#include "lfs/config_migrator.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lfs {

namespace fs = std::filesystem;

namespace {

int16_t rd_i16(const std::vector<uint8_t>& b, size_t off) {
    uint16_t v = static_cast<uint16_t>(b[off]) | (static_cast<uint16_t>(b[off + 1]) << 8);
    return static_cast<int16_t>(v);
}

int32_t rd_i32(const std::vector<uint8_t>& b, size_t off) {
    uint32_t v = static_cast<uint32_t>(b[off]) |
                 (static_cast<uint32_t>(b[off + 1]) << 8) |
                 (static_cast<uint32_t>(b[off + 2]) << 16) |
                 (static_cast<uint32_t>(b[off + 3]) << 24);
    return static_cast<int32_t>(v);
}

void wr_i16(std::vector<uint8_t>& b, size_t off, int16_t val) {
    uint16_t v = static_cast<uint16_t>(val);
    b[off] = static_cast<uint8_t>(v & 0xFF);
    b[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}

void wr_i32(std::vector<uint8_t>& b, size_t off, int32_t val) {
    uint32_t v = static_cast<uint32_t>(val);
    b[off] = static_cast<uint8_t>(v & 0xFF);
    b[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    b[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    b[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

bool read_file_bytes(const fs::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return true;
}

bool write_file_atomic(const fs::path& p, const void* data, size_t len) {
    fs::path tmp = p;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(static_cast<const char*>(data), static_cast<std::streamsize>(len));
        if (!f.good()) return false;
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    if (ec) {
        fs::remove(p, ec);
        ec.clear();
        fs::rename(tmp, p, ec);
    }
    return !ec;
}

// Repair broken LFS_Android_Touch_Wheel.con from alpha.1..alpha.5:
// Verified LFSCON v6 (384 bytes) layout from LFS.exe 0x509ef0..0x50a50a:
//   0x0000: "LFSCON\0\x06"
//   0x0008: float wheel_turn_deg (e.g. 270.0f)
//   0x000c: int32 thr_brk_mode (0=combined, 1=separate, 2=buttons)
//   0x0010: int32 clutch_mode  (0=axis, 1=button)
//   0x0014: int32 handbrk_mode (0=axis, 1=button)
//   0x0030..0x0123: 61 button slots x 4 bytes (int16 wheel_btn, int16 key_vk)
//     slot 6 (0x0048): Shift Up   (default btn 4 = Button 5, key 'S')
//     slot 7 (0x004c): Shift Down (default btn 5 = Button 6, key 'X')
//     slot 9 (0x0054): Handbrake  (default btn 0 = Button 1, key 'Q')
//   0x0124: int32 num_axes (11)
//   0x0128..0x017f: 11 axis slots x 8 bytes (int16 axis_idx, int16 invert, int16 hi_pct, int16 lo_pct)
//     slot 0 (0x0128): Steer       -> (0, 0, 100, 0)
//     slot 1 (0x0130): Combined    -> (1, 1, 95, 5)
//     slot 2 (0x0138): Throttle    -> (1, 1, 95, 5)
//     slot 3 (0x0140): Brake       -> (2, 1, 95, 5)  [was -1 in alpha.1..5!]
//     slot 7 (0x0160): Clutch      -> (4, 1, 65, 5)
//     slot 8 (0x0168): Handbrake   -> (-1, 0, 95, 5)
bool repair_legacy_con(const fs::path& con_path) {
    std::vector<uint8_t> buf;
    if (!read_file_bytes(con_path, buf)) return false;
    if (buf.size() < 384) return false;
    if (std::memcmp(buf.data(), "LFSCON\0\x06", 8) != 0) return false;
    if (rd_i32(buf, 0x0124) != 11) return false;

    int32_t thr_brk_mode = rd_i32(buf, 0x000c);
    int32_t handbrk_mode = rd_i32(buf, 0x0014);
    int16_t steer_ax = rd_i16(buf, 0x0128), steer_inv = rd_i16(buf, 0x012a);
    int16_t thr_ax   = rd_i16(buf, 0x0138), thr_inv   = rd_i16(buf, 0x013a);
    int16_t brk_ax   = rd_i16(buf, 0x0140), brk_inv   = rd_i16(buf, 0x0142);
    int16_t cl_ax    = rd_i16(buf, 0x0160), cl_inv    = rd_i16(buf, 0x0162);

    bool broken = (thr_brk_mode != 1) || (handbrk_mode != 1) ||
                  (steer_ax != 0 || steer_inv != 0) ||
                  (thr_ax != 1 || thr_inv != 1) ||
                  (brk_ax != 2 || brk_inv != 1) ||
                  (cl_ax != 4 || cl_inv != 1);

    if (!broken) return false;

    wr_i32(buf, 0x000c, 1); // Separate throttle/brake axes
    wr_i32(buf, 0x0010, 0); // Analog clutch axis (rests at 65535 -> 0% when released; Auto Clutch handles shifting)
    wr_i32(buf, 0x0014, 1); // Handbrake button (Button 1 / bit 0)

    auto set_slot = [&](int slot, int16_t ax, int16_t inv, int16_t hi, int16_t lo) {
        size_t o = 0x0128 + static_cast<size_t>(slot) * 8;
        wr_i16(buf, o + 0, ax);
        wr_i16(buf, o + 2, inv);
        wr_i16(buf, o + 4, hi);
        wr_i16(buf, o + 6, lo);
    };
    set_slot(0, 0, 0, 100, 0);  // Steer (lX)
    set_slot(1, 1, 1, 95, 5);   // Combined fallback (lY)
    set_slot(2, 1, 1, 95, 5);   // Throttle (lY, inverted)
    set_slot(3, 2, 1, 95, 5);   // Brake (lRz -> LFS axis 2, inverted)
    set_slot(7, 4, 1, 65, 5);   // Clutch (rglSlider[1] -> LFS axis 4, inverted)
    set_slot(8, -1, 0, 95, 5);  // Handbrake axis unassigned (using Button 1)

    // Ensure core wheel buttons are bound if missing (-1), without overwriting custom user bindings
    if (rd_i16(buf, 0x0048) < 0) wr_i16(buf, 0x0048, 4); // Shift Up = Button 5 (bit 4)
    if (rd_i16(buf, 0x004c) < 0) wr_i16(buf, 0x004c, 5); // Shift Down = Button 6 (bit 5)
    if (rd_i16(buf, 0x0054) < 0) wr_i16(buf, 0x0054, 0); // Handbrake = Button 1 (bit 0)

    if (write_file_atomic(con_path, buf.data(), buf.size())) {
        std::fprintf(stderr,
            "[CONFIG] Repaired legacy %s (thr_brk=%d->1, brk_ax=%d->2, thr_inv=%d->1, cl_ax=%d->4)\n",
            con_path.filename().string().c_str(), thr_brk_mode, brk_ax, thr_inv, cl_ax);
        return true;
    }
    return false;
}

// Sync Auto Clutch (offset 0x0013) and Gear Shift Mode (offset 0x0012: 0=Auto, 1=Sequential)
// into existing LFSPLY v7 driver profiles without touching driver name, license, or stats.
int sync_ply_files(const fs::path& misc_dir, const LaunchConfigOptions& opts) {
    std::error_code ec;
    if (!fs::is_directory(misc_dir, ec)) return 0;

    int updated = 0;
    for (const auto& entry : fs::directory_iterator(misc_dir, ec)) {
        if (!entry.is_regular_file()) continue;
        if (entry.path().extension() != ".ply") continue;
        std::vector<uint8_t> buf;
        if (!read_file_bytes(entry.path(), buf)) continue;
        if (buf.size() < 32) continue;
        if (std::memcmp(buf.data(), "LFSPLY\0\x07", 8) != 0) continue;

        bool changed = false;
        uint8_t want_clutch = opts.auto_clutch ? 1 : 0;
        if (buf[0x0013] != want_clutch) {
            buf[0x0013] = want_clutch;
            changed = true;
        }
        if (opts.gearbox_mode == 0 || opts.gearbox_mode == 1) {
            uint8_t want_gear = static_cast<uint8_t>(opts.gearbox_mode);
            if (buf[0x0012] != want_gear) {
                buf[0x0012] = want_gear;
                changed = true;
            }
        }
        if (changed && write_file_atomic(entry.path(), buf.data(), buf.size())) {
            std::fprintf(stderr, "[CONFIG] Synced %s (gear_mode=%u, auto_clutch=%u)\n",
                         entry.path().filename().string().c_str(),
                         static_cast<unsigned>(buf[0x0012]),
                         static_cast<unsigned>(buf[0x0013]));
            ++updated;
        }
    }
    return updated;
}

// Ordered key-value store preserving existing cfg.txt structure and user values
struct CfgFile {
    std::vector<std::pair<std::string, std::string>> lines; // (key, value) or ("", raw_line)
    bool dirty = false;

    static bool split_cfg_line(const std::string& line, std::string& key, std::string& val) {
        // Known LFS cfg.txt keys that contain spaces are matched against a prefix list
        static const char* const kPrefixes[] = {
            "Version", "Welcome U", "Control Mode", "Screen Info",
            "Shadow Mode", "Dynamic Reflections", "Dynamic Lod", "Main LOD", "Dust LOD",
            "Half Tex Res", "Mirror Internal", "Mirror External", "Mirror AA",
            "No Trees", "No Flags", "Filter AF", "Antialiasing", "Sky Res",
            "OutGauge Mode", "OutGauge Delay", "OutGauge IP", "OutGauge Port", "OutGauge ID",
            "OutSim Mode", "OutSim Delay", "OutSim IP", "OutSim Port", "OutSim ID", "OutSim Opts",
            "Ply Name", "Language", "Selected Car", "Map Name", "Show FPS",
        };
        for (const char* pref : kPrefixes) {
            size_t plen = std::strlen(pref);
            if (line.size() > plen && line.compare(0, plen, pref) == 0 && line[plen] == ' ') {
                key = pref;
                val = line.substr(plen + 1);
                return true;
            }
        }
        return false;
    }

    bool load(const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        if (!f) return false;
        std::string raw;
        while (std::getline(f, raw)) {
            if (!raw.empty() && raw.back() == '\r') raw.pop_back();
            std::string k, v;
            if (split_cfg_line(raw, k, v)) {
                lines.emplace_back(std::move(k), std::move(v));
            } else {
                lines.emplace_back("", std::move(raw));
            }
        }
        return true;
    }

    std::string get(const std::string& key) const {
        for (const auto& kv : lines) {
            if (kv.first == key) return kv.second;
        }
        return {};
    }

    void set(const std::string& key, const std::string& val) {
        for (auto& kv : lines) {
            if (kv.first == key) {
                if (kv.second != val) {
                    kv.second = val;
                    dirty = true;
                }
                return;
            }
        }
        lines.emplace_back(key, val);
        dirty = true;
    }

    bool save(const fs::path& p) const {
        std::string out;
        out.reserve(lines.size() * 32);
        for (const auto& kv : lines) {
            if (!kv.first.empty()) {
                out += kv.first;
                out += ' ';
                out += kv.second;
            } else {
                out += kv.second;
            }
            out += "\r\n";
        }
        return write_file_atomic(p, out.data(), out.size());
    }
};

void apply_profile_keys(CfgFile& cfg, GraphicsProfile prof) {
    switch (prof) {
        case GraphicsProfile::Performance:
            cfg.set("Screen Info", "0 60 640 480");
            cfg.set("Shadow Mode", "1");
            cfg.set("Dynamic Reflections", "0");
            cfg.set("Dynamic Lod", "0.35");
            cfg.set("Main LOD", "0.75");
            cfg.set("Dust LOD", "0.50");
            cfg.set("Half Tex Res", "1");
            cfg.set("Mirror Internal", "1");
            cfg.set("Mirror External", "0");
            cfg.set("Mirror AA", "0");
            cfg.set("No Trees", "1");
            cfg.set("No Flags", "1");
            cfg.set("Filter AF", "2");
            cfg.set("Antialiasing", "0");
            cfg.set("Sky Res", "1");
            break;
        case GraphicsProfile::Balanced:
            cfg.set("Screen Info", "0 60 854 480");
            cfg.set("Shadow Mode", "2");
            cfg.set("Dynamic Reflections", "8");
            cfg.set("Dynamic Lod", "0.50");
            cfg.set("Main LOD", "1.00");
            cfg.set("Dust LOD", "1.00");
            cfg.set("Half Tex Res", "0");
            cfg.set("Mirror Internal", "1");
            cfg.set("Mirror External", "1");
            cfg.set("Mirror AA", "0");
            cfg.set("No Trees", "1");
            cfg.set("No Flags", "1");
            cfg.set("Filter AF", "8");
            cfg.set("Antialiasing", "0");
            cfg.set("Sky Res", "2");
            break;
        case GraphicsProfile::Quality:
            cfg.set("Screen Info", "0 60 1280 720");
            cfg.set("Shadow Mode", "2");
            cfg.set("Dynamic Reflections", "32");
            cfg.set("Dynamic Lod", "1.00");
            cfg.set("Main LOD", "1.00");
            cfg.set("Dust LOD", "1.00");
            cfg.set("Half Tex Res", "0");
            cfg.set("Mirror Internal", "1");
            cfg.set("Mirror External", "1");
            cfg.set("Mirror AA", "1");
            cfg.set("No Trees", "0");
            cfg.set("No Flags", "0");
            cfg.set("Filter AF", "8");
            cfg.set("Antialiasing", "0");
            cfg.set("Sky Res", "2");
            break;
    }
}

} // namespace

ConfigMigrationReport prepare_game_config(const std::string& game_dir, const LaunchConfigOptions& opts) {
    ConfigMigrationReport rep;
    if (game_dir.empty()) return rep;

    fs::path root(game_dir);
    fs::path misc_dir = root / "data" / "misc";

    // 1. Repair broken legacy .con from alpha.1..alpha.5 (if present; clean installs let LFS.exe generate it)
    fs::path con_path = misc_dir / "LFS_Android_Touch_Wheel.con";
    std::error_code ec;
    if (fs::is_regular_file(con_path, ec)) {
        rep.repaired_con = repair_legacy_con(con_path);
    }

    // 2. Sync Auto Clutch & Automatic/Manual gearbox into existing .ply files
    rep.updated_ply_count = sync_ply_files(misc_dir, opts);

    // 3. Patch cfg.txt non-destructively (only when cfg.txt exists OR OutGauge/OutSim/profile needed)
    fs::path cfg_path = root / "cfg.txt";
    CfgFile cfg;
    bool existed = fs::is_regular_file(cfg_path, ec) && cfg.load(cfg_path);

    if (!existed) {
        // Minimal clean-start cfg.txt: preserves full LFS first-run setup (Welcome U 1) while
        // applying the selected graphics profile and enabling loopback OutGauge for auto HUD mode!
        cfg.set("Version", "0.7G");
        cfg.set("Welcome U", "1");
        cfg.set("Control Mode", "0 1");
        apply_profile_keys(cfg, opts.graphics_profile);
    } else {
        // Ensure Wheel/Joystick control mode is active (second int = 1)
        std::string cm = cfg.get("Control Mode");
        if (cm.empty() || cm.find(" 1") == std::string::npos) {
            cfg.set("Control Mode", "0 1");
        }
        if (opts.apply_graphics_profile) {
            apply_profile_keys(cfg, opts.graphics_profile);
        }
    }

    if (opts.enable_outgauge) {
        std::string og = cfg.get("OutGauge Mode");
        if (og.empty() || og == "0") {
            cfg.set("OutGauge Mode", "1");
            cfg.set("OutGauge Delay", "5");
            cfg.set("OutGauge IP", "127.0.0.1");
            cfg.set("OutGauge Port", "30000");
        }
    }
    if (opts.enable_outsim) {
        std::string os = cfg.get("OutSim Mode");
        if (os.empty() || os == "0") {
            cfg.set("OutSim Mode", "1");
            cfg.set("OutSim Delay", "1");
            cfg.set("OutSim IP", "127.0.0.1");
            cfg.set("OutSim Port", "30001");
            cfg.set("OutSim Opts", "0");
        }
    }

    if (cfg.dirty && cfg.save(cfg_path)) {
        rep.updated_cfg = true;
        std::fprintf(stderr, "[CONFIG] Updated cfg.txt (existed=%d, profile=%d, outgauge=%d, outsim=%d)\n",
                     existed ? 1 : 0, static_cast<int>(opts.graphics_profile),
                     opts.enable_outgauge ? 1 : 0, opts.enable_outsim ? 1 : 0);
    }

    return rep;
}

} // namespace lfs
