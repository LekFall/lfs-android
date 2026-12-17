#!/usr/bin/env python3
"""
Apply Stage-2 JIT acceleration patches to Unicorn 2.0.1 (work/third_party/unicorn):

1. Flat 4 GiB User-Mode Arena Fast-Path (ARM64 + x86-64):
   - Expose uc_set_flat_mem_base(uc, base) in unicorn.h / uc_priv.h / uc.c.
   - Reserve x28 (AArch64) / R15 (x86-64) as the pinned flat arena base register,
     loaded in tcg_target_qemu_prologue from &s->uc->flat_mem_base.
   - Add zero-flag (no TCG_OPF_CALL_CLOBBER, no TCG_OPF_SIDE_EFFECTS) TCG opcodes:
       flat_ld_i32, flat_ld_i64, flat_st_i32, flat_st_i64
     emitted directly by tcg_gen_qemu_ld/st when uc->flat_mem_base != 0 and no
     UC_HOOK_MEM_READ/WRITE hooks exist.
   - Eliminates SoftMMU TLB lookup (9 insns), Unicorn check_exit_request (3 insns +
     tcg_optimize barrier), and TCG_OPF_CALL_CLOBBER register spills/global syncs
     on every guest load/store -> 1 native LDR/STR [x28, wAddr, UXTW] on ARM64!

2. Native Hardware Inline Scalar FP64/FP32 TCG Opcodes (ARM64 + x86-64):
   - Add cpu_fpstt as a TCG global (stays in a host register across basic blocks,
     auto-synced before C helpers & TB exits).
   - Add 4 zero-clobber scalar FP opcodes operating directly in idle host FP regs
     (d0/d1 on AArch64, xmm0/xmm1 on x86-64, zero GPR<->FP domain crossing):
       fp64_slot_op  : reg-reg add/sub/subr/mul/div/divr/sqrt, int->f64, fiop
       fp64_flat_op  : direct flat-mem flds/fsts/f{op}s/f{op}l (3-5 insns!)
       fp64_cmp_op   : branchless fcom/fcomp/fcompp/fucom/ftst/fcomi/fucomi
       fp64_fist_i32 : exact 4-rounding-mode fist/fistp/fisttp m16/m32 + indefinite
   - Eliminates ~96% of all x87 C helper calls (~53% of 3D Guest CPU time + call-site spills).

3. Cross-Page Direct TB Chaining, RAS Fix, Inline Parity/SAHF, Fast REP MOVS/STOS:
   - Relax use_goto_tb & cpu-exec page-straddle check when flat_mem_base != 0
     (direct B chaining across all 391 .text pages; no helper_lookup_tb_ptr on CALL/JMP).
   - Raise TB_JMP_CACHE_BITS from 12 (4096) to 14 (16384).
   - Fix AArch64 tcg_out_goto_long BL -> B bug (prevents Cortex-A76 RAS mispredicts).
   - Inline JCC_P (parity) and SAHF fast paths (eliminates cc_compute_all on MSVC x87 branches).
   - Add fast native flat-arena helper_rep_movs_flat / helper_rep_stos_flat.
"""
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
UNICORN = ROOT / "work" / "third_party" / "unicorn"

UNICORN_H = UNICORN / "include" / "unicorn" / "unicorn.h"
UC_PRIV_H = UNICORN / "include" / "uc_priv.h"
UC_C = UNICORN / "uc.c"
CPU_CORE_H = UNICORN / "qemu" / "include" / "hw" / "core" / "cpu.h"
CPU_EXEC_C = UNICORN / "qemu" / "accel" / "tcg" / "cpu-exec.c"
TCG_OPC_H = UNICORN / "qemu" / "include" / "tcg" / "tcg-opc.h"
TCG_H = UNICORN / "qemu" / "include" / "tcg" / "tcg.h"
TCG_OP_H = UNICORN / "qemu" / "include" / "tcg" / "tcg-op.h"
TCG_C = UNICORN / "qemu" / "tcg" / "tcg.c"
OPTIMIZE_C = UNICORN / "qemu" / "tcg" / "optimize.c"
TCG_OP_C = UNICORN / "qemu" / "tcg" / "tcg-op.c"
AARCH64_TCG = UNICORN / "qemu" / "tcg" / "aarch64" / "tcg-target.inc.c"
I386_TCG = UNICORN / "qemu" / "tcg" / "i386" / "tcg-target.inc.c"
HELPER_H = UNICORN / "qemu" / "target" / "i386" / "helper.h"
FPU_HELPER_C = UNICORN / "qemu" / "target" / "i386" / "fpu_helper.c"
TRANSLATE_C = UNICORN / "qemu" / "target" / "i386" / "translate.c"


def apply_patch(path: pathlib.Path, label: str, old: str, new: str) -> None:
    src = path.read_text(encoding="utf-8")
    if new in src:
        print(f"[patch_unicorn_jit] {label}: already applied.")
        return
    if old not in src:
        print(f"ERROR: [{label}] expected snippet not found in {path}!", file=sys.stderr)
        sys.exit(1)
    path.write_text(src.replace(old, new, 1), encoding="utf-8")
    print(f"[patch_unicorn_jit] Applied {label}!")


def replace_range(path: pathlib.Path, label: str, start_marker: str, end_marker: str,
                  replacement: str, already_marker: str) -> None:
    src = path.read_text(encoding="utf-8")
    if already_marker in src:
        print(f"[patch_unicorn_jit] {label}: already applied.")
        return
    si = src.find(start_marker)
    ei = src.find(end_marker)
    if si < 0 or ei < 0 or ei <= si:
        print(f"ERROR: [{label}] range markers not found in {path}!", file=sys.stderr)
        sys.exit(1)
    path.write_text(src[:si] + replacement + src[ei:], encoding="utf-8")
    print(f"[patch_unicorn_jit] Applied {label}!")


# ===========================================================================
# 1. Unicorn flat_mem_base API (unicorn.h, uc_priv.h, uc.c)
# ===========================================================================
UNICORN_H_OLD = """UNICORN_EXPORT
uc_err uc_context_free(uc_context *context);"""

UNICORN_H_NEW = """UNICORN_EXPORT
uc_err uc_context_free(uc_context *context);

/* Fast flat 32-bit user-mode guest memory arena base (0 = SoftMMU fallback). */
UNICORN_EXPORT
uc_err uc_set_flat_mem_base(uc_engine *uc, uintptr_t base);"""

UC_PRIV_H_OLD = """    int thumb; // thumb mode for ARM
    MemoryRegion **mapped_blocks;
    uint32_t mapped_block_count;"""

UC_PRIV_H_NEW = """    int thumb; // thumb mode for ARM
    uintptr_t flat_mem_base; // contiguous 4 GiB guest VA arena base (0 = SoftMMU)
    MemoryRegion **mapped_blocks;
    uint32_t mapped_block_count;"""

UC_C_OLD = """    return err;
}

#ifdef UNICORN_TRACER"""

UC_C_NEW = """    return err;
}

UNICORN_EXPORT
uc_err uc_set_flat_mem_base(uc_engine *uc, uintptr_t base)
{
    if (!uc) {
        return UC_ERR_HANDLE;
    }
    if (uc->flat_mem_base != base) {
        uc->flat_mem_base = base;
        if (uc->tb_flush) {
            uc->tb_flush(uc);
        }
    }
    return UC_ERR_OK;
}

#ifdef UNICORN_TRACER"""

# ===========================================================================
# 2. TB_JMP_CACHE_BITS = 14 (16384 entries) & cross-page chaining in cpu-exec.c
# ===========================================================================
CPU_CORE_H_OLD = "#define TB_JMP_CACHE_BITS 12"
CPU_CORE_H_NEW = "#define TB_JMP_CACHE_BITS 14"

CPU_EXEC_C_OLD = """    if (tb->page_addr[1] != -1) {
        last_tb = NULL;
    }"""

CPU_EXEC_C_NEW = """    if (!uc->flat_mem_base && tb->page_addr[1] != -1) {
        last_tb = NULL;
    }"""

# ===========================================================================
# 3. TCG Opcodes, Globals, Optimizer, & Generators
# ===========================================================================
TCG_H_OLD = """    TCGv cpu_cc_dst, cpu_cc_src, cpu_cc_src2;
    TCGv_i32 cpu_cc_op;"""

TCG_H_NEW = """    TCGv cpu_cc_dst, cpu_cc_src, cpu_cc_src2;
    TCGv_i32 cpu_cc_op;
    TCGv_i32 cpu_fpstt;"""

TCG_OPC_H_OLD = """DEF(qemu_st_i64, 0, TLADDR_ARGS + DATA64_ARGS, 1,
    TCG_OPF_CALL_CLOBBER | TCG_OPF_SIDE_EFFECTS | TCG_OPF_64BIT)"""

TCG_OPC_H_NEW = """DEF(qemu_st_i64, 0, TLADDR_ARGS + DATA64_ARGS, 1,
    TCG_OPF_CALL_CLOBBER | TCG_OPF_SIDE_EFFECTS | TCG_OPF_64BIT)

/* Fast flat-arena memory & native hardware FP64/FP32 scalar opcodes (64-bit hosts) */
DEF(flat_ld_i32, 1, 1, 1, 0)
DEF(flat_ld_i64, 1, 1, 1, TCG_OPF_64BIT)
DEF(flat_st_i32, 0, 2, 1, 0)
DEF(flat_st_i64, 0, 2, 1, TCG_OPF_64BIT)
DEF(fp64_slot_op, 0, 2, 1, 0)
DEF(fp64_flat_op, 0, 2, 1, 0)
DEF(fp64_cmp_op, 1, 2, 1, 0)
DEF(fp64_fist_i32, 1, 2, 1, 0)"""

TCG_C_OLD = """    case INDEX_op_qemu_ld_i32:
    case INDEX_op_qemu_st_i32:
    case INDEX_op_qemu_ld_i64:
    case INDEX_op_qemu_st_i64:
        return true;"""

TCG_C_NEW = """    case INDEX_op_qemu_ld_i32:
    case INDEX_op_qemu_st_i32:
    case INDEX_op_qemu_ld_i64:
    case INDEX_op_qemu_st_i64:
    case INDEX_op_flat_ld_i32:
    case INDEX_op_flat_ld_i64:
    case INDEX_op_flat_st_i32:
    case INDEX_op_flat_st_i64:
    case INDEX_op_fp64_slot_op:
    case INDEX_op_fp64_flat_op:
    case INDEX_op_fp64_cmp_op:
    case INDEX_op_fp64_fist_i32:
        return true;"""

OPTIMIZE_C_OLD = """            case INDEX_op_qemu_ld_i32:
            case INDEX_op_qemu_ld_i64:
            case INDEX_op_qemu_st_i32:
            case INDEX_op_qemu_st_i64:
            case INDEX_op_call:"""

OPTIMIZE_C_NEW = """            case INDEX_op_qemu_ld_i32:
            case INDEX_op_qemu_ld_i64:
            case INDEX_op_qemu_st_i32:
            case INDEX_op_qemu_st_i64:
            case INDEX_op_flat_ld_i32:
            case INDEX_op_flat_ld_i64:
            case INDEX_op_flat_st_i32:
            case INDEX_op_flat_st_i64:
            case INDEX_op_fp64_flat_op:
            case INDEX_op_call:"""

TCG_OP_H_OLD = """#undef PTR
#undef NAT

#endif /* TCG_TCG_OP_H */"""

TCG_OP_H_NEW = """/* Native hardware FP64/FP32 scalar TCG op subops */
enum {
    FP64_SLOT_ADD      = 0,  /* *dst = *dst + *src */
    FP64_SLOT_SUB      = 1,  /* *dst = *dst - *src */
    FP64_SLOT_SUBR     = 2,  /* *dst = *src - *dst */
    FP64_SLOT_MUL      = 3,  /* *dst = *dst * *src */
    FP64_SLOT_DIV      = 4,  /* *dst = *dst / *src */
    FP64_SLOT_DIVR     = 5,  /* *dst = *src / *dst */
    FP64_SLOT_SQRT     = 6,  /* *dst = sqrt(*dst) */
    FP64_SLOT_FROM_I32 = 7,  /* *dst = (double)(int32_t)src_reg */
    FP64_SLOT_FROM_I64 = 8,  /* *dst = (double)(int64_t)src_reg */
    FP64_SLOT_FIADD    = 9,  /* *dst = *dst + (double)(int32_t)src_reg */
    FP64_SLOT_FIMUL    = 10, /* *dst = *dst * (double)(int32_t)src_reg */
    FP64_SLOT_FISUB    = 11, /* *dst = *dst - (double)(int32_t)src_reg */
    FP64_SLOT_FISUBR   = 12, /* *dst = (double)(int32_t)src_reg - *dst */
    FP64_SLOT_FIDIV    = 13, /* *dst = *dst / (double)(int32_t)src_reg */
    FP64_SLOT_FIDIVR   = 14, /* *dst = (double)(int32_t)src_reg / *dst */
};

enum {
    FP64_FLAT_LDS   = 0,  /* *slot = (double)*(float*)mem */
    FP64_FLAT_STS   = 1,  /* *(float*)mem = (float)*slot */
    FP64_FLAT_ADDS  = 2,  /* *slot = *slot + (double)*(float*)mem */
    FP64_FLAT_SUBS  = 3,  /* *slot = *slot - (double)*(float*)mem */
    FP64_FLAT_SUBRS = 4,  /* *slot = (double)*(float*)mem - *slot */
    FP64_FLAT_MULS  = 5,  /* *slot = *slot * (double)*(float*)mem */
    FP64_FLAT_DIVS  = 6,  /* *slot = *slot / (double)*(float*)mem */
    FP64_FLAT_DIVRS = 7,  /* *slot = (double)*(float*)mem / *slot */
    FP64_FLAT_ADDL  = 8,  /* *slot = *slot + *(double*)mem */
    FP64_FLAT_SUBL  = 9,  /* *slot = *slot - *(double*)mem */
    FP64_FLAT_SUBRL = 10, /* *slot = *(double*)mem - *slot */
    FP64_FLAT_MULL  = 11, /* *slot = *slot * *(double*)mem */
    FP64_FLAT_DIVL  = 12, /* *slot = *slot / *(double*)mem */
    FP64_FLAT_DIVRL = 13, /* *slot = *(double*)mem / *slot */
};

enum {
    FP64_CMP_SRC_SLOT = 0, /* b = *(double*)arg2 */
    FP64_CMP_SRC_M32  = 1, /* b = (double)*(float*)(flat + arg2) */
    FP64_CMP_SRC_M64  = 2, /* b = *(double*)(flat + arg2) */
    FP64_CMP_SRC_ZERO = 3, /* b = 0.0 (ftst) */
    FP64_CMP_SRC_I32  = 4, /* b = (double)(int32_t)arg2 (ficom) */
    FP64_CMP_SRC_MASK = 7,
    FP64_CMP_OUT_FPUS   = 0, /* returns C3/C2/C0 mask in bits 14/10/8 (0x0000/0x0100/0x4000/0x4500) */
    FP64_CMP_OUT_EFLAGS = 8, /* returns ZF/PF/CF mask in bits 6/2/0   (0x00/0x01/0x40/0x45) */
};

enum {
    FP64_FIST_TRUNC = 1, /* force truncate toward zero (fisttp) */
    FP64_FIST_I16   = 2, /* 16-bit signed output & 0x8000 indefinite */
};

void tcg_gen_fp64_slot_op(TCGContext *tcg_ctx, TCGv_ptr dst_slot, TCGv_ptr src_slot, int subop);
void tcg_gen_fp64_slot_i32(TCGContext *tcg_ctx, TCGv_ptr dst_slot, TCGv_i32 src_val, int subop);
void tcg_gen_fp64_slot_i64(TCGContext *tcg_ctx, TCGv_ptr dst_slot, TCGv_i64 src_val, int subop);
void tcg_gen_fp64_flat_op(TCGContext *tcg_ctx, TCGv_ptr slot_ptr, TCGv addr, int subop);
void tcg_gen_fp64_cmp_op(TCGContext *tcg_ctx, TCGv_i32 res, TCGv_ptr slot0, TCGv_ptr src_or_addr, int mode);
void tcg_gen_fp64_cmp_i32(TCGContext *tcg_ctx, TCGv_i32 res, TCGv_ptr slot0, TCGv_i32 src_val, int mode);
void tcg_gen_fp64_fist_i32(TCGContext *tcg_ctx, TCGv_i32 res, TCGv_ptr slot_ptr, TCGv_i32 fpuc, int flags);

#undef PTR
#undef NAT

#endif /* TCG_TCG_OP_H */"""

TCG_OP_C_LD32_OLD = """    gen_ldst_i32(tcg_ctx, INDEX_op_qemu_ld_i32, val, addr, memop, idx);

    if ((orig_memop ^ memop) & MO_BSWAP) {"""

TCG_OP_C_LD32_NEW = """#if TCG_TARGET_REG_BITS == 64 && (defined(__aarch64__) || defined(__x86_64__))
    if (tcg_ctx->uc->flat_mem_base && !(orig_memop & MO_BSWAP) &&
        !HOOK_EXISTS(tcg_ctx->uc, UC_HOOK_MEM_READ)) {
#if defined(__x86_64__)
        TCGv addr32 = tcg_temp_new(tcg_ctx);
        tcg_gen_ext32u_tl(tcg_ctx, addr32, addr);
        tcg_gen_op3(tcg_ctx, INDEX_op_flat_ld_i32,
                    tcgv_i32_arg(tcg_ctx, val), tcgv_i64_arg(tcg_ctx, addr32), memop);
        tcg_temp_free(tcg_ctx, addr32);
#else
        tcg_gen_op3(tcg_ctx, INDEX_op_flat_ld_i32,
                    tcgv_i32_arg(tcg_ctx, val), tcgv_i64_arg(tcg_ctx, addr), memop);
#endif
        return;
    }
#endif
    gen_ldst_i32(tcg_ctx, INDEX_op_qemu_ld_i32, val, addr, memop, idx);

    if ((orig_memop ^ memop) & MO_BSWAP) {"""

TCG_OP_C_ST32_OLD = """    gen_ldst_i32(tcg_ctx, INDEX_op_qemu_st_i32, val, addr, memop, idx);

    if (swap) {"""

TCG_OP_C_ST32_NEW = """#if TCG_TARGET_REG_BITS == 64 && (defined(__aarch64__) || defined(__x86_64__))
    if (tcg_ctx->uc->flat_mem_base && !(memop & MO_BSWAP) &&
        !HOOK_EXISTS(tcg_ctx->uc, UC_HOOK_MEM_WRITE)) {
#if defined(__x86_64__)
        TCGv addr32 = tcg_temp_new(tcg_ctx);
        tcg_gen_ext32u_tl(tcg_ctx, addr32, addr);
        tcg_gen_op3(tcg_ctx, INDEX_op_flat_st_i32,
                    tcgv_i32_arg(tcg_ctx, val), tcgv_i64_arg(tcg_ctx, addr32), memop);
        tcg_temp_free(tcg_ctx, addr32);
#else
        tcg_gen_op3(tcg_ctx, INDEX_op_flat_st_i32,
                    tcgv_i32_arg(tcg_ctx, val), tcgv_i64_arg(tcg_ctx, addr), memop);
#endif
        return;
    }
#endif
    gen_ldst_i32(tcg_ctx, INDEX_op_qemu_st_i32, val, addr, memop, idx);

    if (swap) {"""

TCG_OP_C_LD64_OLD = """    gen_ldst_i64(tcg_ctx, INDEX_op_qemu_ld_i64, val, addr, memop, idx);

    if ((orig_memop ^ memop) & MO_BSWAP) {"""

TCG_OP_C_LD64_NEW = """#if TCG_TARGET_REG_BITS == 64 && (defined(__aarch64__) || defined(__x86_64__))
    if (tcg_ctx->uc->flat_mem_base && !(orig_memop & MO_BSWAP) &&
        !HOOK_EXISTS(tcg_ctx->uc, UC_HOOK_MEM_READ)) {
#if defined(__x86_64__)
        TCGv addr32 = tcg_temp_new(tcg_ctx);
        tcg_gen_ext32u_tl(tcg_ctx, addr32, addr);
        tcg_gen_op3i_i64(tcg_ctx, INDEX_op_flat_ld_i64, val, addr32, memop);
        tcg_temp_free(tcg_ctx, addr32);
#else
        tcg_gen_op3i_i64(tcg_ctx, INDEX_op_flat_ld_i64, val, addr, memop);
#endif
        return;
    }
#endif
    gen_ldst_i64(tcg_ctx, INDEX_op_qemu_ld_i64, val, addr, memop, idx);

    if ((orig_memop ^ memop) & MO_BSWAP) {"""

TCG_OP_C_ST64_OLD = """    gen_ldst_i64(tcg_ctx, INDEX_op_qemu_st_i64, val, addr, memop, idx);

    if (swap) {"""

TCG_OP_C_ST64_NEW = """#if TCG_TARGET_REG_BITS == 64 && (defined(__aarch64__) || defined(__x86_64__))
    if (tcg_ctx->uc->flat_mem_base && !(memop & MO_BSWAP) &&
        !HOOK_EXISTS(tcg_ctx->uc, UC_HOOK_MEM_WRITE)) {
#if defined(__x86_64__)
        TCGv addr32 = tcg_temp_new(tcg_ctx);
        tcg_gen_ext32u_tl(tcg_ctx, addr32, addr);
        tcg_gen_op3i_i64(tcg_ctx, INDEX_op_flat_st_i64, val, addr32, memop);
        tcg_temp_free(tcg_ctx, addr32);
#else
        tcg_gen_op3i_i64(tcg_ctx, INDEX_op_flat_st_i64, val, addr, memop);
#endif
        return;
    }
#endif
    gen_ldst_i64(tcg_ctx, INDEX_op_qemu_st_i64, val, addr, memop, idx);

    if (swap) {"""

TCG_OP_C_FP_ANCHOR = """static void tcg_gen_ext_i32(TCGContext *tcg_ctx, TCGv_i32 ret, TCGv_i32 val, MemOp opc)"""

TCG_OP_C_FP_NEW = """void tcg_gen_fp64_slot_op(TCGContext *tcg_ctx, TCGv_ptr dst_slot, TCGv_ptr src_slot, int subop)
{
    tcg_gen_op3(tcg_ctx, INDEX_op_fp64_slot_op,
                tcgv_ptr_arg(tcg_ctx, dst_slot), tcgv_ptr_arg(tcg_ctx, src_slot), subop);
}

void tcg_gen_fp64_slot_i32(TCGContext *tcg_ctx, TCGv_ptr dst_slot, TCGv_i32 src_val, int subop)
{
    tcg_gen_op3(tcg_ctx, INDEX_op_fp64_slot_op,
                tcgv_ptr_arg(tcg_ctx, dst_slot), tcgv_i32_arg(tcg_ctx, src_val), subop);
}

void tcg_gen_fp64_slot_i64(TCGContext *tcg_ctx, TCGv_ptr dst_slot, TCGv_i64 src_val, int subop)
{
    tcg_gen_op3(tcg_ctx, INDEX_op_fp64_slot_op,
                tcgv_ptr_arg(tcg_ctx, dst_slot), tcgv_i64_arg(tcg_ctx, src_val), subop);
}

void tcg_gen_fp64_flat_op(TCGContext *tcg_ctx, TCGv_ptr slot_ptr, TCGv addr, int subop)
{
#if defined(__x86_64__)
    TCGv addr32 = tcg_temp_new(tcg_ctx);
    tcg_gen_ext32u_tl(tcg_ctx, addr32, addr);
    tcg_gen_op3(tcg_ctx, INDEX_op_fp64_flat_op,
                tcgv_ptr_arg(tcg_ctx, slot_ptr), tcgv_i64_arg(tcg_ctx, addr32), subop);
    tcg_temp_free(tcg_ctx, addr32);
#else
    tcg_gen_op3(tcg_ctx, INDEX_op_fp64_flat_op,
                tcgv_ptr_arg(tcg_ctx, slot_ptr), tcgv_i64_arg(tcg_ctx, addr), subop);
#endif
}

void tcg_gen_fp64_cmp_op(TCGContext *tcg_ctx, TCGv_i32 res, TCGv_ptr slot0, TCGv_ptr src_or_addr, int mode)
{
#if defined(__x86_64__)
    int sk = mode & FP64_CMP_SRC_MASK;
    if (sk == FP64_CMP_SRC_M32 || sk == FP64_CMP_SRC_M64) {
        TCGv_i64 addr32 = tcg_temp_new_i64(tcg_ctx);
        tcg_gen_ext32u_i64(tcg_ctx, addr32, (TCGv_i64)src_or_addr);
        tcg_gen_op4(tcg_ctx, INDEX_op_fp64_cmp_op,
                    tcgv_i32_arg(tcg_ctx, res), tcgv_ptr_arg(tcg_ctx, slot0),
                    tcgv_i64_arg(tcg_ctx, addr32), mode);
        tcg_temp_free_i64(tcg_ctx, addr32);
        return;
    }
#endif
    tcg_gen_op4(tcg_ctx, INDEX_op_fp64_cmp_op,
                tcgv_i32_arg(tcg_ctx, res), tcgv_ptr_arg(tcg_ctx, slot0),
                tcgv_ptr_arg(tcg_ctx, src_or_addr), mode);
}

void tcg_gen_fp64_cmp_i32(TCGContext *tcg_ctx, TCGv_i32 res, TCGv_ptr slot0, TCGv_i32 src_val, int mode)
{
    tcg_gen_op4(tcg_ctx, INDEX_op_fp64_cmp_op,
                tcgv_i32_arg(tcg_ctx, res), tcgv_ptr_arg(tcg_ctx, slot0),
                tcgv_i32_arg(tcg_ctx, src_val), mode);
}

void tcg_gen_fp64_fist_i32(TCGContext *tcg_ctx, TCGv_i32 res, TCGv_ptr slot_ptr, TCGv_i32 fpuc, int flags)
{
    tcg_gen_op4(tcg_ctx, INDEX_op_fp64_fist_i32,
                tcgv_i32_arg(tcg_ctx, res), tcgv_ptr_arg(tcg_ctx, slot_ptr),
                tcgv_i32_arg(tcg_ctx, fpuc), flags);
}

static void tcg_gen_ext_i32(TCGContext *tcg_ctx, TCGv_i32 ret, TCGv_i32 val, MemOp opc)"""

# ===========================================================================
# 4. AArch64 TCG Backend (tcg/aarch64/tcg-target.inc.c)
# ===========================================================================
A64_GOTO_LONG_OLD = """static inline void tcg_out_goto_long(TCGContext *s, tcg_insn_unit *target)
{
    ptrdiff_t offset = target - s->code_ptr;
    if (offset == sextract64(offset, 0, 26)) {
        tcg_out_insn(s, 3206, BL, offset);
    } else {"""

A64_GOTO_LONG_NEW = """static inline void tcg_out_goto_long(TCGContext *s, tcg_insn_unit *target)
{
    ptrdiff_t offset = target - s->code_ptr;
    if (offset == sextract64(offset, 0, 26)) {
        /* Use B (not BL) to avoid polluting the Cortex-A76 Return Address Stack! */
        tcg_out_insn(s, 3206, B, offset);
    } else {"""

A64_FP_HELPERS_ANCHOR = """static void tcg_out_qemu_ld(TCGContext *s, TCGReg data_reg, TCGReg addr_reg,"""

A64_FP_HELPERS_NEW = """/* Native ARMv8.0-A scalar FP64/FP32 inline emitters (verified with NDK llvm-objdump) */
static void tcg_out_a64_fp64_slot_op(TCGContext *s, TCGReg dst_ptr, TCGReg src_arg, int subop)
{
    /* d0 = 0, d1 = 1; all encodings ARMv8.0-A baseline */
    if (subop == FP64_SLOT_FROM_I32) {
        tcg_out32(s, 0x1E620000u | ((uint32_t)src_arg << 5) | 0u);  /* scvtf d0, w_src */
        tcg_out32(s, 0xFD000000u | ((uint32_t)dst_ptr << 5) | 0u);  /* str d0, [dst] */
        return;
    }
    if (subop == FP64_SLOT_FROM_I64) {
        tcg_out32(s, 0x9E620000u | ((uint32_t)src_arg << 5) | 0u);  /* scvtf d0, x_src */
        tcg_out32(s, 0xFD000000u | ((uint32_t)dst_ptr << 5) | 0u);  /* str d0, [dst] */
        return;
    }
    tcg_out32(s, 0xFD400000u | ((uint32_t)dst_ptr << 5) | 0u);      /* ldr d0, [dst] */
    if (subop == FP64_SLOT_SQRT) {
        tcg_out32(s, 0x1E61C000u | (0u << 5) | 0u);                 /* fsqrt d0, d0 */
        tcg_out32(s, 0xFD000000u | ((uint32_t)dst_ptr << 5) | 0u);  /* str d0, [dst] */
        return;
    }
    if (subop >= FP64_SLOT_FIADD) {
        tcg_out32(s, 0x1E620000u | ((uint32_t)src_arg << 5) | 1u);  /* scvtf d1, w_src */
    } else {
        tcg_out32(s, 0xFD400000u | ((uint32_t)src_arg << 5) | 1u);  /* ldr d1, [src] */
    }
    switch (subop) {
    case FP64_SLOT_ADD:
    case FP64_SLOT_FIADD:
        tcg_out32(s, 0x1E602800u | (1u << 16) | (0u << 5) | 0u);    /* fadd d0, d0, d1 */
        break;
    case FP64_SLOT_SUB:
    case FP64_SLOT_FISUB:
        tcg_out32(s, 0x1E603800u | (1u << 16) | (0u << 5) | 0u);    /* fsub d0, d0, d1 */
        break;
    case FP64_SLOT_SUBR:
    case FP64_SLOT_FISUBR:
        tcg_out32(s, 0x1E603800u | (0u << 16) | (1u << 5) | 0u);    /* fsub d0, d1, d0 */
        break;
    case FP64_SLOT_MUL:
    case FP64_SLOT_FIMUL:
        tcg_out32(s, 0x1E600800u | (1u << 16) | (0u << 5) | 0u);    /* fmul d0, d0, d1 */
        break;
    case FP64_SLOT_DIV:
    case FP64_SLOT_FIDIV:
        tcg_out32(s, 0x1E601800u | (1u << 16) | (0u << 5) | 0u);    /* fdiv d0, d0, d1 */
        break;
    case FP64_SLOT_DIVR:
    case FP64_SLOT_FIDIVR:
        tcg_out32(s, 0x1E601800u | (0u << 16) | (1u << 5) | 0u);    /* fdiv d0, d1, d0 */
        break;
    default:
        tcg_abort();
    }
    tcg_out32(s, 0xFD000000u | ((uint32_t)dst_ptr << 5) | 0u);      /* str d0, [dst] */
}

static void tcg_out_a64_fp64_flat_op(TCGContext *s, TCGReg slot_ptr, TCGReg addr_r, int subop)
{
    /* x28 = flat arena base; [x28, w_addr, uxtw] hardware zero-extends 32-bit addr */
    const uint32_t base = (uint32_t)TCG_REG_X28;
    const uint32_t rm = (uint32_t)addr_r;
    if (subop == FP64_FLAT_LDS) {
        tcg_out32(s, 0xBC604800u | (rm << 16) | (base << 5) | 0u);  /* ldr s0, [x28, w_addr, uxtw] */
        tcg_out32(s, 0x1E22C000u | (0u << 5) | 0u);                 /* fcvt d0, s0 */
        tcg_out32(s, 0xFD000000u | ((uint32_t)slot_ptr << 5) | 0u); /* str d0, [slot] */
        return;
    }
    if (subop == FP64_FLAT_STS) {
        tcg_out32(s, 0xFD400000u | ((uint32_t)slot_ptr << 5) | 0u); /* ldr d0, [slot] */
        tcg_out32(s, 0x1E624000u | (0u << 5) | 0u);                 /* fcvt s0, d0 */
        tcg_out32(s, 0xBC204800u | (rm << 16) | (base << 5) | 0u);  /* str s0, [x28, w_addr, uxtw] */
        return;
    }
    tcg_out32(s, 0xFD400000u | ((uint32_t)slot_ptr << 5) | 0u);     /* ldr d0, [slot] */
    if (subop <= FP64_FLAT_DIVRS) {
        tcg_out32(s, 0xBC604800u | (rm << 16) | (base << 5) | 1u);  /* ldr s1, [x28, w_addr, uxtw] */
        tcg_out32(s, 0x1E22C000u | (1u << 5) | 1u);                 /* fcvt d1, s1 */
    } else {
        tcg_out32(s, 0xFC604800u | (rm << 16) | (base << 5) | 1u);  /* ldr d1, [x28, w_addr, uxtw] */
    }
    switch (subop) {
    case FP64_FLAT_ADDS: case FP64_FLAT_ADDL:
        tcg_out32(s, 0x1E602800u | (1u << 16) | (0u << 5) | 0u);    /* fadd d0, d0, d1 */
        break;
    case FP64_FLAT_SUBS: case FP64_FLAT_SUBL:
        tcg_out32(s, 0x1E603800u | (1u << 16) | (0u << 5) | 0u);    /* fsub d0, d0, d1 */
        break;
    case FP64_FLAT_SUBRS: case FP64_FLAT_SUBRL:
        tcg_out32(s, 0x1E603800u | (0u << 16) | (1u << 5) | 0u);    /* fsub d0, d1, d0 */
        break;
    case FP64_FLAT_MULS: case FP64_FLAT_MULL:
        tcg_out32(s, 0x1E600800u | (1u << 16) | (0u << 5) | 0u);    /* fmul d0, d0, d1 */
        break;
    case FP64_FLAT_DIVS: case FP64_FLAT_DIVL:
        tcg_out32(s, 0x1E601800u | (1u << 16) | (0u << 5) | 0u);    /* fdiv d0, d0, d1 */
        break;
    case FP64_FLAT_DIVRS: case FP64_FLAT_DIVRL:
        tcg_out32(s, 0x1E601800u | (0u << 16) | (1u << 5) | 0u);    /* fdiv d0, d1, d0 */
        break;
    default:
        tcg_abort();
    }
    tcg_out32(s, 0xFD000000u | ((uint32_t)slot_ptr << 5) | 0u);     /* str d0, [slot] */
}

static void tcg_out_a64_fp64_cmp_op(TCGContext *s, TCGReg dst_r, TCGReg slot0, TCGReg src_arg, int mode)
{
    const uint32_t base = (uint32_t)TCG_REG_X28;
    const uint32_t tmp = (uint32_t)TCG_REG_TMP;
    const uint32_t rd = (uint32_t)dst_r;
    int sk = mode & FP64_CMP_SRC_MASK;
    bool eflags = (mode & FP64_CMP_OUT_EFLAGS) != 0;
    uint32_t v_lt = eflags ? 0x01u : 0x0100u;
    uint32_t v_eq = eflags ? 0x40u : 0x4000u;
    uint32_t v_un = eflags ? 0x45u : 0x4500u;

    tcg_out32(s, 0xFD400000u | ((uint32_t)slot0 << 5) | 0u);        /* ldr d0, [slot0] */
    if (sk == FP64_CMP_SRC_ZERO) {
        tcg_out32(s, 0x1E602008u | (0u << 5));                      /* fcmp d0, #0.0 */
    } else {
        if (sk == FP64_CMP_SRC_SLOT) {
            tcg_out32(s, 0xFD400000u | ((uint32_t)src_arg << 5) | 1u); /* ldr d1, [src] */
        } else if (sk == FP64_CMP_SRC_M32) {
            tcg_out32(s, 0xBC604800u | ((uint32_t)src_arg << 16) | (base << 5) | 1u);
            tcg_out32(s, 0x1E22C000u | (1u << 5) | 1u);             /* fcvt d1, s1 */
        } else if (sk == FP64_CMP_SRC_M64) {
            tcg_out32(s, 0xFC604800u | ((uint32_t)src_arg << 16) | (base << 5) | 1u);
        } else { /* FP64_CMP_SRC_I32 */
            tcg_out32(s, 0x1E620000u | ((uint32_t)src_arg << 5) | 1u); /* scvtf d1, w_src */
        }
        tcg_out32(s, 0x1E602000u | (1u << 16) | (0u << 5));         /* fcmp d0, d1 */
    }
    /* Branchless NZCV -> x87 fpus / EFLAGS bits (GT=0, LT=mi, EQ=eq, UN=vs) */
    tcg_out32(s, 0x52800000u | rd);                                 /* movz w_dst, #0 */
    tcg_out32(s, 0x52800000u | (v_lt << 5) | tmp);                  /* movz w_tmp, #v_lt */
    tcg_out32(s, 0x1A800000u | (rd << 16) | (4u << 12) | (tmp << 5) | rd); /* csel mi */
    tcg_out32(s, 0x52800000u | (v_eq << 5) | tmp);                  /* movz w_tmp, #v_eq */
    tcg_out32(s, 0x1A800000u | (rd << 16) | (0u << 12) | (tmp << 5) | rd); /* csel eq */
    tcg_out32(s, 0x52800000u | (v_un << 5) | tmp);                  /* movz w_tmp, #v_un */
    tcg_out32(s, 0x1A800000u | (rd << 16) | (6u << 12) | (tmp << 5) | rd); /* csel vs */
}

static void tcg_out_a64_fp64_fist_i32(TCGContext *s, TCGReg dst_r, TCGReg slot_ptr, TCGReg fpuc_r, int flags)
{
    const uint32_t rd = (uint32_t)dst_r;
    const uint32_t tmp = (uint32_t)TCG_REG_TMP;
    bool trunc = (flags & FP64_FIST_TRUNC) != 0;
    bool is16 = (flags & FP64_FIST_I16) != 0;

    tcg_out32(s, 0xFD400000u | ((uint32_t)slot_ptr << 5) | 0u);     /* ldr d0, [slot] */
    if (trunc) {
        tcg_out32(s, 0x9E780000u | (0u << 5) | rd);                 /* fcvtzs x_dst, d0 */
    } else {
        tcg_out32(s, 0x12160400u | ((uint32_t)fpuc_r << 5) | tmp);  /* and w_tmp, w_fpuc, #0xc00 */
        tcg_out32(s, 0x35000000u | (3u << 5) | tmp);                /* cbnz w_tmp, +3 (not_near) */
        tcg_out32(s, 0x9E600000u | (0u << 5) | rd);                 /* fcvtns x_dst, d0 */
        tcg_out32(s, 0x14000000u | 10u);                            /* b +10 (chk) */
        /* not_near: */
        tcg_out32(s, 0x7100001Fu | (0xC00u << 10) | (tmp << 5));    /* cmp w_tmp, #0xc00 */
        tcg_out32(s, 0x54000000u | (3u << 5) | 1u);                 /* b.ne +3 (not_trunc) */
        tcg_out32(s, 0x9E780000u | (0u << 5) | rd);                 /* fcvtzs x_dst, d0 */
        tcg_out32(s, 0x14000000u | 6u);                             /* b +6 (chk) */
        /* not_trunc: */
        tcg_out32(s, 0x7100001Fu | (0x400u << 10) | (tmp << 5));    /* cmp w_tmp, #0x400 */
        tcg_out32(s, 0x54000000u | (3u << 5) | 1u);                 /* b.ne +3 (ceil) */
        tcg_out32(s, 0x9E700000u | (0u << 5) | rd);                 /* fcvtms x_dst, d0 */
        tcg_out32(s, 0x14000000u | 2u);                             /* b +2 (chk) */
        /* ceil: */
        tcg_out32(s, 0x9E680000u | (0u << 5) | rd);                 /* fcvtps x_dst, d0 */
    }
    /* chk: verify x_dst fits in int32/int16 and d0 is not NaN, else x87 indefinite */
    tcg_out32(s, (is16 ? 0x93403C00u : 0x93407C00u) | (rd << 5) | tmp); /* sxth/sxtw x_tmp, w_dst */
    tcg_out32(s, 0xEB00001Fu | (tmp << 16) | (rd << 5));            /* cmp x_dst, x_tmp */
    tcg_out32(s, 0x54000000u | (3u << 5) | 1u);                     /* b.ne +3 (indef) */
    tcg_out32(s, 0x1E602000u | (0u << 16) | (0u << 5));             /* fcmp d0, d0 */
    tcg_out32(s, 0x54000000u | (2u << 5) | 7u);                     /* b.vc +2 (done) */
    /* indef: */
    if (is16) {
        tcg_out32(s, 0x52800000u | (0x8000u << 5) | rd);            /* movz w_dst, #0x8000 */
    } else {
        tcg_out32(s, 0x52A00000u | (0x8000u << 5) | rd);            /* movz w_dst, #0x8000, lsl #16 */
    }
}

static void tcg_out_qemu_ld(TCGContext *s, TCGReg data_reg, TCGReg addr_reg,"""

A64_OUT_OP_OLD = """    case INDEX_op_qemu_st_i32:
    case INDEX_op_qemu_st_i64:
        tcg_out_qemu_st(s, REG0(0), a1, a2);
        break;"""

A64_OUT_OP_NEW = """    case INDEX_op_qemu_st_i32:
    case INDEX_op_qemu_st_i64:
        tcg_out_qemu_st(s, REG0(0), a1, a2);
        break;

    case INDEX_op_flat_ld_i32:
    case INDEX_op_flat_ld_i64:
        tcg_out_qemu_ld_direct(s, a2, ext, a0, TCG_REG_X28, TCG_TYPE_I32, a1);
        break;
    case INDEX_op_flat_st_i32:
    case INDEX_op_flat_st_i64:
        tcg_out_qemu_st_direct(s, a2, REG0(0), TCG_REG_X28, TCG_TYPE_I32, a1);
        break;
    case INDEX_op_fp64_slot_op:
        tcg_out_a64_fp64_slot_op(s, a0, a1, a2);
        break;
    case INDEX_op_fp64_flat_op:
        tcg_out_a64_fp64_flat_op(s, a0, a1, a2);
        break;
    case INDEX_op_fp64_cmp_op:
        tcg_out_a64_fp64_cmp_op(s, a0, a1, a2, args[3]);
        break;
    case INDEX_op_fp64_fist_i32:
        tcg_out_a64_fp64_fist_i32(s, a0, a1, a2, args[3]);
        break;"""

A64_OP_DEF_OLD = """    case INDEX_op_qemu_st_i32:
    case INDEX_op_qemu_st_i64:
        return &lZ_l;"""

A64_OP_DEF_NEW = """    case INDEX_op_qemu_st_i32:
    case INDEX_op_qemu_st_i64:
        return &lZ_l;

    case INDEX_op_flat_ld_i32:
    case INDEX_op_flat_ld_i64:
    case INDEX_op_fp64_slot_op:
    case INDEX_op_fp64_flat_op:
        return &r_r;
    case INDEX_op_flat_st_i32:
    case INDEX_op_flat_st_i64:
        return &rZ_r;
    case INDEX_op_fp64_cmp_op:
    case INDEX_op_fp64_fist_i32: {
        static const TCGTargetOpDef er_r_r = { .args_ct_str = { "&r", "r", "r" } };
        return &er_r_r;
    }"""

A64_INIT_OLD = """    tcg_regset_set_reg(s->reserved_regs, TCG_REG_X18); /* platform register */
    tcg_regset_set_reg(s->reserved_regs, TCG_VEC_TMP);"""

A64_INIT_NEW = """    tcg_regset_set_reg(s->reserved_regs, TCG_REG_X18); /* platform register */
    tcg_regset_set_reg(s->reserved_regs, TCG_REG_X28); /* flat arena base */
    tcg_regset_set_reg(s->reserved_regs, TCG_VEC_TMP);"""

A64_PROLOGUE_OLD = """    tcg_out_mov(s, TCG_TYPE_PTR, TCG_AREG0, tcg_target_call_iarg_regs[0]);
    tcg_out_insn(s, 3207, BR, tcg_target_call_iarg_regs[1]);"""

A64_PROLOGUE_NEW = """    tcg_out_mov(s, TCG_TYPE_PTR, TCG_AREG0, tcg_target_call_iarg_regs[0]);
    /* Load live uc->flat_mem_base into pinned callee-saved x28 */
    tcg_out_movi(s, TCG_TYPE_PTR, TCG_REG_X28, (uintptr_t)&s->uc->flat_mem_base);
    tcg_out_ld(s, TCG_TYPE_PTR, TCG_REG_X28, TCG_REG_X28, 0);
    tcg_out_insn(s, 3207, BR, tcg_target_call_iarg_regs[1]);"""

# ===========================================================================
# 5. x86-64 TCG Backend (tcg/i386/tcg-target.inc.c)
# ===========================================================================
X86_FP_HELPERS_ANCHOR = """static void tcg_out_qemu_ld(TCGContext *s, const TCGArg *args, bool is64)"""

X86_FP_HELPERS_NEW = """/* Native x86-64 SSE2 scalar FP64/FP32 inline emitters (xmm0/xmm1 idle for x86 guest) */
#if TCG_TARGET_REG_BITS == 64
#define LFS_OPC_MOVSD_VxWx  (0x10 | P_EXT | P_SIMDF2)
#define LFS_OPC_MOVSD_WxVx  (0x11 | P_EXT | P_SIMDF2)
#define LFS_OPC_MOVSS_WxVx  (0x11 | P_EXT | P_SIMDF3)
#define LFS_OPC_ADDSD       (0x58 | P_EXT | P_SIMDF2)
#define LFS_OPC_SUBSD       (0x5c | P_EXT | P_SIMDF2)
#define LFS_OPC_MULSD       (0x59 | P_EXT | P_SIMDF2)
#define LFS_OPC_DIVSD       (0x5e | P_EXT | P_SIMDF2)
#define LFS_OPC_SQRTSD      (0x51 | P_EXT | P_SIMDF2)
#define LFS_OPC_CVTSS2SD    (0x5a | P_EXT | P_SIMDF3)
#define LFS_OPC_CVTSD2SS    (0x5a | P_EXT | P_SIMDF2)
#define LFS_OPC_CVTSI2SD32  (0x2a | P_EXT | P_SIMDF2)
#define LFS_OPC_CVTSI2SD64  (0x2a | P_EXT | P_SIMDF2 | P_REXW)
#define LFS_OPC_CVTSD2SI64  (0x2d | P_EXT | P_SIMDF2 | P_REXW)
#define LFS_OPC_CVTTSD2SI64 (0x2c | P_EXT | P_SIMDF2 | P_REXW)
#define LFS_OPC_UCOMISD     (0x2e | P_EXT | P_DATA16)
#define LFS_OPC_XORPD       (0x57 | P_EXT | P_DATA16)

static void tcg_out_x86_fp64_slot_op(TCGContext *s, TCGReg dst_ptr, TCGReg src_arg, int subop)
{
    if (subop == FP64_SLOT_FROM_I32) {
        tcg_out_modrm(s, LFS_OPC_CVTSI2SD32, TCG_REG_XMM0, src_arg);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, dst_ptr, 0);
        return;
    }
    if (subop == FP64_SLOT_FROM_I64) {
        tcg_out_modrm(s, LFS_OPC_CVTSI2SD64, TCG_REG_XMM0, src_arg);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, dst_ptr, 0);
        return;
    }
    if (subop == FP64_SLOT_SQRT) {
        tcg_out_modrm_offset(s, LFS_OPC_SQRTSD, TCG_REG_XMM0, dst_ptr, 0);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, dst_ptr, 0);
        return;
    }
    if (subop >= FP64_SLOT_FIADD) {
        tcg_out_modrm(s, LFS_OPC_CVTSI2SD32, TCG_REG_XMM1, src_arg);
    } else {
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_VxWx, TCG_REG_XMM1, src_arg, 0);
    }
    tcg_out_modrm_offset(s, LFS_OPC_MOVSD_VxWx, TCG_REG_XMM0, dst_ptr, 0);
    switch (subop) {
    case FP64_SLOT_ADD: case FP64_SLOT_FIADD:
        tcg_out_modrm(s, LFS_OPC_ADDSD, TCG_REG_XMM0, TCG_REG_XMM1);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, dst_ptr, 0);
        break;
    case FP64_SLOT_SUB: case FP64_SLOT_FISUB:
        tcg_out_modrm(s, LFS_OPC_SUBSD, TCG_REG_XMM0, TCG_REG_XMM1);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, dst_ptr, 0);
        break;
    case FP64_SLOT_SUBR: case FP64_SLOT_FISUBR:
        tcg_out_modrm(s, LFS_OPC_SUBSD, TCG_REG_XMM1, TCG_REG_XMM0);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM1, dst_ptr, 0);
        break;
    case FP64_SLOT_MUL: case FP64_SLOT_FIMUL:
        tcg_out_modrm(s, LFS_OPC_MULSD, TCG_REG_XMM0, TCG_REG_XMM1);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, dst_ptr, 0);
        break;
    case FP64_SLOT_DIV: case FP64_SLOT_FIDIV:
        tcg_out_modrm(s, LFS_OPC_DIVSD, TCG_REG_XMM0, TCG_REG_XMM1);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, dst_ptr, 0);
        break;
    case FP64_SLOT_DIVR: case FP64_SLOT_FIDIVR:
        tcg_out_modrm(s, LFS_OPC_DIVSD, TCG_REG_XMM1, TCG_REG_XMM0);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM1, dst_ptr, 0);
        break;
    default:
        tcg_abort();
    }
}

static void tcg_out_x86_fp64_flat_op(TCGContext *s, TCGReg slot_ptr, TCGReg addr_r, int subop)
{
    if (subop == FP64_FLAT_LDS) {
        tcg_out_modrm_sib_offset(s, LFS_OPC_CVTSS2SD, TCG_REG_XMM0, TCG_REG_R15, addr_r, 0, 0);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, slot_ptr, 0);
        return;
    }
    if (subop == FP64_FLAT_STS) {
        tcg_out_modrm_offset(s, LFS_OPC_CVTSD2SS, TCG_REG_XMM0, slot_ptr, 0);
        tcg_out_modrm_sib_offset(s, LFS_OPC_MOVSS_WxVx, TCG_REG_XMM0, TCG_REG_R15, addr_r, 0, 0);
        return;
    }
    if (subop <= FP64_FLAT_DIVRS) {
        tcg_out_modrm_sib_offset(s, LFS_OPC_CVTSS2SD, TCG_REG_XMM1, TCG_REG_R15, addr_r, 0, 0);
    } else {
        tcg_out_modrm_sib_offset(s, LFS_OPC_MOVSD_VxWx, TCG_REG_XMM1, TCG_REG_R15, addr_r, 0, 0);
    }
    tcg_out_modrm_offset(s, LFS_OPC_MOVSD_VxWx, TCG_REG_XMM0, slot_ptr, 0);
    switch (subop) {
    case FP64_FLAT_ADDS: case FP64_FLAT_ADDL:
        tcg_out_modrm(s, LFS_OPC_ADDSD, TCG_REG_XMM0, TCG_REG_XMM1);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, slot_ptr, 0);
        break;
    case FP64_FLAT_SUBS: case FP64_FLAT_SUBL:
        tcg_out_modrm(s, LFS_OPC_SUBSD, TCG_REG_XMM0, TCG_REG_XMM1);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, slot_ptr, 0);
        break;
    case FP64_FLAT_SUBRS: case FP64_FLAT_SUBRL:
        tcg_out_modrm(s, LFS_OPC_SUBSD, TCG_REG_XMM1, TCG_REG_XMM0);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM1, slot_ptr, 0);
        break;
    case FP64_FLAT_MULS: case FP64_FLAT_MULL:
        tcg_out_modrm(s, LFS_OPC_MULSD, TCG_REG_XMM0, TCG_REG_XMM1);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, slot_ptr, 0);
        break;
    case FP64_FLAT_DIVS: case FP64_FLAT_DIVL:
        tcg_out_modrm(s, LFS_OPC_DIVSD, TCG_REG_XMM0, TCG_REG_XMM1);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM0, slot_ptr, 0);
        break;
    case FP64_FLAT_DIVRS: case FP64_FLAT_DIVRL:
        tcg_out_modrm(s, LFS_OPC_DIVSD, TCG_REG_XMM1, TCG_REG_XMM0);
        tcg_out_modrm_offset(s, LFS_OPC_MOVSD_WxVx, TCG_REG_XMM1, slot_ptr, 0);
        break;
    default:
        tcg_abort();
    }
}

static void tcg_out_x86_fp64_cmp_op(TCGContext *s, TCGReg dst_r, TCGReg slot0, TCGReg src_arg, int mode)
{
    int sk = mode & FP64_CMP_SRC_MASK;
    bool eflags = (mode & FP64_CMP_OUT_EFLAGS) != 0;
    uint32_t v_lt = eflags ? 0x01u : 0x0100u;
    uint32_t v_eq = eflags ? 0x40u : 0x4000u;
    uint32_t v_un = eflags ? 0x45u : 0x4500u;
    uint8_t *j_un, *j_eq, *j_lt;

    tcg_out_modrm_offset(s, LFS_OPC_MOVSD_VxWx, TCG_REG_XMM0, slot0, 0);
    if (sk == FP64_CMP_SRC_SLOT) {
        tcg_out_modrm_offset(s, LFS_OPC_UCOMISD, TCG_REG_XMM0, src_arg, 0);
    } else if (sk == FP64_CMP_SRC_M32) {
        tcg_out_modrm_sib_offset(s, LFS_OPC_CVTSS2SD, TCG_REG_XMM1, TCG_REG_R15, src_arg, 0, 0);
        tcg_out_modrm(s, LFS_OPC_UCOMISD, TCG_REG_XMM0, TCG_REG_XMM1);
    } else if (sk == FP64_CMP_SRC_M64) {
        tcg_out_modrm_sib_offset(s, LFS_OPC_UCOMISD, TCG_REG_XMM0, TCG_REG_R15, src_arg, 0, 0);
    } else if (sk == FP64_CMP_SRC_ZERO) {
        tcg_out_modrm(s, LFS_OPC_XORPD, TCG_REG_XMM1, TCG_REG_XMM1);
        tcg_out_modrm(s, LFS_OPC_UCOMISD, TCG_REG_XMM0, TCG_REG_XMM1);
    } else {
        tcg_out_modrm(s, LFS_OPC_CVTSI2SD32, TCG_REG_XMM1, src_arg);
        tcg_out_modrm(s, LFS_OPC_UCOMISD, TCG_REG_XMM0, TCG_REG_XMM1);
    }
    /* mov does NOT modify RFLAGS */
    tcg_out_opc(s, OPC_MOVL_Iv + LOWREGMASK(dst_r), 0, dst_r, 0);
    tcg_out32(s, v_un);
    tcg_out8(s, OPC_JCC_short + JCC_JP);
    j_un = s->code_ptr; tcg_out8(s, 0);

    tcg_out_opc(s, OPC_MOVL_Iv + LOWREGMASK(dst_r), 0, dst_r, 0);
    tcg_out32(s, v_eq);
    tcg_out8(s, OPC_JCC_short + JCC_JE);
    j_eq = s->code_ptr; tcg_out8(s, 0);

    tcg_out_opc(s, OPC_MOVL_Iv + LOWREGMASK(dst_r), 0, dst_r, 0);
    tcg_out32(s, v_lt);
    tcg_out8(s, OPC_JCC_short + JCC_JB);
    j_lt = s->code_ptr; tcg_out8(s, 0);

    tcg_out_opc(s, OPC_MOVL_Iv + LOWREGMASK(dst_r), 0, dst_r, 0);
    tcg_out32(s, 0);

    *j_un = (uint8_t)(s->code_ptr - (j_un + 1));
    *j_eq = (uint8_t)(s->code_ptr - (j_eq + 1));
    *j_lt = (uint8_t)(s->code_ptr - (j_lt + 1));
}

static void tcg_out_x86_fp64_fist_i32(TCGContext *s, TCGReg dst_r, TCGReg slot_ptr, TCGReg fpuc_r, int flags)
{
    bool trunc = (flags & FP64_FIST_TRUNC) != 0;
    bool is16 = (flags & FP64_FIST_I16) != 0;
    int32_t hi_lim = is16 ? 32767 : 2147483647;
    int32_t lo_lim = is16 ? -32768 : (int32_t)0x80000000u;
    uint32_t indef = is16 ? 0x8000u : 0x80000000u;
    uint8_t *j_done[8] = {0};
    int n_done = 0;
    uint8_t *j_indef[12] = {0};
    int n_indef = 0;

    #define EMIT_JCC_LONG(cc, arr, cnt) do { \\
        tcg_out_opc(s, OPC_JCC_long + (cc), 0, 0, 0); \\
        (arr)[(cnt)++] = s->code_ptr; \\
        tcg_out32(s, 0); \\
    } while (0)
    #define EMIT_JMP_LONG(arr, cnt) do { \\
        tcg_out8(s, OPC_JMP_long); \\
        (arr)[(cnt)++] = s->code_ptr; \\
        tcg_out32(s, 0); \\
    } while (0)

    tcg_out_modrm_offset(s, LFS_OPC_MOVSD_VxWx, TCG_REG_XMM0, slot_ptr, 0);
    if (trunc) {
        tcg_out_modrm(s, LFS_OPC_CVTTSD2SI64, dst_r, TCG_REG_XMM0);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, hi_lim, 0);
        EMIT_JCC_LONG(JCC_JG, j_indef, n_indef);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, lo_lim, 0);
        EMIT_JCC_LONG(JCC_JL, j_indef, n_indef);
        EMIT_JMP_LONG(j_done, n_done);
    } else {
        uint8_t *j_not_near, *j_ceil, *j_floor;
        /* test e_fpuc, 0x0c00 */
        tcg_out_modrm(s, OPC_GRP3_Ev, 0, fpuc_r); /* TEST r32, imm32 */
        tcg_out32(s, 0x0c00);
        tcg_out_opc(s, OPC_JCC_long + JCC_JNE, 0, 0, 0);
        j_not_near = s->code_ptr; tcg_out32(s, 0);

        /* RC == 00: nearest-even */
        tcg_out_modrm(s, LFS_OPC_CVTSD2SI64, dst_r, TCG_REG_XMM0);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, hi_lim, 0);
        EMIT_JCC_LONG(JCC_JG, j_indef, n_indef);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, lo_lim, 0);
        EMIT_JCC_LONG(JCC_JL, j_indef, n_indef);
        EMIT_JMP_LONG(j_done, n_done);

        /* not_near: test 0x0400 -> if 0, must be 0x0800 (ceil) */
        tcg_patch32(j_not_near, (int32_t)(s->code_ptr - (j_not_near + 4)));
        tcg_out_modrm(s, OPC_GRP3_Ev, 0, fpuc_r); /* TEST r32, imm32 */
        tcg_out32(s, 0x0400);
        tcg_out_opc(s, OPC_JCC_long + JCC_JE, 0, 0, 0);
        j_ceil = s->code_ptr; tcg_out32(s, 0);

        /* test 0x0800 -> if 0, must be 0x0400 (floor) */
        tcg_out_modrm(s, OPC_GRP3_Ev, 0, fpuc_r); /* TEST r32, imm32 */
        tcg_out32(s, 0x0800);
        tcg_out_opc(s, OPC_JCC_long + JCC_JE, 0, 0, 0);
        j_floor = s->code_ptr; tcg_out32(s, 0);

        /* RC == 11 (0x0c00): trunc */
        tcg_out_modrm(s, LFS_OPC_CVTTSD2SI64, dst_r, TCG_REG_XMM0);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, hi_lim, 0);
        EMIT_JCC_LONG(JCC_JG, j_indef, n_indef);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, lo_lim, 0);
        EMIT_JCC_LONG(JCC_JL, j_indef, n_indef);
        EMIT_JMP_LONG(j_done, n_done);

        /* RC == 01 (0x0400): floor (-inf) */
        tcg_patch32(j_floor, (int32_t)(s->code_ptr - (j_floor + 4)));
        tcg_out_modrm(s, LFS_OPC_CVTTSD2SI64, dst_r, TCG_REG_XMM0);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, hi_lim, 0);
        EMIT_JCC_LONG(JCC_JG, j_indef, n_indef);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, lo_lim, 0);
        EMIT_JCC_LONG(JCC_JL, j_indef, n_indef);
        tcg_out_modrm(s, LFS_OPC_CVTSI2SD64, TCG_REG_XMM1, dst_r);
        tcg_out_modrm(s, LFS_OPC_UCOMISD, TCG_REG_XMM0, TCG_REG_XMM1);
        EMIT_JCC_LONG(JCC_JAE, j_done, n_done);
        tgen_arithi(s, ARITH_SUB + P_REXW, dst_r, 1, 0);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, lo_lim, 0);
        EMIT_JCC_LONG(JCC_JL, j_indef, n_indef);
        EMIT_JMP_LONG(j_done, n_done);

        /* RC == 10 (0x0800): ceil (+inf) */
        tcg_patch32(j_ceil, (int32_t)(s->code_ptr - (j_ceil + 4)));
        tcg_out_modrm(s, LFS_OPC_CVTTSD2SI64, dst_r, TCG_REG_XMM0);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, hi_lim, 0);
        EMIT_JCC_LONG(JCC_JG, j_indef, n_indef);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, lo_lim, 0);
        EMIT_JCC_LONG(JCC_JL, j_indef, n_indef);
        tcg_out_modrm(s, LFS_OPC_CVTSI2SD64, TCG_REG_XMM1, dst_r);
        tcg_out_modrm(s, LFS_OPC_UCOMISD, TCG_REG_XMM0, TCG_REG_XMM1);
        EMIT_JCC_LONG(JCC_JBE, j_done, n_done);
        tgen_arithi(s, ARITH_ADD + P_REXW, dst_r, 1, 0);
        tgen_arithi(s, ARITH_CMP + P_REXW, dst_r, hi_lim, 0);
        EMIT_JCC_LONG(JCC_JG, j_indef, n_indef);
        EMIT_JMP_LONG(j_done, n_done);
    }

    {
        uint8_t *indef_lbl = s->code_ptr;
        int k;
        for (k = 0; k < n_indef; k++) {
            tcg_patch32(j_indef[k], (int32_t)(indef_lbl - (j_indef[k] + 4)));
        }
        tcg_out_opc(s, OPC_MOVL_Iv + LOWREGMASK(dst_r), 0, dst_r, 0);
        tcg_out32(s, indef);
        for (k = 0; k < n_done; k++) {
            tcg_patch32(j_done[k], (int32_t)(s->code_ptr - (j_done[k] + 4)));
        }
    }
    #undef EMIT_JCC_LONG
    #undef EMIT_JMP_LONG
}
#endif

static void tcg_out_qemu_ld(TCGContext *s, const TCGArg *args, bool is64)"""

X86_OUT_OP_OLD = """    case INDEX_op_qemu_st_i64:
        tcg_out_qemu_st(s, args, 1);
        break;"""

X86_OUT_OP_NEW = """    case INDEX_op_qemu_st_i64:
        tcg_out_qemu_st(s, args, 1);
        break;
#if TCG_TARGET_REG_BITS == 64
    case INDEX_op_flat_ld_i32:
        tcg_out_qemu_ld_direct(s, a0, -1, TCG_REG_R15, a1, 0, 0, false, a2);
        break;
    case INDEX_op_flat_ld_i64:
        tcg_out_qemu_ld_direct(s, a0, -1, TCG_REG_R15, a1, 0, 0, true, a2);
        break;
    case INDEX_op_flat_st_i32:
    case INDEX_op_flat_st_i64:
        tcg_out_qemu_st_direct(s, a0, -1, TCG_REG_R15, a1, 0, 0, a2);
        break;
    case INDEX_op_fp64_slot_op:
        tcg_out_x86_fp64_slot_op(s, a0, a1, a2);
        break;
    case INDEX_op_fp64_flat_op:
        tcg_out_x86_fp64_flat_op(s, a0, a1, a2);
        break;
    case INDEX_op_fp64_cmp_op:
        tcg_out_x86_fp64_cmp_op(s, a0, a1, a2, args[3]);
        break;
    case INDEX_op_fp64_fist_i32:
        tcg_out_x86_fp64_fist_i32(s, a0, a1, a2, args[3]);
        break;
#endif"""

X86_OP_DEF_OLD = """    case INDEX_op_qemu_st_i64:
        return (TCG_TARGET_REG_BITS == 64 ? &L_L
                : TARGET_LONG_BITS <= TCG_TARGET_REG_BITS ? &L_L_L
                : &L_L_L_L);"""

X86_OP_DEF_NEW = """    case INDEX_op_qemu_st_i64:
        return (TCG_TARGET_REG_BITS == 64 ? &L_L
                : TARGET_LONG_BITS <= TCG_TARGET_REG_BITS ? &L_L_L
                : &L_L_L_L);
#if TCG_TARGET_REG_BITS == 64
    case INDEX_op_flat_ld_i32:
    case INDEX_op_flat_ld_i64:
    case INDEX_op_flat_st_i32:
    case INDEX_op_flat_st_i64:
    case INDEX_op_fp64_slot_op:
    case INDEX_op_fp64_flat_op:
        return &r_r;
    case INDEX_op_fp64_cmp_op:
    case INDEX_op_fp64_fist_i32: {
        static const TCGTargetOpDef er_r_r = { .args_ct_str = { "&r", "r", "r" } };
        return &er_r_r;
    }
#endif"""

X86_INIT_OLD = """    s->reserved_regs = 0;
    tcg_regset_set_reg(s->reserved_regs, TCG_REG_CALL_STACK);"""

X86_INIT_NEW = """    s->reserved_regs = 0;
    tcg_regset_set_reg(s->reserved_regs, TCG_REG_CALL_STACK);
#if TCG_TARGET_REG_BITS == 64
    tcg_regset_set_reg(s->reserved_regs, TCG_REG_R15); /* flat arena base */
#endif"""

X86_PROLOGUE_OLD = """    tcg_out_mov(s, TCG_TYPE_PTR, TCG_AREG0, tcg_target_call_iarg_regs[0]);
    tcg_out_addi(s, TCG_REG_ESP, -stack_addend);"""

X86_PROLOGUE_NEW = """    tcg_out_mov(s, TCG_TYPE_PTR, TCG_AREG0, tcg_target_call_iarg_regs[0]);
    /* Load live uc->flat_mem_base into pinned callee-saved R15 */
    tcg_out_movi(s, TCG_TYPE_PTR, TCG_REG_R15, (uintptr_t)&s->uc->flat_mem_base);
    tcg_out_ld(s, TCG_TYPE_PTR, TCG_REG_R15, TCG_REG_R15, 0);
    tcg_out_addi(s, TCG_REG_ESP, -stack_addend);"""

# ===========================================================================
# 6. target/i386: fast rep movs/stos helpers, cpu_fpstt global, cross-page
#    use_goto_tb, inline JCC_P / SAHF, and full inline hardware FP64 x87
# ===========================================================================
HELPER_H_REP_OLD = "DEF_HELPER_FLAGS_2(fdivrl_ST0, TCG_CALL_NO_RWG, void, env, i64)"
HELPER_H_REP_NEW = """DEF_HELPER_FLAGS_2(fdivrl_ST0, TCG_CALL_NO_RWG, void, env, i64)
DEF_HELPER_2(rep_movs_flat, void, env, i32)
DEF_HELPER_2(rep_stos_flat, void, env, i32)"""

# Because cpu_fpstt is now a TCG global kept in a host register across basic blocks,
# any C helper that reads or modifies env->fpstt MUST NOT carry TCG_CALL_NO_RWG
# (and helpers that modify env->fpstt MUST NOT carry TCG_CALL_NO_WG).
def strip_x87_no_rwg(path: pathlib.Path) -> None:
    src = path.read_text(encoding="utf-8")
    marker = "/* x86 FPU (FP64 + cpu_fpstt-safe helpers) */"
    if marker in src:
        print("[patch_unicorn_jit] helper.h cpu_fpstt-safe x87 helper flags: already applied.")
        return
    start = src.find("/* x86 FPU (FP64 + TCG_CALL_NO_RWG + fused helpers) */")
    end = src.find("DEF_HELPER_FLAGS_2(xgetbv,")
    if start < 0 or end < 0 or end <= start:
        print("ERROR: helper.h x87 block not found!", file=sys.stderr)
        sys.exit(1)
    block = src[start:end]
    block = block.replace("/* x86 FPU (FP64 + TCG_CALL_NO_RWG + fused helpers) */", marker, 1)
    new_lines = []
    for ln in block.splitlines(keepends=True):
        if any(k in ln for k in ("fldcw,", "fclex,", "fnstcw,", "fxsave,", "xsave,", "xsaveopt,")):
            new_lines.append(ln)
            continue
        if "TCG_CALL_NO_RWG," in ln:
            ln = ln.replace("DEF_HELPER_FLAGS_1(", "DEF_HELPER_1(")
            ln = ln.replace("DEF_HELPER_FLAGS_2(", "DEF_HELPER_2(")
            ln = ln.replace("DEF_HELPER_FLAGS_3(", "DEF_HELPER_3(")
            ln = ln.replace(" TCG_CALL_NO_RWG,", "")
        elif "TCG_CALL_NO_WG," in ln and any(k in ln for k in ("fxrstor,", "xrstor,")):
            ln = ln.replace("DEF_HELPER_FLAGS_2(", "DEF_HELPER_2(")
            ln = ln.replace("DEF_HELPER_FLAGS_3(", "DEF_HELPER_3(")
            ln = ln.replace(" TCG_CALL_NO_WG,", "")
        new_lines.append(ln)
    path.write_text(src[:start] + "".join(new_lines) + src[end:], encoding="utf-8")
    print("[patch_unicorn_jit] Applied helper.h cpu_fpstt-safe x87 helper flags!")

FPU_HELPER_INC_OLD = '#include "fpu/softfloat.h"'
FPU_HELPER_INC_NEW = '#include "fpu/softfloat.h"\n#include "uc_priv.h"'

FPU_HELPER_REP_OLD = "void helper_fdivrl_ST0(CPUX86State *env, uint64_t val)"
FPU_HELPER_REP_NEW = """void helper_rep_movs_flat(CPUX86State *env, uint32_t elem_size)
{
    uint32_t cnt = (uint32_t)env->regs[R_ECX];
    if (cnt == 0) {
        return;
    }
    uint8_t *base = (uint8_t *)env->uc->flat_mem_base;
    uint32_t esi = (uint32_t)env->regs[R_ESI];
    uint32_t edi = (uint32_t)env->regs[R_EDI];
    int32_t df = env->df;
    if (df > 0) {
        uint64_t bytes = (uint64_t)cnt * (uint64_t)elem_size;
        if ((uint64_t)esi + bytes <= 0x100000000ULL &&
            (uint64_t)edi + bytes <= 0x100000000ULL) {
            /* Forward overlapping edi > esi && edi < esi+bytes has repeating-element x86 semantics */
            if (edi <= esi || (uint64_t)edi >= (uint64_t)esi + bytes) {
                memmove(base + edi, base + esi, (size_t)bytes);
            } else if (elem_size == 1) {
                for (uint32_t i = 0; i < cnt; i++) base[edi + i] = base[esi + i];
            } else if (elem_size == 2) {
                for (uint32_t i = 0; i < cnt; i++) {
                    uint16_t v;
                    memcpy(&v, base + esi + i * 2, 2);
                    memcpy(base + edi + i * 2, &v, 2);
                }
            } else {
                for (uint32_t i = 0; i < cnt; i++) {
                    uint32_t v;
                    memcpy(&v, base + esi + i * 4, 4);
                    memcpy(base + edi + i * 4, &v, 4);
                }
            }
            env->regs[R_ESI] = (uint32_t)(esi + bytes);
            env->regs[R_EDI] = (uint32_t)(edi + bytes);
            env->regs[R_ECX] = 0;
            return;
        }
    }
    /* Backward (DF=1) or 32-bit wrap-around: exact element-by-element loop */
    int32_t step = df * (int32_t)elem_size;
    for (uint32_t i = 0; i < cnt; i++) {
        memcpy(base + edi, base + esi, elem_size);
        esi = (uint32_t)((int32_t)esi + step);
        edi = (uint32_t)((int32_t)edi + step);
    }
    env->regs[R_ESI] = esi;
    env->regs[R_EDI] = edi;
    env->regs[R_ECX] = 0;
}

void helper_rep_stos_flat(CPUX86State *env, uint32_t elem_size)
{
    uint32_t cnt = (uint32_t)env->regs[R_ECX];
    if (cnt == 0) {
        return;
    }
    uint8_t *base = (uint8_t *)env->uc->flat_mem_base;
    uint32_t edi = (uint32_t)env->regs[R_EDI];
    uint32_t eax = (uint32_t)env->regs[R_EAX];
    int32_t df = env->df;
    if (df > 0) {
        uint64_t bytes = (uint64_t)cnt * (uint64_t)elem_size;
        if ((uint64_t)edi + bytes <= 0x100000000ULL) {
            if (elem_size == 1) {
                memset(base + edi, (int)(eax & 0xff), (size_t)bytes);
            } else if (elem_size == 4 && eax == 0) {
                memset(base + edi, 0, (size_t)bytes);
            } else if (elem_size == 2) {
                uint16_t v = (uint16_t)eax;
                uint8_t *p = base + edi;
                for (uint32_t i = 0; i < cnt; i++, p += 2) memcpy(p, &v, 2);
            } else {
                uint8_t *p = base + edi;
                for (uint32_t i = 0; i < cnt; i++, p += 4) memcpy(p, &eax, 4);
            }
            env->regs[R_EDI] = (uint32_t)(edi + bytes);
            env->regs[R_ECX] = 0;
            return;
        }
    }
    int32_t step = df * (int32_t)elem_size;
    for (uint32_t i = 0; i < cnt; i++) {
        memcpy(base + edi, &eax, elem_size);
        edi = (uint32_t)((int32_t)edi + step);
    }
    env->regs[R_EDI] = edi;
    env->regs[R_ECX] = 0;
}

void helper_fdivrl_ST0(CPUX86State *env, uint64_t val)"""

TRANSLATE_GLOBAL_OLD = """    tcg_ctx->cpu_cc_op = tcg_global_mem_new_i32(tcg_ctx, tcg_ctx->cpu_env,
                                       offsetof(CPUX86State, cc_op), "cc_op");"""

TRANSLATE_GLOBAL_NEW = """    tcg_ctx->cpu_cc_op = tcg_global_mem_new_i32(tcg_ctx, tcg_ctx->cpu_env,
                                       offsetof(CPUX86State, cc_op), "cc_op");
    tcg_ctx->cpu_fpstt = tcg_global_mem_new_i32(tcg_ctx, tcg_ctx->cpu_env,
                                       offsetof(CPUX86State, fpstt), "fpstt");"""

TRANSLATE_GOTO_TB_OLD = """static inline bool use_goto_tb(DisasContext *s, target_ulong pc)
{
    return (pc & TARGET_PAGE_MASK) == (s->base.tb->pc & TARGET_PAGE_MASK) ||
           (pc & TARGET_PAGE_MASK) == (s->pc_start & TARGET_PAGE_MASK);
}"""

TRANSLATE_GOTO_TB_NEW = """static inline bool use_goto_tb(DisasContext *s, target_ulong pc)
{
    if (s->uc->flat_mem_base && !HOOK_EXISTS_BOUNDED(s->uc, UC_HOOK_CODE, pc)) {
        return true;
    }
    return (pc & TARGET_PAGE_MASK) == (s->base.tb->pc & TARGET_PAGE_MASK) ||
           (pc & TARGET_PAGE_MASK) == (s->pc_start & TARGET_PAGE_MASK);
}"""

TRANSLATE_PARITY_OLD = """/* compute eflags.P to reg */
static CCPrepare gen_prepare_eflags_p(DisasContext *s, TCGv reg)
{
    TCGContext *tcg_ctx = s->uc->tcg_ctx;

    gen_compute_eflags(s);
    return (CCPrepare) { .cond = TCG_COND_NE, .reg = tcg_ctx->cpu_cc_src,
                         .mask = CC_P };
}"""

TRANSLATE_PARITY_NEW = """/* compute eflags.P to reg (inline LUT fast-path for LOGIC/ADD/SUB/INC/DEC) */
static CCPrepare gen_prepare_eflags_p(DisasContext *s, TCGv reg)
{
    TCGContext *tcg_ctx = s->uc->tcg_ctx;

    switch (s->cc_op) {
    case CC_OP_LOGICB: case CC_OP_LOGICW: case CC_OP_LOGICL: case CC_OP_LOGICQ:
    case CC_OP_ADDB:   case CC_OP_ADDW:   case CC_OP_ADDL:   case CC_OP_ADDQ:
    case CC_OP_SUBB:   case CC_OP_SUBW:   case CC_OP_SUBL:   case CC_OP_SUBQ:
    case CC_OP_INCB:   case CC_OP_INCW:   case CC_OP_INCL:   case CC_OP_INCQ:
    case CC_OP_DECB:   case CC_OP_DECW:   case CC_OP_DECL:   case CC_OP_DECQ:
    case CC_OP_ADCB:   case CC_OP_ADCW:   case CC_OP_ADCL:   case CC_OP_ADCQ:
    case CC_OP_SBBB:   case CC_OP_SBBW:   case CC_OP_SBBL:   case CC_OP_SBBQ:
        {
            TCGv t_lut = tcg_const_tl(tcg_ctx, 0x9669);
            tcg_gen_shri_tl(tcg_ctx, reg, tcg_ctx->cpu_cc_dst, 4);
            tcg_gen_xor_tl(tcg_ctx, reg, reg, tcg_ctx->cpu_cc_dst);
            tcg_gen_andi_tl(tcg_ctx, reg, reg, 0xF);
            tcg_gen_shr_tl(tcg_ctx, reg, t_lut, reg);
            tcg_temp_free(tcg_ctx, t_lut);
            return (CCPrepare) { .cond = TCG_COND_NE, .reg = reg, .mask = 1 };
        }
    case CC_OP_EFLAGS:
    case CC_OP_ADCX:
    case CC_OP_ADOX:
    case CC_OP_ADCOX:
        return (CCPrepare) { .cond = TCG_COND_NE, .reg = tcg_ctx->cpu_cc_src,
                             .mask = CC_P };
    default:
        gen_compute_eflags(s);
        return (CCPrepare) { .cond = TCG_COND_NE, .reg = tcg_ctx->cpu_cc_src,
                             .mask = CC_P };
    }
}"""

TRANSLATE_SAHF_OLD = """    case 0x9e: /* sahf */
        if (CODE64(s) && !(s->cpuid_ext3_features & CPUID_EXT3_LAHF_LM))
            goto illegal_op;
        gen_op_mov_v_reg(s, MO_8, s->T0, R_AH);
        gen_compute_eflags(s);
        tcg_gen_andi_tl(tcg_ctx, tcg_ctx->cpu_cc_src, tcg_ctx->cpu_cc_src, CC_O);
        tcg_gen_andi_tl(tcg_ctx, s->T0, s->T0, CC_S | CC_Z | CC_A | CC_P | CC_C);
        tcg_gen_or_tl(tcg_ctx, tcg_ctx->cpu_cc_src, tcg_ctx->cpu_cc_src, s->T0);
        break;"""

TRANSLATE_SAHF_NEW = """    case 0x9e: /* sahf */
        if (CODE64(s) && !(s->cpuid_ext3_features & CPUID_EXT3_LAHF_LM))
            goto illegal_op;
        gen_op_mov_v_reg(s, MO_8, s->T0, R_AH);
        tcg_gen_andi_tl(tcg_ctx, s->T0, s->T0, CC_S | CC_Z | CC_A | CC_P | CC_C);
        if (s->cc_op >= CC_OP_LOGICB && s->cc_op <= CC_OP_LOGICQ) {
            /* LOGIC ops always have OF=0 -> skip cc_compute_all! */
            tcg_gen_mov_tl(tcg_ctx, tcg_ctx->cpu_cc_src, s->T0);
            set_cc_op(s, CC_OP_EFLAGS);
        } else {
            gen_compute_eflags(s);
            tcg_gen_andi_tl(tcg_ctx, tcg_ctx->cpu_cc_src, tcg_ctx->cpu_cc_src, CC_O);
            tcg_gen_or_tl(tcg_ctx, tcg_ctx->cpu_cc_src, tcg_ctx->cpu_cc_src, s->T0);
        }
        break;"""

TRANSLATE_REP_OLD = """GEN_REPZ(movs)
GEN_REPZ(stos)"""

TRANSLATE_REP_NEW = """static inline void gen_repz_movs(DisasContext *s, MemOp ot,
                                 target_ulong cur_eip, target_ulong next_eip)
{
    TCGContext *tcg_ctx = s->uc->tcg_ctx;
    if (s->uc->flat_mem_base && s->aflag == MO_32 && s->override < 0 &&
        !(s->flags & HF_TF_MASK) &&
        !HOOK_EXISTS(s->uc, UC_HOOK_MEM_READ) &&
        !HOOK_EXISTS(s->uc, UC_HOOK_MEM_WRITE)) {
        TCGv_i32 esz = tcg_const_i32(tcg_ctx, 1 << ot);
        gen_helper_rep_movs_flat(tcg_ctx, tcg_ctx->cpu_env, esz);
        tcg_temp_free_i32(tcg_ctx, esz);
        return;
    }
    TCGLabel *l2;
    gen_update_cc_op(s);
    l2 = gen_jz_ecx_string(s, next_eip);
    gen_movs(s, ot);
    gen_op_add_reg_im(s, s->aflag, R_ECX, -1);
    if (s->repz_opt)
        gen_op_jz_ecx(s, s->aflag, l2);
    gen_jmp(s, cur_eip);
}

static inline void gen_repz_stos(DisasContext *s, MemOp ot,
                                 target_ulong cur_eip, target_ulong next_eip)
{
    TCGContext *tcg_ctx = s->uc->tcg_ctx;
    if (s->uc->flat_mem_base && s->aflag == MO_32 && s->override < 0 &&
        !(s->flags & HF_TF_MASK) &&
        !HOOK_EXISTS(s->uc, UC_HOOK_MEM_WRITE)) {
        TCGv_i32 esz = tcg_const_i32(tcg_ctx, 1 << ot);
        gen_helper_rep_stos_flat(tcg_ctx, tcg_ctx->cpu_env, esz);
        tcg_temp_free_i32(tcg_ctx, esz);
        return;
    }
    TCGLabel *l2;
    gen_update_cc_op(s);
    l2 = gen_jz_ecx_string(s, next_eip);
    gen_stos(s, ot);
    gen_op_add_reg_im(s, s->aflag, R_ECX, -1);
    if (s->repz_opt)
        gen_op_jz_ecx(s, s->aflag, l2);
    gen_jmp(s, cur_eip);
}"""

# Replace our alpha.4 inline x87 helper section with native hardware FP64 + cpu_fpstt version!
TRANSLATE_X87_HELPERS_START = "/* Inline TCG x87 helpers (FP64 layout, sizeof(FPReg) == 16) */"
TRANSLATE_X87_HELPERS_END = "static void gen_exception(DisasContext *s, int trapno, target_ulong cur_eip)"

TRANSLATE_X87_HELPERS_NEW = """/* Inline TCG x87 helpers (Native Hardware FP64/FP32 + cpu_fpstt TCG global) */
#if TCG_TARGET_REG_BITS == 64 && (defined(__aarch64__) || defined(__x86_64__))
#define LFS_HAVE_NATIVE_FP64_TCG 1
#else
#define LFS_HAVE_NATIVE_FP64_TCG 0
#endif

static void gen_fpu_reg_ptr(TCGContext *tcg_ctx, TCGv_ptr ptr_out, TCGv_i32 idx)
{
    TCGv_i32 off = tcg_temp_new_i32(tcg_ctx);
    QEMU_BUILD_BUG_ON(sizeof(FPReg) != 16);
    tcg_gen_shli_i32(tcg_ctx, off, idx, 4);
    tcg_gen_ext_i32_ptr(tcg_ctx, ptr_out, off);
    tcg_gen_add_ptr(tcg_ctx, ptr_out, ptr_out, tcg_ctx->cpu_env);
    tcg_temp_free_i32(tcg_ctx, off);
}

/* Compute exact host double* pointer to &env->fpregs[(fpstt + opreg) & 7].f64 */
static void gen_fpu_slot_ptr_n(TCGContext *tcg_ctx, TCGv_ptr ptr_out, int opreg)
{
    TCGv_i32 idx = tcg_temp_new_i32(tcg_ctx);
    TCGv_ptr base = tcg_temp_new_ptr(tcg_ctx);
    QEMU_BUILD_BUG_ON(sizeof(FPReg) != 16);
    if (opreg != 0) {
        tcg_gen_addi_i32(tcg_ctx, idx, tcg_ctx->cpu_fpstt, opreg);
        tcg_gen_andi_i32(tcg_ctx, idx, idx, 7);
    } else {
        tcg_gen_mov_i32(tcg_ctx, idx, tcg_ctx->cpu_fpstt);
    }
    tcg_gen_shli_i32(tcg_ctx, idx, idx, 4);
    tcg_gen_ext_i32_ptr(tcg_ctx, ptr_out, idx);
    tcg_gen_addi_ptr(tcg_ctx, base, tcg_ctx->cpu_env,
                     offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_gen_add_ptr(tcg_ctx, ptr_out, base, ptr_out);
    tcg_temp_free_ptr(tcg_ctx, base);
    tcg_temp_free_i32(tcg_ctx, idx);
}

static void gen_fpu_set_tag(TCGContext *tcg_ctx, TCGv_i32 idx, int tag_val)
{
    TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i32 v = tcg_const_i32(tcg_ctx, tag_val);
    tcg_gen_ext_i32_ptr(tcg_ctx, p, idx);
    tcg_gen_add_ptr(tcg_ctx, p, p, tcg_ctx->cpu_env);
    tcg_gen_st8_i32(tcg_ctx, v, p, offsetof(CPUX86State, fptags));
    tcg_temp_free_i32(tcg_ctx, v);
    tcg_temp_free_ptr(tcg_ctx, p);
}

static void gen_fpu_pop_inline(TCGContext *tcg_ctx)
{
    gen_fpu_set_tag(tcg_ctx, tcg_ctx->cpu_fpstt, 1);
    tcg_gen_addi_i32(tcg_ctx, tcg_ctx->cpu_fpstt, tcg_ctx->cpu_fpstt, 1);
    tcg_gen_andi_i32(tcg_ctx, tcg_ctx->cpu_fpstt, tcg_ctx->cpu_fpstt, 7);
}

static void gen_fpu_push_slot_inline(TCGContext *tcg_ctx, TCGv_ptr slot_out)
{
    tcg_gen_subi_i32(tcg_ctx, tcg_ctx->cpu_fpstt, tcg_ctx->cpu_fpstt, 1);
    tcg_gen_andi_i32(tcg_ctx, tcg_ctx->cpu_fpstt, tcg_ctx->cpu_fpstt, 7);
    gen_fpu_set_tag(tcg_ctx, tcg_ctx->cpu_fpstt, 0);
    gen_fpu_slot_ptr_n(tcg_ctx, slot_out, 0);
}

static void gen_fpu_push_val_i64(TCGContext *tcg_ctx, TCGv_i64 val)
{
    TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
    tcg_gen_subi_i32(tcg_ctx, tcg_ctx->cpu_fpstt, tcg_ctx->cpu_fpstt, 1);
    tcg_gen_andi_i32(tcg_ctx, tcg_ctx->cpu_fpstt, tcg_ctx->cpu_fpstt, 7);
    gen_fpu_set_tag(tcg_ctx, tcg_ctx->cpu_fpstt, 0);
    gen_fpu_reg_ptr(tcg_ctx, p, tcg_ctx->cpu_fpstt);
    tcg_gen_st_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_temp_free_ptr(tcg_ctx, p);
}

static void gen_fpu_push_const_i64(TCGContext *tcg_ctx, uint64_t bits)
{
    TCGv_i64 c = tcg_const_i64(tcg_ctx, (int64_t)bits);
    gen_fpu_push_val_i64(tcg_ctx, c);
    tcg_temp_free_i64(tcg_ctx, c);
}

static void gen_fpu_load_st0_i64(TCGContext *tcg_ctx, TCGv_i64 out)
{
    TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
    gen_fpu_reg_ptr(tcg_ctx, p, tcg_ctx->cpu_fpstt);
    tcg_gen_ld_i64(tcg_ctx, out, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_temp_free_ptr(tcg_ctx, p);
}

static void gen_fpu_fld_sti_inline(TCGContext *tcg_ctx, int opreg)
{
    TCGv_i32 src_idx = tcg_temp_new_i32(tcg_ctx);
    TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i64 val = tcg_temp_new_i64(tcg_ctx);
    if (opreg != 0) {
        tcg_gen_addi_i32(tcg_ctx, src_idx, tcg_ctx->cpu_fpstt, opreg);
        tcg_gen_andi_i32(tcg_ctx, src_idx, src_idx, 7);
    } else {
        tcg_gen_mov_i32(tcg_ctx, src_idx, tcg_ctx->cpu_fpstt);
    }
    gen_fpu_reg_ptr(tcg_ctx, p, src_idx);
    tcg_gen_ld_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_gen_subi_i32(tcg_ctx, tcg_ctx->cpu_fpstt, tcg_ctx->cpu_fpstt, 1);
    tcg_gen_andi_i32(tcg_ctx, tcg_ctx->cpu_fpstt, tcg_ctx->cpu_fpstt, 7);
    gen_fpu_set_tag(tcg_ctx, tcg_ctx->cpu_fpstt, 0);
    gen_fpu_reg_ptr(tcg_ctx, p, tcg_ctx->cpu_fpstt);
    tcg_gen_st_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_temp_free_i64(tcg_ctx, val);
    tcg_temp_free_ptr(tcg_ctx, p);
    tcg_temp_free_i32(tcg_ctx, src_idx);
}

static void gen_fpu_fst_sti_inline(TCGContext *tcg_ctx, int opreg, bool do_pop)
{
    if (opreg != 0) {
        TCGv_i32 dst_idx = tcg_temp_new_i32(tcg_ctx);
        TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
        TCGv_i64 val = tcg_temp_new_i64(tcg_ctx);
        gen_fpu_reg_ptr(tcg_ctx, p, tcg_ctx->cpu_fpstt);
        tcg_gen_ld_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
        tcg_gen_addi_i32(tcg_ctx, dst_idx, tcg_ctx->cpu_fpstt, opreg);
        tcg_gen_andi_i32(tcg_ctx, dst_idx, dst_idx, 7);
        gen_fpu_reg_ptr(tcg_ctx, p, dst_idx);
        tcg_gen_st_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
        tcg_temp_free_i64(tcg_ctx, val);
        tcg_temp_free_ptr(tcg_ctx, p);
        tcg_temp_free_i32(tcg_ctx, dst_idx);
    }
    if (do_pop) {
        gen_fpu_pop_inline(tcg_ctx);
    }
}

static void gen_fpu_mov_st0_sti_inline(TCGContext *tcg_ctx, int opreg)
{
    if (opreg == 0) {
        return;
    }
    TCGv_i32 src_idx = tcg_temp_new_i32(tcg_ctx);
    TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i64 val = tcg_temp_new_i64(tcg_ctx);
    tcg_gen_addi_i32(tcg_ctx, src_idx, tcg_ctx->cpu_fpstt, opreg);
    tcg_gen_andi_i32(tcg_ctx, src_idx, src_idx, 7);
    gen_fpu_reg_ptr(tcg_ctx, p, src_idx);
    tcg_gen_ld_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    gen_fpu_reg_ptr(tcg_ctx, p, tcg_ctx->cpu_fpstt);
    tcg_gen_st_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_temp_free_i64(tcg_ctx, val);
    tcg_temp_free_ptr(tcg_ctx, p);
    tcg_temp_free_i32(tcg_ctx, src_idx);
}

static void gen_fpu_fxchg_inline(TCGContext *tcg_ctx, int opreg)
{
    if (opreg == 0) {
        return;
    }
    TCGv_i32 idxn = tcg_temp_new_i32(tcg_ctx);
    TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
    TCGv_ptr pn = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i64 v0 = tcg_temp_new_i64(tcg_ctx);
    TCGv_i64 vn = tcg_temp_new_i64(tcg_ctx);
    tcg_gen_addi_i32(tcg_ctx, idxn, tcg_ctx->cpu_fpstt, opreg);
    tcg_gen_andi_i32(tcg_ctx, idxn, idxn, 7);
    gen_fpu_reg_ptr(tcg_ctx, p0, tcg_ctx->cpu_fpstt);
    gen_fpu_reg_ptr(tcg_ctx, pn, idxn);
    tcg_gen_ld_i64(tcg_ctx, v0, p0, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_gen_ld_i64(tcg_ctx, vn, pn, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_gen_st_i64(tcg_ctx, vn, p0, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_gen_st_i64(tcg_ctx, v0, pn, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_temp_free_i64(tcg_ctx, vn);
    tcg_temp_free_i64(tcg_ctx, v0);
    tcg_temp_free_ptr(tcg_ctx, pn);
    tcg_temp_free_ptr(tcg_ctx, p0);
    tcg_temp_free_i32(tcg_ctx, idxn);
}

static void gen_fpu_sign_op_inline(TCGContext *tcg_ctx, bool is_abs)
{
    TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i64 v = tcg_temp_new_i64(tcg_ctx);
    gen_fpu_reg_ptr(tcg_ctx, p, tcg_ctx->cpu_fpstt);
    tcg_gen_ld_i64(tcg_ctx, v, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    if (is_abs) {
        tcg_gen_andi_i64(tcg_ctx, v, v, 0x7fffffffffffffffLL);
    } else {
        tcg_gen_xori_i64(tcg_ctx, v, v, (int64_t)0x8000000000000000ULL);
    }
    tcg_gen_st_i64(tcg_ctx, v, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_temp_free_i64(tcg_ctx, v);
    tcg_temp_free_ptr(tcg_ctx, p);
}

static void gen_fpu_fnstsw_inline(TCGContext *tcg_ctx, TCGv_i32 out)
{
    TCGv_i32 stt = tcg_temp_new_i32(tcg_ctx);
    tcg_gen_ld16u_i32(tcg_ctx, out, tcg_ctx->cpu_env, offsetof(CPUX86State, fpus));
    tcg_gen_andi_i32(tcg_ctx, out, out, ~0x3800);
    tcg_gen_andi_i32(tcg_ctx, stt, tcg_ctx->cpu_fpstt, 7);
    tcg_gen_shli_i32(tcg_ctx, stt, stt, 11);
    tcg_gen_or_i32(tcg_ctx, out, out, stt);
    tcg_temp_free_i32(tcg_ctx, stt);
}

static void gen_fpu_ffree_inline(TCGContext *tcg_ctx, int opreg, bool do_pop)
{
    if (opreg != 0) {
        TCGv_i32 idx = tcg_temp_new_i32(tcg_ctx);
        tcg_gen_addi_i32(tcg_ctx, idx, tcg_ctx->cpu_fpstt, opreg);
        tcg_gen_andi_i32(tcg_ctx, idx, idx, 7);
        gen_fpu_set_tag(tcg_ctx, idx, 1);
        tcg_temp_free_i32(tcg_ctx, idx);
    } else {
        gen_fpu_set_tag(tcg_ctx, tcg_ctx->cpu_fpstt, 1);
    }
    if (do_pop) {
        gen_fpu_pop_inline(tcg_ctx);
    }
}

#if LFS_HAVE_NATIVE_FP64_TCG
static void gen_fpu_set_fpus_cc(TCGContext *tcg_ctx, TCGv_i32 cc_bits)
{
    TCGv_i32 fpus = tcg_temp_new_i32(tcg_ctx);
    tcg_gen_ld16u_i32(tcg_ctx, fpus, tcg_ctx->cpu_env, offsetof(CPUX86State, fpus));
    tcg_gen_andi_i32(tcg_ctx, fpus, fpus, ~0x4500);
    tcg_gen_or_i32(tcg_ctx, fpus, fpus, cc_bits);
    tcg_gen_st16_i32(tcg_ctx, fpus, tcg_ctx->cpu_env, offsetof(CPUX86State, fpus));
    tcg_temp_free_i32(tcg_ctx, fpus);
}

static void gen_fpu_cmp_slot_inline(TCGContext *tcg_ctx, int opreg, int pop_cnt)
{
    TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
    TCGv_ptr pn = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i32 cc = tcg_temp_new_i32(tcg_ctx);
    gen_fpu_slot_ptr_n(tcg_ctx, p0, 0);
    gen_fpu_slot_ptr_n(tcg_ctx, pn, opreg);
    tcg_gen_fp64_cmp_op(tcg_ctx, cc, p0, pn, FP64_CMP_SRC_SLOT | FP64_CMP_OUT_FPUS);
    gen_fpu_set_fpus_cc(tcg_ctx, cc);
    tcg_temp_free_i32(tcg_ctx, cc);
    tcg_temp_free_ptr(tcg_ctx, pn);
    tcg_temp_free_ptr(tcg_ctx, p0);
    while (pop_cnt-- > 0) {
        gen_fpu_pop_inline(tcg_ctx);
    }
}

static void gen_fpu_comi_inline(DisasContext *s, int opreg, bool do_pop)
{
    TCGContext *tcg_ctx = s->uc->tcg_ctx;
    TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
    TCGv_ptr pn = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i32 cc = tcg_temp_new_i32(tcg_ctx);
    gen_fpu_slot_ptr_n(tcg_ctx, p0, 0);
    gen_fpu_slot_ptr_n(tcg_ctx, pn, opreg);
    tcg_gen_fp64_cmp_op(tcg_ctx, cc, p0, pn, FP64_CMP_SRC_SLOT | FP64_CMP_OUT_EFLAGS);
    /* Intel SDM FCOMI/FUCOMI: sets ZF/PF/CF from compare, clears OF/SF/AF */
    tcg_gen_extu_i32_tl(tcg_ctx, tcg_ctx->cpu_cc_src, cc);
    set_cc_op(s, CC_OP_EFLAGS);
    tcg_temp_free_i32(tcg_ctx, cc);
    tcg_temp_free_ptr(tcg_ctx, pn);
    tcg_temp_free_ptr(tcg_ctx, p0);
    if (do_pop) {
        gen_fpu_pop_inline(tcg_ctx);
    }
}

static void gen_fpu_fist_inline(TCGContext *tcg_ctx, TCGv_i32 out, int flags)
{
    TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i32 fpuc = tcg_temp_new_i32(tcg_ctx);
    gen_fpu_slot_ptr_n(tcg_ctx, p0, 0);
    if (flags & FP64_FIST_TRUNC) {
        tcg_gen_movi_i32(tcg_ctx, fpuc, 0);
    } else {
        tcg_gen_ld16u_i32(tcg_ctx, fpuc, tcg_ctx->cpu_env, offsetof(CPUX86State, fpuc));
    }
    tcg_gen_fp64_fist_i32(tcg_ctx, out, p0, fpuc, flags);
    tcg_temp_free_i32(tcg_ctx, fpuc);
    tcg_temp_free_ptr(tcg_ctx, p0);
}
#endif

static void gen_helper_fp_arith_ST0_STN(TCGContext *tcg_ctx, int op, int opreg)
{
#if LFS_HAVE_NATIVE_FP64_TCG
    int subop = -1;
    switch (op) {
    case 0: subop = FP64_SLOT_ADD;  break;
    case 1: subop = FP64_SLOT_MUL;  break;
    case 4: subop = FP64_SLOT_SUB;  break;
    case 5: subop = FP64_SLOT_SUBR; break;
    case 6: subop = FP64_SLOT_DIV;  break;
    case 7: subop = FP64_SLOT_DIVR; break;
    }
    if (subop >= 0) {
        TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
        TCGv_ptr pn = tcg_temp_new_ptr(tcg_ctx);
        gen_fpu_slot_ptr_n(tcg_ctx, p0, 0);
        gen_fpu_slot_ptr_n(tcg_ctx, pn, opreg);
        tcg_gen_fp64_slot_op(tcg_ctx, p0, pn, subop);
        tcg_temp_free_ptr(tcg_ctx, pn);
        tcg_temp_free_ptr(tcg_ctx, p0);
        return;
    }
#endif
    TCGv_i32 tmp = tcg_const_i32(tcg_ctx, opreg);
    switch (op) {
    case 0: gen_helper_fadd_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 1: gen_helper_fmul_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 4: gen_helper_fsub_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 5: gen_helper_fsubr_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 6: gen_helper_fdiv_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 7: gen_helper_fdivr_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    }
    tcg_temp_free_i32(tcg_ctx, tmp);
}

/* NOTE the exception in "r" op ordering for DC/DE reg-reg ops */
static void gen_helper_fp_arith_STN_ST0(TCGContext *tcg_ctx, int op, int opreg)
{
#if LFS_HAVE_NATIVE_FP64_TCG
    int subop = -1;
    switch (op) {
    case 0: subop = FP64_SLOT_ADD;  break;
    case 1: subop = FP64_SLOT_MUL;  break;
    case 4: subop = FP64_SLOT_SUBR; break; /* fsubr_STN_ST0: ST(n) = ST0 - ST(n) */
    case 5: subop = FP64_SLOT_SUB;  break; /* fsub_STN_ST0:  ST(n) = ST(n) - ST0 */
    case 6: subop = FP64_SLOT_DIVR; break; /* fdivr_STN_ST0: ST(n) = ST0 / ST(n) */
    case 7: subop = FP64_SLOT_DIV;  break; /* fdiv_STN_ST0:  ST(n) = ST(n) / ST0 */
    }
    if (subop >= 0) {
        TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
        TCGv_ptr pn = tcg_temp_new_ptr(tcg_ctx);
        gen_fpu_slot_ptr_n(tcg_ctx, p0, 0);
        gen_fpu_slot_ptr_n(tcg_ctx, pn, opreg);
        tcg_gen_fp64_slot_op(tcg_ctx, pn, p0, subop);
        tcg_temp_free_ptr(tcg_ctx, pn);
        tcg_temp_free_ptr(tcg_ctx, p0);
        return;
    }
#endif
    TCGv_i32 tmp = tcg_const_i32(tcg_ctx, opreg);
    switch (op) {
    case 0: gen_helper_fadd_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 1: gen_helper_fmul_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 4: gen_helper_fsubr_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 5: gen_helper_fsub_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 6: gen_helper_fdivr_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 7: gen_helper_fdiv_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    }
    tcg_temp_free_i32(tcg_ctx, tmp);
}

static void gen_helper_fp_arithp_STN_ST0(TCGContext *tcg_ctx, int op, int opreg)
{
#if LFS_HAVE_NATIVE_FP64_TCG
    gen_helper_fp_arith_STN_ST0(tcg_ctx, op, opreg);
    gen_fpu_pop_inline(tcg_ctx);
    return;
#endif
    TCGv_i32 tmp = tcg_const_i32(tcg_ctx, opreg);
    switch (op) {
    case 0: gen_helper_faddp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 1: gen_helper_fmulp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 4: gen_helper_fsubrp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 5: gen_helper_fsubp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 6: gen_helper_fdivrp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    case 7: gen_helper_fdivp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp); break;
    }
    tcg_temp_free_i32(tcg_ctx, tmp);
}

static void gen_helper_fp_arith_s_ST0(TCGContext *tcg_ctx, int op, TCGv_i32 val)
{
    switch (op) {
    case 0: gen_helper_fadds_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 1: gen_helper_fmuls_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 2: gen_helper_fcoms_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 3: gen_helper_fcomps_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 4: gen_helper_fsubs_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 5: gen_helper_fsubrs_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 6: gen_helper_fdivs_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 7: gen_helper_fdivrs_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    }
}

static void gen_helper_fp_arith_l_ST0(TCGContext *tcg_ctx, int op, TCGv_i64 val)
{
    switch (op) {
    case 0: gen_helper_faddl_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 1: gen_helper_fmull_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 2: gen_helper_fcoml_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 3: gen_helper_fcompl_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 4: gen_helper_fsubl_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 5: gen_helper_fsubrl_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 6: gen_helper_fdivl_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    case 7: gen_helper_fdivrl_ST0(tcg_ctx, tcg_ctx->cpu_env, val); break;
    }
}

"""

# Upgrade the x87 decoder in translate.c to emit direct native FP64/FP32 TCG ops!
TRANSLATE_X87_DEC_START = "    case 0xd8: /* floats (FP64 inline TCG + fused helpers, dead fip/fdp stores removed) */"
TRANSLATE_X87_DEC_END = "        /* Now we get to the real instructions.  */"

# Wait: let's check what immediately follows line 7025 (`break;` of 0xd8..0xdf)!
# We'll use exact anchor snippets inside the x87 decoder for maximum precision!

TRANSLATE_X87_MEM_OLD = """                case 0x00: case 0x01: case 0x02: case 0x03:
                case 0x04: case 0x05: case 0x06: case 0x07:
                case 0x10: case 0x11: case 0x12: case 0x13:
                case 0x14: case 0x15: case 0x16: case 0x17:
                case 0x20: case 0x21: case 0x22: case 0x23:
                case 0x24: case 0x25: case 0x26: case 0x27:
                case 0x30: case 0x31: case 0x32: case 0x33:
                case 0x34: case 0x35: case 0x36: case 0x37:
                    {
                        int op1 = op & 7;
                        switch (op >> 4) {
                        case 0:
                            tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            gen_helper_fp_arith_s_ST0(tcg_ctx, op1, s->tmp2_i32);
                            break;
                        case 1: {
                            TCGv_i32 c_op = tcg_const_i32(tcg_ctx, op1);
                            tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            gen_helper_fiop_ST0(tcg_ctx, tcg_ctx->cpu_env,
                                                s->tmp2_i32, c_op);
                            tcg_temp_free_i32(tcg_ctx, c_op);
                            break;
                        }
                        case 2:
                            tcg_gen_qemu_ld_i64(tcg_ctx, s->tmp1_i64, s->A0,
                                                s->mem_index, MO_LEQ);
                            gen_helper_fp_arith_l_ST0(tcg_ctx, op1, s->tmp1_i64);
                            break;
                        case 3:
                        default: {
                            TCGv_i32 c_op = tcg_const_i32(tcg_ctx, op1);
                            tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LESW);
                            gen_helper_fiop_ST0(tcg_ctx, tcg_ctx->cpu_env,
                                                s->tmp2_i32, c_op);
                            tcg_temp_free_i32(tcg_ctx, c_op);
                            break;
                        }
                        }
                    }
                    break;
                case 0x08: case 0x0a: case 0x0b:
                case 0x18: case 0x19: case 0x1a: case 0x1b:
                case 0x28: case 0x29: case 0x2a: case 0x2b:
                case 0x38: case 0x39: case 0x3a: case 0x3b:
                    switch (op & 7) {
                    case 0:
                        switch (op >> 4) {
                        case 0:
                            tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            gen_helper_flds_ST0(tcg_ctx, tcg_ctx->cpu_env, s->tmp2_i32);
                            break;
                        case 1:
                            tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            gen_helper_fildl_ST0(tcg_ctx, tcg_ctx->cpu_env, s->tmp2_i32);
                            break;
                        case 2:
                            tcg_gen_qemu_ld_i64(tcg_ctx, s->tmp1_i64, s->A0,
                                                s->mem_index, MO_LEQ);
                            gen_fpu_push_val_i64(tcg_ctx, s->tmp1_i64);
                            break;
                        case 3:
                        default:
                            tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LESW);
                            gen_helper_fildl_ST0(tcg_ctx, tcg_ctx->cpu_env, s->tmp2_i32);
                            break;
                        }
                        break;
                    case 1:
                        switch (op >> 4) {
                        case 1:
                            gen_helper_fisttl_ST0(tcg_ctx, s->tmp2_i32, tcg_ctx->cpu_env);
                            tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            break;
                        case 2:
                            gen_helper_fisttll_ST0(tcg_ctx, s->tmp1_i64, tcg_ctx->cpu_env);
                            tcg_gen_qemu_st_i64(tcg_ctx, s->tmp1_i64, s->A0,
                                                s->mem_index, MO_LEQ);
                            break;
                        case 3:
                        default:
                            gen_helper_fistt_ST0(tcg_ctx, s->tmp2_i32, tcg_ctx->cpu_env);
                            tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUW);
                            break;
                        }
                        gen_fpu_pop_inline(tcg_ctx);
                        break;
                    default:
                        switch (op >> 4) {
                        case 0:
                            gen_helper_fsts_ST0(tcg_ctx, s->tmp2_i32, tcg_ctx->cpu_env);
                            tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            break;
                        case 1:
                            gen_helper_fistl_ST0(tcg_ctx, s->tmp2_i32, tcg_ctx->cpu_env);
                            tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            break;
                        case 2:
                            gen_fpu_load_st0_i64(tcg_ctx, s->tmp1_i64);
                            tcg_gen_qemu_st_i64(tcg_ctx, s->tmp1_i64, s->A0,
                                                s->mem_index, MO_LEQ);
                            break;
                        case 3:
                        default:
                            gen_helper_fist_ST0(tcg_ctx, s->tmp2_i32, tcg_ctx->cpu_env);
                            tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUW);
                            break;
                        }
                        if ((op & 7) == 3) {
                            gen_fpu_pop_inline(tcg_ctx);
                        }
                        break;
                    }
                    break;"""

TRANSLATE_X87_MEM_NEW = """                case 0x00: case 0x01: case 0x02: case 0x03:
                case 0x04: case 0x05: case 0x06: case 0x07:
                case 0x10: case 0x11: case 0x12: case 0x13:
                case 0x14: case 0x15: case 0x16: case 0x17:
                case 0x20: case 0x21: case 0x22: case 0x23:
                case 0x24: case 0x25: case 0x26: case 0x27:
                case 0x30: case 0x31: case 0x32: case 0x33:
                case 0x34: case 0x35: case 0x36: case 0x37:
                    {
                        int op1 = op & 7;
                        bool use_flat = (LFS_HAVE_NATIVE_FP64_TCG &&
                                         s->uc->flat_mem_base &&
                                         !HOOK_EXISTS(s->uc, UC_HOOK_MEM_READ));
                        switch (op >> 4) {
                        case 0:
#if LFS_HAVE_NATIVE_FP64_TCG
                            if (use_flat) {
                                TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
                                gen_fpu_slot_ptr_n(tcg_ctx, p0, 0);
                                if (op1 == 2 || op1 == 3) {
                                    TCGv_i32 cc = tcg_temp_new_i32(tcg_ctx);
                                    tcg_gen_fp64_cmp_op(tcg_ctx, cc, p0, (TCGv_ptr)s->A0,
                                                        FP64_CMP_SRC_M32 | FP64_CMP_OUT_FPUS);
                                    gen_fpu_set_fpus_cc(tcg_ctx, cc);
                                    tcg_temp_free_i32(tcg_ctx, cc);
                                    if (op1 == 3) gen_fpu_pop_inline(tcg_ctx);
                                } else {
                                    static const int m32_ops[8] = {
                                        FP64_FLAT_ADDS, FP64_FLAT_MULS, -1, -1,
                                        FP64_FLAT_SUBS, FP64_FLAT_SUBRS, FP64_FLAT_DIVS, FP64_FLAT_DIVRS
                                    };
                                    tcg_gen_fp64_flat_op(tcg_ctx, p0, s->A0, m32_ops[op1]);
                                }
                                tcg_temp_free_ptr(tcg_ctx, p0);
                                break;
                            }
#endif
                            tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            gen_helper_fp_arith_s_ST0(tcg_ctx, op1, s->tmp2_i32);
                            break;
                        case 1:
                        case 3:
                        default:
                            tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, (op >> 4) == 1 ? MO_LEUL : MO_LESW);
#if LFS_HAVE_NATIVE_FP64_TCG
                            {
                                TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
                                gen_fpu_slot_ptr_n(tcg_ctx, p0, 0);
                                if (op1 == 2 || op1 == 3) {
                                    TCGv_i32 cc = tcg_temp_new_i32(tcg_ctx);
                                    tcg_gen_fp64_cmp_i32(tcg_ctx, cc, p0, s->tmp2_i32,
                                                         FP64_CMP_SRC_I32 | FP64_CMP_OUT_FPUS);
                                    gen_fpu_set_fpus_cc(tcg_ctx, cc);
                                    tcg_temp_free_i32(tcg_ctx, cc);
                                    if (op1 == 3) gen_fpu_pop_inline(tcg_ctx);
                                } else {
                                    static const int fi_ops[8] = {
                                        FP64_SLOT_FIADD, FP64_SLOT_FIMUL, -1, -1,
                                        FP64_SLOT_FISUB, FP64_SLOT_FISUBR, FP64_SLOT_FIDIV, FP64_SLOT_FIDIVR
                                    };
                                    tcg_gen_fp64_slot_i32(tcg_ctx, p0, s->tmp2_i32, fi_ops[op1]);
                                }
                                tcg_temp_free_ptr(tcg_ctx, p0);
                                break;
                            }
#else
                            {
                                TCGv_i32 c_op = tcg_const_i32(tcg_ctx, op1);
                                gen_helper_fiop_ST0(tcg_ctx, tcg_ctx->cpu_env, s->tmp2_i32, c_op);
                                tcg_temp_free_i32(tcg_ctx, c_op);
                                break;
                            }
#endif
                        case 2:
#if LFS_HAVE_NATIVE_FP64_TCG
                            if (use_flat) {
                                TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
                                gen_fpu_slot_ptr_n(tcg_ctx, p0, 0);
                                if (op1 == 2 || op1 == 3) {
                                    TCGv_i32 cc = tcg_temp_new_i32(tcg_ctx);
                                    tcg_gen_fp64_cmp_op(tcg_ctx, cc, p0, (TCGv_ptr)s->A0,
                                                        FP64_CMP_SRC_M64 | FP64_CMP_OUT_FPUS);
                                    gen_fpu_set_fpus_cc(tcg_ctx, cc);
                                    tcg_temp_free_i32(tcg_ctx, cc);
                                    if (op1 == 3) gen_fpu_pop_inline(tcg_ctx);
                                } else {
                                    static const int m64_ops[8] = {
                                        FP64_FLAT_ADDL, FP64_FLAT_MULL, -1, -1,
                                        FP64_FLAT_SUBL, FP64_FLAT_SUBRL, FP64_FLAT_DIVL, FP64_FLAT_DIVRL
                                    };
                                    tcg_gen_fp64_flat_op(tcg_ctx, p0, s->A0, m64_ops[op1]);
                                }
                                tcg_temp_free_ptr(tcg_ctx, p0);
                                break;
                            }
#endif
                            tcg_gen_qemu_ld_i64(tcg_ctx, s->tmp1_i64, s->A0,
                                                s->mem_index, MO_LEQ);
                            gen_helper_fp_arith_l_ST0(tcg_ctx, op1, s->tmp1_i64);
                            break;
                        }
                    }
                    break;
                case 0x08: case 0x0a: case 0x0b:
                case 0x18: case 0x19: case 0x1a: case 0x1b:
                case 0x28: case 0x29: case 0x2a: case 0x2b:
                case 0x38: case 0x39: case 0x3a: case 0x3b:
                    switch (op & 7) {
                    case 0:
                        switch (op >> 4) {
                        case 0:
#if LFS_HAVE_NATIVE_FP64_TCG
                            if (s->uc->flat_mem_base && !HOOK_EXISTS(s->uc, UC_HOOK_MEM_READ)) {
                                TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
                                gen_fpu_push_slot_inline(tcg_ctx, p0);
                                tcg_gen_fp64_flat_op(tcg_ctx, p0, s->A0, FP64_FLAT_LDS);
                                tcg_temp_free_ptr(tcg_ctx, p0);
                                break;
                            }
#endif
                            tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            gen_helper_flds_ST0(tcg_ctx, tcg_ctx->cpu_env, s->tmp2_i32);
                            break;
                        case 1:
                            tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
#if LFS_HAVE_NATIVE_FP64_TCG
                            {
                                TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
                                gen_fpu_push_slot_inline(tcg_ctx, p0);
                                tcg_gen_fp64_slot_i32(tcg_ctx, p0, s->tmp2_i32, FP64_SLOT_FROM_I32);
                                tcg_temp_free_ptr(tcg_ctx, p0);
                                break;
                            }
#else
                            gen_helper_fildl_ST0(tcg_ctx, tcg_ctx->cpu_env, s->tmp2_i32);
                            break;
#endif
                        case 2:
                            tcg_gen_qemu_ld_i64(tcg_ctx, s->tmp1_i64, s->A0,
                                                s->mem_index, MO_LEQ);
                            gen_fpu_push_val_i64(tcg_ctx, s->tmp1_i64);
                            break;
                        case 3:
                        default:
                            tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LESW);
#if LFS_HAVE_NATIVE_FP64_TCG
                            {
                                TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
                                gen_fpu_push_slot_inline(tcg_ctx, p0);
                                tcg_gen_fp64_slot_i32(tcg_ctx, p0, s->tmp2_i32, FP64_SLOT_FROM_I32);
                                tcg_temp_free_ptr(tcg_ctx, p0);
                                break;
                            }
#else
                            gen_helper_fildl_ST0(tcg_ctx, tcg_ctx->cpu_env, s->tmp2_i32);
                            break;
#endif
                        }
                        break;
                    case 1:
                        switch (op >> 4) {
                        case 1:
#if LFS_HAVE_NATIVE_FP64_TCG
                            gen_fpu_fist_inline(tcg_ctx, s->tmp2_i32, FP64_FIST_TRUNC);
#else
                            gen_helper_fisttl_ST0(tcg_ctx, s->tmp2_i32, tcg_ctx->cpu_env);
#endif
                            tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            break;
                        case 2:
                            gen_helper_fisttll_ST0(tcg_ctx, s->tmp1_i64, tcg_ctx->cpu_env);
                            tcg_gen_qemu_st_i64(tcg_ctx, s->tmp1_i64, s->A0,
                                                s->mem_index, MO_LEQ);
                            break;
                        case 3:
                        default:
#if LFS_HAVE_NATIVE_FP64_TCG
                            gen_fpu_fist_inline(tcg_ctx, s->tmp2_i32, FP64_FIST_TRUNC | FP64_FIST_I16);
#else
                            gen_helper_fistt_ST0(tcg_ctx, s->tmp2_i32, tcg_ctx->cpu_env);
#endif
                            tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUW);
                            break;
                        }
                        gen_fpu_pop_inline(tcg_ctx);
                        break;
                    default:
                        switch (op >> 4) {
                        case 0:
#if LFS_HAVE_NATIVE_FP64_TCG
                            if (s->uc->flat_mem_base && !HOOK_EXISTS(s->uc, UC_HOOK_MEM_WRITE)) {
                                TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
                                gen_fpu_slot_ptr_n(tcg_ctx, p0, 0);
                                tcg_gen_fp64_flat_op(tcg_ctx, p0, s->A0, FP64_FLAT_STS);
                                tcg_temp_free_ptr(tcg_ctx, p0);
                                break;
                            }
#endif
                            gen_helper_fsts_ST0(tcg_ctx, s->tmp2_i32, tcg_ctx->cpu_env);
                            tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            break;
                        case 1:
#if LFS_HAVE_NATIVE_FP64_TCG
                            gen_fpu_fist_inline(tcg_ctx, s->tmp2_i32, 0);
#else
                            gen_helper_fistl_ST0(tcg_ctx, s->tmp2_i32, tcg_ctx->cpu_env);
#endif
                            tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUL);
                            break;
                        case 2:
                            gen_fpu_load_st0_i64(tcg_ctx, s->tmp1_i64);
                            tcg_gen_qemu_st_i64(tcg_ctx, s->tmp1_i64, s->A0,
                                                s->mem_index, MO_LEQ);
                            break;
                        case 3:
                        default:
#if LFS_HAVE_NATIVE_FP64_TCG
                            gen_fpu_fist_inline(tcg_ctx, s->tmp2_i32, FP64_FIST_I16);
#else
                            gen_helper_fist_ST0(tcg_ctx, s->tmp2_i32, tcg_ctx->cpu_env);
#endif
                            tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                                s->mem_index, MO_LEUW);
                            break;
                        }
                        if ((op & 7) == 3) {
                            gen_fpu_pop_inline(tcg_ctx);
                        }
                        break;
                    }
                    break;"""

TRANSLATE_X87_FILDLL_OLD = """                case 0x3d: /* fildll */
                    tcg_gen_qemu_ld_i64(tcg_ctx, s->tmp1_i64, s->A0, s->mem_index, MO_LEQ);
                    gen_helper_fildll_ST0(tcg_ctx, tcg_ctx->cpu_env, s->tmp1_i64);
                    break;"""

TRANSLATE_X87_FILDLL_NEW = """                case 0x3d: /* fildll */
                    tcg_gen_qemu_ld_i64(tcg_ctx, s->tmp1_i64, s->A0, s->mem_index, MO_LEQ);
#if LFS_HAVE_NATIVE_FP64_TCG
                    {
                        TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
                        gen_fpu_push_slot_inline(tcg_ctx, p0);
                        tcg_gen_fp64_slot_i64(tcg_ctx, p0, s->tmp1_i64, FP64_SLOT_FROM_I64);
                        tcg_temp_free_ptr(tcg_ctx, p0);
                    }
#else
                    gen_helper_fildll_ST0(tcg_ctx, tcg_ctx->cpu_env, s->tmp1_i64);
#endif
                    break;"""

TRANSLATE_X87_FTST_OLD = """                    case 4: /* ftst */
                        gen_helper_ftst_ST0(tcg_ctx, tcg_ctx->cpu_env);
                        break;"""

TRANSLATE_X87_FTST_NEW = """                    case 4: /* ftst */
#if LFS_HAVE_NATIVE_FP64_TCG
                        {
                            TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
                            TCGv_i32 cc = tcg_temp_new_i32(tcg_ctx);
                            gen_fpu_slot_ptr_n(tcg_ctx, p0, 0);
                            tcg_gen_fp64_cmp_op(tcg_ctx, cc, p0, p0,
                                                FP64_CMP_SRC_ZERO | FP64_CMP_OUT_FPUS);
                            gen_fpu_set_fpus_cc(tcg_ctx, cc);
                            tcg_temp_free_i32(tcg_ctx, cc);
                            tcg_temp_free_ptr(tcg_ctx, p0);
                        }
#else
                        gen_helper_ftst_ST0(tcg_ctx, tcg_ctx->cpu_env);
#endif
                        break;"""

TRANSLATE_X87_FSQRT_OLD = """                    case 2: gen_helper_fsqrt(tcg_ctx, tcg_ctx->cpu_env); break;"""

TRANSLATE_X87_FSQRT_NEW = """                    case 2:
#if LFS_HAVE_NATIVE_FP64_TCG
                        {
                            TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
                            gen_fpu_slot_ptr_n(tcg_ctx, p0, 0);
                            tcg_gen_fp64_slot_op(tcg_ctx, p0, p0, FP64_SLOT_SQRT);
                            tcg_temp_free_ptr(tcg_ctx, p0);
                        }
#else
                        gen_helper_fsqrt(tcg_ctx, tcg_ctx->cpu_env);
#endif
                        break;"""

TRANSLATE_X87_REG_CMP_OLD = """                case 0x02: /* fcom */
                case 0x22: /* fcom2, undocumented op */
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_helper_fcom_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                    }
                    break;
                case 0x03: /* fcomp */
                case 0x23: /* fcomp3, undocumented op */
                case 0x32: /* fcomp5, undocumented op */
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_helper_fcomp_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                    }
                    break;
                case 0x15: /* da/5 */
                    switch (rm) {
                    case 1: /* fucompp */
                        gen_helper_fucompp(tcg_ctx, tcg_ctx->cpu_env);
                        break;
                    default:
                        goto unknown_op;
                    }
                    break;
                case 0x1c:
                    switch (rm) {
                    case 0: break;
                    case 1: break;
                    case 2: gen_helper_fclex(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 3: gen_helper_fninit(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 4: break;
                    default: goto unknown_op;
                    }
                    break;
                case 0x1d: /* fucomi */
                    if (!(s->cpuid_features & CPUID_CMOV)) {
                        goto illegal_op;
                    }
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_update_cc_op(s);
                        gen_helper_fucomi_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                        set_cc_op(s, CC_OP_EFLAGS);
                    }
                    break;
                case 0x1e: /* fcomi */
                    if (!(s->cpuid_features & CPUID_CMOV)) {
                        goto illegal_op;
                    }
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_update_cc_op(s);
                        gen_helper_fcomi_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                        set_cc_op(s, CC_OP_EFLAGS);
                    }
                    break;
                case 0x28: /* ffree sti */
                    gen_fpu_ffree_inline(tcg_ctx, opreg, false);
                    break;
                case 0x2a: /* fst sti */
                    gen_fpu_fst_sti_inline(tcg_ctx, opreg, false);
                    break;
                case 0x2b: /* fstp sti */
                case 0x0b: /* fstp1 sti, undocumented op */
                case 0x3a: /* fstp8 sti, undocumented op */
                case 0x3b: /* fstp9 sti, undocumented op */
                    gen_fpu_fst_sti_inline(tcg_ctx, opreg, true);
                    break;
                case 0x2c: /* fucom st(i) */
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_helper_fucom_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                    }
                    break;
                case 0x2d: /* fucomp st(i) */
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_helper_fucomp_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                    }
                    break;
                case 0x33: /* de/3 */
                    switch (rm) {
                    case 1: /* fcompp */
                        gen_helper_fcompp(tcg_ctx, tcg_ctx->cpu_env);
                        break;
                    default:
                        goto unknown_op;
                    }
                    break;
                case 0x38: /* ffreep sti, undocumented op */
                    gen_fpu_ffree_inline(tcg_ctx, opreg, true);
                    break;
                case 0x3c: /* df/4 */
                    switch (rm) {
                    case 0:
                        gen_fpu_fnstsw_inline(tcg_ctx, s->tmp2_i32);
                        tcg_gen_extu_i32_tl(tcg_ctx, s->T0, s->tmp2_i32);
                        gen_op_mov_reg_v(s, MO_16, R_EAX, s->T0);
                        break;
                    default:
                        goto unknown_op;
                    }
                    break;
                case 0x3d: /* fucomip */
                    if (!(s->cpuid_features & CPUID_CMOV)) {
                        goto illegal_op;
                    }
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_update_cc_op(s);
                        gen_helper_fucomip_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                        set_cc_op(s, CC_OP_EFLAGS);
                    }
                    break;
                case 0x3e: /* fcomip */
                    if (!(s->cpuid_features & CPUID_CMOV)) {
                        goto illegal_op;
                    }
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_update_cc_op(s);
                        gen_helper_fcomip_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                        set_cc_op(s, CC_OP_EFLAGS);
                    }
                    break;"""

TRANSLATE_X87_REG_CMP_NEW = """                case 0x02: /* fcom */
                case 0x22: /* fcom2, undocumented op */
#if LFS_HAVE_NATIVE_FP64_TCG
                    gen_fpu_cmp_slot_inline(tcg_ctx, opreg, 0);
#else
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_helper_fcom_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                    }
#endif
                    break;
                case 0x03: /* fcomp */
                case 0x23: /* fcomp3, undocumented op */
                case 0x32: /* fcomp5, undocumented op */
#if LFS_HAVE_NATIVE_FP64_TCG
                    gen_fpu_cmp_slot_inline(tcg_ctx, opreg, 1);
#else
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_helper_fcomp_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                    }
#endif
                    break;
                case 0x15: /* da/5 */
                    switch (rm) {
                    case 1: /* fucompp */
#if LFS_HAVE_NATIVE_FP64_TCG
                        gen_fpu_cmp_slot_inline(tcg_ctx, 1, 2);
#else
                        gen_helper_fucompp(tcg_ctx, tcg_ctx->cpu_env);
#endif
                        break;
                    default:
                        goto unknown_op;
                    }
                    break;
                case 0x1c:
                    switch (rm) {
                    case 0: break;
                    case 1: break;
                    case 2: gen_helper_fclex(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 3: gen_helper_fninit(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 4: break;
                    default: goto unknown_op;
                    }
                    break;
                case 0x1d: /* fucomi */
                case 0x1e: /* fcomi */
                    if (!(s->cpuid_features & CPUID_CMOV)) {
                        goto illegal_op;
                    }
#if LFS_HAVE_NATIVE_FP64_TCG
                    gen_fpu_comi_inline(s, opreg, false);
#else
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_update_cc_op(s);
                        if (op == 0x1d) gen_helper_fucomi_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        else gen_helper_fcomi_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                        set_cc_op(s, CC_OP_EFLAGS);
                    }
#endif
                    break;
                case 0x28: /* ffree sti */
                    gen_fpu_ffree_inline(tcg_ctx, opreg, false);
                    break;
                case 0x2a: /* fst sti */
                    gen_fpu_fst_sti_inline(tcg_ctx, opreg, false);
                    break;
                case 0x2b: /* fstp sti */
                case 0x0b: /* fstp1 sti, undocumented op */
                case 0x3a: /* fstp8 sti, undocumented op */
                case 0x3b: /* fstp9 sti, undocumented op */
                    gen_fpu_fst_sti_inline(tcg_ctx, opreg, true);
                    break;
                case 0x2c: /* fucom st(i) */
#if LFS_HAVE_NATIVE_FP64_TCG
                    gen_fpu_cmp_slot_inline(tcg_ctx, opreg, 0);
#else
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_helper_fucom_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                    }
#endif
                    break;
                case 0x2d: /* fucomp st(i) */
#if LFS_HAVE_NATIVE_FP64_TCG
                    gen_fpu_cmp_slot_inline(tcg_ctx, opreg, 1);
#else
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_helper_fucomp_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                    }
#endif
                    break;
                case 0x33: /* de/3 */
                    switch (rm) {
                    case 1: /* fcompp */
#if LFS_HAVE_NATIVE_FP64_TCG
                        gen_fpu_cmp_slot_inline(tcg_ctx, 1, 2);
#else
                        gen_helper_fcompp(tcg_ctx, tcg_ctx->cpu_env);
#endif
                        break;
                    default:
                        goto unknown_op;
                    }
                    break;
                case 0x38: /* ffreep sti, undocumented op */
                    gen_fpu_ffree_inline(tcg_ctx, opreg, true);
                    break;
                case 0x3c: /* df/4 */
                    switch (rm) {
                    case 0:
                        gen_fpu_fnstsw_inline(tcg_ctx, s->tmp2_i32);
                        tcg_gen_extu_i32_tl(tcg_ctx, s->T0, s->tmp2_i32);
                        gen_op_mov_reg_v(s, MO_16, R_EAX, s->T0);
                        break;
                    default:
                        goto unknown_op;
                    }
                    break;
                case 0x3d: /* fucomip */
                case 0x3e: /* fcomip */
                    if (!(s->cpuid_features & CPUID_CMOV)) {
                        goto illegal_op;
                    }
#if LFS_HAVE_NATIVE_FP64_TCG
                    gen_fpu_comi_inline(s, opreg, true);
#else
                    {
                        TCGv_i32 c = tcg_const_i32(tcg_ctx, opreg);
                        gen_update_cc_op(s);
                        if (op == 0x3d) gen_helper_fucomip_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        else gen_helper_fcomip_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, c);
                        tcg_temp_free_i32(tcg_ctx, c);
                        set_cc_op(s, CC_OP_EFLAGS);
                    }
#endif
                    break;"""


def main() -> int:
    # 1. Flat arena API
    apply_patch(UNICORN_H, "unicorn.h uc_set_flat_mem_base", UNICORN_H_OLD, UNICORN_H_NEW)
    apply_patch(UC_PRIV_H, "uc_priv.h flat_mem_base field", UC_PRIV_H_OLD, UC_PRIV_H_NEW)
    apply_patch(UC_C, "uc.c uc_set_flat_mem_base", UC_C_OLD, UC_C_NEW)

    # 2. TB_JMP_CACHE_BITS=14 & cross-page chaining
    apply_patch(CPU_CORE_H, "cpu.h TB_JMP_CACHE_BITS=14", CPU_CORE_H_OLD, CPU_CORE_H_NEW)
    apply_patch(CPU_EXEC_C, "cpu-exec.c cross-page chaining", CPU_EXEC_C_OLD, CPU_EXEC_C_NEW)

    # 3. TCG opcodes, cpu_fpstt, optimizer, generators
    apply_patch(TCG_H, "tcg.h cpu_fpstt global", TCG_H_OLD, TCG_H_NEW)
    apply_patch(TCG_OPC_H, "tcg-opc.h flat/fp64 opcodes", TCG_OPC_H_OLD, TCG_OPC_H_NEW)
    apply_patch(TCG_C, "tcg.c tcg_op_supported flat/fp64", TCG_C_OLD, TCG_C_NEW)
    apply_patch(OPTIMIZE_C, "optimize.c prev_mb flat/fp64", OPTIMIZE_C_OLD, OPTIMIZE_C_NEW)
    apply_patch(TCG_OP_H, "tcg-op.h fp64 enums & decls", TCG_OP_H_OLD, TCG_OP_H_NEW)
    apply_patch(TCG_OP_C, "tcg-op.c flat_ld_i32 fast-path", TCG_OP_C_LD32_OLD, TCG_OP_C_LD32_NEW)
    apply_patch(TCG_OP_C, "tcg-op.c flat_st_i32 fast-path", TCG_OP_C_ST32_OLD, TCG_OP_C_ST32_NEW)
    apply_patch(TCG_OP_C, "tcg-op.c flat_ld_i64 fast-path", TCG_OP_C_LD64_OLD, TCG_OP_C_LD64_NEW)
    apply_patch(TCG_OP_C, "tcg-op.c flat_st_i64 fast-path", TCG_OP_C_ST64_OLD, TCG_OP_C_ST64_NEW)
    apply_patch(TCG_OP_C, "tcg-op.c fp64 generators", TCG_OP_C_FP_ANCHOR, TCG_OP_C_FP_NEW)

    # 4. AArch64 backend
    apply_patch(AARCH64_TCG, "aarch64 tcg_out_goto_long BL->B fix", A64_GOTO_LONG_OLD, A64_GOTO_LONG_NEW)
    apply_patch(AARCH64_TCG, "aarch64 fp64 inline emitters", A64_FP_HELPERS_ANCHOR, A64_FP_HELPERS_NEW)
    apply_patch(AARCH64_TCG, "aarch64 tcg_out_op flat/fp64", A64_OUT_OP_OLD, A64_OUT_OP_NEW)
    apply_patch(AARCH64_TCG, "aarch64 tcg_target_op_def flat/fp64", A64_OP_DEF_OLD, A64_OP_DEF_NEW)
    apply_patch(AARCH64_TCG, "aarch64 reserve x28", A64_INIT_OLD, A64_INIT_NEW)
    apply_patch(AARCH64_TCG, "aarch64 prologue load x28 flat_mem_base", A64_PROLOGUE_OLD, A64_PROLOGUE_NEW)

    # 5. x86-64 backend
    apply_patch(I386_TCG, "x86-64 fp64 inline emitters", X86_FP_HELPERS_ANCHOR, X86_FP_HELPERS_NEW)
    apply_patch(I386_TCG, "x86-64 tcg_out_op flat/fp64", X86_OUT_OP_OLD, X86_OUT_OP_NEW)
    apply_patch(I386_TCG, "x86-64 tcg_target_op_def flat/fp64", X86_OP_DEF_OLD, X86_OP_DEF_NEW)
    apply_patch(I386_TCG, "x86-64 reserve R15", X86_INIT_OLD, X86_INIT_NEW)
    apply_patch(I386_TCG, "x86-64 prologue load R15 flat_mem_base", X86_PROLOGUE_OLD, X86_PROLOGUE_NEW)

    # 6. target/i386 fast rep, cpu_fpstt, cross-page goto_tb, inline parity/SAHF, native FP64 x87
    if "rep_movs_flat" not in HELPER_H.read_text(encoding="utf-8"):
        apply_patch(HELPER_H, "helper.h rep_movs_flat/rep_stos_flat", HELPER_H_REP_OLD, HELPER_H_REP_NEW)
    else:
        print("[patch_unicorn_jit] helper.h rep_movs_flat/rep_stos_flat: already applied.")
    strip_x87_no_rwg(HELPER_H)
    apply_patch(FPU_HELPER_C, "fpu_helper.c include uc_priv.h", FPU_HELPER_INC_OLD, FPU_HELPER_INC_NEW)
    apply_patch(FPU_HELPER_C, "fpu_helper.c rep_movs_flat/rep_stos_flat", FPU_HELPER_REP_OLD, FPU_HELPER_REP_NEW)
    apply_patch(TRANSLATE_C, "translate.c cpu_fpstt global init", TRANSLATE_GLOBAL_OLD, TRANSLATE_GLOBAL_NEW)
    apply_patch(TRANSLATE_C, "translate.c cross-page use_goto_tb", TRANSLATE_GOTO_TB_OLD, TRANSLATE_GOTO_TB_NEW)
    apply_patch(TRANSLATE_C, "translate.c inline JCC_P parity", TRANSLATE_PARITY_OLD, TRANSLATE_PARITY_NEW)
    apply_patch(TRANSLATE_C, "translate.c inline SAHF fast-path", TRANSLATE_SAHF_OLD, TRANSLATE_SAHF_NEW)
    apply_patch(TRANSLATE_C, "translate.c fast rep movs/stos", TRANSLATE_REP_OLD, TRANSLATE_REP_NEW)
    replace_range(
        TRANSLATE_C,
        "translate.c native FP64 x87 helpers + cpu_fpstt",
        TRANSLATE_X87_HELPERS_START,
        TRANSLATE_X87_HELPERS_END,
        TRANSLATE_X87_HELPERS_NEW,
        "/* Inline TCG x87 helpers (Native Hardware FP64/FP32 + cpu_fpstt TCG global) */",
    )
    apply_patch(TRANSLATE_C, "translate.c native FP64 mem ops", TRANSLATE_X87_MEM_OLD, TRANSLATE_X87_MEM_NEW)
    apply_patch(TRANSLATE_C, "translate.c native FP64 fildll", TRANSLATE_X87_FILDLL_OLD, TRANSLATE_X87_FILDLL_NEW)
    apply_patch(TRANSLATE_C, "translate.c native FP64 ftst", TRANSLATE_X87_FTST_OLD, TRANSLATE_X87_FTST_NEW)
    apply_patch(TRANSLATE_C, "translate.c native FP64 fsqrt", TRANSLATE_X87_FSQRT_OLD, TRANSLATE_X87_FSQRT_NEW)
    apply_patch(TRANSLATE_C, "translate.c native FP64 reg cmp & fcomi", TRANSLATE_X87_REG_CMP_OLD, TRANSLATE_X87_REG_CMP_NEW)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
