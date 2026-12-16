#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace lfs {

class GuestMemory;
class ThunkTable;
class Win32State;

enum class DiDeviceKind {
    Keyboard,
    Mouse,
    Wheel
};

struct DiDeviceObj {
    uint32_t id = 0;
    uint32_t guest_va = 0;
    DiDeviceKind kind = DiDeviceKind::Wheel;
    int32_t axis_min = 0;
    int32_t axis_max = 65535;
    int32_t last_mouse_x = 0;
    int32_t last_mouse_y = 0;
};

class DirectInput8Backend {
public:
    DirectInput8Backend(GuestMemory& mem, ThunkTable& thunks, Win32State& win32);

    bool init();

private:
    uint32_t build_vtable(const std::string& name,
                          const std::vector<std::tuple<std::string, uint16_t, std::function<void(struct ThunkCall&)>, bool>>& methods);
    uint32_t alloc_com_obj(uint32_t vtable_va, uint32_t host_id);

    GuestMemory& mem_;
    ThunkTable& thunks_;
    Win32State& win32_;

    uint32_t vt_di8_ = 0;
    uint32_t vt_dev_ = 0;
    uint32_t di8_obj_va_ = 0;
    uint32_t next_id_ = 1;
    std::unordered_map<uint32_t, DiDeviceObj> devices_;
};

} // namespace lfs
