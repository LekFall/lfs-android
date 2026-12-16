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
"""
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
CPUTLB = ROOT / "work" / "third_party" / "unicorn" / "qemu" / "accel" / "tcg" / "cputlb.c"
CPUDEFS = ROOT / "work" / "third_party" / "unicorn" / "qemu" / "include" / "exec" / "cpu-defs.h"

OLD_SNIPPET = """        if (prot & PAGE_WRITE) {
            if (section->readonly) {
                write_address |= TLB_DISCARD_WRITE;
            } else if (cpu_physical_memory_is_clean(iotlb)) {
                write_address |= TLB_NOTDIRTY;
            }
        }"""

NEW_SNIPPET = """        if (prot & PAGE_WRITE) {
            if (section->readonly) {
                write_address |= TLB_DISCARD_WRITE;
            } else if (!(section->mr->perms & UC_PROT_WRITE)) {
                write_address |= TLB_INVALID_MASK;
            } else if ((section->mr->perms & UC_PROT_EXEC) &&
                       cpu_physical_memory_is_clean(iotlb)) {
                write_address |= TLB_NOTDIRTY;
            }
        }"""

OLD_TLB_BITS = "#define CPU_TLB_DYN_DEFAULT_BITS 8"
NEW_TLB_BITS = "#define CPU_TLB_DYN_DEFAULT_BITS 11"

def main() -> int:
    if not CPUTLB.exists() or not CPUDEFS.exists():
        print(f"ERROR: Unicorn sources not found under {ROOT / 'work/third_party/unicorn'}", file=sys.stderr)
        return 1

    src = CPUTLB.read_text(encoding="utf-8")
    if NEW_SNIPPET in src:
        print("[patch_unicorn] cputlb.c W^X fast-path store fix already applied.")
    elif OLD_SNIPPET in src:
        CPUTLB.write_text(src.replace(OLD_SNIPPET, NEW_SNIPPET, 1), encoding="utf-8")
        print("[patch_unicorn] Applied cputlb.c W^X fast-path store fix!")
    else:
        print("ERROR: expected cputlb.c snippet not found!", file=sys.stderr)
        return 1

    dsrc = CPUDEFS.read_text(encoding="utf-8")
    if NEW_TLB_BITS in dsrc:
        print("[patch_unicorn] cpu-defs.h 2048-entry default TLB patch already applied.")
    elif OLD_TLB_BITS in dsrc:
        CPUDEFS.write_text(dsrc.replace(OLD_TLB_BITS, NEW_TLB_BITS, 1), encoding="utf-8")
        print("[patch_unicorn] Applied cpu-defs.h 2048-entry default TLB patch!")
    else:
        print("ERROR: expected cpu-defs.h snippet not found!", file=sys.stderr)
        return 1

    return 0

if __name__ == "__main__":
    raise SystemExit(main())
