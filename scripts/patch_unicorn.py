#!/usr/bin/env python3
"""
Apply reproducible performance patches to Unicorn 2.0.1 (work/third_party/unicorn):

1. cputlb.c W^X Fast-Path Store Fix:
   Upstream Unicorn 2.0.1 stubs cpu_physical_memory_is_clean() to always return true,
   which permanently forces TLB_NOTDIRTY onto every writable RAM TLB entry. Consequently,
   every single guest store instruction (PUSH, CALL, MOV [mem], FSTP [mem]) misses the
   TCG inline fast-path and invokes store_helper() -> memory_mapping() -> notdirty_write()
   -> page_collection_lock() -> g_tree_new_full()/malloc()/free()!

   For strict W^X non-executable pages (!(section->mr->perms & UC_PROT_EXEC)), no JIT
   TranslationBlock can ever exist on the page, so TLB_NOTDIRTY is completely unnecessary.
   Writable+executable (RWX) pages retain TLB_NOTDIRTY for exact SMC invalidation, and
   non-writable pages set TLB_INVALID_MASK so UC_ERR_WRITE_PROT hooks still fire.

2. cpu-defs.h Default SoftMMU TLB Size:
   Raise default TLB entries from 256 (8 bits) to 2048 (11 bits).

3. Hardware IEEE-754 FP64 x87 FPU + TCG Acceleration (cpu.h, helper.h, fpu_helper.c,
   translate.c, unicorn.c, xsave_helper.c):
   - Replace software 80-bit floatx80 arithmetic in x87 stack registers with native hardware
     IEEE-754 double (`double f64;` in `union FPReg`, preserving `sizeof(FPReg) == 16` and
     `MMXReg mmx`).
   - Preserve exact floatx80 <-> double conversion at 80-bit boundaries (`fldt`, `fstt`,
     `fsave`, `frstor`, `fxsave`, `fxrstor`, `xsave`/`xrstor`, Unicorn `UC_X86_REG_ST0..7`
     and `UC_X86_REG_FP0..7`).
   - Honor x87 rounding mode (`env->fpuc` FPU_RC_*) in `fist*`/`frndint`/`fbst` with exact
     x87 integer-indefinite overflow handling.
   - Add `TCG_CALL_NO_RWG` to all pure non-faulting x87 helpers (never on `fcomi`/`fucomi`
     which access EFLAGS/CC_OP or memory/exception helpers).
   - Fuse memory-operand and pop x87 operations into single C helpers.
   - Inline hot x87 stack/move/const/sign/status/control ops (`fldl`, `fstl`, `fstpl`,
     `fld st(i)`, `fst/fstp st(i)`, `fxchg`, `fld1..fldz`, `fchs`, `fabs`, `fnstsw`,
     `fnstcw`, `ffree`, `ffreep`, `fcmov`, `fpop`) directly into TCG IR (0 C helper calls).
   - Remove dead `update_fip`/`update_fdp` stores emitted on every x87 instruction.
"""
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
UNICORN = ROOT / "work" / "third_party" / "unicorn"

CPUTLB = UNICORN / "qemu" / "accel" / "tcg" / "cputlb.c"
CPUDEFS = UNICORN / "qemu" / "include" / "exec" / "cpu-defs.h"
CPU_H = UNICORN / "qemu" / "target" / "i386" / "cpu.h"
HELPER_H = UNICORN / "qemu" / "target" / "i386" / "helper.h"
FPU_HELPER_C = UNICORN / "qemu" / "target" / "i386" / "fpu_helper.c"
TRANSLATE_C = UNICORN / "qemu" / "target" / "i386" / "translate.c"
UNICORN_C = UNICORN / "qemu" / "target" / "i386" / "unicorn.c"
XSAVE_HELPER_C = UNICORN / "qemu" / "target" / "i386" / "xsave_helper.c"


def apply_patch(path: pathlib.Path, label: str, old: str, new: str) -> None:
    src = path.read_text(encoding="utf-8")
    if new in src:
        print(f"[patch_unicorn] {label}: already applied.")
        return
    if old not in src:
        print(f"ERROR: [{label}] expected snippet not found in {path}!", file=sys.stderr)
        sys.exit(1)
    path.write_text(src.replace(old, new, 1), encoding="utf-8")
    print(f"[patch_unicorn] Applied {label}!")


# ---------------------------------------------------------------------------
# 1. cputlb.c W^X Fast-Path Store Fix
# ---------------------------------------------------------------------------
CPUTLB_OLD = """        if (prot & PAGE_WRITE) {
            if (section->readonly) {
                write_address |= TLB_DISCARD_WRITE;
            } else if (cpu_physical_memory_is_clean(iotlb)) {
                write_address |= TLB_NOTDIRTY;
            }
        }"""

CPUTLB_NEW = """        if (prot & PAGE_WRITE) {
            if (section->readonly) {
                write_address |= TLB_DISCARD_WRITE;
            } else if (!(section->mr->perms & UC_PROT_WRITE)) {
                write_address |= TLB_INVALID_MASK;
            } else if ((section->mr->perms & UC_PROT_EXEC) &&
                       cpu_physical_memory_is_clean(iotlb)) {
                write_address |= TLB_NOTDIRTY;
            }
        }"""

# ---------------------------------------------------------------------------
# 2. cpu-defs.h 2048-entry default SoftMMU TLB
# ---------------------------------------------------------------------------
TLB_OLD = "#define CPU_TLB_DYN_DEFAULT_BITS 8"
TLB_NEW = "#define CPU_TLB_DYN_DEFAULT_BITS 11"

# ---------------------------------------------------------------------------
# 3. target/i386/cpu.h: FPReg.f64, double ft0, ST0/ST(n) macros
# ---------------------------------------------------------------------------
CPU_H_FPREG_OLD = """typedef union {
    floatx80 QEMU_ALIGN(16, d);
    MMXReg mmx;
} FPReg;"""

CPU_H_FPREG_NEW = """typedef union {
    floatx80 QEMU_ALIGN(16, d);
    double f64;
    MMXReg mmx;
} FPReg;"""

CPU_H_FT0_OLD = """    /* emulator internal variables */
    float_status fp_status;
    floatx80 ft0;"""

CPU_H_FT0_NEW = """    /* emulator internal variables */
    float_status fp_status;
    double ft0;"""

CPU_H_MACROS_OLD = """/* float macros */
#define FT0    (env->ft0)
#define ST0    (env->fpregs[env->fpstt].d)
#define ST(n)  (env->fpregs[(env->fpstt + (n)) & 7].d)
#define ST1    ST(1)"""

CPU_H_MACROS_NEW = """/* float macros (hardware IEEE-754 FP64 x87 acceleration) */
#define LFS_X87_FP64_PATCH 1
#define FT0    (env->ft0)
#define ST0    (env->fpregs[env->fpstt].f64)
#define ST(n)  (env->fpregs[(env->fpstt + (n)) & 7].f64)
#define ST1    ST(1)

double cpu_fp80_to_f64(CPUX86State *env, floatx80 a);
floatx80 cpu_f64_to_fp80(CPUX86State *env, double a);"""

# ---------------------------------------------------------------------------
# 4. target/i386/unicorn.c: ST0..ST7, FP0..FP7, FPTAG conversion
# ---------------------------------------------------------------------------
UNICORN_C_FPST_OLD = "#define FPST(n) (env->fpregs[(env->fpstt + (n)) & 7].d)"
UNICORN_C_FPST_NEW = "#define FPST_F64(n) (env->fpregs[(env->fpstt + (n)) & 7].f64)"

UNICORN_C_READ_FP_OLD = """    case UC_X86_REG_FP0:
    case UC_X86_REG_FP1:
    case UC_X86_REG_FP2:
    case UC_X86_REG_FP3:
    case UC_X86_REG_FP4:
    case UC_X86_REG_FP5:
    case UC_X86_REG_FP6:
    case UC_X86_REG_FP7: {
        floatx80 reg = env->fpregs[regid - UC_X86_REG_FP0].d;
        cpu_get_fp80(value, (uint16_t *)((char *)value + sizeof(uint64_t)),
                     reg);
    }
        return;"""

UNICORN_C_READ_FP_NEW = """    case UC_X86_REG_FP0:
    case UC_X86_REG_FP1:
    case UC_X86_REG_FP2:
    case UC_X86_REG_FP3:
    case UC_X86_REG_FP4:
    case UC_X86_REG_FP5:
    case UC_X86_REG_FP6:
    case UC_X86_REG_FP7: {
        floatx80 reg = cpu_f64_to_fp80(env, env->fpregs[regid - UC_X86_REG_FP0].f64);
        cpu_get_fp80(value, (uint16_t *)((char *)value + sizeof(uint64_t)),
                     reg);
    }
        return;"""

UNICORN_C_READ_FPTAG_OLD = """    case UC_X86_REG_FPTAG: {
#define EXPD(fp) (fp.l.upper & 0x7fff)
#define MANTD(fp) (fp.l.lower)
#define MAXEXPD 0x7fff
        int fptag, exp, i;
        uint64_t mant;
        CPU_LDoubleU tmp;
        fptag = 0;
        for (i = 7; i >= 0; i--) {
            fptag <<= 2;
            if (env->fptags[i]) {
                fptag |= 3;
            } else {
                tmp.d = env->fpregs[i].d;
                exp = EXPD(tmp);
                mant = MANTD(tmp);
                if (exp == 0 && mant == 0) {
                    /* zero */
                    fptag |= 1;
                } else if (exp == 0 || exp == MAXEXPD ||
                           (mant & (1LL << 63)) == 0) {
                    /* NaNs, infinity, denormal */
                    fptag |= 2;
                }
            }
        }
        *(uint16_t *)value = fptag;
    }
        return;"""

UNICORN_C_READ_FPTAG_NEW = """    case UC_X86_REG_FPTAG: {
        int fptag = 0, i;
        for (i = 7; i >= 0; i--) {
            fptag <<= 2;
            if (env->fptags[i]) {
                fptag |= 3;
            } else {
                uint64_t bits;
                uint32_t exp;
                uint64_t frac;
                double v = env->fpregs[i].f64;
                memcpy(&bits, &v, sizeof(bits));
                exp = (uint32_t)((bits >> 52) & 0x7ff);
                frac = bits & 0xfffffffffffffULL;
                if (exp == 0 && frac == 0) {
                    /* zero */
                    fptag |= 1;
                } else if (exp == 0 || exp == 0x7ff) {
                    /* NaNs, infinity, denormal */
                    fptag |= 2;
                }
            }
        }
        *(uint16_t *)value = fptag;
    }
        return;"""

UNICORN_C_READ_ST_OLD = """    case UC_X86_REG_ST0:
    case UC_X86_REG_ST1:
    case UC_X86_REG_ST2:
    case UC_X86_REG_ST3:
    case UC_X86_REG_ST4:
    case UC_X86_REG_ST5:
    case UC_X86_REG_ST6:
    case UC_X86_REG_ST7: {
        // value must be big enough to keep 80 bits (10 bytes)
        memcpy(value, &FPST(regid - UC_X86_REG_ST0), 10);
        return;
    }"""

UNICORN_C_READ_ST_NEW = """    case UC_X86_REG_ST0:
    case UC_X86_REG_ST1:
    case UC_X86_REG_ST2:
    case UC_X86_REG_ST3:
    case UC_X86_REG_ST4:
    case UC_X86_REG_ST5:
    case UC_X86_REG_ST6:
    case UC_X86_REG_ST7: {
        // value must be big enough to keep 80 bits (10 bytes)
        floatx80 f80 = cpu_f64_to_fp80(env, FPST_F64(regid - UC_X86_REG_ST0));
        memcpy(value, &f80.low, 8);
        memcpy((char *)value + 8, &f80.high, 2);
        return;
    }"""

UNICORN_C_WRITE_FP_OLD = """    case UC_X86_REG_FP0:
    case UC_X86_REG_FP1:
    case UC_X86_REG_FP2:
    case UC_X86_REG_FP3:
    case UC_X86_REG_FP4:
    case UC_X86_REG_FP5:
    case UC_X86_REG_FP6:
    case UC_X86_REG_FP7: {
        uint64_t mant = *(uint64_t *)value;
        uint16_t upper = *(uint16_t *)((char *)value + sizeof(uint64_t));
        env->fpregs[regid - UC_X86_REG_FP0].d = cpu_set_fp80(mant, upper);
    }
        return 0;"""

UNICORN_C_WRITE_FP_NEW = """    case UC_X86_REG_FP0:
    case UC_X86_REG_FP1:
    case UC_X86_REG_FP2:
    case UC_X86_REG_FP3:
    case UC_X86_REG_FP4:
    case UC_X86_REG_FP5:
    case UC_X86_REG_FP6:
    case UC_X86_REG_FP7: {
        uint64_t mant = *(uint64_t *)value;
        uint16_t upper = *(uint16_t *)((char *)value + sizeof(uint64_t));
        env->fpregs[regid - UC_X86_REG_FP0].f64 =
            cpu_fp80_to_f64(env, cpu_set_fp80(mant, upper));
    }
        return 0;"""

UNICORN_C_WRITE_ST_OLD = """    case UC_X86_REG_ST0:
    case UC_X86_REG_ST1:
    case UC_X86_REG_ST2:
    case UC_X86_REG_ST3:
    case UC_X86_REG_ST4:
    case UC_X86_REG_ST5:
    case UC_X86_REG_ST6:
    case UC_X86_REG_ST7: {
        // value must be big enough to keep 80 bits (10 bytes)
        memcpy(&FPST(regid - UC_X86_REG_ST0), value, 10);
        return 0;
    }"""

UNICORN_C_WRITE_ST_NEW = """    case UC_X86_REG_ST0:
    case UC_X86_REG_ST1:
    case UC_X86_REG_ST2:
    case UC_X86_REG_ST3:
    case UC_X86_REG_ST4:
    case UC_X86_REG_ST5:
    case UC_X86_REG_ST6:
    case UC_X86_REG_ST7: {
        // value must be big enough to keep 80 bits (10 bytes)
        floatx80 f80;
        memcpy(&f80.low, value, 8);
        memcpy(&f80.high, (const char *)value + 8, 2);
        FPST_F64(regid - UC_X86_REG_ST0) = cpu_fp80_to_f64(env, f80);
        return 0;
    }"""

# ---------------------------------------------------------------------------
# 5. target/i386/xsave_helper.c: convert f64 <-> floatx80
# ---------------------------------------------------------------------------
XSAVE_SAVE_OLD = """    memcpy(&xsave->legacy.fpregs, env->fpregs,
            sizeof env->fpregs);"""

XSAVE_SAVE_NEW = """    for (i = 0; i < 8; ++i) {
        xsave->legacy.fpregs[i].d = cpu_f64_to_fp80(env, env->fpregs[i].f64);
    }"""

XSAVE_RESTORE_OLD = """    memcpy(env->fpregs, &xsave->legacy.fpregs,
            sizeof env->fpregs);"""

XSAVE_RESTORE_NEW = """    for (i = 0; i < 8; ++i) {
        env->fpregs[i].f64 = cpu_fp80_to_f64(env, xsave->legacy.fpregs[i].d);
    }"""

# ---------------------------------------------------------------------------
# 6. target/i386/helper.h: TCG_CALL_NO_RWG + fused x87 helpers
# ---------------------------------------------------------------------------
HELPER_H_OLD = """/* x86 FPU */

DEF_HELPER_2(flds_FT0, void, env, i32)
DEF_HELPER_2(fldl_FT0, void, env, i64)
DEF_HELPER_2(fildl_FT0, void, env, s32)
DEF_HELPER_2(flds_ST0, void, env, i32)
DEF_HELPER_2(fldl_ST0, void, env, i64)
DEF_HELPER_2(fildl_ST0, void, env, s32)
DEF_HELPER_2(fildll_ST0, void, env, s64)
DEF_HELPER_1(fsts_ST0, i32, env)
DEF_HELPER_1(fstl_ST0, i64, env)
DEF_HELPER_1(fist_ST0, s32, env)
DEF_HELPER_1(fistl_ST0, s32, env)
DEF_HELPER_1(fistll_ST0, s64, env)
DEF_HELPER_1(fistt_ST0, s32, env)
DEF_HELPER_1(fisttl_ST0, s32, env)
DEF_HELPER_1(fisttll_ST0, s64, env)
DEF_HELPER_2(fldt_ST0, void, env, tl)
DEF_HELPER_2(fstt_ST0, void, env, tl)
DEF_HELPER_1(fpush, void, env)
DEF_HELPER_1(fpop, void, env)
DEF_HELPER_1(fdecstp, void, env)
DEF_HELPER_1(fincstp, void, env)
DEF_HELPER_2(ffree_STN, void, env, int)
DEF_HELPER_1(fmov_ST0_FT0, void, env)
DEF_HELPER_2(fmov_FT0_STN, void, env, int)
DEF_HELPER_2(fmov_ST0_STN, void, env, int)
DEF_HELPER_2(fmov_STN_ST0, void, env, int)
DEF_HELPER_2(fxchg_ST0_STN, void, env, int)
DEF_HELPER_1(fcom_ST0_FT0, void, env)
DEF_HELPER_1(fucom_ST0_FT0, void, env)
DEF_HELPER_1(fcomi_ST0_FT0, void, env)
DEF_HELPER_1(fucomi_ST0_FT0, void, env)
DEF_HELPER_1(fadd_ST0_FT0, void, env)
DEF_HELPER_1(fmul_ST0_FT0, void, env)
DEF_HELPER_1(fsub_ST0_FT0, void, env)
DEF_HELPER_1(fsubr_ST0_FT0, void, env)
DEF_HELPER_1(fdiv_ST0_FT0, void, env)
DEF_HELPER_1(fdivr_ST0_FT0, void, env)
DEF_HELPER_2(fadd_STN_ST0, void, env, int)
DEF_HELPER_2(fmul_STN_ST0, void, env, int)
DEF_HELPER_2(fsub_STN_ST0, void, env, int)
DEF_HELPER_2(fsubr_STN_ST0, void, env, int)
DEF_HELPER_2(fdiv_STN_ST0, void, env, int)
DEF_HELPER_2(fdivr_STN_ST0, void, env, int)
DEF_HELPER_1(fchs_ST0, void, env)
DEF_HELPER_1(fabs_ST0, void, env)
DEF_HELPER_1(fxam_ST0, void, env)
DEF_HELPER_1(fld1_ST0, void, env)
DEF_HELPER_1(fldl2t_ST0, void, env)
DEF_HELPER_1(fldl2e_ST0, void, env)
DEF_HELPER_1(fldpi_ST0, void, env)
DEF_HELPER_1(fldlg2_ST0, void, env)
DEF_HELPER_1(fldln2_ST0, void, env)
DEF_HELPER_1(fldz_ST0, void, env)
DEF_HELPER_1(fldz_FT0, void, env)
DEF_HELPER_1(fnstsw, i32, env)
DEF_HELPER_1(fnstcw, i32, env)
DEF_HELPER_2(fldcw, void, env, i32)
DEF_HELPER_1(fclex, void, env)
DEF_HELPER_1(fwait, void, env)
DEF_HELPER_1(fninit, void, env)
DEF_HELPER_2(fbld_ST0, void, env, tl)
DEF_HELPER_2(fbst_ST0, void, env, tl)
DEF_HELPER_1(f2xm1, void, env)
DEF_HELPER_1(fyl2x, void, env)
DEF_HELPER_1(fptan, void, env)
DEF_HELPER_1(fpatan, void, env)
DEF_HELPER_1(fxtract, void, env)
DEF_HELPER_1(fprem1, void, env)
DEF_HELPER_1(fprem, void, env)
DEF_HELPER_1(fyl2xp1, void, env)
DEF_HELPER_1(fsqrt, void, env)
DEF_HELPER_1(fsincos, void, env)
DEF_HELPER_1(frndint, void, env)
DEF_HELPER_1(fscale, void, env)
DEF_HELPER_1(fsin, void, env)
DEF_HELPER_1(fcos, void, env)"""

HELPER_H_NEW = """/* x86 FPU (FP64 + TCG_CALL_NO_RWG + fused helpers) */

DEF_HELPER_FLAGS_2(flds_FT0, TCG_CALL_NO_RWG, void, env, i32)
DEF_HELPER_FLAGS_2(fldl_FT0, TCG_CALL_NO_RWG, void, env, i64)
DEF_HELPER_FLAGS_2(fildl_FT0, TCG_CALL_NO_RWG, void, env, s32)
DEF_HELPER_FLAGS_2(flds_ST0, TCG_CALL_NO_RWG, void, env, i32)
DEF_HELPER_FLAGS_2(fldl_ST0, TCG_CALL_NO_RWG, void, env, i64)
DEF_HELPER_FLAGS_2(fildl_ST0, TCG_CALL_NO_RWG, void, env, s32)
DEF_HELPER_FLAGS_2(fildll_ST0, TCG_CALL_NO_RWG, void, env, s64)
DEF_HELPER_FLAGS_1(fsts_ST0, TCG_CALL_NO_RWG, i32, env)
DEF_HELPER_FLAGS_1(fstl_ST0, TCG_CALL_NO_RWG, i64, env)
DEF_HELPER_FLAGS_1(fist_ST0, TCG_CALL_NO_RWG, s32, env)
DEF_HELPER_FLAGS_1(fistl_ST0, TCG_CALL_NO_RWG, s32, env)
DEF_HELPER_FLAGS_1(fistll_ST0, TCG_CALL_NO_RWG, s64, env)
DEF_HELPER_FLAGS_1(fistt_ST0, TCG_CALL_NO_RWG, s32, env)
DEF_HELPER_FLAGS_1(fisttl_ST0, TCG_CALL_NO_RWG, s32, env)
DEF_HELPER_FLAGS_1(fisttll_ST0, TCG_CALL_NO_RWG, s64, env)
DEF_HELPER_2(fldt_ST0, void, env, tl)
DEF_HELPER_2(fstt_ST0, void, env, tl)
DEF_HELPER_FLAGS_1(fpush, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fpop, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fdecstp, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fincstp, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_2(ffree_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_1(fmov_ST0_FT0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_2(fmov_FT0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fmov_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fmov_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fxchg_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_1(fcom_ST0_FT0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fucom_ST0_FT0, TCG_CALL_NO_RWG, void, env)
/* fcomi/fucomi touch EFLAGS/CC_OP/CC_SRC: MUST NOT use TCG_CALL_NO_RWG */
DEF_HELPER_1(fcomi_ST0_FT0, void, env)
DEF_HELPER_1(fucomi_ST0_FT0, void, env)
DEF_HELPER_2(fcomi_ST0_STN, void, env, int)
DEF_HELPER_2(fucomi_ST0_STN, void, env, int)
DEF_HELPER_2(fcomip_ST0_STN, void, env, int)
DEF_HELPER_2(fucomip_ST0_STN, void, env, int)
DEF_HELPER_FLAGS_1(fadd_ST0_FT0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fmul_ST0_FT0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fsub_ST0_FT0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fsubr_ST0_FT0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fdiv_ST0_FT0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fdivr_ST0_FT0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_2(fadd_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fmul_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fsub_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fsubr_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fdiv_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fdivr_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
/* Fused reg-reg and pop arithmetic/compare helpers */
DEF_HELPER_FLAGS_2(fadd_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fmul_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fsub_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fsubr_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fdiv_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fdivr_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(faddp_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fmulp_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fsubp_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fsubrp_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fdivp_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fdivrp_STN_ST0, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fcom_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fcomp_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_1(fcompp, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_2(fucom_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_2(fucomp_ST0_STN, TCG_CALL_NO_RWG, void, env, int)
DEF_HELPER_FLAGS_1(fucompp, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(ftst_ST0, TCG_CALL_NO_RWG, void, env)
/* Fused memory-operand arithmetic/compare helpers */
DEF_HELPER_FLAGS_2(fadds_ST0, TCG_CALL_NO_RWG, void, env, i32)
DEF_HELPER_FLAGS_2(fmuls_ST0, TCG_CALL_NO_RWG, void, env, i32)
DEF_HELPER_FLAGS_2(fcoms_ST0, TCG_CALL_NO_RWG, void, env, i32)
DEF_HELPER_FLAGS_2(fcomps_ST0, TCG_CALL_NO_RWG, void, env, i32)
DEF_HELPER_FLAGS_2(fsubs_ST0, TCG_CALL_NO_RWG, void, env, i32)
DEF_HELPER_FLAGS_2(fsubrs_ST0, TCG_CALL_NO_RWG, void, env, i32)
DEF_HELPER_FLAGS_2(fdivs_ST0, TCG_CALL_NO_RWG, void, env, i32)
DEF_HELPER_FLAGS_2(fdivrs_ST0, TCG_CALL_NO_RWG, void, env, i32)
DEF_HELPER_FLAGS_2(faddl_ST0, TCG_CALL_NO_RWG, void, env, i64)
DEF_HELPER_FLAGS_2(fmull_ST0, TCG_CALL_NO_RWG, void, env, i64)
DEF_HELPER_FLAGS_2(fcoml_ST0, TCG_CALL_NO_RWG, void, env, i64)
DEF_HELPER_FLAGS_2(fcompl_ST0, TCG_CALL_NO_RWG, void, env, i64)
DEF_HELPER_FLAGS_2(fsubl_ST0, TCG_CALL_NO_RWG, void, env, i64)
DEF_HELPER_FLAGS_2(fsubrl_ST0, TCG_CALL_NO_RWG, void, env, i64)
DEF_HELPER_FLAGS_2(fdivl_ST0, TCG_CALL_NO_RWG, void, env, i64)
DEF_HELPER_FLAGS_2(fdivrl_ST0, TCG_CALL_NO_RWG, void, env, i64)
DEF_HELPER_FLAGS_3(fiop_ST0, TCG_CALL_NO_RWG, void, env, s32, int)
DEF_HELPER_FLAGS_1(fchs_ST0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fabs_ST0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fxam_ST0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fld1_ST0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fldl2t_ST0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fldl2e_ST0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fldpi_ST0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fldlg2_ST0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fldln2_ST0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fldz_ST0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fldz_FT0, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fnstsw, TCG_CALL_NO_RWG, i32, env)
DEF_HELPER_FLAGS_1(fnstcw, TCG_CALL_NO_RWG, i32, env)
DEF_HELPER_FLAGS_2(fldcw, TCG_CALL_NO_RWG, void, env, i32)
DEF_HELPER_FLAGS_1(fclex, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_1(fwait, void, env)
DEF_HELPER_FLAGS_1(fninit, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_2(fbld_ST0, void, env, tl)
DEF_HELPER_2(fbst_ST0, void, env, tl)
DEF_HELPER_FLAGS_1(f2xm1, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fyl2x, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fptan, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fpatan, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fxtract, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fprem1, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fprem, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fyl2xp1, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fsqrt, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fsincos, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(frndint, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fscale, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fsin, TCG_CALL_NO_RWG, void, env)
DEF_HELPER_FLAGS_1(fcos, TCG_CALL_NO_RWG, void, env)"""

# ---------------------------------------------------------------------------
# 7. target/i386/fpu_helper.c: hardware FP64 x87 helpers
# ---------------------------------------------------------------------------
FPU_HELPER_START_MARKER = "/* x87 FPU helpers */"
FPU_HELPER_END_MARKER = "static void do_xsave_mxcsr(CPUX86State *env, target_ulong ptr, uintptr_t ra)"

FPU_HELPER_REPLACEMENT = """/* x87 FPU helpers (hardware IEEE-754 FP64 accelerated) */

static inline double floatx80_to_double(CPUX86State *env, floatx80 a)
{
    union {
        float64 f64;
        double d;
    } u;

    u.f64 = floatx80_to_float64(a, &env->fp_status);
    return u.d;
}

static inline floatx80 double_to_floatx80(CPUX86State *env, double a)
{
    union {
        float64 f64;
        double d;
    } u;

    u.d = a;
    return float64_to_floatx80(u.f64, &env->fp_status);
}

double cpu_fp80_to_f64(CPUX86State *env, floatx80 a)
{
    return floatx80_to_double(env, a);
}

floatx80 cpu_f64_to_fp80(CPUX86State *env, double a)
{
    return double_to_floatx80(env, a);
}

static void fpu_set_exception(CPUX86State *env, int mask)
{
    env->fpus |= mask;
    if (env->fpus & (~env->fpuc & FPUC_EM)) {
        env->fpus |= FPUS_SE | FPUS_B;
    }
}

static inline double helper_fdiv_f64(CPUX86State *env, double a, double b)
{
    if (b == 0.0) {
        fpu_set_exception(env, FPUS_ZE);
    }
    return a / b;
}

static inline double f64_round_with_fpuc(CPUX86State *env, double x)
{
    switch (env->fpuc & FPU_RC_MASK) {
    case FPU_RC_NEAR:
        return rint(x);
    case FPU_RC_DOWN:
        return floor(x);
    case FPU_RC_UP:
        return ceil(x);
    case FPU_RC_CHOP:
        return trunc(x);
    default:
        return rint(x);
    }
}

static inline int32_t f64_to_i16_rounded(double r)
{
    if (!(r >= -32768.0 && r <= 32767.0)) {
        return -32768;
    }
    return (int32_t)(int16_t)r;
}

static inline int32_t f64_to_i32_rounded(double r)
{
    if (!(r >= -2147483648.0 && r <= 2147483647.0)) {
        return (int32_t)0x80000000U;
    }
    return (int32_t)r;
}

static inline int64_t f64_to_i64_rounded(double r)
{
    if (!(r >= -9223372036854775808.0 && r < 9223372036854775808.0)) {
        return (int64_t)0x8000000000000000ULL;
    }
    return (int64_t)r;
}

static inline int f64_compare(double a, double b)
{
    if (a < b) {
        return -1;
    }
    if (a > b) {
        return 1;
    }
    if (a == b) {
        return 0;
    }
    return 2; /* unordered (NaN) */
}

static inline double u32_bits_to_f64(uint32_t val)
{
    union {
        float f;
        uint32_t i;
    } u;
    u.i = val;
    return (double)u.f;
}

static inline double u64_bits_to_f64(uint64_t val)
{
    union {
        double d;
        uint64_t i;
    } u;
    u.i = val;
    return u.d;
}

static void fpu_raise_exception(CPUX86State *env, uintptr_t retaddr)
{
    if (env->cr[0] & CR0_NE_MASK) {
        raise_exception_ra(env, EXCP10_COPR, retaddr);
    }
}

void helper_flds_FT0(CPUX86State *env, uint32_t val)
{
    FT0 = u32_bits_to_f64(val);
}

void helper_fldl_FT0(CPUX86State *env, uint64_t val)
{
    FT0 = u64_bits_to_f64(val);
}

void helper_fildl_FT0(CPUX86State *env, int32_t val)
{
    FT0 = (double)val;
}

void helper_flds_ST0(CPUX86State *env, uint32_t val)
{
    int new_fpstt = (env->fpstt - 1) & 7;
    env->fpregs[new_fpstt].f64 = u32_bits_to_f64(val);
    env->fpstt = new_fpstt;
    env->fptags[new_fpstt] = 0;
}

void helper_fldl_ST0(CPUX86State *env, uint64_t val)
{
    int new_fpstt = (env->fpstt - 1) & 7;
    env->fpregs[new_fpstt].f64 = u64_bits_to_f64(val);
    env->fpstt = new_fpstt;
    env->fptags[new_fpstt] = 0;
}

void helper_fildl_ST0(CPUX86State *env, int32_t val)
{
    int new_fpstt = (env->fpstt - 1) & 7;
    env->fpregs[new_fpstt].f64 = (double)val;
    env->fpstt = new_fpstt;
    env->fptags[new_fpstt] = 0;
}

void helper_fildll_ST0(CPUX86State *env, int64_t val)
{
    int new_fpstt = (env->fpstt - 1) & 7;
    env->fpregs[new_fpstt].f64 = (double)val;
    env->fpstt = new_fpstt;
    env->fptags[new_fpstt] = 0;
}

uint32_t helper_fsts_ST0(CPUX86State *env)
{
    union {
        float f;
        uint32_t i;
    } u;
    u.f = (float)ST0;
    return u.i;
}

uint64_t helper_fstl_ST0(CPUX86State *env)
{
    union {
        double d;
        uint64_t i;
    } u;
    u.d = ST0;
    return u.i;
}

int32_t helper_fist_ST0(CPUX86State *env)
{
    return f64_to_i16_rounded(f64_round_with_fpuc(env, ST0));
}

int32_t helper_fistl_ST0(CPUX86State *env)
{
    return f64_to_i32_rounded(f64_round_with_fpuc(env, ST0));
}

int64_t helper_fistll_ST0(CPUX86State *env)
{
    return f64_to_i64_rounded(f64_round_with_fpuc(env, ST0));
}

int32_t helper_fistt_ST0(CPUX86State *env)
{
    return f64_to_i16_rounded(trunc(ST0));
}

int32_t helper_fisttl_ST0(CPUX86State *env)
{
    return f64_to_i32_rounded(trunc(ST0));
}

int64_t helper_fisttll_ST0(CPUX86State *env)
{
    return f64_to_i64_rounded(trunc(ST0));
}

void helper_fldt_ST0(CPUX86State *env, target_ulong ptr)
{
    floatx80 f80 = helper_fldt(env, ptr, GETPC());
    int new_fpstt = (env->fpstt - 1) & 7;
    env->fpregs[new_fpstt].f64 = floatx80_to_double(env, f80);
    env->fpstt = new_fpstt;
    env->fptags[new_fpstt] = 0;
}

void helper_fstt_ST0(CPUX86State *env, target_ulong ptr)
{
    helper_fstt(env, double_to_floatx80(env, ST0), ptr, GETPC());
}

void helper_fpush(CPUX86State *env)
{
    fpush(env);
}

void helper_fpop(CPUX86State *env)
{
    fpop(env);
}

void helper_fdecstp(CPUX86State *env)
{
    env->fpstt = (env->fpstt - 1) & 7;
    env->fpus &= ~0x4700;
}

void helper_fincstp(CPUX86State *env)
{
    env->fpstt = (env->fpstt + 1) & 7;
    env->fpus &= ~0x4700;
}

/* FPU move */

void helper_ffree_STN(CPUX86State *env, int st_index)
{
    env->fptags[(env->fpstt + st_index) & 7] = 1;
}

void helper_fmov_ST0_FT0(CPUX86State *env)
{
    ST0 = FT0;
}

void helper_fmov_FT0_STN(CPUX86State *env, int st_index)
{
    FT0 = ST(st_index);
}

void helper_fmov_ST0_STN(CPUX86State *env, int st_index)
{
    ST0 = ST(st_index);
}

void helper_fmov_STN_ST0(CPUX86State *env, int st_index)
{
    ST(st_index) = ST0;
}

void helper_fxchg_ST0_STN(CPUX86State *env, int st_index)
{
    double tmp = ST(st_index);
    ST(st_index) = ST0;
    ST0 = tmp;
}

/* FPU operations */

static const int fcom_ccval[4] = {0x0100, 0x4000, 0x0000, 0x4500};

void helper_fcom_ST0_FT0(CPUX86State *env)
{
    int ret = f64_compare(ST0, FT0);
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
}

void helper_fucom_ST0_FT0(CPUX86State *env)
{
    int ret = f64_compare(ST0, FT0);
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
}

static const int fcomi_ccval[4] = {CC_C, CC_Z, 0, CC_Z | CC_P | CC_C};

void helper_fcomi_ST0_FT0(CPUX86State *env)
{
    int ret = f64_compare(ST0, FT0);
    int eflags = cpu_cc_compute_all(env, CC_OP);
    eflags = (eflags & ~(CC_Z | CC_P | CC_C)) | fcomi_ccval[ret + 1];
    CC_SRC = eflags;
}

void helper_fucomi_ST0_FT0(CPUX86State *env)
{
    int ret = f64_compare(ST0, FT0);
    int eflags = cpu_cc_compute_all(env, CC_OP);
    eflags = (eflags & ~(CC_Z | CC_P | CC_C)) | fcomi_ccval[ret + 1];
    CC_SRC = eflags;
}

void helper_fcomi_ST0_STN(CPUX86State *env, int st_index)
{
    int ret = f64_compare(ST0, ST(st_index));
    int eflags = cpu_cc_compute_all(env, CC_OP);
    eflags = (eflags & ~(CC_Z | CC_P | CC_C)) | fcomi_ccval[ret + 1];
    CC_SRC = eflags;
}

void helper_fucomi_ST0_STN(CPUX86State *env, int st_index)
{
    int ret = f64_compare(ST0, ST(st_index));
    int eflags = cpu_cc_compute_all(env, CC_OP);
    eflags = (eflags & ~(CC_Z | CC_P | CC_C)) | fcomi_ccval[ret + 1];
    CC_SRC = eflags;
}

void helper_fcomip_ST0_STN(CPUX86State *env, int st_index)
{
    int ret = f64_compare(ST0, ST(st_index));
    int eflags = cpu_cc_compute_all(env, CC_OP);
    eflags = (eflags & ~(CC_Z | CC_P | CC_C)) | fcomi_ccval[ret + 1];
    CC_SRC = eflags;
    fpop(env);
}

void helper_fucomip_ST0_STN(CPUX86State *env, int st_index)
{
    int ret = f64_compare(ST0, ST(st_index));
    int eflags = cpu_cc_compute_all(env, CC_OP);
    eflags = (eflags & ~(CC_Z | CC_P | CC_C)) | fcomi_ccval[ret + 1];
    CC_SRC = eflags;
    fpop(env);
}

void helper_fadd_ST0_FT0(CPUX86State *env)
{
    ST0 += FT0;
}

void helper_fmul_ST0_FT0(CPUX86State *env)
{
    ST0 *= FT0;
}

void helper_fsub_ST0_FT0(CPUX86State *env)
{
    ST0 -= FT0;
}

void helper_fsubr_ST0_FT0(CPUX86State *env)
{
    ST0 = FT0 - ST0;
}

void helper_fdiv_ST0_FT0(CPUX86State *env)
{
    ST0 = helper_fdiv_f64(env, ST0, FT0);
}

void helper_fdivr_ST0_FT0(CPUX86State *env)
{
    ST0 = helper_fdiv_f64(env, FT0, ST0);
}

/* fp operations between STN and ST0 */

void helper_fadd_STN_ST0(CPUX86State *env, int st_index)
{
    ST(st_index) += ST0;
}

void helper_fmul_STN_ST0(CPUX86State *env, int st_index)
{
    ST(st_index) *= ST0;
}

void helper_fsub_STN_ST0(CPUX86State *env, int st_index)
{
    ST(st_index) -= ST0;
}

void helper_fsubr_STN_ST0(CPUX86State *env, int st_index)
{
    ST(st_index) = ST0 - ST(st_index);
}

void helper_fdiv_STN_ST0(CPUX86State *env, int st_index)
{
    double *p = &ST(st_index);
    *p = helper_fdiv_f64(env, *p, ST0);
}

void helper_fdivr_STN_ST0(CPUX86State *env, int st_index)
{
    double *p = &ST(st_index);
    *p = helper_fdiv_f64(env, ST0, *p);
}

/* Fused reg-reg & pop ops */

void helper_fadd_ST0_STN(CPUX86State *env, int st_index)
{
    ST0 += ST(st_index);
}

void helper_fmul_ST0_STN(CPUX86State *env, int st_index)
{
    ST0 *= ST(st_index);
}

void helper_fsub_ST0_STN(CPUX86State *env, int st_index)
{
    ST0 -= ST(st_index);
}

void helper_fsubr_ST0_STN(CPUX86State *env, int st_index)
{
    ST0 = ST(st_index) - ST0;
}

void helper_fdiv_ST0_STN(CPUX86State *env, int st_index)
{
    ST0 = helper_fdiv_f64(env, ST0, ST(st_index));
}

void helper_fdivr_ST0_STN(CPUX86State *env, int st_index)
{
    ST0 = helper_fdiv_f64(env, ST(st_index), ST0);
}

void helper_faddp_STN_ST0(CPUX86State *env, int st_index)
{
    ST(st_index) += ST0;
    fpop(env);
}

void helper_fmulp_STN_ST0(CPUX86State *env, int st_index)
{
    ST(st_index) *= ST0;
    fpop(env);
}

void helper_fsubp_STN_ST0(CPUX86State *env, int st_index)
{
    ST(st_index) -= ST0;
    fpop(env);
}

void helper_fsubrp_STN_ST0(CPUX86State *env, int st_index)
{
    ST(st_index) = ST0 - ST(st_index);
    fpop(env);
}

void helper_fdivp_STN_ST0(CPUX86State *env, int st_index)
{
    double *p = &ST(st_index);
    *p = helper_fdiv_f64(env, *p, ST0);
    fpop(env);
}

void helper_fdivrp_STN_ST0(CPUX86State *env, int st_index)
{
    double *p = &ST(st_index);
    *p = helper_fdiv_f64(env, ST0, *p);
    fpop(env);
}

void helper_fcom_ST0_STN(CPUX86State *env, int st_index)
{
    int ret = f64_compare(ST0, ST(st_index));
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
}

void helper_fcomp_ST0_STN(CPUX86State *env, int st_index)
{
    int ret = f64_compare(ST0, ST(st_index));
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
    fpop(env);
}

void helper_fcompp(CPUX86State *env)
{
    int ret = f64_compare(ST0, ST1);
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
    fpop(env);
    fpop(env);
}

void helper_fucom_ST0_STN(CPUX86State *env, int st_index)
{
    int ret = f64_compare(ST0, ST(st_index));
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
}

void helper_fucomp_ST0_STN(CPUX86State *env, int st_index)
{
    int ret = f64_compare(ST0, ST(st_index));
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
    fpop(env);
}

void helper_fucompp(CPUX86State *env)
{
    int ret = f64_compare(ST0, ST1);
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
    fpop(env);
    fpop(env);
}

void helper_ftst_ST0(CPUX86State *env)
{
    int ret = f64_compare(ST0, 0.0);
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
}

/* Fused memory-operand ops */

void helper_fadds_ST0(CPUX86State *env, uint32_t val)
{
    ST0 += u32_bits_to_f64(val);
}

void helper_fmuls_ST0(CPUX86State *env, uint32_t val)
{
    ST0 *= u32_bits_to_f64(val);
}

void helper_fcoms_ST0(CPUX86State *env, uint32_t val)
{
    int ret = f64_compare(ST0, u32_bits_to_f64(val));
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
}

void helper_fcomps_ST0(CPUX86State *env, uint32_t val)
{
    int ret = f64_compare(ST0, u32_bits_to_f64(val));
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
    fpop(env);
}

void helper_fsubs_ST0(CPUX86State *env, uint32_t val)
{
    ST0 -= u32_bits_to_f64(val);
}

void helper_fsubrs_ST0(CPUX86State *env, uint32_t val)
{
    ST0 = u32_bits_to_f64(val) - ST0;
}

void helper_fdivs_ST0(CPUX86State *env, uint32_t val)
{
    ST0 = helper_fdiv_f64(env, ST0, u32_bits_to_f64(val));
}

void helper_fdivrs_ST0(CPUX86State *env, uint32_t val)
{
    ST0 = helper_fdiv_f64(env, u32_bits_to_f64(val), ST0);
}

void helper_faddl_ST0(CPUX86State *env, uint64_t val)
{
    ST0 += u64_bits_to_f64(val);
}

void helper_fmull_ST0(CPUX86State *env, uint64_t val)
{
    ST0 *= u64_bits_to_f64(val);
}

void helper_fcoml_ST0(CPUX86State *env, uint64_t val)
{
    int ret = f64_compare(ST0, u64_bits_to_f64(val));
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
}

void helper_fcompl_ST0(CPUX86State *env, uint64_t val)
{
    int ret = f64_compare(ST0, u64_bits_to_f64(val));
    env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
    fpop(env);
}

void helper_fsubl_ST0(CPUX86State *env, uint64_t val)
{
    ST0 -= u64_bits_to_f64(val);
}

void helper_fsubrl_ST0(CPUX86State *env, uint64_t val)
{
    ST0 = u64_bits_to_f64(val) - ST0;
}

void helper_fdivl_ST0(CPUX86State *env, uint64_t val)
{
    ST0 = helper_fdiv_f64(env, ST0, u64_bits_to_f64(val));
}

void helper_fdivrl_ST0(CPUX86State *env, uint64_t val)
{
    ST0 = helper_fdiv_f64(env, u64_bits_to_f64(val), ST0);
}

void helper_fiop_ST0(CPUX86State *env, int32_t val, int op1)
{
    double rhs = (double)val;
    switch (op1) {
    case 0:
        ST0 += rhs;
        break;
    case 1:
        ST0 *= rhs;
        break;
    case 2: {
        int ret = f64_compare(ST0, rhs);
        env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
        break;
    }
    case 3: {
        int ret = f64_compare(ST0, rhs);
        env->fpus = (env->fpus & ~0x4500) | fcom_ccval[ret + 1];
        fpop(env);
        break;
    }
    case 4:
        ST0 -= rhs;
        break;
    case 5:
        ST0 = rhs - ST0;
        break;
    case 6:
        ST0 = helper_fdiv_f64(env, ST0, rhs);
        break;
    case 7:
        ST0 = helper_fdiv_f64(env, rhs, ST0);
        break;
    }
}

/* misc FPU operations */
void helper_fchs_ST0(CPUX86State *env)
{
    ST0 = -ST0;
}

void helper_fabs_ST0(CPUX86State *env)
{
    ST0 = fabs(ST0);
}

void helper_fld1_ST0(CPUX86State *env)
{
    ST0 = 1.0;
}

void helper_fldl2t_ST0(CPUX86State *env)
{
    ST0 = 3.321928094887362347870319429489390176;
}

void helper_fldl2e_ST0(CPUX86State *env)
{
    ST0 = 1.442695040888963407359924681001892137;
}

void helper_fldpi_ST0(CPUX86State *env)
{
    ST0 = 3.141592653589793238462643383279502884;
}

void helper_fldlg2_ST0(CPUX86State *env)
{
    ST0 = 0.301029995663981195213738894724493027;
}

void helper_fldln2_ST0(CPUX86State *env)
{
    ST0 = 0.693147180559945309417232121458176568;
}

void helper_fldz_ST0(CPUX86State *env)
{
    ST0 = 0.0;
}

void helper_fldz_FT0(CPUX86State *env)
{
    FT0 = 0.0;
}

uint32_t helper_fnstsw(CPUX86State *env)
{
    return (env->fpus & ~0x3800) | (env->fpstt & 0x7) << 11;
}

uint32_t helper_fnstcw(CPUX86State *env)
{
    return env->fpuc;
}

void update_fp_status(CPUX86State *env)
{
    int rnd_type;

    /* set rounding mode */
    switch (env->fpuc & FPU_RC_MASK) {
    default:
    case FPU_RC_NEAR:
        rnd_type = float_round_nearest_even;
        break;
    case FPU_RC_DOWN:
        rnd_type = float_round_down;
        break;
    case FPU_RC_UP:
        rnd_type = float_round_up;
        break;
    case FPU_RC_CHOP:
        rnd_type = float_round_to_zero;
        break;
    }
    set_float_rounding_mode(rnd_type, &env->fp_status);
    switch ((env->fpuc >> 8) & 3) {
    case 0:
        rnd_type = 32;
        break;
    case 2:
        rnd_type = 64;
        break;
    case 3:
    default:
        rnd_type = 80;
        break;
    }
    set_floatx80_rounding_precision(rnd_type, &env->fp_status);
}

void helper_fldcw(CPUX86State *env, uint32_t val)
{
    if (env->fpuc != (uint16_t)val) {
        cpu_set_fpuc(env, (uint16_t)val);
    }
}

void helper_fclex(CPUX86State *env)
{
    env->fpus &= 0x7f00;
}

void helper_fwait(CPUX86State *env)
{
    if (env->fpus & FPUS_SE) {
        fpu_raise_exception(env, GETPC());
    }
}

static void do_fninit(CPUX86State *env)
{
    env->fpus = 0;
    env->fpstt = 0;
    env->fpcs = 0;
    env->fpds = 0;
    env->fpip = 0;
    env->fpdp = 0;
    cpu_set_fpuc(env, 0x37f);
    env->fptags[0] = 1;
    env->fptags[1] = 1;
    env->fptags[2] = 1;
    env->fptags[3] = 1;
    env->fptags[4] = 1;
    env->fptags[5] = 1;
    env->fptags[6] = 1;
    env->fptags[7] = 1;
}

void helper_fninit(CPUX86State *env)
{
    do_fninit(env);
}

/* BCD ops */

void helper_fbld_ST0(CPUX86State *env, target_ulong ptr)
{
    double tmp;
    uint64_t val = 0;
    unsigned int v;
    int i;

    for (i = 8; i >= 0; i--) {
        v = cpu_ldub_data_ra(env, ptr + i, GETPC());
        val = (val * 100) + ((v >> 4) * 10) + (v & 0xf);
    }
    tmp = (double)val;
    if (cpu_ldub_data_ra(env, ptr + 9, GETPC()) & 0x80) {
        tmp = -tmp;
    }
    fpush(env);
    ST0 = tmp;
}

void helper_fbst_ST0(CPUX86State *env, target_ulong ptr)
{
    int v;
    target_ulong mem_ref, mem_end;
    int64_t val;

    val = f64_to_i64_rounded(f64_round_with_fpuc(env, ST0));
    mem_ref = ptr;
    mem_end = mem_ref + 9;
    if (val < 0) {
        cpu_stb_data_ra(env, mem_end, 0x80, GETPC());
        if (val != (int64_t)0x8000000000000000LL) {
            val = -val;
        }
    } else {
        cpu_stb_data_ra(env, mem_end, 0x00, GETPC());
    }
    while (mem_ref < mem_end) {
        if (val == 0) {
            break;
        }
        v = (int)(val % 100);
        val = val / 100;
        v = (int)((unsigned int)(v / 10) << 4) | (v % 10);
        cpu_stb_data_ra(env, mem_ref++, v, GETPC());
    }
    while (mem_ref < mem_end) {
        cpu_stb_data_ra(env, mem_ref++, 0, GETPC());
    }
}

void helper_f2xm1(CPUX86State *env)
{
    ST0 = exp2(ST0) - 1.0;
}

void helper_fyl2x(CPUX86State *env)
{
    double fptemp = ST0;

    if (fptemp > 0.0) {
        ST1 = log2(fptemp) * ST1;
        fpop(env);
    } else {
        env->fpus &= ~0x4700;
        env->fpus |= 0x400;
    }
}

void helper_fptan(CPUX86State *env)
{
    double fptemp = ST0;

    if ((fptemp > MAXTAN) || (fptemp < -MAXTAN)) {
        env->fpus |= 0x400;
    } else {
        ST0 = tan(fptemp);
        fpush(env);
        ST0 = 1.0;
        env->fpus &= ~0x400; /* C2 <-- 0 */
    }
}

void helper_fpatan(CPUX86State *env)
{
    ST1 = atan2(ST1, ST0);
    fpop(env);
}

void helper_fxtract(CPUX86State *env)
{
    double orig = ST0;

    if (orig == 0.0) {
        fpu_set_exception(env, FPUS_ZE);
        ST0 = -INFINITY;
        fpush(env);
        ST0 = orig;
    } else if (isinf(orig)) {
        ST0 = INFINITY;
        fpush(env);
        ST0 = orig;
    } else if (isnan(orig)) {
        ST0 = orig;
        fpush(env);
        ST0 = orig;
    } else {
        int exp = 0;
        double m = frexp(orig, &exp);
        ST0 = (double)(exp - 1);
        fpush(env);
        ST0 = m * 2.0;
    }
}

void helper_fprem1(CPUX86State *env)
{
    double st0 = ST0;
    double st1 = ST1;
    double dblq, fpsrcop, fptemp;
    int exp0 = 0, exp1 = 0, expdif;
    signed long long int q;

    if (isinf(st0) || isnan(st0) || isnan(st1) || (st1 == 0.0)) {
        ST0 = NAN;
        env->fpus &= ~0x4700;
        return;
    }
    if (st0 == 0.0) {
        env->fpus &= ~0x4700;
        return;
    }

    frexp(st0, &exp0);
    frexp(st1, &exp1);
    expdif = exp0 - exp1;

    if (expdif < 0) {
        env->fpus &= ~0x4700;
        return;
    }

    fpsrcop = st0;
    fptemp = st1;
    if (expdif < 53) {
        dblq = rint(fpsrcop / fptemp);
        st0 = fpsrcop - fptemp * dblq;

        if (dblq < 0.0) {
            q = (signed long long int)(-dblq);
        } else {
            q = (signed long long int)dblq;
        }

        env->fpus &= ~0x4700;
        env->fpus |= (q & 0x4) << (8 - 2);
        env->fpus |= (q & 0x2) << (14 - 1);
        env->fpus |= (q & 0x1) << (9 - 0);
    } else {
        env->fpus |= 0x400;  /* C2 <-- 1 */
        fptemp = ldexp(1.0, expdif - 50);
        fpsrcop = (st0 / st1) / fptemp;
        fpsrcop = trunc(fpsrcop);
        st0 -= (st1 * fpsrcop * fptemp);
    }
    ST0 = st0;
}

void helper_fprem(CPUX86State *env)
{
    double st0 = ST0;
    double st1 = ST1;
    double dblq, fpsrcop, fptemp;
    int exp0 = 0, exp1 = 0, expdif;
    signed long long int q;

    if (isinf(st0) || isnan(st0) || isnan(st1) || (st1 == 0.0)) {
        ST0 = NAN;
        env->fpus &= ~0x4700;
        return;
    }
    if (st0 == 0.0) {
        env->fpus &= ~0x4700;
        return;
    }

    frexp(st0, &exp0);
    frexp(st1, &exp1);
    expdif = exp0 - exp1;

    if (expdif < 0) {
        env->fpus &= ~0x4700;
        return;
    }

    fpsrcop = st0;
    fptemp = st1;
    if (expdif < 53) {
        dblq = trunc(fpsrcop / fptemp);
        st0 = fpsrcop - fptemp * dblq;

        if (dblq < 0.0) {
            q = (signed long long int)(-dblq);
        } else {
            q = (signed long long int)dblq;
        }

        env->fpus &= ~0x4700;
        env->fpus |= (q & 0x4) << (8 - 2);
        env->fpus |= (q & 0x2) << (14 - 1);
        env->fpus |= (q & 0x1) << (9 - 0);
    } else {
        int N = 32 + (expdif % 32);

        env->fpus |= 0x400;  /* C2 <-- 1 */
        fptemp = ldexp(1.0, expdif - N);
        fpsrcop = (st0 / st1) / fptemp;
        fpsrcop = trunc(fpsrcop);
        st0 -= (st1 * fpsrcop * fptemp);
    }
    ST0 = st0;
}

void helper_fyl2xp1(CPUX86State *env)
{
    double fptemp = ST0;

    if ((fptemp + 1.0) > 0.0) {
        ST1 = (log1p(fptemp) * 1.442695040888963407359924681001892137) * ST1;
        fpop(env);
    } else {
        env->fpus &= ~0x4700;
        env->fpus |= 0x400;
    }
}

void helper_fsqrt(CPUX86State *env)
{
    double v = ST0;
    if (signbit(v)) {
        env->fpus &= ~0x4700;
        env->fpus |= 0x400;
    }
    ST0 = sqrt(v);
}

void helper_fsincos(CPUX86State *env)
{
    double fptemp = ST0;

    if ((fptemp > MAXTAN) || (fptemp < -MAXTAN)) {
        env->fpus |= 0x400;
    } else {
        ST0 = sin(fptemp);
        fpush(env);
        ST0 = cos(fptemp);
        env->fpus &= ~0x400;  /* C2 <-- 0 */
    }
}

void helper_frndint(CPUX86State *env)
{
    ST0 = f64_round_with_fpuc(env, ST0);
}

void helper_fscale(CPUX86State *env)
{
    double st1 = ST1;
    if (isnan(st1)) {
        ST0 = st1;
    } else {
        double t = trunc(st1);
        int n;
        if (t > 10000.0) {
            n = 10000;
        } else if (t < -10000.0) {
            n = -10000;
        } else {
            n = (int)t;
        }
        ST0 = ldexp(ST0, n);
    }
}

void helper_fsin(CPUX86State *env)
{
    double fptemp = ST0;

    if ((fptemp > MAXTAN) || (fptemp < -MAXTAN)) {
        env->fpus |= 0x400;
    } else {
        ST0 = sin(fptemp);
        env->fpus &= ~0x400;  /* C2 <-- 0 */
    }
}

void helper_fcos(CPUX86State *env)
{
    double fptemp = ST0;

    if ((fptemp > MAXTAN) || (fptemp < -MAXTAN)) {
        env->fpus |= 0x400;
    } else {
        ST0 = cos(fptemp);
        env->fpus &= ~0x400;  /* C2 <-- 0 */
    }
}

void helper_fxam_ST0(CPUX86State *env)
{
    uint64_t bits;
    uint32_t exp;
    uint64_t frac;
    double v = ST0;
    memcpy(&bits, &v, sizeof(bits));

    env->fpus &= ~0x4700; /* (C3,C2,C1,C0) <-- 0000 */
    if (bits >> 63) {
        env->fpus |= 0x200; /* C1 <-- 1 */
    }

    if (env->fptags[env->fpstt]) {
        env->fpus |= 0x4100; /* Empty */
        return;
    }

    exp = (uint32_t)((bits >> 52) & 0x7ff);
    frac = bits & 0xfffffffffffffULL;
    if (exp == 0x7ff) {
        if (frac == 0) {
            env->fpus |= 0x500; /* Infinity */
        } else {
            env->fpus |= 0x100; /* NaN */
        }
    } else if (exp == 0) {
        if (frac == 0) {
            env->fpus |= 0x4000; /* Zero */
        } else {
            env->fpus |= 0x4400; /* Denormal */
        }
    } else {
        env->fpus |= 0x400; /* Normal */
    }
}

static void do_fstenv(CPUX86State *env, target_ulong ptr, int data32,
                      uintptr_t retaddr)
{
    int fpus, fptag, i;

    fpus = (env->fpus & ~0x3800) | (env->fpstt & 0x7) << 11;
    fptag = 0;
    for (i = 7; i >= 0; i--) {
        fptag <<= 2;
        if (env->fptags[i]) {
            fptag |= 3;
        } else {
            uint64_t bits;
            uint32_t exp;
            uint64_t frac;
            double v = env->fpregs[i].f64;
            memcpy(&bits, &v, sizeof(bits));
            exp = (uint32_t)((bits >> 52) & 0x7ff);
            frac = bits & 0xfffffffffffffULL;
            if (exp == 0 && frac == 0) {
                /* zero */
                fptag |= 1;
            } else if (exp == 0 || exp == 0x7ff) {
                /* NaNs, infinity, denormal */
                fptag |= 2;
            }
        }
    }

    if (data32) {
        cpu_stl_data_ra(env, ptr, env->fpuc, retaddr);
        cpu_stl_data_ra(env, ptr + 4, fpus, retaddr);
        cpu_stl_data_ra(env, ptr + 8, fptag, retaddr);
        cpu_stl_data_ra(env, ptr + 12, env->fpip, retaddr);
        cpu_stl_data_ra(env, ptr + 16, env->fpcs, retaddr);
        cpu_stl_data_ra(env, ptr + 20, env->fpdp, retaddr);
        cpu_stl_data_ra(env, ptr + 24, env->fpds, retaddr);
    } else {
        cpu_stw_data_ra(env, ptr, env->fpuc, retaddr);
        cpu_stw_data_ra(env, ptr + 2, fpus, retaddr);
        cpu_stw_data_ra(env, ptr + 4, fptag, retaddr);
        cpu_stw_data_ra(env, ptr + 6, env->fpip, retaddr);
        cpu_stw_data_ra(env, ptr + 8, env->fpcs, retaddr);
        cpu_stw_data_ra(env, ptr + 10, env->fpdp, retaddr);
        cpu_stw_data_ra(env, ptr + 12, env->fpds, retaddr);
    }
}

void helper_fstenv(CPUX86State *env, target_ulong ptr, int data32)
{
    do_fstenv(env, ptr, data32, GETPC());
}

static void cpu_set_fpus(CPUX86State *env, uint16_t fpus)
{
    env->fpstt = (fpus >> 11) & 7;
    env->fpus = fpus & ~0x3800 & ~FPUS_B;
    env->fpus |= env->fpus & FPUS_SE ? FPUS_B : 0;
    if (!(env->fpus & FPUS_SE)) {
        cpu_clear_ignne(env);
    }
}

static void do_fldenv(CPUX86State *env, target_ulong ptr, int data32,
                      uintptr_t retaddr)
{
    int i, fpus, fptag;

    if (data32) {
        cpu_set_fpuc(env, cpu_lduw_data_ra(env, ptr, retaddr));
        fpus = cpu_lduw_data_ra(env, ptr + 4, retaddr);
        fptag = cpu_lduw_data_ra(env, ptr + 8, retaddr);
    } else {
        cpu_set_fpuc(env, cpu_lduw_data_ra(env, ptr, retaddr));
        fpus = cpu_lduw_data_ra(env, ptr + 2, retaddr);
        fptag = cpu_lduw_data_ra(env, ptr + 4, retaddr);
    }
    cpu_set_fpus(env, fpus);
    for (i = 0; i < 8; i++) {
        env->fptags[i] = ((fptag & 3) == 3);
        fptag >>= 2;
    }
}

void helper_fldenv(CPUX86State *env, target_ulong ptr, int data32)
{
    do_fldenv(env, ptr, data32, GETPC());
}

void helper_fsave(CPUX86State *env, target_ulong ptr, int data32)
{
    int i;

    do_fstenv(env, ptr, data32, GETPC());

    ptr += (14 << data32);
    for (i = 0; i < 8; i++) {
        floatx80 tmp = double_to_floatx80(env, ST(i));
        helper_fstt(env, tmp, ptr, GETPC());
        ptr += 10;
    }

    do_fninit(env);
}

void helper_frstor(CPUX86State *env, target_ulong ptr, int data32)
{
    int i;

    do_fldenv(env, ptr, data32, GETPC());
    ptr += (14 << data32);

    for (i = 0; i < 8; i++) {
        floatx80 tmp = helper_fldt(env, ptr, GETPC());
        ST(i) = floatx80_to_double(env, tmp);
        ptr += 10;
    }
}

#define XO(X)  offsetof(X86XSaveArea, X)

static void do_xsave_fpu(CPUX86State *env, target_ulong ptr, uintptr_t ra)
{
    int fpus, fptag, i;
    target_ulong addr;

    fpus = (env->fpus & ~0x3800) | (env->fpstt & 0x7) << 11;
    fptag = 0;
    for (i = 0; i < 8; i++) {
        fptag |= (env->fptags[i] << i);
    }

    cpu_stw_data_ra(env, ptr + XO(legacy.fcw), env->fpuc, ra);
    cpu_stw_data_ra(env, ptr + XO(legacy.fsw), fpus, ra);
    cpu_stw_data_ra(env, ptr + XO(legacy.ftw), fptag ^ 0xff, ra);

    cpu_stq_data_ra(env, ptr + XO(legacy.fpip), 0, ra);
    cpu_stq_data_ra(env, ptr + XO(legacy.fpdp), 0, ra);

    addr = ptr + XO(legacy.fpregs);
    for (i = 0; i < 8; i++) {
        floatx80 tmp = double_to_floatx80(env, ST(i));
        helper_fstt(env, tmp, addr, ra);
        addr += 16;
    }
}

"""

FPU_XRSTOR_OLD = """    addr = ptr + XO(legacy.fpregs);
    for (i = 0; i < 8; i++) {
        floatx80 tmp = helper_fldt(env, addr, ra);
        ST(i) = tmp;
        addr += 16;
    }"""

FPU_XRSTOR_NEW = """    addr = ptr + XO(legacy.fpregs);
    for (i = 0; i < 8; i++) {
        floatx80 tmp = helper_fldt(env, addr, ra);
        ST(i) = floatx80_to_double(env, tmp);
        addr += 16;
    }"""

# ---------------------------------------------------------------------------
# 8. target/i386/translate.c: inline TCG x87 ops + fused helpers + no update_fip/fdp
# ---------------------------------------------------------------------------
TRANSLATE_HELPERS_OLD = """static void gen_helper_fp_arith_ST0_FT0(TCGContext *tcg_ctx, int op)
{
    switch (op) {
    case 0:
        gen_helper_fadd_ST0_FT0(tcg_ctx, tcg_ctx->cpu_env);
        break;
    case 1:
        gen_helper_fmul_ST0_FT0(tcg_ctx, tcg_ctx->cpu_env);
        break;
    case 2:
        gen_helper_fcom_ST0_FT0(tcg_ctx, tcg_ctx->cpu_env);
        break;
    case 3:
        gen_helper_fcom_ST0_FT0(tcg_ctx, tcg_ctx->cpu_env);
        break;
    case 4:
        gen_helper_fsub_ST0_FT0(tcg_ctx, tcg_ctx->cpu_env);
        break;
    case 5:
        gen_helper_fsubr_ST0_FT0(tcg_ctx, tcg_ctx->cpu_env);
        break;
    case 6:
        gen_helper_fdiv_ST0_FT0(tcg_ctx, tcg_ctx->cpu_env);
        break;
    case 7:
        gen_helper_fdivr_ST0_FT0(tcg_ctx, tcg_ctx->cpu_env);
        break;
    }
}

/* NOTE the exception in "r" op ordering */
static void gen_helper_fp_arith_STN_ST0(TCGContext *tcg_ctx, int op, int opreg)
{
    TCGv_i32 tmp = tcg_const_i32(tcg_ctx, opreg);
    switch (op) {
    case 0:
        gen_helper_fadd_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 1:
        gen_helper_fmul_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 4:
        gen_helper_fsubr_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 5:
        gen_helper_fsub_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 6:
        gen_helper_fdivr_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 7:
        gen_helper_fdiv_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    }
}"""

TRANSLATE_HELPERS_NEW = """/* Inline TCG x87 helpers (FP64 layout, sizeof(FPReg) == 16) */
static void gen_fpu_reg_ptr(TCGContext *tcg_ctx, TCGv_ptr ptr_out, TCGv_i32 idx)
{
    TCGv_i32 off = tcg_temp_new_i32(tcg_ctx);
    QEMU_BUILD_BUG_ON(sizeof(FPReg) != 16);
    tcg_gen_shli_i32(tcg_ctx, off, idx, 4);
    tcg_gen_ext_i32_ptr(tcg_ctx, ptr_out, off);
    tcg_gen_add_ptr(tcg_ctx, ptr_out, ptr_out, tcg_ctx->cpu_env);
    tcg_temp_free_i32(tcg_ctx, off);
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
    TCGv_i32 stt = tcg_temp_new_i32(tcg_ctx);
    tcg_gen_ld_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    gen_fpu_set_tag(tcg_ctx, stt, 1);
    tcg_gen_addi_i32(tcg_ctx, stt, stt, 1);
    tcg_gen_andi_i32(tcg_ctx, stt, stt, 7);
    tcg_gen_st_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    tcg_temp_free_i32(tcg_ctx, stt);
}

static void gen_fpu_push_val_i64(TCGContext *tcg_ctx, TCGv_i64 val)
{
    TCGv_i32 stt = tcg_temp_new_i32(tcg_ctx);
    TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
    tcg_gen_ld_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    tcg_gen_subi_i32(tcg_ctx, stt, stt, 1);
    tcg_gen_andi_i32(tcg_ctx, stt, stt, 7);
    tcg_gen_st_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    gen_fpu_set_tag(tcg_ctx, stt, 0);
    gen_fpu_reg_ptr(tcg_ctx, p, stt);
    tcg_gen_st_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_temp_free_ptr(tcg_ctx, p);
    tcg_temp_free_i32(tcg_ctx, stt);
}

static void gen_fpu_push_const_i64(TCGContext *tcg_ctx, uint64_t bits)
{
    TCGv_i64 c = tcg_const_i64(tcg_ctx, (int64_t)bits);
    gen_fpu_push_val_i64(tcg_ctx, c);
    tcg_temp_free_i64(tcg_ctx, c);
}

static void gen_fpu_load_st0_i64(TCGContext *tcg_ctx, TCGv_i64 out)
{
    TCGv_i32 stt = tcg_temp_new_i32(tcg_ctx);
    TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
    tcg_gen_ld_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    gen_fpu_reg_ptr(tcg_ctx, p, stt);
    tcg_gen_ld_i64(tcg_ctx, out, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_temp_free_ptr(tcg_ctx, p);
    tcg_temp_free_i32(tcg_ctx, stt);
}

static void gen_fpu_fld_sti_inline(TCGContext *tcg_ctx, int opreg)
{
    TCGv_i32 stt = tcg_temp_new_i32(tcg_ctx);
    TCGv_i32 src_idx = tcg_temp_new_i32(tcg_ctx);
    TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i64 val = tcg_temp_new_i64(tcg_ctx);
    tcg_gen_ld_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    if (opreg != 0) {
        tcg_gen_addi_i32(tcg_ctx, src_idx, stt, opreg);
        tcg_gen_andi_i32(tcg_ctx, src_idx, src_idx, 7);
    } else {
        tcg_gen_mov_i32(tcg_ctx, src_idx, stt);
    }
    gen_fpu_reg_ptr(tcg_ctx, p, src_idx);
    tcg_gen_ld_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_gen_subi_i32(tcg_ctx, stt, stt, 1);
    tcg_gen_andi_i32(tcg_ctx, stt, stt, 7);
    tcg_gen_st_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    gen_fpu_set_tag(tcg_ctx, stt, 0);
    gen_fpu_reg_ptr(tcg_ctx, p, stt);
    tcg_gen_st_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_temp_free_i64(tcg_ctx, val);
    tcg_temp_free_ptr(tcg_ctx, p);
    tcg_temp_free_i32(tcg_ctx, src_idx);
    tcg_temp_free_i32(tcg_ctx, stt);
}

static void gen_fpu_fst_sti_inline(TCGContext *tcg_ctx, int opreg, bool do_pop)
{
    TCGv_i32 stt = tcg_temp_new_i32(tcg_ctx);
    tcg_gen_ld_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    if (opreg != 0) {
        TCGv_i32 dst_idx = tcg_temp_new_i32(tcg_ctx);
        TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
        TCGv_i64 val = tcg_temp_new_i64(tcg_ctx);
        gen_fpu_reg_ptr(tcg_ctx, p, stt);
        tcg_gen_ld_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
        tcg_gen_addi_i32(tcg_ctx, dst_idx, stt, opreg);
        tcg_gen_andi_i32(tcg_ctx, dst_idx, dst_idx, 7);
        gen_fpu_reg_ptr(tcg_ctx, p, dst_idx);
        tcg_gen_st_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
        tcg_temp_free_i64(tcg_ctx, val);
        tcg_temp_free_ptr(tcg_ctx, p);
        tcg_temp_free_i32(tcg_ctx, dst_idx);
    }
    if (do_pop) {
        gen_fpu_set_tag(tcg_ctx, stt, 1);
        tcg_gen_addi_i32(tcg_ctx, stt, stt, 1);
        tcg_gen_andi_i32(tcg_ctx, stt, stt, 7);
        tcg_gen_st_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    }
    tcg_temp_free_i32(tcg_ctx, stt);
}

static void gen_fpu_mov_st0_sti_inline(TCGContext *tcg_ctx, int opreg)
{
    if (opreg == 0) {
        return;
    }
    TCGv_i32 stt = tcg_temp_new_i32(tcg_ctx);
    TCGv_i32 src_idx = tcg_temp_new_i32(tcg_ctx);
    TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i64 val = tcg_temp_new_i64(tcg_ctx);
    tcg_gen_ld_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    tcg_gen_addi_i32(tcg_ctx, src_idx, stt, opreg);
    tcg_gen_andi_i32(tcg_ctx, src_idx, src_idx, 7);
    gen_fpu_reg_ptr(tcg_ctx, p, src_idx);
    tcg_gen_ld_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    gen_fpu_reg_ptr(tcg_ctx, p, stt);
    tcg_gen_st_i64(tcg_ctx, val, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_temp_free_i64(tcg_ctx, val);
    tcg_temp_free_ptr(tcg_ctx, p);
    tcg_temp_free_i32(tcg_ctx, src_idx);
    tcg_temp_free_i32(tcg_ctx, stt);
}

static void gen_fpu_fxchg_inline(TCGContext *tcg_ctx, int opreg)
{
    if (opreg == 0) {
        return;
    }
    TCGv_i32 stt = tcg_temp_new_i32(tcg_ctx);
    TCGv_i32 idxn = tcg_temp_new_i32(tcg_ctx);
    TCGv_ptr p0 = tcg_temp_new_ptr(tcg_ctx);
    TCGv_ptr pn = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i64 v0 = tcg_temp_new_i64(tcg_ctx);
    TCGv_i64 vn = tcg_temp_new_i64(tcg_ctx);
    tcg_gen_ld_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    tcg_gen_addi_i32(tcg_ctx, idxn, stt, opreg);
    tcg_gen_andi_i32(tcg_ctx, idxn, idxn, 7);
    gen_fpu_reg_ptr(tcg_ctx, p0, stt);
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
    tcg_temp_free_i32(tcg_ctx, stt);
}

static void gen_fpu_sign_op_inline(TCGContext *tcg_ctx, bool is_abs)
{
    TCGv_i32 stt = tcg_temp_new_i32(tcg_ctx);
    TCGv_ptr p = tcg_temp_new_ptr(tcg_ctx);
    TCGv_i64 v = tcg_temp_new_i64(tcg_ctx);
    tcg_gen_ld_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    gen_fpu_reg_ptr(tcg_ctx, p, stt);
    tcg_gen_ld_i64(tcg_ctx, v, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    if (is_abs) {
        tcg_gen_andi_i64(tcg_ctx, v, v, 0x7fffffffffffffffLL);
    } else {
        tcg_gen_xori_i64(tcg_ctx, v, v, (int64_t)0x8000000000000000ULL);
    }
    tcg_gen_st_i64(tcg_ctx, v, p, offsetof(CPUX86State, fpregs) + offsetof(FPReg, f64));
    tcg_temp_free_i64(tcg_ctx, v);
    tcg_temp_free_ptr(tcg_ctx, p);
    tcg_temp_free_i32(tcg_ctx, stt);
}

static void gen_fpu_fnstsw_inline(TCGContext *tcg_ctx, TCGv_i32 out)
{
    TCGv_i32 stt = tcg_temp_new_i32(tcg_ctx);
    tcg_gen_ld16u_i32(tcg_ctx, out, tcg_ctx->cpu_env, offsetof(CPUX86State, fpus));
    tcg_gen_andi_i32(tcg_ctx, out, out, ~0x3800);
    tcg_gen_ld_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    tcg_gen_andi_i32(tcg_ctx, stt, stt, 7);
    tcg_gen_shli_i32(tcg_ctx, stt, stt, 11);
    tcg_gen_or_i32(tcg_ctx, out, out, stt);
    tcg_temp_free_i32(tcg_ctx, stt);
}

static void gen_fpu_ffree_inline(TCGContext *tcg_ctx, int opreg, bool do_pop)
{
    TCGv_i32 stt = tcg_temp_new_i32(tcg_ctx);
    tcg_gen_ld_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    if (opreg != 0) {
        TCGv_i32 idx = tcg_temp_new_i32(tcg_ctx);
        tcg_gen_addi_i32(tcg_ctx, idx, stt, opreg);
        tcg_gen_andi_i32(tcg_ctx, idx, idx, 7);
        gen_fpu_set_tag(tcg_ctx, idx, 1);
        tcg_temp_free_i32(tcg_ctx, idx);
    } else {
        gen_fpu_set_tag(tcg_ctx, stt, 1);
    }
    if (do_pop) {
        gen_fpu_set_tag(tcg_ctx, stt, 1);
        tcg_gen_addi_i32(tcg_ctx, stt, stt, 1);
        tcg_gen_andi_i32(tcg_ctx, stt, stt, 7);
        tcg_gen_st_i32(tcg_ctx, stt, tcg_ctx->cpu_env, offsetof(CPUX86State, fpstt));
    }
    tcg_temp_free_i32(tcg_ctx, stt);
}

static void gen_helper_fp_arith_ST0_STN(TCGContext *tcg_ctx, int op, int opreg)
{
    TCGv_i32 tmp = tcg_const_i32(tcg_ctx, opreg);
    switch (op) {
    case 0:
        gen_helper_fadd_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 1:
        gen_helper_fmul_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 4:
        gen_helper_fsub_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 5:
        gen_helper_fsubr_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 6:
        gen_helper_fdiv_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 7:
        gen_helper_fdivr_ST0_STN(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    }
    tcg_temp_free_i32(tcg_ctx, tmp);
}

/* NOTE the exception in "r" op ordering */
static void gen_helper_fp_arith_STN_ST0(TCGContext *tcg_ctx, int op, int opreg)
{
    TCGv_i32 tmp = tcg_const_i32(tcg_ctx, opreg);
    switch (op) {
    case 0:
        gen_helper_fadd_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 1:
        gen_helper_fmul_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 4:
        gen_helper_fsubr_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 5:
        gen_helper_fsub_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 6:
        gen_helper_fdivr_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 7:
        gen_helper_fdiv_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    }
    tcg_temp_free_i32(tcg_ctx, tmp);
}

static void gen_helper_fp_arithp_STN_ST0(TCGContext *tcg_ctx, int op, int opreg)
{
    TCGv_i32 tmp = tcg_const_i32(tcg_ctx, opreg);
    switch (op) {
    case 0:
        gen_helper_faddp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 1:
        gen_helper_fmulp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 4:
        gen_helper_fsubrp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 5:
        gen_helper_fsubp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 6:
        gen_helper_fdivrp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
    case 7:
        gen_helper_fdivp_STN_ST0(tcg_ctx, tcg_ctx->cpu_env, tmp);
        break;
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
}"""

TRANSLATE_X87_START = "        /* floats */\n    case 0xd8:"
TRANSLATE_X87_END = "        /************************/\n        /* string ops */"

TRANSLATE_X87_NEW = """        /* floats (FP64 inline TCG + fused helpers, dead fip/fdp stores removed) */
    case 0xd8:
    case 0xd9:
    case 0xda:
    case 0xdb:
    case 0xdc:
    case 0xdd:
    case 0xde:
    case 0xdf:
        {
            if (s->flags & (HF_EM_MASK | HF_TS_MASK)) {
                gen_exception(s, EXCP07_PREX, pc_start - s->cs_base);
                break;
            }
            modrm = x86_ldub_code(env, s);
            mod = (modrm >> 6) & 3;
            rm = modrm & 7;
            op = ((b & 7) << 3) | ((modrm >> 3) & 7);
            if (mod != 3) {
                /* memory op */
                AddressParts a = gen_lea_modrm_0(env, s, modrm);
                TCGv ea = gen_lea_modrm_1(s, a);
                gen_lea_v_seg(s, s->aflag, ea, a.def_seg, s->override);
                switch (op) {
                case 0x00: case 0x01: case 0x02: case 0x03:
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
                    break;
                case 0x0c: /* fldenv mem */
                    gen_helper_fldenv(tcg_ctx, tcg_ctx->cpu_env, s->A0, tcg_const_i32(tcg_ctx, dflag - 1));
                    break;
                case 0x0d: /* fldcw mem */
                    tcg_gen_qemu_ld_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                        s->mem_index, MO_LEUW);
                    gen_helper_fldcw(tcg_ctx, tcg_ctx->cpu_env, s->tmp2_i32);
                    break;
                case 0x0e: /* fnstenv mem */
                    gen_helper_fstenv(tcg_ctx, tcg_ctx->cpu_env, s->A0, tcg_const_i32(tcg_ctx, dflag - 1));
                    break;
                case 0x0f: /* fnstcw mem */
                    tcg_gen_ld16u_i32(tcg_ctx, s->tmp2_i32, tcg_ctx->cpu_env,
                                      offsetof(CPUX86State, fpuc));
                    tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                        s->mem_index, MO_LEUW);
                    break;
                case 0x1d: /* fldt mem */
                    gen_helper_fldt_ST0(tcg_ctx, tcg_ctx->cpu_env, s->A0);
                    break;
                case 0x1f: /* fstpt mem */
                    gen_helper_fstt_ST0(tcg_ctx, tcg_ctx->cpu_env, s->A0);
                    gen_fpu_pop_inline(tcg_ctx);
                    break;
                case 0x2c: /* frstor mem */
                    gen_helper_frstor(tcg_ctx, tcg_ctx->cpu_env, s->A0, tcg_const_i32(tcg_ctx, dflag - 1));
                    break;
                case 0x2e: /* fnsave mem */
                    gen_helper_fsave(tcg_ctx, tcg_ctx->cpu_env, s->A0, tcg_const_i32(tcg_ctx, dflag - 1));
                    break;
                case 0x2f: /* fnstsw mem */
                    gen_fpu_fnstsw_inline(tcg_ctx, s->tmp2_i32);
                    tcg_gen_qemu_st_i32(tcg_ctx, s->tmp2_i32, s->A0,
                                        s->mem_index, MO_LEUW);
                    break;
                case 0x3c: /* fbld */
                    gen_helper_fbld_ST0(tcg_ctx, tcg_ctx->cpu_env, s->A0);
                    break;
                case 0x3e: /* fbstp */
                    gen_helper_fbst_ST0(tcg_ctx, tcg_ctx->cpu_env, s->A0);
                    gen_fpu_pop_inline(tcg_ctx);
                    break;
                case 0x3d: /* fildll */
                    tcg_gen_qemu_ld_i64(tcg_ctx, s->tmp1_i64, s->A0, s->mem_index, MO_LEQ);
                    gen_helper_fildll_ST0(tcg_ctx, tcg_ctx->cpu_env, s->tmp1_i64);
                    break;
                case 0x3f: /* fistpll */
                    gen_helper_fistll_ST0(tcg_ctx, s->tmp1_i64, tcg_ctx->cpu_env);
                    tcg_gen_qemu_st_i64(tcg_ctx, s->tmp1_i64, s->A0, s->mem_index, MO_LEQ);
                    gen_fpu_pop_inline(tcg_ctx);
                    break;
                default:
                    goto unknown_op;
                }
            } else {
                /* register float ops */
                opreg = rm;

                switch (op) {
                case 0x08: /* fld sti */
                    gen_fpu_fld_sti_inline(tcg_ctx, opreg);
                    break;
                case 0x09: /* fxchg sti */
                case 0x29: /* fxchg4 sti, undocumented op */
                case 0x39: /* fxchg7 sti, undocumented op */
                    gen_fpu_fxchg_inline(tcg_ctx, opreg);
                    break;
                case 0x0a: /* grp d9/2 */
                    switch (rm) {
                    case 0: /* fnop */
                        gen_helper_fwait(tcg_ctx, tcg_ctx->cpu_env);
                        break;
                    default:
                        goto unknown_op;
                    }
                    break;
                case 0x0c: /* grp d9/4 */
                    switch (rm) {
                    case 0: /* fchs */
                        gen_fpu_sign_op_inline(tcg_ctx, false);
                        break;
                    case 1: /* fabs */
                        gen_fpu_sign_op_inline(tcg_ctx, true);
                        break;
                    case 4: /* ftst */
                        gen_helper_ftst_ST0(tcg_ctx, tcg_ctx->cpu_env);
                        break;
                    case 5: /* fxam */
                        gen_helper_fxam_ST0(tcg_ctx, tcg_ctx->cpu_env);
                        break;
                    default:
                        goto unknown_op;
                    }
                    break;
                case 0x0d: /* grp d9/5 */
                    switch (rm) {
                    case 0: /* fld1 */
                        gen_fpu_push_const_i64(tcg_ctx, 0x3ff0000000000000ULL);
                        break;
                    case 1: /* fldl2t */
                        gen_fpu_push_const_i64(tcg_ctx, 0x400a934f0979a371ULL);
                        break;
                    case 2: /* fldl2e */
                        gen_fpu_push_const_i64(tcg_ctx, 0x3ff71547652b82feULL);
                        break;
                    case 3: /* fldpi */
                        gen_fpu_push_const_i64(tcg_ctx, 0x400921fb54442d18ULL);
                        break;
                    case 4: /* fldlg2 */
                        gen_fpu_push_const_i64(tcg_ctx, 0x3fd34413509f79ffULL);
                        break;
                    case 5: /* fldln2 */
                        gen_fpu_push_const_i64(tcg_ctx, 0x3fe62e42fefa39efULL);
                        break;
                    case 6: /* fldz */
                        gen_fpu_push_const_i64(tcg_ctx, 0x0000000000000000ULL);
                        break;
                    default:
                        goto unknown_op;
                    }
                    break;
                case 0x0e: /* grp d9/6 */
                    switch (rm) {
                    case 0: gen_helper_f2xm1(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 1: gen_helper_fyl2x(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 2: gen_helper_fptan(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 3: gen_helper_fpatan(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 4: gen_helper_fxtract(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 5: gen_helper_fprem1(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 6: gen_helper_fdecstp(tcg_ctx, tcg_ctx->cpu_env); break;
                    default:
                    case 7: gen_helper_fincstp(tcg_ctx, tcg_ctx->cpu_env); break;
                    }
                    break;
                case 0x0f: /* grp d9/7 */
                    switch (rm) {
                    case 0: gen_helper_fprem(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 1: gen_helper_fyl2xp1(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 2: gen_helper_fsqrt(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 3: gen_helper_fsincos(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 4: gen_helper_frndint(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 5: gen_helper_fscale(tcg_ctx, tcg_ctx->cpu_env); break;
                    case 6: gen_helper_fsin(tcg_ctx, tcg_ctx->cpu_env); break;
                    default:
                    case 7: gen_helper_fcos(tcg_ctx, tcg_ctx->cpu_env); break;
                    }
                    break;
                case 0x00: case 0x01:
                case 0x04: case 0x05: case 0x06: case 0x07:
                case 0x20: case 0x21:
                case 0x24: case 0x25: case 0x26: case 0x27:
                case 0x30: case 0x31:
                case 0x34: case 0x35: case 0x36: case 0x37:
                    {
                        int op1 = op & 7;
                        if (op >= 0x30) {
                            gen_helper_fp_arithp_STN_ST0(tcg_ctx, op1, opreg);
                        } else if (op >= 0x20) {
                            gen_helper_fp_arith_STN_ST0(tcg_ctx, op1, opreg);
                        } else {
                            gen_helper_fp_arith_ST0_STN(tcg_ctx, op1, opreg);
                        }
                    }
                    break;
                case 0x02: /* fcom */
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
                    break;
                case 0x10: case 0x11: case 0x12: case 0x13:
                case 0x18: case 0x19: case 0x1a: case 0x1b:
                    {
                        int op1;
                        TCGLabel *l1;
                        static const uint8_t fcmov_cc[8] = {
                            (JCC_B << 1),
                            (JCC_Z << 1),
                            (JCC_BE << 1),
                            (JCC_P << 1),
                        };

                        if (!(s->cpuid_features & CPUID_CMOV)) {
                            goto illegal_op;
                        }
                        op1 = fcmov_cc[op & 3] | (((op >> 3) & 1) ^ 1);
                        l1 = gen_new_label(tcg_ctx);
                        gen_jcc1_noeob(s, op1, l1);
                        gen_fpu_mov_st0_sti_inline(tcg_ctx, opreg);
                        gen_set_label(tcg_ctx, l1);
                    }
                    break;
                default:
                    goto unknown_op;
                }
            }
        }
        break;
"""


def replace_range(path: pathlib.Path, label: str, start_marker: str, end_marker: str,
                  replacement: str, already_marker: str) -> None:
    src = path.read_text(encoding="utf-8")
    if already_marker in src:
        print(f"[patch_unicorn] {label}: already applied.")
        return
    si = src.find(start_marker)
    ei = src.find(end_marker)
    if si < 0 or ei < 0 or ei <= si:
        print(f"ERROR: [{label}] range markers not found in {path}!", file=sys.stderr)
        sys.exit(1)
    out = src[:si] + replacement + src[ei:]
    path.write_text(out, encoding="utf-8")
    print(f"[patch_unicorn] Applied {label}!")


def main() -> int:
    for p in (CPUTLB, CPUDEFS, CPU_H, HELPER_H, FPU_HELPER_C, TRANSLATE_C, UNICORN_C, XSAVE_HELPER_C):
        if not p.exists():
            print(f"ERROR: Unicorn source not found: {p}", file=sys.stderr)
            return 1

    # 1. cputlb.c W^X fast-path store fix
    apply_patch(CPUTLB, "cputlb.c W^X fast-path store fix", CPUTLB_OLD, CPUTLB_NEW)

    # 2. cpu-defs.h 2048-entry default SoftMMU TLB
    apply_patch(CPUDEFS, "cpu-defs.h 2048-entry default TLB", TLB_OLD, TLB_NEW)

    # 3. cpu.h FP64 x87 layout & macros
    apply_patch(CPU_H, "cpu.h FPReg.f64 union member", CPU_H_FPREG_OLD, CPU_H_FPREG_NEW)
    apply_patch(CPU_H, "cpu.h double ft0", CPU_H_FT0_OLD, CPU_H_FT0_NEW)
    apply_patch(CPU_H, "cpu.h ST0/ST(n) FP64 macros", CPU_H_MACROS_OLD, CPU_H_MACROS_NEW)

    # 4. unicorn.c ST0..ST7 / FP0..FP7 / FPTAG conversion
    apply_patch(UNICORN_C, "unicorn.c FPST_F64 macro", UNICORN_C_FPST_OLD, UNICORN_C_FPST_NEW)
    apply_patch(UNICORN_C, "unicorn.c read FP0..FP7", UNICORN_C_READ_FP_OLD, UNICORN_C_READ_FP_NEW)
    apply_patch(UNICORN_C, "unicorn.c read FPTAG", UNICORN_C_READ_FPTAG_OLD, UNICORN_C_READ_FPTAG_NEW)
    apply_patch(UNICORN_C, "unicorn.c read ST0..ST7", UNICORN_C_READ_ST_OLD, UNICORN_C_READ_ST_NEW)
    apply_patch(UNICORN_C, "unicorn.c write FP0..FP7", UNICORN_C_WRITE_FP_OLD, UNICORN_C_WRITE_FP_NEW)
    apply_patch(UNICORN_C, "unicorn.c write ST0..ST7", UNICORN_C_WRITE_ST_OLD, UNICORN_C_WRITE_ST_NEW)

    # 5. xsave_helper.c f64 <-> floatx80
    apply_patch(XSAVE_HELPER_C, "xsave_helper.c xsave fpregs", XSAVE_SAVE_OLD, XSAVE_SAVE_NEW)
    apply_patch(XSAVE_HELPER_C, "xsave_helper.c xrstor fpregs", XSAVE_RESTORE_OLD, XSAVE_RESTORE_NEW)

    # 6. helper.h TCG_CALL_NO_RWG + fused helpers (superseded cleanly by cpu_fpstt-safe flags in Stage 2)
    helper_h_src = HELPER_H.read_text(encoding="utf-8")
    if ("/* x86 FPU (FP64 + cpu_fpstt-safe helpers) */" not in helper_h_src and
            "rep_movs_flat" not in helper_h_src):
        apply_patch(HELPER_H, "helper.h x87 TCG_CALL_NO_RWG & fused helpers", HELPER_H_OLD, HELPER_H_NEW)
    else:
        print("[patch_unicorn] helper.h x87 helpers: Stage-2 already applied.")

    # 7. fpu_helper.c hardware IEEE-754 FP64 implementation
    replace_range(
        FPU_HELPER_C,
        "fpu_helper.c FP64 x87 helpers",
        FPU_HELPER_START_MARKER,
        FPU_HELPER_END_MARKER,
        FPU_HELPER_REPLACEMENT,
        "/* x87 FPU helpers (hardware IEEE-754 FP64 accelerated) */",
    )
    apply_patch(FPU_HELPER_C, "fpu_helper.c do_xrstor_fpu f64", FPU_XRSTOR_OLD, FPU_XRSTOR_NEW)

    # 8. translate.c inline TCG x87 + fused helpers + remove dead fip/fdp stores
    if "/* Inline TCG x87 helpers (Native Hardware FP64/FP32 + cpu_fpstt TCG global) */" not in TRANSLATE_C.read_text(encoding="utf-8"):
        apply_patch(TRANSLATE_C, "translate.c inline TCG x87 helpers", TRANSLATE_HELPERS_OLD, TRANSLATE_HELPERS_NEW)
        replace_range(
            TRANSLATE_C,
            "translate.c x87 decoder",
            TRANSLATE_X87_START,
            TRANSLATE_X87_END,
            TRANSLATE_X87_NEW,
            "/* floats (FP64 inline TCG + fused helpers, dead fip/fdp stores removed) */",
        )
    else:
        print("[patch_unicorn] translate.c x87 helpers: Stage-2 native FP64 already applied.")

    # 9. Stage-2 JIT acceleration (flat arena, native hardware FP64 TCG, cross-page chaining, parity/SAHF, fast rep)
    import patch_unicorn_jit
    return patch_unicorn_jit.main()


if __name__ == "__main__":
    raise SystemExit(main())
