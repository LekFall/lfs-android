#include "lfs/d3d9.h"
#include "lfs/hlsl_to_glsl.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"
#include "lfs/win32.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb/stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace lfs {

namespace {

// Software DXT1 / DXT3 / DXT5 block decompressors -> RGBA8 (works on 100% of Mali/Adreno/Mesa GPUs)
void unpack_rgb565(uint16_t c, uint8_t& r, uint8_t& g, uint8_t& b) {
    r = static_cast<uint8_t>(((c >> 11) & 0x1F) * 255 / 31);
    g = static_cast<uint8_t>(((c >> 5) & 0x3F) * 255 / 63);
    b = static_cast<uint8_t>((c & 0x1F) * 255 / 31);
}

void decode_dxt_color_block(const uint8_t* blk, uint8_t rgba[16][4], bool is_dxt1) {
    uint16_t c0 = blk[0] | (blk[1] << 8);
    uint16_t c1 = blk[2] | (blk[3] << 8);
    uint32_t bits = blk[4] | (blk[5] << 8) | (blk[6] << 16) | (blk[7] << 24);

    uint8_t col[4][4];
    unpack_rgb565(c0, col[0][0], col[0][1], col[0][2]); col[0][3] = 255;
    unpack_rgb565(c1, col[1][0], col[1][1], col[1][2]); col[1][3] = 255;

    if (!is_dxt1 || c0 > c1) {
        for (int i = 0; i < 3; ++i) {
            col[2][i] = static_cast<uint8_t>((2 * col[0][i] + col[1][i]) / 3);
            col[3][i] = static_cast<uint8_t>((col[0][i] + 2 * col[1][i]) / 3);
        }
        col[2][3] = 255;
        col[3][3] = 255;
    } else {
        for (int i = 0; i < 3; ++i) {
            col[2][i] = static_cast<uint8_t>((col[0][i] + col[1][i]) / 2);
            col[3][i] = 0;
        }
        col[2][3] = 255;
        col[3][3] = 0;
    }

    for (int i = 0; i < 16; ++i) {
        int idx = (bits >> (i * 2)) & 3;
        rgba[i][0] = col[idx][0];
        rgba[i][1] = col[idx][1];
        rgba[i][2] = col[idx][2];
        rgba[i][3] = col[idx][3];
    }
}

void decode_dxt5_alpha_block(const uint8_t* blk, uint8_t rgba[16][4]) {
    uint8_t a0 = blk[0], a1 = blk[1];
    uint8_t alphas[8];
    alphas[0] = a0;
    alphas[1] = a1;
    if (a0 > a1) {
        for (int i = 1; i <= 6; ++i)
            alphas[i + 1] = static_cast<uint8_t>(((7 - i) * a0 + i * a1) / 7);
    } else {
        for (int i = 1; i <= 4; ++i)
            alphas[i + 1] = static_cast<uint8_t>(((5 - i) * a0 + i * a1) / 5);
        alphas[6] = 0;
        alphas[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= static_cast<uint64_t>(blk[2 + i]) << (i * 8);
    for (int i = 0; i < 16; ++i) {
        rgba[i][3] = alphas[(bits >> (i * 3)) & 7];
    }
}

bool decode_dds_rgba(const uint8_t* data, size_t size, uint32_t& out_w, uint32_t& out_h, std::vector<uint8_t>& out_rgba) {
    if (size < 128 || std::memcmp(data, "DDS ", 4) != 0) return false;

    auto rd32 = [&](size_t off) -> uint32_t {
        uint32_t v = 0;
        std::memcpy(&v, data + off, 4);
        return v;
    };

    out_h = rd32(12);
    out_w = rd32(16);
    uint32_t pf_flags = rd32(80);
    uint32_t fourcc   = rd32(84);
    uint32_t rgb_bits = rd32(88);
    uint32_t r_mask   = rd32(92);
    uint32_t g_mask   = rd32(96);
    uint32_t b_mask   = rd32(100);
    uint32_t a_mask   = rd32(104);

    if (out_w == 0 || out_h == 0 || out_w > 8192 || out_h > 8192) return false;
    out_rgba.assign(static_cast<size_t>(out_w) * out_h * 4, 255);
    const uint8_t* src = data + 128;
    size_t rem = size - 128;

    if (pf_flags & 0x4) { // DDPF_FOURCC
        int mode = 0;
        if (fourcc == 0x31545844) mode = 1;      // DXT1
        else if (fourcc == 0x33545844) mode = 3; // DXT3
        else if (fourcc == 0x35545844) mode = 5; // DXT5
        else return false;

        uint32_t bw = (out_w + 3) / 4;
        uint32_t bh = (out_h + 3) / 4;
        size_t blk_bytes = (mode == 1) ? 8 : 16;
        if (rem < static_cast<size_t>(bw) * bh * blk_bytes) return false;

        for (uint32_t by = 0; by < bh; ++by) {
            for (uint32_t bx = 0; bx < bw; ++bx) {
                const uint8_t* blk = src + (static_cast<size_t>(by) * bw + bx) * blk_bytes;
                uint8_t px[16][4];
                if (mode == 1) {
                    decode_dxt_color_block(blk, px, true);
                } else if (mode == 3) {
                    decode_dxt_color_block(blk + 8, px, false);
                    for (int i = 0; i < 8; ++i) {
                        px[i * 2 + 0][3] = static_cast<uint8_t>((blk[i] & 0x0F) * 17);
                        px[i * 2 + 1][3] = static_cast<uint8_t>(((blk[i] >> 4) & 0x0F) * 17);
                    }
                } else {
                    decode_dxt_color_block(blk + 8, px, false);
                    decode_dxt5_alpha_block(blk, px);
                }
                for (int py = 0; py < 4; ++py) {
                    uint32_t y = by * 4 + py;
                    if (y >= out_h) continue;
                    for (int px_i = 0; px_i < 4; ++px_i) {
                        uint32_t x = bx * 4 + px_i;
                        if (x >= out_w) continue;
                        uint8_t* dst = &out_rgba[(static_cast<size_t>(y) * out_w + x) * 4];
                        std::memcpy(dst, px[py * 4 + px_i], 4);
                    }
                }
            }
        }
        return true;
    }

    // Uncompressed RGB / RGBA / L8
    auto extract_chan = [](uint32_t px, uint32_t mask) -> uint8_t {
        if (!mask) return 255;
        uint32_t shift = 0;
        uint32_t m = mask;
        while ((m & 1) == 0) { m >>= 1; ++shift; }
        uint32_t val = (px & mask) >> shift;
        return m ? static_cast<uint8_t>(val * 255 / m) : 0;
    };

    uint32_t bpp = rgb_bits / 8;
    if (bpp == 0 || rem < static_cast<size_t>(out_w) * out_h * bpp) return false;
    for (uint32_t y = 0; y < out_h; ++y) {
        for (uint32_t x = 0; x < out_w; ++x) {
            const uint8_t* p = src + (static_cast<size_t>(y) * out_w + x) * bpp;
            uint32_t v = 0;
            std::memcpy(&v, p, std::min<uint32_t>(bpp, 4));
            uint8_t* dst = &out_rgba[(static_cast<size_t>(y) * out_w + x) * 4];
            if (bpp == 1) {
                dst[0] = dst[1] = dst[2] = p[0];
                dst[3] = 255;
            } else {
                dst[0] = extract_chan(v, r_mask ? r_mask : 0x00FF0000);
                dst[1] = extract_chan(v, g_mask ? g_mask : 0x0000FF00);
                dst[2] = extract_chan(v, b_mask ? b_mask : 0x000000FF);
                dst[3] = a_mask ? extract_chan(v, a_mask) : 255;
            }
        }
    }
    return true;
}

bool decode_image_bytes(const uint8_t* data, size_t size, uint32_t& out_w, uint32_t& out_h, std::vector<uint8_t>& out_rgba) {
    if (size >= 128 && std::memcmp(data, "DDS ", 4) == 0) {
        return decode_dds_rgba(data, size, out_w, out_h, out_rgba);
    }
    int w = 0, h = 0, comp = 0;
    stbi_uc* img = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &comp, 4);
    if (!img) return false;
    out_w = static_cast<uint32_t>(w);
    out_h = static_cast<uint32_t>(h);
    out_rgba.assign(img, img + static_cast<size_t>(w) * h * 4);
    stbi_image_free(img);
    return true;
}

bool invert_4x4(const float m[16], float invOut[16], float* detOut) {
    float inv[16];
    inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
    inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
    inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
    inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
    inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];
    inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
    inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
    inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];

    float det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
    if (detOut) *detOut = det;
    if (std::fabs(det) < 1e-12f) return false;
    float inv_det = 1.0f / det;
    for (int i = 0; i < 16; ++i) invOut[i] = inv[i] * inv_det;
    return true;
}

} // namespace

void D3d9Backend::register_d3dx9() {
    auto X = [&](const char* fn, uint16_t nargs, ThunkHandler h) {
        thunks_.register_thunk(make_import_key("D3DX9_43.DLL", fn), nargs, std::move(h));
    };

    // D3DXCompileShader(pSrcData, srcDataLen, pDefines, pInclude, pFunctionName, pProfile, Flags, ppShader, ppErrorMsgs, ppConstantTable)
    X("D3DXCompileShader", 10, [this](ThunkCall& c) {
        uint32_t src_va = c.arg(0);
        uint32_t src_len = c.arg(1);
        uint32_t defs_va = c.arg(2);
        std::string entry = c.arg_cstr(4);
        std::string profile = c.arg_cstr(5);
        uint32_t pp_shader = c.arg(7);
        uint32_t pp_errors = c.arg(8);
        uint32_t pp_ctab = c.arg(9);

        if (pp_errors) c.mem.write<uint32_t>(pp_errors, 0);
        if (pp_ctab) c.mem.write<uint32_t>(pp_ctab, 0);

        const char* src_ptr = static_cast<const char*>(c.mem.to_host(src_va, src_len));
        if (!src_ptr || src_len == 0) { c.set_ret(0x80070057u); return; }
        std::string hlsl(src_ptr, src_len);

        std::vector<std::pair<std::string, std::string>> macros;
        if (defs_va) {
            uint32_t cur = defs_va;
            for (int i = 0; i < 64; ++i) {
                uint32_t name_va = c.mem.read<uint32_t>(cur);
                uint32_t def_va = c.mem.read<uint32_t>(cur + 4);
                if (!name_va) break;
                macros.push_back({c.mem.read_cstr(name_va), def_va ? c.mem.read_cstr(def_va) : ""});
                cur += 8;
            }
        }

        ShaderStage stage = (!profile.empty() && (profile[0] == 'p' || profile[0] == 'P'))
                                ? ShaderStage::Pixel : ShaderStage::Vertex;
        auto res = translate_hlsl_to_glsl(hlsl, entry, stage, macros);
        if (!res.ok) {
            std::fprintf(stderr, "[D3DX9] D3DXCompileShader('%s', '%s') FAILED: %s\n",
                         entry.c_str(), profile.c_str(), res.error.c_str());
            if (pp_errors) {
                uint32_t err_buf = create_d3dx_buffer(res.error.data(), static_cast<uint32_t>(res.error.size() + 1));
                c.mem.write<uint32_t>(pp_errors, err_buf);
            }
            c.set_ret(0x80004005u); // E_FAIL
            return;
        }

        // Pack binary shader blob: magic 'LFSS' (4) | stage (4) | num_samplers (4) | samplers | glsl_len (4) | glsl
        std::vector<uint8_t> blob;
        auto put32 = [&](uint32_t v) {
            uint8_t b[4]; std::memcpy(b, &v, 4); blob.insert(blob.end(), b, b + 4);
        };
        auto put_str = [&](const std::string& s) {
            put32(static_cast<uint32_t>(s.size()));
            blob.insert(blob.end(), s.begin(), s.end());
        };
        put32(0x5353464Cu); // 'LFSS'
        put32(stage == ShaderStage::Pixel ? 1u : 0u);
        put32(static_cast<uint32_t>(res.samplers.size()));
        for (const auto& s : res.samplers) {
            put_str(s.first);
            put32(static_cast<uint32_t>(s.second));
        }
        put_str(res.glsl);

        uint32_t buf_va = create_d3dx_buffer(blob.data(), static_cast<uint32_t>(blob.size()));
        if (pp_shader) c.mem.write<uint32_t>(pp_shader, buf_va);
        c.set_ret(0); // D3D_OK
    });

    // D3DXCreateTexture(pDevice, Width, Height, MipLevels, Usage, Format, Pool, ppTexture)
    X("D3DXCreateTexture", 8, [this](ThunkCall& c) {
        uint32_t w = c.arg(1), h = c.arg(2), levels = c.arg(3);
        uint32_t usage = c.arg(4), fmt = c.arg(5), pool = c.arg(6), pp_tex = c.arg(7);
        uint32_t tex_va = create_texture_internal(w, h, levels, usage, fmt, pool);
        if (pp_tex) c.mem.write<uint32_t>(pp_tex, tex_va);
        c.set_ret(tex_va ? 0u : 0x80004005u);
    });

    // Helper for loading textures from bytes
    auto create_tex_from_bytes = [this](ThunkCall& c, const uint8_t* data, size_t len,
                                        uint32_t p_src_info_va, uint32_t pp_tex_va, uint32_t usage) {
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> rgba;
        if (!decode_image_bytes(data, len, w, h, rgba)) {
            c.set_ret(0x88760B59u); // D3DXERR_INVALIDDATA
            return;
        }
        if (p_src_info_va && c.mem.to_host(p_src_info_va, 28)) {
            c.mem.write<uint32_t>(p_src_info_va + 0, w);
            c.mem.write<uint32_t>(p_src_info_va + 4, h);
            c.mem.write<uint32_t>(p_src_info_va + 8, 1);  // Depth
            c.mem.write<uint32_t>(p_src_info_va + 12, 1); // MipLevels
            c.mem.write<uint32_t>(p_src_info_va + 16, 21);// D3DFMT_A8R8G8B8
            c.mem.write<uint32_t>(p_src_info_va + 20, 3); // D3DRTYPE_TEXTURE
            c.mem.write<uint32_t>(p_src_info_va + 24, 4); // D3DXIFF_DDS
        }
        uint32_t tex_va = upload_rgba_texture(w, h, rgba.data(), usage);
        if (pp_tex_va) c.mem.write<uint32_t>(pp_tex_va, tex_va);
        c.set_ret(tex_va ? 0u : 0x80004005u);
    };

    // D3DXCreateTextureFromFileExA (14 args):
    // pDevice(0), pSrcFile(1), Width(2), Height(3), MipLevels(4), Usage(5), Format(6), Pool(7),
    // Filter(8), MipFilter(9), ColorKey(10), pSrcInfo(11), pPalette(12), ppTexture(13)
    X("D3DXCreateTextureFromFileExA", 14, [this, create_tex_from_bytes](ThunkCall& c) {
        std::string host_path = win32_.resolve_path(c.arg_cstr(1));
        std::ifstream ifs(host_path, std::ios::binary | std::ios::ate);
        if (!ifs) { c.set_ret(0x88760B59u); return; }
        auto sz = static_cast<size_t>(ifs.tellg());
        ifs.seekg(0);
        std::vector<uint8_t> buf(sz);
        ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(sz));
        create_tex_from_bytes(c, buf.data(), buf.size(), c.arg(11), c.arg(13), c.arg(5));
    });

    // D3DXCreateTextureFromFileInMemoryEx (15 args):
    // pDevice(0), pSrcData(1), SrcDataSize(2), Width(3), Height(4), MipLevels(5), Usage(6), Format(7),
    // Pool(8), Filter(9), MipFilter(10), ColorKey(11), pSrcInfo(12), pPalette(13), ppTexture(14)
    X("D3DXCreateTextureFromFileInMemoryEx", 15, [create_tex_from_bytes](ThunkCall& c) {
        uint32_t data_va = c.arg(1), sz = c.arg(2);
        const auto* ptr = static_cast<const uint8_t*>(c.mem.to_host(data_va, sz));
        if (!ptr || sz == 0) { c.set_ret(0x88760B59u); return; }
        create_tex_from_bytes(c, ptr, sz, c.arg(12), c.arg(14), c.arg(6));
    });

    // D3DXLoadSurfaceFromSurface (8 args)
    X("D3DXLoadSurfaceFromSurface", 8, [this](ThunkCall& c) {
        D3dSurfaceObj* dst = get_surface(c.arg(0));
        D3dSurfaceObj* src = get_surface(c.arg(3));
        if (dst && src && dst->texture_id && src->texture_id) {
            auto it_d = textures_.find(dst->texture_id);
            auto it_s = textures_.find(src->texture_id);
            if (it_d != textures_.end() && it_s != textures_.end()) {
                auto& dt = *it_d->second;
                auto& st = *it_s->second;
                if (dst->level < dt.mip_levels.size() && src->level < st.mip_levels.size()) {
                    auto& dl = dt.mip_levels[dst->level];
                    auto& sl = st.mip_levels[src->level];
                    if (dl.guest_buf && sl.guest_buf && dl.w == sl.w && dl.h == sl.h) {
                        std::memcpy(mem_.to_host(dl.guest_buf, dl.pitch * dl.h),
                                    mem_.to_host(sl.guest_buf, sl.pitch * sl.h),
                                    std::min(dl.pitch * dl.h, sl.pitch * sl.h));
                        upload_texture_level(dt, dst->level);
                    }
                }
            }
        }
        c.set_ret(0);
    });

    // D3DXMatrixInverse(pOut, pDeterminant, pM) -> returns pOut or NULL
    X("D3DXMatrixInverse", 3, [](ThunkCall& c) {
        uint32_t out_va = c.arg(0), det_va = c.arg(1), in_va = c.arg(2);
        const float* m = static_cast<const float*>(c.mem.to_host(in_va, 64));
        float* out = static_cast<float*>(c.mem.to_host(out_va, 64));
        if (!m || !out) { c.set_ret(0); return; }
        float tmp[16], det = 0.0f;
        bool ok = invert_4x4(m, tmp, &det);
        if (det_va) c.mem.write<float>(det_va, det);
        if (!ok) { c.set_ret(0); return; }
        std::memcpy(out, tmp, 64);
        c.set_ret(out_va);
    });

    X("D3DXSaveSurfaceToFileA", 5, [](ThunkCall& c) { c.set_ret(0); });
    X("D3DXSaveTextureToFileA", 4, [](ThunkCall& c) { c.set_ret(0); });
}

} // namespace lfs
