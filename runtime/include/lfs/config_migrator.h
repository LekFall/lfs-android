#pragma once

#include <string>

namespace lfs {

enum class GraphicsProfile : int {
    Performance = 0,
    Balanced = 1,
    Quality = 2
};

struct LaunchConfigOptions {
    GraphicsProfile graphics_profile = GraphicsProfile::Balanced;
    bool apply_graphics_profile = false; // Update graphics keys in cfg.txt
    bool auto_clutch = true;             // Ensure Auto Clutch ON in .ply files
    int gearbox_mode = -1;               // -1=keep, 0=Auto, 1=Sequential
    bool enable_outgauge = true;         // Enable loopback OutGauge (if currently disabled) for auto Menu/Drive HUD
    bool enable_outsim = false;          // Enable loopback OutSim (used by automated physics verification)
};

struct ConfigMigrationReport {
    bool repaired_con = false;
    int updated_ply_count = 0;
    bool updated_cfg = false;
};

// Non-destructive pre-launch configuration preparation & legacy migration:
// - Repairs broken alpha.1..5 LFS_Android_Touch_Wheel.con axis mappings without wiping user bindings
// - Syncs Auto Clutch & Automatic/Manual gearbox preference into existing .ply driver files
// - Applies graphics profile & enables loopback OutGauge telemetry in cfg.txt while preserving user profile/language
ConfigMigrationReport prepare_game_config(const std::string& game_dir, const LaunchConfigOptions& opts);

} // namespace lfs
