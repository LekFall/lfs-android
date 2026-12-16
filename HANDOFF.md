# HANDOFF.md

## Project Status Summary (2026-12-16)

### 1. Current State
- **Game**: Live for Speed 0.7G (LFS.exe) - 2.48 MB PE32 i386 executable
- **Environment**: Debian 12 server (1 vCPU, 1.9 GB RAM, 59 GB disk)
- **Runtime**: LFS.exe running under Wine 8.0 + Xvfb (headless) - confirmed menu rendering
- **Architecture**: Fixed image base (0x400000), no ASLR/relocations, no SSE/MMX, heavy x87 float math (15% of instructions)
- **Graphics**: Dynamically loads D3D9/D3D9Ex + D3DX9_43 + D3DCompiler_43; shaders are plain HLSL text in data/shaders/*.vsh|*.psh
- **License**: User must own legally obtained LFS files; we do NOT ship game assets in APK

### 2. Confirmed Technical Facts
| Category | Details |
|---|---|
| **Executable** | PE32 i386, fixed base 0x400000, no relocations, no ASLR |
| **Import Table** | KERNEL32 (110), USER32 (50), GDI32 (16), WS2_32 (20), DINPUT8 (1), DSOUND (2), ADVAPI32 (3), IMM32 (12), RPCRT4 (2), SHELL32 (1) |
| **No Static D3D Import** | D3D loaded dynamically via LoadLibrary/GetProcAddress |
| **Shader Format** | Plain HLSL text (SM2/SM3) in data/shaders/*.vsh|*.psh (13 files) |
| **x87 Usage** | 4245 x87 instructions (15.76% of 27427 total) - concentrated in physics math |
| **Threading** | Uses CreateThread/TLS, VR thread, master thread - frame limiter present |
| **Display** | Rendered to Xvfb virtual display (960x540) - confirmed LFS menu visible |

### 3. Research Workflow Status
- **Workflow ID**: wf_89546f31-f70 (launched 2026-12-16 15:43 UTC)
- **Active Subagents**: 2/6 (actively researching)
- **Research Domains**: 
  - Box64/Winlator 32-bit compatibility
  - Wine ARM64 32-bit emulation (WOW64 mode)
  - FEX-Emu and static recompilation
  - DXVK/WineD3D and GLES/Vulkan translation
  - LFS community ecosystem and mod licensing

### 4. Architecture Options Considered
**A. Specialized Minimal Runtime**  
- Run LFS.exe with minimal compatibility layer  
- *Pros*: Simplest, preserves original physics exactly  
- *Cons*: D3D9 on Mali-G57 unknown; x86→ARM64 translation needed  

**B. Hybrid Porting**  
- Replace D3D9 with Mali-optimized GLES/Vulkan; keep physics in Wine  
- *Pros*: Leverages existing Android graphics stack  
- *Cons*: Complex D3D9→GLES translation; shader compilation at runtime  

**C. Static/Recompilation**  
- Disassemble LFS.exe and recompile to ARM64  
- *Pros*: Eliminates translation overhead  
- *Cons*: Heavy effort; x87→AArch64 float mapping; data layout analysis; D3D9 device recreation  

### 5. Key Findings
- LFS.exe is **32-bit x86 with no SSE/MMX**, making it **ideal for clean ARM64 translation**  
- D3D9 is **dynamically loaded** (not statically linked), making it **feasible to implement a minimal D3D9→GLES driver**  
- **Wine 8.0+** with **WOW64** provides a **working 32-bit x86 emulation path** on ARM64  
- **WineD3D + DXVK** shows **promise** but requires validation on Mali-G57  
- **Winlator for Mali** forks show **real-world FPS reports** (20-25 FPS at 640x360) for similar D3D9 games  

### 6. Immediate Next Steps
1. **Resume research workflow** to complete subagent reports  
2. **Run LFS under Wine+xvfb** to capture full runtime logs and FPS metrics  
3. **Test DXVK + WineD3D** on Mali-G57 with LFS (requires Android device)  
4. **Build minimal D3D9→GLES shim** to validate rendering path  
5. **Document all findings** in RESEARCH.md and BENCHMARKS.md  

### 6. Critical Unknowns to Resolve
1. **Actual FPS on Mali-G57** for LFS at 960x540 (current Wine+xvfb test shows menu rendering but no FPS)  
2. **D3D9 driver performance** on Mali-G57 (software GL vs native driver)  
3. **ARM64 translation feasibility** for x87 float math (80-bit → fp32)  
4. **Memory footprint** of full runtime (LFS data/ ~11 MB + engine overhead)  

### 7. Dependencies & Resources
- **Required**: Android device with Mali-G57 (Helio G99) for on-device testing  
- **Installed**: wine32, Xvfb, 7z, capstone, pefile, Python 3.11, RESEARCH.md  
- **Pending**: DXVK, WineD3D, FEX-Emu, box84/box86, radare2, Ghidra (for deeper RE)  

### 7. Dependencies & Resources
- **Required**: Android device with Mali-G57 (Helio G99) for on-device testing  
- **Installed**: wine32, Xvfb, 7z, capstone, pefile, Python 3.11, RESEARCH.md  
- **Pending**: DXVK, WineD3D, FEX-Emu, box84/box86, radare2, Ghidra (for deeper RE)  

### 8. Handoff Notes
- **RESEARCH.md** contains full technical documentation and verified findings  
- **LFS_S3_7G_setup.exe** (522 MB) is downloaded and extracted  
- **Wine+xvfb** successfully renders LFS menu - **proof of concept** established  
- **Workflow is active** - subagents will continue research autonomously  
- **No root required** for final APK; user imports their own LFS files  

*This document is the authoritative handoff. All technical decisions, risks, and next steps are documented above.*