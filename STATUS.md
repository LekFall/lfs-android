# STATUS.md

Updated: 2026-12-17 12:16 +07 (`v0.1.0-alpha.6`)

## Done (`v0.1.0-alpha.6` — Out-of-the-box Experience)
- **Analyzed Real Helio G99 `alpha.5` Diagnostics (`lfs_android_diag_20261217_114425.zip`)**:
  - Confirmed ARM64 Flat 4 GiB Arena + Native Inline FP64 TCG JIT ran cleanly on real Infinix X676C (`MT6789V/CD`, Cortex-A76, `base=0x7addec7000`, `f=1` boot `665.2 ms`, `mhz=1500`, `40` cached Mali-G57 shader binaries, user reached Main Menu/Solo with `Ply Name LekFal`, `Language Russian`, `XF GTI`).
  - Added log rotation (`lfs_runtime_prev.log`) so quick re-launches never lose 3D driving telemetry on export.
- **Root-Cause Control Fixes (`runtime/src/dinput8.cpp`, `runtime/src/config_migrator.cpp`)**:
  - Fixed `GUID_RzAxis` typo (`0xE5 -> 0xE3`) so LFS automatically enumerates & maps `Brake` to `lRz` (axis 2) instead of leaving it unassigned (`-1`).
  - Fixed DirectInput pedal polarity (`1.0f - val`: `65535 = released 0%`, `0 = pressed 100%`) across `lY` (Throttle), `lRz` (Brake), `rglSlider[0..1]` (Clutch), `lZ` (Handbrake) matching LFS's built-in `invert = 1` defaults — eliminating self-pressing 100% gas, stuck clutch, and broken brake/handbrake on clean installs with zero manual calibration.
  - Added non-destructive `prepare_game_config()` repairing legacy broken `alpha.1..5` `LFS_Android_Touch_Wheel.con` axis/mode slots without deleting user bindings/profiles, syncing `Auto Clutch` (ON by default) and `Automatic / Manual` gearbox into `.ply` files, applying `Performance / Balanced / Quality` graphics profiles, and enabling loopback `OutGauge`.
- **Automatic Menu ↔ Driving HUD Switching & Full Mobile UI Redesign (`win32_misc.cpp`, `MainActivity.kt`, `GameActivity.kt`, `TouchControlsView.kt`, `DeviceProfile.kt`, `SettingsStore.kt`)**:
  - Passive zero-overhead `OutGauge`/`OutSim` decoding + Win32 `ShowCursor` tracking automatically switches between full-screen `MENU TOUCH` and clutter-free `DRIVE MODE` (with live Gear/Speed telemetry badge and compact corner `☰`/`⏸`/`CAM`).
  - Redesigned modern minimalist LFS-styled Android launcher with hardware auto-detection (`DeviceProfileDetector`), `Performance` / `Balanced` / `Quality` profiles, real SAF file-import progress bar, and full sensitivity/deadzone/size/opacity/layout customization.
  - Upgraded driving controls: continuous angular-delta Virtual Touch Wheel with smooth spring-back, orientation-aware (`ROTATION_90`/`270`) smoothed Tilt steering with calibration & deadzone, responsive progressive pedals, independent multitouch (`Steer + Gas + Shift/Handbrake`), `D/+` & `R/-` paddles, edge-to-edge fullscreen cutout support, and in-game loading banner.
- **Verified End-to-End Clean-Config Driving Test & Zero Perf Regression**:
  - `test_core` **8/8 PASSED** (both Flat Arena & SoftMMU fallback, including legacy `.con` repair, `.ply` sync, `cfg.txt` preservation, and `OutGauge`/auto-HUD); `test_shaders` **38/38 PASSED**; `test_d3d9_modes` **ALL PASSED**.
  - Full 8-step clean-config test on unmodified `LFS.exe` verified via `OutSim` + `OutGauge`: idle `950 RPM / 0.00 km/h / thr=0.05 / brk=0.00 / cl=0.00` → `N → 1st → 2nd` → acceleration `0 → 87.14 km/h` (`>330 m` real coordinate movement `(-60.22, 111.38) → (34.62, 428.38)`) → simultaneous throttle + steering turn (`hdg -0.041 → -2.149 rad`) → full brake + handbrake to `0.00 km/h` stop → `ESC` pause auto-switch (`drv=1 → 0`). Zero CPU regression vs `alpha.5` (`0.45–0.85 ms/tick` solo).

## Next Priorities
1. Validate `v0.1.0-alpha.6` out-of-the-box driving & real Helio G99 FPS telemetry on Infinix X676C (`lfs_runtime.log` + `lfs_runtime_prev.log`).
