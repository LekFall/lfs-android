# STATUS.md

Updated: 2026-12-16 23:00 UTC

## Done
- Environment mapped: 1 vCPU, 1.9 GiB RAM, 33 GB free, Debian 12, outbound network works.
- LFS 0.7G (522 MB NSIS) downloaded and extracted to `work/game/` (4005 files, 1.49 GiB).
- `LFS.exe` statically analyzed: PE32 i386, fixed base 0x400000, no relocs, no TLS, no SafeSEH,
  no SSE/MMX in the swept region, ~15.8% x87 float instructions.
- Import table fully dumped (`work/imports.txt`). No static D3D import: D3D9/9Ex, D3DX9_43 and
  D3DCompiler_43 are loaded dynamically. 13 HLSL shaders ship as text in `data/shaders/`.
- Wine 8.0 (amd64 + i386) installed; Xvfb + Mesa installed.
- **LFS.exe runs under Wine 8.0 + Xvfb (software GL)**: menu renders (white text + LFS orange on
  black, 960x540), `deb.log` shows startup through `preinit d3d`. The D3D9Ex creation fails
  ("Not available") and it falls back. This is a real runtime baseline [verified].
- RESEARCH.md initial findings written; git repo initialized.

## In progress
- Research workflow `wf_89546f31-f70` (6 parallel research agents on translation/GPU/Android
  stacks). Journal shows 2 agents started; results not yet returned. Context can be resumed.

## Not yet done
- No Android SDK/NDK installed yet; no APK.
- No ARM64 translation layer chosen or built.
- No FPS measurement on target hardware (impossible on this x86 VPS).
- Runtime test under Wine stops at D3D init headless; needs a real GL context / display to go
  beyond the menu. Wine 8.0 on this box uses the old WoW64; ARM64 path is untested here.

## Next steps
See HANDOFF.md section 6.
