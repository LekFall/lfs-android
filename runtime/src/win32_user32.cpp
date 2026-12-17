#include "lfs/win32.h"
#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"

#include <cstdio>
#include <cstring>

namespace lfs {

namespace {

constexpr uint32_t WM_CREATE        = 0x0001;
constexpr uint32_t WM_DESTROY       = 0x0002;
constexpr uint32_t WM_SIZE          = 0x0005;
constexpr uint32_t WM_ACTIVATE      = 0x0006;
constexpr uint32_t WM_SETFOCUS      = 0x0007;
constexpr uint32_t WM_PAINT         = 0x000F;
constexpr uint32_t WM_CLOSE         = 0x0010;
constexpr uint32_t WM_QUIT          = 0x0012;
constexpr uint32_t WM_ACTIVATEAPP   = 0x001C;
constexpr uint32_t WM_SETCURSOR     = 0x0020;
constexpr uint32_t WM_KEYDOWN       = 0x0100;
constexpr uint32_t WM_KEYUP         = 0x0101;
constexpr uint32_t WM_CHAR          = 0x0102;
constexpr uint32_t WM_MOUSEMOVE     = 0x0200;
constexpr uint32_t WM_LBUTTONDOWN   = 0x0201;
constexpr uint32_t WM_LBUTTONUP     = 0x0202;
constexpr uint32_t WM_RBUTTONDOWN   = 0x0204;
constexpr uint32_t WM_RBUTTONUP     = 0x0205;

std::string w2a(const std::u16string& w) {
    std::string out;
    out.reserve(w.size());
    for (char16_t c : w) out.push_back(c < 128 ? static_cast<char>(c) : '?');
    return out;
}

uint32_t vk_to_scancode(uint8_t vk) {
    switch (vk) {
        case 0x1B: return 0x01; // ESC
        case 0x0D: return 0x1C; // ENTER
        case 0x20: return 0x39; // SPACE
        case 0x08: return 0x0E; // BACKSPACE
        case 0x09: return 0x0F; // TAB
        case 0x10: return 0x2A; // SHIFT
        case 0x11: return 0x1D; // CTRL
        case 0x25: return 0x4B; // LEFT
        case 0x26: return 0x48; // UP
        case 0x27: return 0x4D; // RIGHT
        case 0x28: return 0x50; // DOWN
        case '1': return 0x02; case '2': return 0x03; case '3': return 0x04; case '4': return 0x05;
        case 'Q': return 0x10; case 'W': return 0x11; case 'E': return 0x12; case 'R': return 0x13;
        case 'A': return 0x1E; case 'S': return 0x1F; case 'D': return 0x20; case 'F': return 0x21;
        case 'Z': return 0x2C; case 'X': return 0x2D; case 'C': return 0x2E; case 'V': return 0x2F;
        default: return 0;
    }
}

} // namespace

void Win32State::post_message(uint32_t hwnd, uint32_t msg, uint32_t wparam, uint32_t lparam) {
    std::lock_guard<std::mutex> lock(mtx_);
    Win32Msg m;
    m.hwnd = hwnd ? hwnd : main_hwnd_;
    m.message = msg;
    m.wparam = wparam;
    m.lparam = lparam;
    m.time = get_tick_ms();
    {
        std::lock_guard<std::mutex> il(input_mtx_);
        m.pt_x = input_.mouse_x;
        m.pt_y = input_.mouse_y;
    }
    msg_queue_.push_back(m);
}

void Win32State::post_key_event(uint8_t vk, bool down, uint32_t char_code) {
    {
        std::lock_guard<std::mutex> il(input_mtx_);
        input_.vk_down[vk] = down ? 1 : 0;
    }
    uint32_t scan = vk_to_scancode(vk);
    uint32_t lp = (scan << 16) | (down ? 1u : 0xC0000001u);
    post_message(main_hwnd_, down ? WM_KEYDOWN : WM_KEYUP, vk, lp);
    if (down) {
        uint32_t ch = char_code;
        if (ch == 0 && (vk == 0x1B || vk == 0x0D || vk == 0x20 || vk == 0x08)) {
            ch = vk;
        }
        if (ch != 0) {
            post_message(main_hwnd_, WM_CHAR, ch, (scan << 16) | 1u);
        }
    }
}

void Win32State::post_mouse_move(int32_t x, int32_t y) {
    uint32_t wparam = 0;
    {
        std::lock_guard<std::mutex> il(input_mtx_);
        input_.mouse_x = x;
        input_.mouse_y = y;
        if (input_.mouse_left) wparam |= 0x0001;
        if (input_.mouse_right) wparam |= 0x0002;
    }
    uint32_t lparam = (static_cast<uint32_t>(y & 0xFFFF) << 16) | static_cast<uint32_t>(x & 0xFFFF);
    post_message(main_hwnd_, WM_MOUSEMOVE, wparam, lparam);
}

void Win32State::post_mouse_button(int button, bool down, int32_t x, int32_t y) {
    uint32_t wparam = 0;
    {
        std::lock_guard<std::mutex> il(input_mtx_);
        input_.mouse_x = x;
        input_.mouse_y = y;
        if (button == 0) {
            input_.mouse_left = down;
            input_.vk_down[0x01] = down ? 1 : 0; // VK_LBUTTON
        } else {
            input_.mouse_right = down;
            input_.vk_down[0x02] = down ? 1 : 0; // VK_RBUTTON
        }
        if (input_.mouse_left) wparam |= 0x0001;
        if (input_.mouse_right) wparam |= 0x0002;
    }
    uint32_t lparam = (static_cast<uint32_t>(y & 0xFFFF) << 16) | static_cast<uint32_t>(x & 0xFFFF);
    if (down) {
        // Move cursor to tap coordinates first so single-finger menu taps immediately hover + click!
        post_message(main_hwnd_, WM_MOUSEMOVE, wparam & ~((button == 0) ? 1u : 2u), lparam);
    }
    uint32_t msg = (button == 0) ? (down ? WM_LBUTTONDOWN : WM_LBUTTONUP)
                                 : (down ? WM_RBUTTONDOWN : WM_RBUTTONUP);
    post_message(main_hwnd_, msg, wparam, lparam);
}

void Win32State::post_quit() {
    post_message(main_hwnd_, WM_CLOSE, 0, 0);
    post_message(main_hwnd_, WM_QUIT, 0, 0);
}

void Win32State::update_input_state(const InputState& st) {
    std::lock_guard<std::mutex> il(input_mtx_);
    input_.steer = st.steer;
    input_.throttle = st.throttle;
    input_.brake = st.brake;
    input_.clutch = st.clutch;
    input_.handbrake = st.handbrake;
    input_.buttons = st.buttons;
}

InputState Win32State::get_input_state() const {
    std::lock_guard<std::mutex> il(input_mtx_);
    return input_;
}

void Win32State::register_user32() {
    auto U = [&](const char* fn, uint16_t nargs, ThunkHandler h, bool cb = false) {
        thunks_.register_thunk(make_import_key("USER32.DLL", fn), nargs, std::move(h), cb);
    };

    auto eff_screen_size = [this](uint32_t& out_w, uint32_t& out_h) {
        uint32_t rw = platform_.screen_width;
        uint32_t rh = platform_.screen_height;
        if (rw < 640 || rh < 480) {
            if (rw > 0 && rh > 0 && rh < 480) {
                uint32_t sw = static_cast<uint32_t>((static_cast<uint64_t>(rw) * 480 + rh / 2) / rh);
                sw = (sw + 1u) & ~1u;
                out_w = (sw >= 640) ? sw : 640u;
                out_h = 480u;
            } else {
                out_w = (rw >= 640) ? rw : 640u;
                out_h = (rh >= 480) ? rh : 480u;
            }
        } else {
            out_w = rw;
            out_h = rh;
        }
    };

    // WNDCLASSW (40 bytes): style(0), lpfnWndProc(4), cbClsExtra(8), cbWndExtra(12),
    // hInstance(16), hIcon(20), hCursor(24), hbrBackground(28), lpszMenuName(32), lpszClassName(36)
    U("RegisterClassW", 1, [this](ThunkCall& c) {
        uint32_t wc = c.arg(0);
        uint32_t wndproc = c.mem.read<uint32_t>(wc + 4);
        uint32_t cls_va = c.mem.read<uint32_t>(wc + 36);
        std::string cls = cls_va ? w2a(c.mem.read_wstr(cls_va)) : "LFSWindow";
        {
            std::lock_guard<std::mutex> lock(mtx_);
            window_classes_[cls] = wndproc;
        }
        std::fprintf(stderr, "[USER32] RegisterClassW('%s', wndproc=0x%08x)\n", cls.c_str(), wndproc);
        c.set_ret(0xC001);
    });

    U("CreateWindowExW", 12, [this, eff_screen_size](ThunkCall& c) {
        uint32_t ex_style = c.arg(0);
        std::string cls = c.arg(1) ? w2a(c.arg_wstr(1)) : "LFSWindow";
        std::string title = c.arg(2) ? w2a(c.arg_wstr(2)) : "Live for Speed";
        uint32_t style = c.arg(3);
        uint32_t sw = 960, sh = 540;
        eff_screen_size(sw, sh);
        int32_t w = static_cast<int32_t>(c.arg(6));
        int32_t h = static_cast<int32_t>(c.arg(7));
        if (w <= 0 || w > 4096) w = static_cast<int32_t>(sw);
        if (h <= 0 || h > 4096) h = static_cast<int32_t>(sh);

        uint32_t hwnd = 0;
        uint32_t wndproc = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            hwnd = next_hwnd_;
            next_hwnd_ += 4;
            auto it = window_classes_.find(cls);
            if (it != window_classes_.end()) wndproc = it->second;
            Win32Window win;
            win.hwnd = hwnd;
            win.class_name = cls;
            win.title = title;
            win.wndproc = wndproc;
            win.style = style;
            win.ex_style = ex_style;
            win.width = static_cast<int32_t>(sw);
            win.height = static_cast<int32_t>(sh);
            windows_[hwnd] = win;
            if (main_hwnd_ == 0) main_hwnd_ = hwnd;
        }
        std::fprintf(stderr, "[USER32] CreateWindowExW('%s', '%s', %dx%d) -> hwnd=0x%08x (wndproc=0x%08x)\n",
                     cls.c_str(), title.c_str(), w, h, hwnd, wndproc);

        if (wndproc) {
            c.cpu.call_stdcall(wndproc, {hwnd, WM_CREATE, 0, 0});
            uint32_t sz_lp = (sh << 16) | (sw & 0xFFFF);
            c.cpu.call_stdcall(wndproc, {hwnd, WM_SIZE, 0, sz_lp});
            c.cpu.call_stdcall(wndproc, {hwnd, WM_ACTIVATEAPP, 1, 0});
            c.cpu.call_stdcall(wndproc, {hwnd, WM_ACTIVATE, 1, 0});
            c.cpu.call_stdcall(wndproc, {hwnd, WM_SETFOCUS, 0, 0});
        }
        c.set_ret(hwnd);
    }, /*may_callback=*/true);

    U("DefWindowProcW", 4, [](ThunkCall& c) {
        uint32_t msg = c.arg(1);
        if (msg == WM_CLOSE) {
            c.set_ret(0);
            return;
        }
        c.set_ret(0);
    });

    U("ShowWindow", 2, [this](ThunkCall& c) {
        uint32_t hwnd = c.arg(0);
        uint32_t wndproc = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = windows_.find(hwnd);
            if (it != windows_.end()) {
                it->second.visible = (c.arg(1) != 0);
                wndproc = it->second.wndproc;
            }
        }
        if (wndproc && c.arg(1) != 0) {
            c.cpu.call_stdcall(wndproc, {hwnd, WM_ACTIVATEAPP, 1, 0});
            c.cpu.call_stdcall(wndproc, {hwnd, WM_ACTIVATE, 1, 0});
        }
        c.set_ret(1);
    }, /*may_callback=*/true);

    U("SetWindowPos", 7, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = windows_.find(c.arg(0));
        if (it != windows_.end()) {
            uint32_t flags = c.arg(6);
            if (!(flags & 0x0001)) { // !SWP_NOSIZE
                int32_t w = static_cast<int32_t>(c.arg(4));
                int32_t h = static_cast<int32_t>(c.arg(5));
                if (w > 0 && h > 0) {
                    it->second.width = w;
                    it->second.height = h;
                }
            }
        }
        c.set_ret(1);
    });
    U("SetWindowLongA", 3, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = windows_.find(c.arg(0));
        if (it == windows_.end()) { c.set_ret(0); return; }
        int32_t idx = static_cast<int32_t>(c.arg(1));
        uint32_t prev = 0;
        if (idx == -16) { prev = it->second.style; it->second.style = c.arg(2); }
        else if (idx == -20) { prev = it->second.ex_style; it->second.ex_style = c.arg(2); }
        else if (idx == -4) { prev = it->second.wndproc; it->second.wndproc = c.arg(2); }
        else if (idx == -21) { prev = it->second.userdata; it->second.userdata = c.arg(2); }
        c.set_ret(prev);
    });
    U("GetWindowLongA", 2, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = windows_.find(c.arg(0));
        if (it == windows_.end()) { c.set_ret(0); return; }
        int32_t idx = static_cast<int32_t>(c.arg(1));
        if (idx == -16) c.set_ret(it->second.style);
        else if (idx == -20) c.set_ret(it->second.ex_style);
        else if (idx == -4) c.set_ret(it->second.wndproc);
        else if (idx == -21) c.set_ret(it->second.userdata);
        else c.set_ret(0);
    });
    U("GetClientRect", 2, [eff_screen_size](ThunkCall& c) {
        uint32_t rect_va = c.arg(1);
        uint32_t sw = 960, sh = 540;
        eff_screen_size(sw, sh);
        c.mem.write<int32_t>(rect_va + 0, 0);
        c.mem.write<int32_t>(rect_va + 4, 0);
        c.mem.write<int32_t>(rect_va + 8, static_cast<int32_t>(sw));
        c.mem.write<int32_t>(rect_va + 12, static_cast<int32_t>(sh));
        c.set_ret(1);
    });
    U("AdjustWindowRectEx", 4, [](ThunkCall& c) { c.set_ret(1); });
    U("SetForegroundWindow", 1, [](ThunkCall& c) { c.set_ret(1); });
    U("GetForegroundWindow", 0, [this](ThunkCall& c) { c.set_ret(main_hwnd_); });
    U("IsIconic", 1, [](ThunkCall& c) { c.set_ret(0); });
    U("FindWindowW", 2, [](ThunkCall& c) { c.set_ret(0); }); // Never find another LFS instance
    U("EnumWindows", 2, [](ThunkCall& c) { c.set_ret(1); });
    U("GetClassNameW", 3, [](ThunkCall& c) { c.set_ret(0); });

    // Message loop
    U("PeekMessageA", 5, [this](ThunkCall& c) {
        uint32_t msg_va = c.arg(0);
        uint32_t remove_flags = c.arg(4);
        std::lock_guard<std::mutex> lock(mtx_);
        if (msg_queue_.empty()) {
            c.set_ret(0);
            return;
        }
        Win32Msg m = msg_queue_.front();
        if (remove_flags & 1) msg_queue_.pop_front();
        c.mem.write<uint32_t>(msg_va + 0, m.hwnd);
        c.mem.write<uint32_t>(msg_va + 4, m.message);
        c.mem.write<uint32_t>(msg_va + 8, m.wparam);
        c.mem.write<uint32_t>(msg_va + 12, m.lparam);
        c.mem.write<uint32_t>(msg_va + 16, m.time);
        c.mem.write<int32_t>(msg_va + 20, m.pt_x);
        c.mem.write<int32_t>(msg_va + 24, m.pt_y);
        c.set_ret(1);
    });
    U("TranslateMessage", 1, [](ThunkCall& c) { c.set_ret(1); });
    U("DispatchMessageA", 1, [this](ThunkCall& c) {
        uint32_t msg_va = c.arg(0);
        uint32_t hwnd = c.mem.read<uint32_t>(msg_va + 0);
        uint32_t message = c.mem.read<uint32_t>(msg_va + 4);
        uint32_t wparam = c.mem.read<uint32_t>(msg_va + 8);
        uint32_t lparam = c.mem.read<uint32_t>(msg_va + 12);
        uint32_t wndproc = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = windows_.find(hwnd ? hwnd : main_hwnd_);
            if (it != windows_.end()) wndproc = it->second.wndproc;
        }
        if (wndproc) {
            uint32_t res = c.cpu.call_stdcall(wndproc, {hwnd ? hwnd : main_hwnd_, message, wparam, lparam});
            c.set_ret(res);
        } else {
            c.set_ret(0);
        }
    }, /*may_callback=*/true);

    U("SendMessageA", 4, [this](ThunkCall& c) {
        uint32_t hwnd = c.arg(0), msg = c.arg(1), wp = c.arg(2), lp = c.arg(3);
        uint32_t wndproc = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            auto it = windows_.find(hwnd);
            if (it != windows_.end()) wndproc = it->second.wndproc;
        }
        if (wndproc) c.set_ret(c.cpu.call_stdcall(wndproc, {hwnd, msg, wp, lp}));
        else c.set_ret(0);
    }, /*may_callback=*/true);

    U("PostMessageA", 4, [this](ThunkCall& c) {
        post_message(c.arg(0), c.arg(1), c.arg(2), c.arg(3));
        c.set_ret(1);
    });

    // Painting / DC
    U("GetDC", 1, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        uint32_t id = next_gdi_++;
        GdiObject obj;
        obj.kind = GdiObjKind::DC;
        obj.dc = std::make_shared<GdiDC>();
        gdi_objects_[id] = std::move(obj);
        c.set_ret(id);
    });
    U("ReleaseDC", 2, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        gdi_objects_.erase(c.arg(1));
        c.set_ret(1);
    });
    U("BeginPaint", 2, [](ThunkCall& c) {
        if (void* p = c.mem.to_host(c.arg(1), 64)) std::memset(p, 0, 64);
        c.set_ret(0x00200001);
    });
    U("EndPaint", 2, [](ThunkCall& c) { c.set_ret(1); });
    U("FillRect", 3, [](ThunkCall& c) { c.set_ret(1); });
    U("ValidateRgn", 2, [](ThunkCall& c) { c.set_ret(1); });
    U("DrawTextW", 5, [](ThunkCall& c) { c.set_ret(16); });
    U("MessageBoxA", 4, [this](ThunkCall& c) {
        std::string text = c.arg_cstr(1);
        std::string caption = c.arg_cstr(2);
        uint32_t flags = c.arg(3);
        std::fprintf(stderr, "[USER32] MessageBoxA(caption='%s', text='%s', flags=0x%x)\n",
                     caption.c_str(), text.c_str(), flags);
        int res = 1; // IDOK
        if (platform_.on_message_box) {
            res = platform_.on_message_box(caption, text, flags);
        }
        c.set_ret(static_cast<uint32_t>(res));
    });

    // System metrics & icons
    U("LoadIconA", 2, [](ThunkCall& c) { c.set_ret(0x00010001); });
    U("LoadCursorA", 2, [](ThunkCall& c) { c.set_ret(0x00010002); });
    U("GetSystemMetrics", 1, [eff_screen_size](ThunkCall& c) {
        uint32_t sw = 960, sh = 540;
        eff_screen_size(sw, sh);
        int32_t idx = static_cast<int32_t>(c.arg(0));
        switch (idx) {
            case 0: c.set_ret(sw); break;  // SM_CXSCREEN
            case 1: c.set_ret(sh); break;  // SM_CYSCREEN
            case 78: c.set_ret(sw); break; // SM_CXVIRTUALSCREEN
            case 79: c.set_ret(sh); break; // SM_CYVIRTUALSCREEN
            case 80: c.set_ret(1); break;  // SM_CMONITORS
            default: c.set_ret(0); break;
        }
    });
    U("SystemParametersInfoA", 4, [](ThunkCall& c) { c.set_ret(1); });

    // Input, keyboard, mouse, cursor
    U("GetKeyState", 1, [this](ThunkCall& c) {
        uint32_t vk = c.arg(0) & 0xFF;
        std::lock_guard<std::mutex> il(input_mtx_);
        c.set_ret(input_.vk_down[vk] ? 0x8000u : 0u);
    });
    U("GetAsyncKeyState", 1, [this](ThunkCall& c) {
        uint32_t vk = c.arg(0) & 0xFF;
        std::lock_guard<std::mutex> il(input_mtx_);
        c.set_ret(input_.vk_down[vk] ? 0x8000u : 0u);
    });
    U("ToUnicode", 6, [](ThunkCall& c) {
        uint32_t vk = c.arg(0), dst_va = c.arg(3), dst_len = c.arg(4);
        if (vk >= 0x20 && vk <= 0x7E && dst_va && dst_len >= 1) {
            c.mem.write<uint16_t>(dst_va, static_cast<uint16_t>(vk));
            c.set_ret(1);
        } else {
            c.set_ret(0);
        }
    });
    U("SendInput", 3, [](ThunkCall& c) { c.set_ret(c.arg(0)); });
    U("GetKeyboardLayout", 1, [](ThunkCall& c) { c.set_ret(0x04090409); });
    U("GetKeyboardLayoutNameA", 1, [](ThunkCall& c) {
        c.mem.write_cstr(c.arg(0), "00000409", 9);
        c.set_ret(1);
    });
    U("ShowCursor", 1, [this](ThunkCall& c) {
        bool show = (c.arg(0) != 0);
        cursor_show_count_ += (show ? 1 : -1);
        cursor_visible_.store(show, std::memory_order_relaxed);
        c.set_ret(static_cast<uint32_t>(cursor_show_count_));
    });
    U("SetCursorPos", 2, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> il(input_mtx_);
        input_.mouse_x = static_cast<int32_t>(c.arg(0));
        input_.mouse_y = static_cast<int32_t>(c.arg(1));
        c.set_ret(1);
    });
    U("ClipCursor", 1, [](ThunkCall& c) { c.set_ret(1); });
    U("ClientToScreen", 2, [](ThunkCall& c) { c.set_ret(1); });
    U("ScreenToClient", 2, [](ThunkCall& c) { c.set_ret(1); });
    U("SetCapture", 1, [this](ThunkCall& c) { c.set_ret(main_hwnd_); });
    U("ReleaseCapture", 0, [](ThunkCall& c) { c.set_ret(1); });
    U("TrackMouseEvent", 1, [](ThunkCall& c) { c.set_ret(1); });

    // Clipboard
    U("OpenClipboard", 1, [](ThunkCall& c) { c.set_ret(1); });
    U("CloseClipboard", 0, [](ThunkCall& c) { c.set_ret(1); });
    U("EmptyClipboard", 0, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        clipboard_text_.clear();
        c.set_ret(1);
    });
    U("GetClipboardData", 1, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (clipboard_text_.empty()) { c.set_ret(0); return; }
        uint32_t buf = c.mem.heap_alloc(static_cast<uint32_t>(clipboard_text_.size() + 1));
        c.mem.write_cstr(buf, clipboard_text_, clipboard_text_.size() + 1);
        c.set_ret(buf);
    });
    U("SetClipboardData", 2, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        clipboard_text_ = c.arg_cstr(1);
        c.set_ret(c.arg(1));
    });
    U("MonitorFromWindow", 2, [](ThunkCall& c) { c.set_ret(0x00010010); });
    U("MonitorFromRect", 2, [](ThunkCall& c) { c.set_ret(0x00010010); });
    U("MonitorFromPoint", 3, [](ThunkCall& c) { c.set_ret(0x00010010); });
    U("EnumDisplayMonitors", 4, [eff_screen_size](ThunkCall& c) {
        uint32_t hdc = c.arg(0), cb_fn = c.arg(2), dw_data = c.arg(3);
        if (cb_fn) {
            uint32_t sw = 960, sh = 540;
            eff_screen_size(sw, sh);
            uint32_t rc = c.mem.heap_alloc(16, true);
            c.mem.write<int32_t>(rc + 8, static_cast<int32_t>(sw));
            c.mem.write<int32_t>(rc + 12, static_cast<int32_t>(sh));
            c.cpu.call_stdcall(cb_fn, {0x00010010, hdc, rc, dw_data});
            c.mem.heap_free(rc);
        }
        c.set_ret(1);
    }, /*may_callback=*/true);
    auto fill_monitor_info = [eff_screen_size](ThunkCall& c, bool wide) {
        uint32_t va = c.arg(1);
        uint32_t sw = 960, sh = 540;
        eff_screen_size(sw, sh);
        if (va && c.mem.to_host(va, 40)) {
            uint32_t cb = c.mem.read<uint32_t>(va);
            c.mem.write<int32_t>(va + 4, 0);  c.mem.write<int32_t>(va + 8, 0);
            c.mem.write<int32_t>(va + 12, static_cast<int32_t>(sw));
            c.mem.write<int32_t>(va + 16, static_cast<int32_t>(sh));
            c.mem.write<int32_t>(va + 20, 0); c.mem.write<int32_t>(va + 24, 0);
            c.mem.write<int32_t>(va + 28, static_cast<int32_t>(sw));
            c.mem.write<int32_t>(va + 32, static_cast<int32_t>(sh));
            c.mem.write<uint32_t>(va + 36, 1); // MONITORINFOF_PRIMARY
            if (!wide && cb >= 72) {
                c.mem.write_cstr(va + 40, "\\\\.\\DISPLAY1", 32);
            } else if (wide && cb >= 104) {
                const char* dev = "\\\\.\\DISPLAY1";
                for (uint32_t i = 0; dev[i]; ++i) c.mem.write<uint16_t>(va + 40 + i * 2, dev[i]);
                c.mem.write<uint16_t>(va + 40 + 24, 0);
            }
        }
        c.set_ret(1);
    };
    U("GetMonitorInfoA", 2, [fill_monitor_info](ThunkCall& c) { fill_monitor_info(c, false); });
    U("GetMonitorInfoW", 2, [fill_monitor_info](ThunkCall& c) { fill_monitor_info(c, true); });
    U("EnumDisplaySettingsA", 3, [eff_screen_size](ThunkCall& c) {
        uint32_t mode_num = c.arg(1), dm_va = c.arg(2);
        uint32_t sw = 960, sh = 540;
        eff_screen_size(sw, sh);
        if (mode_num != 0xFFFFFFFFu && mode_num != 0xFFFFFFFEu && mode_num > 0) {
            c.set_ret(0);
            return;
        }
        if (dm_va && c.mem.to_host(dm_va, 156)) {
            c.mem.write<uint32_t>(dm_va + 40, 0x001C0000u); // DM_BITSPERPEL|PELSWIDTH|PELSHEIGHT|DISPLAYFREQUENCY
            c.mem.write<uint32_t>(dm_va + 104, 32);         // dmBitsPerPel
            c.mem.write<uint32_t>(dm_va + 108, sw);         // dmPelsWidth
            c.mem.write<uint32_t>(dm_va + 112, sh);         // dmPelsHeight
            c.mem.write<uint32_t>(dm_va + 120, 60);         // dmDisplayFrequency
        }
        c.set_ret(1);
    });
}

uint32_t vk_to_scancode(uint8_t vk) {
    switch (vk) {
        case 0x1B: return 0x01; // ESC
        case 0x0D: return 0x1C; // ENTER
        case 0x20: return 0x39; // SPACE
        case 0x08: return 0x0E; // BACKSPACE
        case 0x09: return 0x0F; // TAB
        case 0x10: return 0x2A; // SHIFT
        case 0x11: return 0x1D; // CTRL
        case 0x25: return 0x4B; // LEFT
        case 0x26: return 0x48; // UP
        case 0x27: return 0x4D; // RIGHT
        case 0x28: return 0x50; // DOWN
        case '1': return 0x02; case '2': return 0x03; case '3': return 0x04; case '4': return 0x05;
        case 'Q': return 0x10; case 'W': return 0x11; case 'E': return 0x12; case 'R': return 0x13;
        case 'A': return 0x1E; case 'S': return 0x1F; case 'D': return 0x20; case 'F': return 0x21;
        case 'Z': return 0x2C; case 'X': return 0x2D; case 'C': return 0x2E; case 'V': return 0x2F;
        default: return 0;
    }
}

} // namespace lfs
