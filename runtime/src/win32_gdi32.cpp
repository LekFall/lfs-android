#include "lfs/win32.h"
#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb/stb_truetype.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace lfs {

bool Win32State::init_gdi_font(const std::string& ttf_path) {
    std::ifstream ifs(ttf_path, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    auto sz = static_cast<size_t>(ifs.tellg());
    ifs.seekg(0);
    ttf_data_.resize(sz);
    if (!ifs.read(reinterpret_cast<char*>(ttf_data_.data()), static_cast<std::streamsize>(sz))) {
        ttf_data_.clear();
        return false;
    }
    auto* info = new stbtt_fontinfo();
    if (!stbtt_InitFont(info, ttf_data_.data(), stbtt_GetFontOffsetForIndex(ttf_data_.data(), 0))) {
        delete info;
        ttf_data_.clear();
        return false;
    }
    if (stb_font_info_) delete static_cast<stbtt_fontinfo*>(stb_font_info_);
    stb_font_info_ = info;
    ttf_loaded_ = true;
    std::fprintf(stderr, "[GDI32] Loaded TrueType font: %s (%zu bytes)\n", ttf_path.c_str(), sz);
    return true;
}

namespace {

// Convert Win32 COLORREF (0x00BBGGRR) to ARGB (0xFFRRGGBB)
uint32_t colorref_to_argb(uint32_t cr) {
    uint32_t r = cr & 0xFF;
    uint32_t g = (cr >> 8) & 0xFF;
    uint32_t b = (cr >> 16) & 0xFF;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

} // namespace

void Win32State::register_gdi32() {
    auto G = [&](const char* fn, uint16_t nargs, ThunkHandler h, bool cb = false) {
        thunks_.register_thunk(make_import_key("GDI32.DLL", fn), nargs, std::move(h), cb);
    };

    G("CreateCompatibleDC", 1, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        uint32_t id = next_gdi_++;
        GdiObject obj;
        obj.kind = GdiObjKind::DC;
        obj.dc = std::make_shared<GdiDC>();
        gdi_objects_[id] = std::move(obj);
        c.set_ret(id);
    });
    G("DeleteDC", 1, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        gdi_objects_.erase(c.arg(0));
        c.set_ret(1);
    });

    G("CreateCompatibleBitmap", 3, [this](ThunkCall& c) {
        int w = std::max(1, static_cast<int>(c.arg(1)));
        int h = std::max(1, static_cast<int>(c.arg(2)));
        std::lock_guard<std::mutex> lock(mtx_);
        uint32_t id = next_gdi_++;
        GdiObject obj;
        obj.kind = GdiObjKind::Bitmap;
        obj.bitmap = std::make_shared<GdiBitmap>();
        obj.bitmap->width = w;
        obj.bitmap->height = h;
        obj.bitmap->bpp = 32;
        obj.bitmap->pixels.assign(static_cast<size_t>(w) * h, 0xFF000000u);
        gdi_objects_[id] = std::move(obj);
        c.set_ret(id);
    });

    G("CreateDIBitmap", 6, [this](ThunkCall& c) {
        uint32_t lpbmih = c.arg(1);
        int w = std::max(1, c.mem.read<int32_t>(lpbmih + 4));
        int h = std::max(1, std::abs(c.mem.read<int32_t>(lpbmih + 8)));
        std::lock_guard<std::mutex> lock(mtx_);
        uint32_t id = next_gdi_++;
        GdiObject obj;
        obj.kind = GdiObjKind::Bitmap;
        obj.bitmap = std::make_shared<GdiBitmap>();
        obj.bitmap->width = w;
        obj.bitmap->height = h;
        obj.bitmap->bpp = 32;
        obj.bitmap->pixels.assign(static_cast<size_t>(w) * h, 0xFF000000u);
        gdi_objects_[id] = std::move(obj);
        c.set_ret(id);
    });

    G("CreateFontA", 14, [this](ThunkCall& c) {
        int height = std::abs(static_cast<int32_t>(c.arg(0)));
        if (height <= 0) height = 16;
        int weight = static_cast<int32_t>(c.arg(4));
        bool italic = c.arg(5) != 0;
        std::string face = c.arg_cstr(13);
        std::lock_guard<std::mutex> lock(mtx_);
        uint32_t id = next_gdi_++;
        GdiObject obj;
        obj.kind = GdiObjKind::Font;
        obj.font = std::make_shared<GdiFont>();
        obj.font->height = height;
        obj.font->weight = weight;
        obj.font->italic = italic;
        obj.font->face = face;
        gdi_objects_[id] = std::move(obj);
        c.set_ret(id);
    });

    G("CreateSolidBrush", 1, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        uint32_t id = next_gdi_++;
        GdiObject obj;
        obj.kind = GdiObjKind::Brush;
        obj.brush_color = c.arg(0);
        gdi_objects_[id] = std::move(obj);
        c.set_ret(id);
    });

    G("GetStockObject", 1, [this](ThunkCall& c) {
        uint32_t idx = c.arg(0);
        c.set_ret(0x80000000u | idx);
    });

    G("SelectObject", 2, [this](ThunkCall& c) {
        uint32_t hdc = c.arg(0), hobj = c.arg(1);
        std::lock_guard<std::mutex> lock(mtx_);
        auto dcit = gdi_objects_.find(hdc);
        auto objit = gdi_objects_.find(hobj);
        if (dcit == gdi_objects_.end() || !dcit->second.dc || objit == gdi_objects_.end()) {
            c.set_ret(0);
            return;
        }
        uint32_t prev = 0;
        switch (objit->second.kind) {
            case GdiObjKind::Bitmap: prev = dcit->second.dc->selected_bitmap; dcit->second.dc->selected_bitmap = hobj; break;
            case GdiObjKind::Font:   prev = dcit->second.dc->selected_font;   dcit->second.dc->selected_font = hobj; break;
            case GdiObjKind::Brush:  prev = dcit->second.dc->selected_brush;  dcit->second.dc->selected_brush = hobj; break;
            default: break;
        }
        c.set_ret(prev ? prev : 1);
    });

    G("DeleteObject", 1, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        gdi_objects_.erase(c.arg(0));
        c.set_ret(1);
    });

    G("SetTextColor", 2, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = gdi_objects_.find(c.arg(0));
        if (it == gdi_objects_.end() || !it->second.dc) { c.set_ret(0); return; }
        uint32_t prev = it->second.dc->text_color;
        it->second.dc->text_color = c.arg(1);
        c.set_ret(prev);
    });

    G("SetBkColor", 2, [this](ThunkCall& c) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = gdi_objects_.find(c.arg(0));
        if (it == gdi_objects_.end() || !it->second.dc) { c.set_ret(0); return; }
        uint32_t prev = it->second.dc->bk_color;
        it->second.dc->bk_color = c.arg(1);
        c.set_ret(prev);
    });

    // ExtTextOutA(hdc, x, y, options, lprect, lpString, c, lpDx)
    G("ExtTextOutA", 8, [this](ThunkCall& c) {
        uint32_t hdc = c.arg(0);
        int x0 = static_cast<int32_t>(c.arg(1));
        int y0 = static_cast<int32_t>(c.arg(2));
        uint32_t opts = c.arg(3);
        uint32_t rect_va = c.arg(4);
        uint32_t str_va = c.arg(5);
        uint32_t count = c.arg(6);

        std::lock_guard<std::mutex> lock(mtx_);
        auto dcit = gdi_objects_.find(hdc);
        if (dcit == gdi_objects_.end() || !dcit->second.dc) { c.set_ret(1); return; }
        auto& dc = *dcit->second.dc;
        auto bmpit = gdi_objects_.find(dc.selected_bitmap);
        if (bmpit == gdi_objects_.end() || !bmpit->second.bitmap) { c.set_ret(1); return; }
        auto& bmp = *bmpit->second.bitmap;

        uint32_t fg = colorref_to_argb(dc.text_color);
        uint32_t bg = colorref_to_argb(dc.bk_color);

        // If ETO_OPAQUE (0x2) and lprect given, fill rect with background color
        if ((opts & 2) && rect_va) {
            int rl = std::max(0, c.mem.read<int32_t>(rect_va + 0));
            int rt = std::max(0, c.mem.read<int32_t>(rect_va + 4));
            int rr = std::min(bmp.width, c.mem.read<int32_t>(rect_va + 8));
            int rb = std::min(bmp.height, c.mem.read<int32_t>(rect_va + 12));
            for (int y = rt; y < rb; ++y) {
                for (int x = rl; x < rr; ++x) {
                    bmp.pixels[static_cast<size_t>(y) * bmp.width + x] = bg;
                }
            }
        }

        if (!str_va || count == 0 || !ttf_loaded_ || !stb_font_info_) {
            c.set_ret(1);
            return;
        }

        int font_h = 16;
        auto fit = gdi_objects_.find(dc.selected_font);
        if (fit != gdi_objects_.end() && fit->second.font) {
            font_h = std::max(6, fit->second.font->height);
        }

        auto* fi = static_cast<stbtt_fontinfo*>(stb_font_info_);
        float scale = stbtt_ScaleForPixelHeight(fi, static_cast<float>(font_h));
        int ascent = 0, descent = 0, line_gap = 0;
        stbtt_GetFontVMetrics(fi, &ascent, &descent, &line_gap);
        int baseline = y0 + static_cast<int>(std::round(ascent * scale));

        const uint8_t* str = static_cast<const uint8_t*>(c.mem.to_host(str_va, count));
        if (!str) { c.set_ret(1); return; }

        uint8_t fg_r = (fg >> 16) & 0xFF, fg_g = (fg >> 8) & 0xFF, fg_b = fg & 0xFF;
        float pen_x = static_cast<float>(x0);

        for (uint32_t i = 0; i < count; ++i) {
            int cp = str[i];
            int adv = 0, lsb = 0;
            stbtt_GetCodepointHMetrics(fi, cp, &adv, &lsb);

            int gw = 0, gh = 0, gxoff = 0, gyoff = 0;
            uint8_t* glyph = stbtt_GetCodepointBitmap(fi, scale, scale, cp, &gw, &gh, &gxoff, &gyoff);
            if (glyph) {
                int dst_x0 = static_cast<int>(std::round(pen_x)) + gxoff;
                int dst_y0 = baseline + gyoff;
                for (int gy = 0; gy < gh; ++gy) {
                    int dy = dst_y0 + gy;
                    if (dy < 0 || dy >= bmp.height) continue;
                    for (int gx = 0; gx < gw; ++gx) {
                        int dx = dst_x0 + gx;
                        if (dx < 0 || dx >= bmp.width) continue;
                        uint8_t a = glyph[gy * gw + gx];
                        if (a == 0) continue;
                        uint32_t& dst = bmp.pixels[static_cast<size_t>(dy) * bmp.width + dx];
                        uint8_t dr = (dst >> 16) & 0xFF, dg = (dst >> 8) & 0xFF, db = dst & 0xFF;
                        uint8_t nr = static_cast<uint8_t>((fg_r * a + dr * (255 - a)) / 255);
                        uint8_t ng = static_cast<uint8_t>((fg_g * a + dg * (255 - a)) / 255);
                        uint8_t nb = static_cast<uint8_t>((fg_b * a + db * (255 - a)) / 255);
                        dst = 0xFF000000u | (static_cast<uint32_t>(nr) << 16) |
                              (static_cast<uint32_t>(ng) << 8) | nb;
                    }
                }
                stbtt_FreeBitmap(glyph, nullptr);
            }
            pen_x += adv * scale;
        }
        c.set_ret(1);
    });

    // GetDIBits(hdc, hbm, start, cLines, lpvBits, lpbmi, usage)
    G("GetDIBits", 7, [this](ThunkCall& c) {
        uint32_t hbm = c.arg(1);
        uint32_t start = c.arg(2);
        uint32_t clines = c.arg(3);
        uint32_t bits_va = c.arg(4);
        uint32_t bmi_va = c.arg(5);

        std::lock_guard<std::mutex> lock(mtx_);
        auto it = gdi_objects_.find(hbm);
        if (it == gdi_objects_.end() || !it->second.bitmap) { c.set_ret(0); return; }
        const auto& bmp = *it->second.bitmap;

        if (!bits_va) {
            // Query mode: fill BITMAPINFOHEADER
            c.mem.write<int32_t>(bmi_va + 4, bmp.width);
            c.mem.write<int32_t>(bmi_va + 8, bmp.height);
            c.mem.write<uint16_t>(bmi_va + 12, 1);
            c.mem.write<uint16_t>(bmi_va + 14, 32);
            c.mem.write<uint32_t>(bmi_va + 16, 0); // BI_RGB
            c.mem.write<uint32_t>(bmi_va + 20, static_cast<uint32_t>(bmp.width * bmp.height * 4));
            c.set_ret(static_cast<uint32_t>(bmp.height));
            return;
        }

        int32_t req_h = c.mem.read<int32_t>(bmi_va + 8);
        uint16_t req_bpp = c.mem.read<uint16_t>(bmi_va + 14);
        if (req_bpp == 0) req_bpp = 32;
        bool top_down = (req_h < 0);
        uint32_t lines = std::min<uint32_t>(clines, static_cast<uint32_t>(bmp.height));
        uint32_t row_bytes = ((bmp.width * req_bpp + 31) / 32) * 4;
        uint8_t* dst = static_cast<uint8_t*>(c.mem.to_host(bits_va, static_cast<size_t>(row_bytes) * lines));
        if (!dst) { c.set_ret(0); return; }

        for (uint32_t row = 0; row < lines; ++row) {
            int src_y = top_down ? static_cast<int>(start + row) : (bmp.height - 1 - static_cast<int>(start + row));
            if (src_y < 0 || src_y >= bmp.height) continue;
            uint8_t* out = dst + row * row_bytes;
            for (int x = 0; x < bmp.width; ++x) {
                uint32_t argb = bmp.pixels[static_cast<size_t>(src_y) * bmp.width + x];
                uint8_t b = argb & 0xFF, g = (argb >> 8) & 0xFF, r = (argb >> 16) & 0xFF, a = (argb >> 24) & 0xFF;
                if (req_bpp == 32) {
                    out[x * 4 + 0] = b; out[x * 4 + 1] = g; out[x * 4 + 2] = r; out[x * 4 + 3] = a;
                } else if (req_bpp == 24) {
                    out[x * 3 + 0] = b; out[x * 3 + 1] = g; out[x * 3 + 2] = r;
                } else if (req_bpp == 8) {
                    out[x] = r;
                }
            }
        }
        c.set_ret(lines);
    });

    G("SetDIBits", 7, [this](ThunkCall& c) {
        uint32_t hbm = c.arg(1), start = c.arg(2), clines = c.arg(3);
        uint32_t bits_va = c.arg(4), bmi_va = c.arg(5);
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = gdi_objects_.find(hbm);
        if (it == gdi_objects_.end() || !it->second.bitmap || !bits_va) { c.set_ret(0); return; }
        auto& bmp = *it->second.bitmap;
        int32_t req_h = c.mem.read<int32_t>(bmi_va + 8);
        uint16_t req_bpp = c.mem.read<uint16_t>(bmi_va + 14);
        if (req_bpp == 0) req_bpp = 32;
        bool top_down = (req_h < 0);
        uint32_t lines = std::min<uint32_t>(clines, static_cast<uint32_t>(bmp.height));
        uint32_t row_bytes = ((bmp.width * req_bpp + 31) / 32) * 4;
        const uint8_t* src = static_cast<const uint8_t*>(c.mem.to_host(bits_va, static_cast<size_t>(row_bytes) * lines));
        if (!src) { c.set_ret(0); return; }
        for (uint32_t row = 0; row < lines; ++row) {
            int dst_y = top_down ? static_cast<int>(start + row) : (bmp.height - 1 - static_cast<int>(start + row));
            if (dst_y < 0 || dst_y >= bmp.height) continue;
            const uint8_t* in = src + row * row_bytes;
            for (int x = 0; x < bmp.width; ++x) {
                uint8_t b = 0, g = 0, r = 0, a = 255;
                if (req_bpp == 32) { b = in[x*4]; g = in[x*4+1]; r = in[x*4+2]; a = in[x*4+3]; }
                else if (req_bpp == 24) { b = in[x*3]; g = in[x*3+1]; r = in[x*3+2]; }
                bmp.pixels[static_cast<size_t>(dst_y) * bmp.width + x] =
                    (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) |
                    (static_cast<uint32_t>(g) << 8) | b;
            }
        }
        c.set_ret(lines);
    });

    G("BitBlt", 9, [this](ThunkCall& c) {
        uint32_t hdcd = c.arg(0), hdcs = c.arg(5);
        int xd = static_cast<int32_t>(c.arg(1)), yd = static_cast<int32_t>(c.arg(2));
        int w = static_cast<int32_t>(c.arg(3)), h = static_cast<int32_t>(c.arg(4));
        int xs = static_cast<int32_t>(c.arg(6)), ys = static_cast<int32_t>(c.arg(7));
        std::lock_guard<std::mutex> lock(mtx_);
        auto dit = gdi_objects_.find(hdcd), sit = gdi_objects_.find(hdcs);
        if (dit == gdi_objects_.end() || sit == gdi_objects_.end() || !dit->second.dc || !sit->second.dc) {
            c.set_ret(1);
            return;
        }
        auto db = gdi_objects_.find(dit->second.dc->selected_bitmap);
        auto sb = gdi_objects_.find(sit->second.dc->selected_bitmap);
        if (db == gdi_objects_.end() || sb == gdi_objects_.end() || !db->second.bitmap || !sb->second.bitmap) {
            c.set_ret(1);
            return;
        }
        auto& dst = *db->second.bitmap;
        const auto& src = *sb->second.bitmap;
        for (int y = 0; y < h; ++y) {
            int sy = ys + y, dy = yd + y;
            if (sy < 0 || sy >= src.height || dy < 0 || dy >= dst.height) continue;
            for (int x = 0; x < w; ++x) {
                int sx = xs + x, dx = xd + x;
                if (sx < 0 || sx >= src.width || dx < 0 || dx >= dst.width) continue;
                dst.pixels[static_cast<size_t>(dy) * dst.width + dx] =
                    src.pixels[static_cast<size_t>(sy) * src.width + sx];
            }
        }
        c.set_ret(1);
    });

    G("EnumFontFamiliesExA", 5, [](ThunkCall& c) {
        // Report one clean TrueType font ("Arial") via callback if non-null
        uint32_t cb_fn = c.arg(2);
        uint32_t lparam = c.arg(3);
        if (cb_fn) {
            uint32_t lf = c.mem.heap_alloc(256, true);
            uint32_t tm = c.mem.heap_alloc(256, true);
            c.mem.write_cstr(lf + 28, "Arial", 32);
            c.cpu.call_stdcall(cb_fn, {lf, tm, 4 /*TRUETYPE_FONTTYPE*/, lparam});
            c.mem.heap_free(lf);
            c.mem.heap_free(tm);
        }
        c.set_ret(1);
    }, /*may_callback=*/true);
}

} // namespace lfs
