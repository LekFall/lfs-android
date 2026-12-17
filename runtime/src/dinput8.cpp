#include "lfs/dinput8.h"
#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"
#include "lfs/win32.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace lfs {

namespace {

// Fixed GUID for our virtual Android Touch/Gyro Racing Wheel
constexpr uint8_t WHEEL_GUID[16] = {
    0x4C, 0x46, 0x53, 0x41, 0x4E, 0x44, 0x52, 0x4F,
    0x49, 0x44, 0x57, 0x48, 0x45, 0x45, 0x4C, 0x01
};
// GUID_SysMouse = {6F1D2B60-D5A0-11CF-BFC7-444553540000}
constexpr uint8_t MOUSE_GUID[16] = {
    0x60, 0x2B, 0x1D, 0x6F, 0xA0, 0xD5, 0xCF, 0x11,
    0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00
};
// GUID_SysKeyboard = {6F1D2B61-D5A0-11CF-BFC7-444553540000}
constexpr uint8_t KBD_GUID[16] = {
    0x61, 0x2B, 0x1D, 0x6F, 0xA0, 0xD5, 0xCF, 0x11,
    0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00
};

// Map Win32 VK to DirectInput DIK scan code (for keyboard GetDeviceState)
uint8_t vk_to_dik(uint8_t vk) {
    switch (vk) {
        case 0x1B: return 0x01; // ESC
        case '1': return 0x02; case '2': return 0x03; case '3': return 0x04; case '4': return 0x05;
        case 'Q': return 0x10; case 'W': return 0x11; case 'E': return 0x12; case 'R': return 0x13;
        case 'A': return 0x1E; case 'S': return 0x1F; case 'D': return 0x20; case 'F': return 0x21;
        case 'Z': return 0x2C; case 'X': return 0x2D; case 'C': return 0x2E; case 'V': return 0x2F;
        case 0x20: return 0x39; // SPACE
        case 0x0D: return 0x1C; // ENTER
        case 0x10: return 0x2A; // LSHIFT
        case 0x11: return 0x1D; // LCTRL
        case 0x26: return 0xC8; // UP
        case 0x28: return 0xD0; // DOWN
        case 0x25: return 0xCB; // LEFT
        case 0x27: return 0xCD; // RIGHT
        default: return 0;
    }
}

int32_t map_axis(float norm_0_1, int32_t mn, int32_t mx) {
    float c = std::clamp(norm_0_1, 0.0f, 1.0f);
    return static_cast<int32_t>(std::lround(mn + c * static_cast<float>(mx - mn)));
}

} // namespace

DirectInput8Backend::DirectInput8Backend(GuestMemory& mem, ThunkTable& thunks, Win32State& win32)
    : mem_(mem), thunks_(thunks), win32_(win32) {}

uint32_t DirectInput8Backend::build_vtable(
    const std::string& name,
    const std::vector<std::tuple<std::string, uint16_t, std::function<void(ThunkCall&)>, bool>>& methods) {
    uint32_t vt = mem_.alloc_com(static_cast<uint32_t>(methods.size() * 4), 16);
    for (size_t i = 0; i < methods.size(); ++i) {
        const auto& [mname, nargs, fn, cb] = methods[i];
        uint32_t thunk = thunks_.register_thunk("COM::" + name + "::" + mname, nargs, fn, cb);
        mem_.write<uint32_t>(vt + static_cast<uint32_t>(i * 4), thunk);
    }
    return vt;
}

uint32_t DirectInput8Backend::alloc_com_obj(uint32_t vtable_va, uint32_t host_id) {
    uint32_t va = mem_.alloc_com(8, 8);
    mem_.write<uint32_t>(va + 0, vtable_va);
    mem_.write<uint32_t>(va + 4, host_id);
    return va;
}

bool DirectInput8Backend::init() {
    using M = std::tuple<std::string, uint16_t, std::function<void(ThunkCall&)>, bool>;
    auto ok = [](ThunkCall& c) { c.set_ret(0); };
    auto ref1 = [](ThunkCall& c) { c.set_ret(1); };

    auto qi_self = [](ThunkCall& c) {
        if (!c.arg(2)) { c.set_ret(0x80004003u); return; }
        c.mem.write<uint32_t>(c.arg(2), c.arg(0));
        c.set_ret(0);
    };

    // --- IDirectInputDevice8A (32 methods) ---
    vt_dev_ = build_vtable("IDirectInputDevice8A", {
        M{"QueryInterface", 3, qi_self, false},
        M{"AddRef", 1, ref1, false},
        M{"Release", 1, [](ThunkCall& c) { c.set_ret(0); }, false},
        M{"GetCapabilities", 2, [this](ThunkCall& c) { // 3: DIDEVCAPS (44 bytes)
            uint32_t dst = c.arg(1);
            if (dst && c.mem.to_host(dst, 44)) {
                std::memset(c.mem.to_host(dst, 44), 0, 44);
                c.mem.write<uint32_t>(dst + 0, 44);
                c.mem.write<uint32_t>(dst + 4, 0x01);       // DIDC_ATTACHED
                c.mem.write<uint32_t>(dst + 8, 0x00010216); // DI8DEVTYPE_DRIVING | WHEEL
                c.mem.write<uint32_t>(dst + 12, 5);         // dwAxes (Steer, Throttle, Brake, Clutch, Handbrake)
                c.mem.write<uint32_t>(dst + 16, 16);        // dwButtons
                c.mem.write<uint32_t>(dst + 20, 0);         // dwPOVs
            }
            c.set_ret(0);
        }, false},
        M{"EnumObjects", 4, [this](ThunkCall& c) { // 4: EnumObjects(this, lpCallback, pvRef, dwFlags)
            uint32_t id = mem_.read<uint32_t>(c.arg(0) + 4);
            uint32_t cb_fn = c.arg(1), pv_ref = c.arg(2);
            auto it = devices_.find(id);
            if (cb_fn && it != devices_.end() && it->second.kind == DiDeviceKind::Wheel) {
                // Official Microsoft DirectInput8 axis GUIDs (dinput.h):
                //   GUID_XAxis  = A36D02E0 -> LFS bit 0 (lX,  ofs 0)  [Steer]
                //   GUID_YAxis  = A36D02E1 -> LFS bit 1 (lY,  ofs 4)  [Throttle]
                //   GUID_RzAxis = A36D02E3 -> LFS bit 5 (lRz, ofs 20) [Brake]
                //   GUID_Slider = A36D02E4 -> LFS bits 6&7 (rglSlider[0..1], ofs 24&28) [Clutch]
                static const uint8_t GUID_X[16]  = {0xE0,0x02,0x6D,0xA3, 0xF3,0xC9,0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00};
                static const uint8_t GUID_Y[16]  = {0xE1,0x02,0x6D,0xA3, 0xF3,0xC9,0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00};
                static const uint8_t GUID_RZ[16] = {0xE3,0x02,0x6D,0xA3, 0xF3,0xC9,0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00};
                static const uint8_t GUID_SL[16] = {0xE4,0x02,0x6D,0xA3, 0xF3,0xC9,0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00};
                static const uint8_t GUID_BTN[16]= {0xF0,0x02,0x6D,0xA3, 0xF3,0xC9,0xCF,0x11, 0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00};

                // Report standard racing wheel axes (LFS adds 5 axes: lX, lY, lRz, rglSlider[0], rglSlider[1])
                // and auto-assigns: Steer=lX(inv=0), Throttle=lY(inv=1), Brake=lRz(inv=1), Clutch=rglSlider[1](inv=1)
                uint32_t inst = mem_.heap_alloc(320, true);
                struct AxisSpec { uint32_t ofs; uint32_t type; const uint8_t* guid; const char* name; };
                const AxisSpec axes[] = {
                    {0,  0x00000002u | (0 << 8), GUID_X,  "Steering Axis"},
                    {4,  0x00000002u | (1 << 8), GUID_Y,  "Throttle Axis"},
                    {20, 0x00000002u | (2 << 8), GUID_RZ, "Brake Axis"},
                    {24, 0x00000002u | (3 << 8), GUID_SL, "Clutch Axis"},
                };
                for (const auto& a : axes) {
                    std::memset(mem_.to_host(inst, 316), 0, 316);
                    mem_.write<uint32_t>(inst + 0, 316);
                    std::memcpy(mem_.to_host(inst + 4, 16), a.guid, 16);
                    mem_.write<uint32_t>(inst + 20, a.ofs);
                    mem_.write<uint32_t>(inst + 24, a.type);
                    mem_.write_cstr(inst + 32, a.name, 260);
                    if (c.cpu.call_stdcall(cb_fn, {inst, pv_ref}) == 0) break;
                }
                for (uint32_t b = 0; b < 16; ++b) {
                    std::memset(mem_.to_host(inst, 316), 0, 316);
                    mem_.write<uint32_t>(inst + 0, 316);
                    std::memcpy(mem_.to_host(inst + 4, 16), GUID_BTN, 16);
                    mem_.write<uint32_t>(inst + 20, 48 + b);
                    mem_.write<uint32_t>(inst + 24, 0x0000000Cu | (b << 8)); // DIDFT_BUTTON
                    mem_.write_cstr(inst + 32, "Button " + std::to_string(b + 1), 260);
                    if (c.cpu.call_stdcall(cb_fn, {inst, pv_ref}) == 0) break;
                }
                mem_.heap_free(inst);
            }
            c.set_ret(0);
        }, true},
        M{"GetProperty", 3, [this](ThunkCall& c) { // 5
            uint32_t prop = c.arg(1), hdr = c.arg(2);
            uint32_t id = mem_.read<uint32_t>(c.arg(0) + 4);
            auto it = devices_.find(id);
            if (prop == 4 && hdr && it != devices_.end()) { // DIPROP_RANGE
                c.mem.write<int32_t>(hdr + 16, it->second.axis_min);
                c.mem.write<int32_t>(hdr + 20, it->second.axis_max);
            }
            c.set_ret(0);
        }, false},
        M{"SetProperty", 3, [this](ThunkCall& c) { // 6
            uint32_t prop = c.arg(1), hdr = c.arg(2);
            uint32_t id = mem_.read<uint32_t>(c.arg(0) + 4);
            auto it = devices_.find(id);
            if (prop == 4 && hdr && it != devices_.end()) { // DIPROP_RANGE
                it->second.axis_min = c.mem.read<int32_t>(hdr + 16);
                it->second.axis_max = c.mem.read<int32_t>(hdr + 20);
            }
            c.set_ret(0);
        }, false},
        M{"Acquire", 1, ok, false},
        M{"Unacquire", 1, ok, false},
        M{"GetDeviceState", 3, [this](ThunkCall& c) { // 9
            uint32_t id = mem_.read<uint32_t>(c.arg(0) + 4);
            uint32_t cb = c.arg(1), dst = c.arg(2);
            void* raw = c.mem.to_host(dst, cb);
            if (!raw) { c.set_ret(0x80070057u); return; }
            std::memset(raw, 0, cb);

            auto it = devices_.find(id);
            if (it == devices_.end()) { c.set_ret(0); return; }
            InputState st = win32_.get_input_state();

            if (it->second.kind == DiDeviceKind::Keyboard && cb >= 256) {
                auto* keys = static_cast<uint8_t*>(raw);
                for (int vk = 0; vk < 256; ++vk) {
                    if (st.vk_down[vk]) {
                        uint8_t dik = vk_to_dik(static_cast<uint8_t>(vk));
                        if (dik) keys[dik] = 0x80;
                    }
                }
            } else if (it->second.kind == DiDeviceKind::Mouse && cb >= 16) {
                int32_t dx = st.mouse_x - it->second.last_mouse_x;
                int32_t dy = st.mouse_y - it->second.last_mouse_y;
                it->second.last_mouse_x = st.mouse_x;
                it->second.last_mouse_y = st.mouse_y;
                c.mem.write<int32_t>(dst + 0, dx);
                c.mem.write<int32_t>(dst + 4, dy);
                c.mem.write<int32_t>(dst + 8, 0);
                c.mem.write<uint8_t>(dst + 12, st.mouse_left ? 0x80 : 0);
                c.mem.write<uint8_t>(dst + 13, st.mouse_right ? 0x80 : 0);
            } else if (it->second.kind == DiDeviceKind::Wheel && cb >= 80) {
                // DIJOYSTATE (80 bytes) / DIJOYSTATE2 (272 bytes):
                // Standard DirectInput racing wheel polarity (matches LFS default invert=1 on pedals):
                //   lX(0)           = Steer     [0=left, 32768=center, 65535=right] (invert=0)
                //   lY(4)           = Throttle  [65535=released 0%, 0=pressed 100%] (invert=1)
                //   lZ(8)           = Handbrake [65535=released 0%, 0=pressed 100%] (aux)
                //   lRz(20)         = Brake     [65535=released 0%, 0=pressed 100%] (invert=1)
                //   rglSlider[0](24)= Clutch    [65535=released 0%, 0=pressed 100%] (invert=1)
                //   rglSlider[1](28)= Clutch    [65535=released 0%, 0=pressed 100%] (LFS default Clutch slot 7)
                //   rgdwPOV[0..3](32..44) = -1, rgbButtons[0..15](48..63)
                int32_t mn = it->second.axis_min;
                int32_t mx = it->second.axis_max;
                c.mem.write<int32_t>(dst + 0,  map_axis((st.steer + 1.0f) * 0.5f, mn, mx));
                c.mem.write<int32_t>(dst + 4,  map_axis(1.0f - st.throttle, mn, mx));
                c.mem.write<int32_t>(dst + 8,  map_axis(1.0f - st.handbrake, mn, mx));
                c.mem.write<int32_t>(dst + 12, map_axis(0.5f, mn, mx));
                c.mem.write<int32_t>(dst + 16, map_axis(0.5f, mn, mx));
                c.mem.write<int32_t>(dst + 20, map_axis(1.0f - st.brake, mn, mx));
                c.mem.write<int32_t>(dst + 24, map_axis(1.0f - st.clutch, mn, mx));
                c.mem.write<int32_t>(dst + 28, map_axis(1.0f - st.clutch, mn, mx));
                for (int p = 0; p < 4; ++p) c.mem.write<uint32_t>(dst + 32 + p * 4, 0xFFFFFFFFu);
                for (uint32_t b = 0; b < 16; ++b) {
                    c.mem.write<uint8_t>(dst + 48 + b, (st.buttons & (1u << b)) ? 0x80 : 0);
                }
            }
            c.set_ret(0);
        }, false},
        M{"GetDeviceData", 5, [](ThunkCall& c) { // 10
            if (c.arg(3)) c.mem.write<uint32_t>(c.arg(3), 0);
            c.set_ret(0);
        }, false},
        M{"SetDataFormat", 2, ok, false},
        M{"SetEventNotification", 2, ok, false},
        M{"SetCooperativeLevel", 3, ok, false},
        M{"GetObjectInfo", 4, ok, false},
        M{"GetDeviceInfo", 2, ok, false},
        M{"RunControlPanel", 3, ok, false},
        M{"Initialize", 4, ok, false},
        M{"CreateEffect", 5, [](ThunkCall& c) { c.set_ret(0x80004001u); }, false},
        M{"EnumEffects", 4, ok, false},
        M{"GetEffectInfo", 3, ok, false},
        M{"GetForceFeedbackState", 2, ok, false},
        M{"SendForceFeedbackCommand", 2, ok, false},
        M{"EnumCreatedEffectObjects", 4, ok, false},
        M{"Escape", 2, ok, false},
        M{"Poll", 1, ok, false},
        M{"SendDeviceData", 5, ok, false},
        M{"EnumEffectsInFile", 5, ok, false},
        M{"WriteEffectToFile", 5, ok, false},
        M{"BuildActionMap", 4, ok, false},
        M{"SetActionMap", 4, ok, false},
        M{"GetImageInfo", 2, ok, false},
    });

    // --- IDirectInput8A (11 methods) ---
    vt_di8_ = build_vtable("IDirectInput8A", {
        M{"QueryInterface", 3, qi_self, false},
        M{"AddRef", 1, ref1, false},
        M{"Release", 1, [](ThunkCall& c) { c.set_ret(0); }, false},
        M{"CreateDevice", 4, [this](ThunkCall& c) { // 3: (this, rguid, lplpDev, pUnkOuter)
            const uint8_t* guid = static_cast<const uint8_t*>(c.arg_ptr(1, 16));
            uint32_t pp_dev = c.arg(2);
            DiDeviceKind kind = DiDeviceKind::Wheel;
            if (guid && std::memcmp(guid, KBD_GUID, 16) == 0) kind = DiDeviceKind::Keyboard;
            else if (guid && std::memcmp(guid, MOUSE_GUID, 16) == 0) kind = DiDeviceKind::Mouse;

            uint32_t id = next_id_++;
            DiDeviceObj dev;
            dev.id = id;
            dev.kind = kind;
            dev.guest_va = alloc_com_obj(vt_dev_, id);
            devices_[id] = dev;
            if (pp_dev) c.mem.write<uint32_t>(pp_dev, dev.guest_va);
            std::fprintf(stderr, "[DINPUT8] CreateDevice(kind=%d) -> 0x%08x\n", static_cast<int>(kind), dev.guest_va);
            c.set_ret(0);
        }, false},
        M{"EnumDevices", 5, [this](ThunkCall& c) { // 4: (this, dwDevType, lpCallback, pvRef, dwFlags)
            uint32_t dev_type = c.arg(1), cb_fn = c.arg(2), pv_ref = c.arg(3);
            // DI8DEVCLASS_ALL(0) or DI8DEVCLASS_GAMECTRL(4) -> enumerate our Android Touch Wheel!
            if (cb_fn && (dev_type == 0 || dev_type == 4)) {
                // DIDEVICEINSTANCEA (580 bytes)
                uint32_t inst = mem_.heap_alloc(600, true);
                mem_.write<uint32_t>(inst + 0, 580);
                std::memcpy(mem_.to_host(inst + 4, 16), WHEEL_GUID, 16);
                std::memcpy(mem_.to_host(inst + 20, 16), WHEEL_GUID, 16);
                mem_.write<uint32_t>(inst + 36, 0x00010216); // DI8DEVTYPE_DRIVING | WHEEL
                mem_.write_cstr(inst + 40, "LFS Android Touch Wheel", 260);
                mem_.write_cstr(inst + 300, "LFS Android Touch Wheel", 260);
                c.cpu.call_stdcall(cb_fn, {inst, pv_ref});
                mem_.heap_free(inst);
            }
            c.set_ret(0);
        }, true},
        M{"GetDeviceStatus", 2, ok, false},
        M{"RunControlPanel", 3, ok, false},
        M{"Initialize", 3, ok, false},
        M{"FindDevice", 4, [](ThunkCall& c) { c.set_ret(0x80070002u); }, false},
        M{"EnumDevicesBySemantics", 6, ok, false},
        M{"ConfigureDevices", 5, ok, false},
    });

    di8_obj_va_ = alloc_com_obj(vt_di8_, 1);

    thunks_.register_thunk(make_import_key("DINPUT8.DLL", "DirectInput8Create"), 5, [this](ThunkCall& c) {
        if (c.arg(3)) c.mem.write<uint32_t>(c.arg(3), di8_obj_va_);
        std::fprintf(stderr, "[DINPUT8] DirectInput8Create -> 0x%08x\n", di8_obj_va_);
        c.set_ret(0);
    });
    return true;
}

} // namespace lfs
