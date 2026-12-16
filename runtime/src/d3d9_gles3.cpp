#include "lfs/d3d9.h"
#include "lfs/cpu.h"
#include "lfs/memory.h"
#include "lfs/pe_loader.h"
#include "lfs/thunks.h"
#include "lfs/win32.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <tuple>

namespace lfs {

namespace {

// D3D9 constants
constexpr uint32_t D3DFMT_R8G8B8   = 20;
constexpr uint32_t D3DFMT_A8R8G8B8 = 21;
constexpr uint32_t D3DFMT_X8R8G8B8 = 22;
constexpr uint32_t D3DFMT_R5G6B5   = 23;
constexpr uint32_t D3DFMT_X1R5G5B5 = 24;
constexpr uint32_t D3DFMT_A1R5G5B5 = 25;
constexpr uint32_t D3DFMT_A4R4G4B4 = 26;
constexpr uint32_t D3DFMT_A8       = 28;
constexpr uint32_t D3DFMT_L8       = 50;
constexpr uint32_t D3DFMT_A8L8     = 51;
constexpr uint32_t D3DFMT_D16      = 80;
constexpr uint32_t D3DFMT_D24S8    = 75;
constexpr uint32_t D3DFMT_D24X8    = 77;
constexpr uint32_t D3DFMT_INDEX16  = 101;
constexpr uint32_t D3DFMT_INDEX32  = 102;

constexpr uint32_t D3DUSAGE_RENDERTARGET = 0x00000001;
constexpr uint32_t D3DUSAGE_DEPTHSTENCIL = 0x00000002;

uint32_t format_bpp(uint32_t fmt) {
    switch (fmt) {
        case D3DFMT_A8:
        case D3DFMT_L8: return 1;
        case D3DFMT_R5G6B5:
        case D3DFMT_X1R5G5B5:
        case D3DFMT_A1R5G5B5:
        case D3DFMT_A4R4G4B4:
        case D3DFMT_A8L8:
        case D3DFMT_D16: return 2;
        case D3DFMT_R8G8B8: return 3;
        default: return 4;
    }
}

void convert_d3d_pixels_to_rgba(uint32_t fmt, uint32_t w, uint32_t h,
                                const uint8_t* src, uint32_t pitch, std::vector<uint8_t>& out) {
    out.resize(static_cast<size_t>(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* row = src + static_cast<size_t>(y) * pitch;
        uint8_t* dst = out.data() + static_cast<size_t>(y) * w * 4;
        for (uint32_t x = 0; x < w; ++x) {
            if (fmt == D3DFMT_A8R8G8B8) {
                dst[x*4+0] = row[x*4+2];
                dst[x*4+1] = row[x*4+1];
                dst[x*4+2] = row[x*4+0];
                dst[x*4+3] = row[x*4+3];
            } else if (fmt == D3DFMT_X8R8G8B8) {
                dst[x*4+0] = row[x*4+2];
                dst[x*4+1] = row[x*4+1];
                dst[x*4+2] = row[x*4+0];
                dst[x*4+3] = 255;
            } else if (fmt == D3DFMT_R8G8B8) {
                dst[x*4+0] = row[x*3+2];
                dst[x*4+1] = row[x*3+1];
                dst[x*4+2] = row[x*3+0];
                dst[x*4+3] = 255;
            } else if (fmt == D3DFMT_R5G6B5) {
                uint16_t v = row[x*2] | (row[x*2+1] << 8);
                dst[x*4+0] = static_cast<uint8_t>(((v >> 11) & 0x1F) * 255 / 31);
                dst[x*4+1] = static_cast<uint8_t>(((v >> 5) & 0x3F) * 255 / 63);
                dst[x*4+2] = static_cast<uint8_t>((v & 0x1F) * 255 / 31);
                dst[x*4+3] = 255;
            } else if (fmt == D3DFMT_A4R4G4B4) {
                uint16_t v = row[x*2] | (row[x*2+1] << 8);
                dst[x*4+0] = static_cast<uint8_t>(((v >> 8) & 0xF) * 17);
                dst[x*4+1] = static_cast<uint8_t>(((v >> 4) & 0xF) * 17);
                dst[x*4+2] = static_cast<uint8_t>((v & 0xF) * 17);
                dst[x*4+3] = static_cast<uint8_t>(((v >> 12) & 0xF) * 17);
            } else if (fmt == D3DFMT_A1R5G5B5 || fmt == D3DFMT_X1R5G5B5) {
                uint16_t v = row[x*2] | (row[x*2+1] << 8);
                dst[x*4+0] = static_cast<uint8_t>(((v >> 10) & 0x1F) * 255 / 31);
                dst[x*4+1] = static_cast<uint8_t>(((v >> 5) & 0x1F) * 255 / 31);
                dst[x*4+2] = static_cast<uint8_t>((v & 0x1F) * 255 / 31);
                dst[x*4+3] = (fmt == D3DFMT_A1R5G5B5) ? ((v & 0x8000) ? 255 : 0) : 255;
            } else if (fmt == D3DFMT_A8) {
                dst[x*4+0] = dst[x*4+1] = dst[x*4+2] = 255;
                dst[x*4+3] = row[x];
            } else if (fmt == D3DFMT_L8) {
                dst[x*4+0] = dst[x*4+1] = dst[x*4+2] = row[x];
                dst[x*4+3] = 255;
            } else if (fmt == D3DFMT_A8L8) {
                dst[x*4+0] = dst[x*4+1] = dst[x*4+2] = row[x*2];
                dst[x*4+3] = row[x*2+1];
            } else {
                dst[x*4+0] = row[x*4+2];
                dst[x*4+1] = row[x*4+1];
                dst[x*4+2] = row[x*4+0];
                dst[x*4+3] = row[x*4+3];
            }
        }
    }
}

GLenum map_blend_factor(uint32_t f) {
    switch (f) {
        case 1:  return GL_ZERO;
        case 2:  return GL_ONE;
        case 3:  return GL_SRC_COLOR;
        case 4:  return GL_ONE_MINUS_SRC_COLOR;
        case 5:  return GL_SRC_ALPHA;
        case 6:  return GL_ONE_MINUS_SRC_ALPHA;
        case 7:  return GL_DST_ALPHA;
        case 8:  return GL_ONE_MINUS_DST_ALPHA;
        case 9:  return GL_DST_COLOR;
        case 10: return GL_ONE_MINUS_DST_COLOR;
        case 11: return GL_SRC_ALPHA_SATURATE;
        default: return GL_ONE;
    }
}

GLenum map_cmp_func(uint32_t f) {
    switch (f) {
        case 1: return GL_NEVER;
        case 2: return GL_LESS;
        case 3: return GL_EQUAL;
        case 4: return GL_LEQUAL;
        case 5: return GL_GREATER;
        case 6: return GL_NOTEQUAL;
        case 7: return GL_GEQUAL;
        case 8: return GL_ALWAYS;
        default: return GL_LEQUAL;
    }
}

GLenum map_address_mode(uint32_t m) {
    switch (m) {
        case 1: return GL_REPEAT;
        case 2: return GL_MIRRORED_REPEAT;
        case 3: return GL_CLAMP_TO_EDGE;
        case 4: return GL_CLAMP_TO_EDGE; // BORDER fallback on GLES
        default: return GL_REPEAT;
    }
}

void mat4_mul(const float a[16], const float b[16], float out[16]) {
    float r[16];
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            r[i*4+j] = a[i*4+0]*b[0*4+j] + a[i*4+1]*b[1*4+j] + a[i*4+2]*b[2*4+j] + a[i*4+3]*b[3*4+j];
        }
    }
    std::memcpy(out, r, 64);
}

const char* FFP_VS_SRC = R"(#version 300 es
precision highp float;
layout(location = 0) in vec4 a_pos;
layout(location = 2) in vec4 a_col;
layout(location = 4) in vec2 a_uv0;

uniform int u_is_rhw;
uniform vec2 u_viewport_size;
uniform float u_yflip;
uniform mat4 u_mvp;
uniform int u_has_color;

out vec4 v_col;
out vec2 v_uv0;

void main() {
    if (u_is_rhw != 0) {
        float nx = (a_pos.x / max(u_viewport_size.x, 1.0)) * 2.0 - 1.0;
        float ny = 1.0 - (a_pos.y / max(u_viewport_size.y, 1.0)) * 2.0;
        float nz = a_pos.z * 2.0 - 1.0;
        gl_Position = vec4(nx, ny * u_yflip, nz, 1.0);
    } else {
        vec4 p = vec4(a_pos.xyz, 1.0) * u_mvp;
        gl_Position = vec4(p.x, p.y * u_yflip, p.z * 2.0 - p.w, p.w);
    }
    v_col = (u_has_color != 0) ? a_col.bgra : vec4(1.0);
    v_uv0 = a_uv0;
}
)";

const char* FFP_FS_SRC = R"(#version 300 es
precision highp float;
in vec4 v_col;
in vec2 v_uv0;
out vec4 o_fragColor;

uniform sampler2D u_tex0;
uniform int u_use_tex0;
uniform int u_color_op;
uniform float u_alpha_test_enable;
uniform float u_alpha_ref;

void main() {
    vec4 c = v_col;
    if (u_use_tex0 != 0) {
        vec4 t = texture(u_tex0, v_uv0);
        if (u_color_op == 2) { // SELECTARG1 (TEXTURE)
            c = t;
        } else if (u_color_op == 5) { // MODULATE2X
            c = vec4(t.rgb * v_col.rgb * 2.0, t.a * v_col.a);
        } else { // MODULATE (default)
            c = t * v_col;
        }
    }
    if (u_alpha_test_enable > 0.5 && c.a < u_alpha_ref) discard;
    o_fragColor = c;
}
)";

GLuint compile_gl_shader(GLenum type, const std::string& src, const char* tag) {
    GLuint s = glCreateShader(type);
    const char* p = src.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::fprintf(stderr, "[D3D9-GL] Shader compile error (%s): %s\n", tag, log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

uint32_t prim_vertex_count(uint32_t prim_type, uint32_t prim_count) {
    switch (prim_type) {
        case 1: return prim_count;          // POINTLIST
        case 2: return prim_count * 2;      // LINELIST
        case 3: return prim_count + 1;      // LINESTRIP
        case 4: return prim_count * 3;      // TRIANGLELIST
        case 5: return prim_count + 2;      // TRIANGLESTRIP
        case 6: return prim_count + 2;      // TRIANGLEFAN
        default: return prim_count * 3;
    }
}

GLenum map_prim_type(uint32_t prim_type) {
    switch (prim_type) {
        case 1: return GL_POINTS;
        case 2: return GL_LINES;
        case 3: return GL_LINE_STRIP;
        case 4: return GL_TRIANGLES;
        case 5: return GL_TRIANGLE_STRIP;
        case 6: return GL_TRIANGLE_FAN;
        default: return GL_TRIANGLES;
    }
}

} // namespace

D3d9Backend::D3d9Backend(GuestMemory& mem, ThunkTable& thunks, Win32State& win32)
    : mem_(mem), thunks_(thunks), win32_(win32) {
    // Default D3D9 render states
    std::memset(render_states_, 0, sizeof(render_states_));
    render_states_[7]  = 1;  // ZENABLE = TRUE
    render_states_[14] = 1;  // ZWRITEENABLE = TRUE
    render_states_[23] = 4;  // ZFUNC = LESSEQUAL
    render_states_[22] = 3;  // CULLMODE = CCW
    render_states_[19] = 2;  // SRCBLEND = ONE
    render_states_[20] = 1;  // DESTBLEND = ZERO
    render_states_[27] = 0;  // ALPHABLENDENABLE = FALSE
    render_states_[15] = 0;  // ALPHATESTENABLE = FALSE
    render_states_[24] = 0;  // ALPHAREF = 0
    render_states_[25] = 8;  // ALPHAFUNC = ALWAYS
    render_states_[168] = 0xF; // COLORWRITEENABLE = RGBA
    for (int s = 0; s < 8; ++s) {
        sampler_states_[s][1] = 1; // ADDRESSU = WRAP
        sampler_states_[s][2] = 1; // ADDRESSV = WRAP
        sampler_states_[s][5] = 2; // MAGFILTER = LINEAR
        sampler_states_[s][6] = 2; // MINFILTER = LINEAR
        sampler_states_[s][7] = 0; // MIPFILTER = NONE
        tss_states_[s][1] = (s == 0) ? 4 : 1; // COLOROP: MODULATE on stage 0, DISABLE on 1..7
        tss_states_[s][4] = (s == 0) ? 4 : 1; // ALPHAOP
    }
}

D3d9Backend::~D3d9Backend() {
    shutdown();
}

void D3d9Backend::shutdown() {
    if (gl_ready_) {
        for (auto& kv : prog_cache_) if (kv.second.prog) glDeleteProgram(kv.second.prog);
        prog_cache_.clear();
        if (ffp_prog_) { glDeleteProgram(ffp_prog_); ffp_prog_ = 0; }
        if (white_tex_) { glDeleteTextures(1, &white_tex_); white_tex_ = 0; }
        if (up_vbo_) { glDeleteBuffers(1, &up_vbo_); up_vbo_ = 0; }
        if (up_ibo_) { glDeleteBuffers(1, &up_ibo_); up_ibo_ = 0; }
        if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
        gl_ready_ = false;
    }
}

uint32_t D3d9Backend::build_vtable(
    const std::string& iface_name,
    const std::vector<std::tuple<std::string, uint16_t, std::function<void(ThunkCall&)>>>& methods) {
    uint32_t vt_va = mem_.alloc_com(static_cast<uint32_t>(methods.size() * 4), 16);
    for (size_t i = 0; i < methods.size(); ++i) {
        const auto& [mname, nargs, fn] = methods[i];
        std::string key = "COM::" + iface_name + "::" + mname;
        uint32_t thunk_va = thunks_.register_thunk(key, nargs, fn);
        mem_.write<uint32_t>(vt_va + static_cast<uint32_t>(i * 4), thunk_va);
    }
    return vt_va;
}

uint32_t D3d9Backend::alloc_com_obj(uint32_t vtable_va, uint32_t host_id) {
    uint32_t va = mem_.alloc_com(8, 8);
    mem_.write<uint32_t>(va + 0, vtable_va);
    mem_.write<uint32_t>(va + 4, host_id);
    return va;
}

uint32_t D3d9Backend::get_host_id(uint32_t obj_va) const {
    if (!obj_va) return 0;
    return mem_.read<uint32_t>(obj_va + 4);
}

D3dTextureObj* D3d9Backend::get_texture(uint32_t obj_va) {
    uint32_t id = get_host_id(obj_va);
    auto it = textures_.find(id);
    return it != textures_.end() ? it->second.get() : nullptr;
}

D3dSurfaceObj* D3d9Backend::get_surface(uint32_t obj_va) {
    uint32_t id = get_host_id(obj_va);
    auto it = surfaces_.find(id);
    return it != surfaces_.end() ? it->second.get() : nullptr;
}

bool D3d9Backend::init_gl_resources() {
    if (gl_ready_) return true;
    if (win32_.platform().init_gl) {
        if (!win32_.platform().init_gl(backbuffer_w_, backbuffer_h_)) {
            std::fprintf(stderr, "[D3D9-GL] platform.init_gl failed!\n");
            return false;
        }
    }

    glGenVertexArrays(1, &vao_);
    glBindVertexArray(vao_);
    glGenBuffers(1, &up_vbo_);
    glGenBuffers(1, &up_ibo_);

    // 1x1 white fallback texture
    glGenTextures(1, &white_tex_);
    glBindTexture(GL_TEXTURE_2D, white_tex_);
    uint32_t white = 0xFFFFFFFFu;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    // Compile FFP uber-shader
    GLuint vs = compile_gl_shader(GL_VERTEX_SHADER, FFP_VS_SRC, "FFP_VS");
    GLuint fs = compile_gl_shader(GL_FRAGMENT_SHADER, FFP_FS_SRC, "FFP_FS");
    ffp_prog_ = glCreateProgram();
    glAttachShader(ffp_prog_, vs);
    glAttachShader(ffp_prog_, fs);
    glLinkProgram(ffp_prog_);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = 0;
    glGetProgramiv(ffp_prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetProgramInfoLog(ffp_prog_, sizeof(log), nullptr, log);
        std::fprintf(stderr, "[D3D9-GL] FFP link failed: %s\n", log);
        return false;
    }

    gl_ready_ = true;
    std::fprintf(stderr, "[D3D9-GL] Initialized GLES3 backend (%ux%u, GL=%s)\n",
                 backbuffer_w_, backbuffer_h_, reinterpret_cast<const char*>(glGetString(GL_VERSION)));
    return true;
}

uint32_t D3d9Backend::create_d3dx_buffer(const void* data, uint32_t size) {
    uint32_t id = next_id_++;
    auto obj = std::make_unique<D3dxBufferObj>();
    obj->id = id;
    obj->size = size;
    obj->data_va = mem_.heap_alloc(std::max<uint32_t>(size, 16), true);
    if (data && size > 0) {
        if (void* dst = mem_.to_host(obj->data_va, size)) std::memcpy(dst, data, size);
    }
    obj->guest_va = alloc_com_obj(vt_d3dxbuf_, id);
    uint32_t va = obj->guest_va;
    d3dx_bufs_[id] = std::move(obj);
    return va;
}

uint32_t D3d9Backend::create_texture_internal(uint32_t w, uint32_t h, uint32_t levels,
                                              uint32_t usage, uint32_t fmt, uint32_t pool) {
    if (w == 0) w = 1;
    if (h == 0) h = 1;
    if (levels == 0) levels = 1;
    if (fmt == 0) fmt = D3DFMT_A8R8G8B8;

    uint32_t id = next_id_++;
    auto tex = std::make_unique<D3dTextureObj>();
    tex->id = id;
    tex->width = w;
    tex->height = h;
    tex->levels = 1; // Keep single base level + mipmap auto-gen on GLES for memory efficiency
    tex->usage = usage;
    tex->format = fmt;
    tex->pool = pool;

    if (gl_ready_) {
        glGenTextures(1, &tex->gl_tex);
        glBindTexture(GL_TEXTURE_2D, tex->gl_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                     0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

        if (usage & D3DUSAGE_RENDERTARGET) {
            glGenFramebuffers(1, &tex->gl_fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, tex->gl_fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex->gl_tex, 0);
            glGenRenderbuffers(1, &tex->gl_depth_rb);
            glBindRenderbuffer(GL_RENDERBUFFER, tex->gl_depth_rb);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, tex->gl_depth_rb);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
    }

    D3dTextureObj::Level lv;
    lv.w = w;
    lv.h = h;
    lv.pitch = w * format_bpp(fmt);
    tex->mip_levels.push_back(lv);

    tex->guest_va = alloc_com_obj(vt_texture_, id);
    uint32_t va = tex->guest_va;
    textures_[id] = std::move(tex);
    return va;
}

uint32_t D3d9Backend::upload_rgba_texture(uint32_t w, uint32_t h, const uint8_t* rgba, uint32_t usage) {
    uint32_t va = create_texture_internal(w, h, 1, usage, D3DFMT_A8R8G8B8, 1);
    D3dTextureObj* tex = get_texture(va);
    if (!tex) return 0;
    if (gl_ready_ && tex->gl_tex && rgba) {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex->gl_tex);
        last_gl_tex_[0] = tex->gl_tex;
        sampler_dirty_[0] = true;
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                     0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
#ifdef __ANDROID__
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
#else
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
#endif
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    return va;
}

void D3d9Backend::upload_texture_level(D3dTextureObj& tex, uint32_t level) {
    if (!gl_ready_ || !tex.gl_tex || level >= tex.mip_levels.size()) return;
    auto& lv = tex.mip_levels[level];
    if (!lv.guest_buf) return;
    const auto* src = static_cast<const uint8_t*>(mem_.to_host(lv.guest_buf, lv.pitch * lv.h));
    if (!src) return;
    std::vector<uint8_t> rgba;
    convert_d3d_pixels_to_rgba(tex.format, lv.w, lv.h, src, lv.pitch, rgba);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex.gl_tex);
    last_gl_tex_[0] = tex.gl_tex;
    sampler_dirty_[0] = true;
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(lv.w), static_cast<GLsizei>(lv.h),
                    GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
}

void D3d9Backend::apply_render_states() {
    if (!rs_dirty_) return;
    rs_dirty_ = false;

    // Depth test & write
    if (render_states_[7]) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(map_cmp_func(render_states_[23]));
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDepthMask(render_states_[14] ? GL_TRUE : GL_FALSE);

    // Cull mode (account for offscreen RT Y-flip!)
    bool offscreen = (cur_rt_surf_id_ != 0);
    uint32_t cull = render_states_[22];
    if (cull == 1) { // D3DCULL_NONE
        glDisable(GL_CULL_FACE);
    } else {
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        // D3D default CW front-face (CULL_CCW=3 culls CCW -> CW is front)
        bool cw_front = (cull == 3);
        if (offscreen) cw_front = !cw_front;
        glFrontFace(cw_front ? GL_CW : GL_CCW);
    }

    // Alpha blending
    if (render_states_[27]) {
        glEnable(GL_BLEND);
        glBlendFunc(map_blend_factor(render_states_[19]), map_blend_factor(render_states_[20]));
        uint32_t bop = render_states_[171];
        GLenum eq = GL_FUNC_ADD;
        if (bop == 2) eq = GL_FUNC_SUBTRACT;
        else if (bop == 3) eq = GL_FUNC_REVERSE_SUBTRACT;
        else if (bop == 4) eq = GL_MIN;
        else if (bop == 5) eq = GL_MAX;
        glBlendEquation(eq);
    } else {
        glDisable(GL_BLEND);
    }

    // Color write mask
    uint32_t cw = render_states_[168];
    glColorMask((cw & 1) != 0, (cw & 2) != 0, (cw & 4) != 0, (cw & 8) != 0);

    // Scissor
    if (render_states_[174]) glEnable(GL_SCISSOR_TEST);
    else glDisable(GL_SCISSOR_TEST);
}

void D3d9Backend::apply_samplers() {
    for (int s = 0; s < 4; ++s) { // LFS uses at most s0..s3 (4 samplers)
        GLuint tex = white_tex_;
        if (bound_textures_[s]) {
            auto it = textures_.find(bound_textures_[s]);
            if (it != textures_.end() && it->second->gl_tex) tex = it->second->gl_tex;
        }
        if (tex == last_gl_tex_[s] && !sampler_dirty_[s]) continue;
        glActiveTexture(GL_TEXTURE0 + s);
        if (tex != last_gl_tex_[s]) {
            glBindTexture(GL_TEXTURE_2D, tex);
            last_gl_tex_[s] = tex;
        }
        if (sampler_dirty_[s]) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, map_address_mode(sampler_states_[s][1]));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, map_address_mode(sampler_states_[s][2]));
            GLint mag = (sampler_states_[s][5] == 1) ? GL_NEAREST : GL_LINEAR;
            GLint min = (sampler_states_[s][6] == 1) ? GL_NEAREST : GL_LINEAR;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min);
            sampler_dirty_[s] = false;
        }
    }
}

void D3d9Backend::bind_program_and_uniforms(bool is_rhw) {
    float yflip = (cur_rt_surf_id_ != 0) ? -1.0f : 1.0f;
    float alpha_en = render_states_[15] ? 1.0f : 0.0f;
    float alpha_ref = static_cast<float>(render_states_[24] & 0xFF) / 255.0f;

    if (cur_vs_id_ && cur_ps_id_) {
        uint64_t key = (static_cast<uint64_t>(cur_vs_id_) << 32) | cur_ps_id_;
        auto it = prog_cache_.find(key);
        if (it == prog_cache_.end()) {
            auto ivs = shaders_.find(cur_vs_id_);
            auto ips = shaders_.find(cur_ps_id_);
            if (ivs != shaders_.end() && ips != shaders_.end() &&
                ivs->second->gl_shader && ips->second->gl_shader) {
                GLuint p = glCreateProgram();
                bool loaded_from_cache = false;
                std::string cache_file;
                const std::string& cdir = win32_.platform().cache_dir;
                if (!cdir.empty()) {
                    // Hash VS + PS GLSL + GL driver strings (FNV-1a 64-bit)
                    uint64_t h = 14695981039346656037ull;
                    auto mix_str = [&](const char* s, size_t n) {
                        for (size_t i = 0; i < n; ++i) {
                            h ^= static_cast<uint8_t>(s[i]);
                            h *= 1099511628211ull;
                        }
                    };
                    const char* ren = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
                    const char* ver = reinterpret_cast<const char*>(glGetString(GL_VERSION));
                    if (ren) mix_str(ren, std::strlen(ren));
                    if (ver) mix_str(ver, std::strlen(ver));
                    mix_str(ivs->second->glsl.data(), ivs->second->glsl.size());
                    mix_str(ips->second->glsl.data(), ips->second->glsl.size());

                    char hex[32];
                    std::snprintf(hex, sizeof(hex), "%016llx.bin", static_cast<unsigned long long>(h));
                    std::string dir = cdir + "/shaders";
                    std::error_code ec;
                    std::filesystem::create_directories(dir, ec);
                    cache_file = dir + "/" + hex;

                    std::ifstream ifs(cache_file, std::ios::binary);
                    if (ifs) {
                        uint32_t magic = 0, fmt = 0, blen = 0;
                        ifs.read(reinterpret_cast<char*>(&magic), 4);
                        ifs.read(reinterpret_cast<char*>(&fmt), 4);
                        ifs.read(reinterpret_cast<char*>(&blen), 4);
                        if (ifs && magic == 0x4253464Cu && blen > 0 && blen < 4 * 1024 * 1024) {
                            std::vector<uint8_t> bin(blen);
                            ifs.read(reinterpret_cast<char*>(bin.data()), blen);
                            if (ifs) {
                                glProgramBinary(p, static_cast<GLenum>(fmt), bin.data(), static_cast<GLsizei>(blen));
                                GLint ok_bin = 0;
                                glGetProgramiv(p, GL_LINK_STATUS, &ok_bin);
                                if (ok_bin) loaded_from_cache = true;
                            }
                        }
                    }
                }

                GLint ok = loaded_from_cache ? GL_TRUE : GL_FALSE;
                if (!loaded_from_cache) {
                    glAttachShader(p, ivs->second->gl_shader);
                    glAttachShader(p, ips->second->gl_shader);
                    glLinkProgram(p);
                    glGetProgramiv(p, GL_LINK_STATUS, &ok);
                    if (ok && !cache_file.empty()) {
                        GLint blen = 0;
                        glGetProgramiv(p, GL_PROGRAM_BINARY_LENGTH, &blen);
                        if (blen > 0 && blen < 4 * 1024 * 1024) {
                            std::vector<uint8_t> bin(static_cast<size_t>(blen));
                            GLenum fmt = 0;
                            GLsizei actual = 0;
                            glGetProgramBinary(p, blen, &actual, &fmt, bin.data());
                            if (actual > 0) {
                                std::ofstream ofs(cache_file, std::ios::binary | std::ios::trunc);
                                if (ofs) {
                                    uint32_t magic = 0x4253464Cu; // 'LFSB'
                                    uint32_t ufmt = static_cast<uint32_t>(fmt);
                                    uint32_t ulen = static_cast<uint32_t>(actual);
                                    ofs.write(reinterpret_cast<const char*>(&magic), 4);
                                    ofs.write(reinterpret_cast<const char*>(&ufmt), 4);
                                    ofs.write(reinterpret_cast<const char*>(&ulen), 4);
                                    ofs.write(reinterpret_cast<const char*>(bin.data()), actual);
                                }
                            }
                        }
                    }
                }
                if (!ok) {
                    char log[1024] = {};
                    glGetProgramInfoLog(p, sizeof(log), nullptr, log);
                    std::fprintf(stderr, "[D3D9-GL] Program link failed (vs=%u ps=%u): %s\n",
                                 cur_vs_id_, cur_ps_id_, log);
                    glDeleteProgram(p);
                    p = 0;
                } else {
                    glUseProgram(p);
                    last_gl_prog_ = p;
                    for (const auto& sp : ips->second->samplers) {
                        GLint loc = glGetUniformLocation(p, sp.first.c_str());
                        if (loc >= 0) glUniform1i(loc, sp.second);
                    }
                }
                LinkedProgram lp;
                lp.prog = p;
                if (p) {
                    lp.loc_vc = glGetUniformLocation(p, "u_vc");
                    lp.loc_pc = glGetUniformLocation(p, "u_pc");
                    lp.loc_yflip = glGetUniformLocation(p, "u_yflip");
                    lp.loc_alpha_test = glGetUniformLocation(p, "u_alpha_test_enable");
                    lp.loc_alpha_ref = glGetUniformLocation(p, "u_alpha_ref");
                    lp.loc_fog_enable = glGetUniformLocation(p, "u_fog_enable");
                    lp.loc_fog_color = glGetUniformLocation(p, "u_fog_color");
                }
                it = prog_cache_.emplace(key, lp).first;
            }
        }
        if (it != prog_cache_.end() && it->second.prog) {
            ++shader_draws_;
            static bool logged_first_3d = false;
            if (!logged_first_3d) {
                logged_first_3d = true;
                std::fprintf(stderr, "[D3D9-GL] FIRST 3D PROGRAMMABLE SHADER DRAW! (vs=%u ps=%u, frame=%u)\n",
                             cur_vs_id_, cur_ps_id_, frames_presented_);
            }
            const auto& lp = it->second;
            bool prog_changed = (last_gl_prog_ != lp.prog);
            if (prog_changed) {
                glUseProgram(lp.prog);
                last_gl_prog_ = lp.prog;
            }
            if ((prog_changed || vs_consts_dirty_) && lp.loc_vc >= 0) {
                glUniform4fv(lp.loc_vc, 128, vs_consts_);
                vs_consts_dirty_ = false;
            }
            if ((prog_changed || ps_consts_dirty_) && lp.loc_pc >= 0) {
                glUniform4fv(lp.loc_pc, 32, ps_consts_);
                ps_consts_dirty_ = false;
            }
            if (lp.loc_yflip >= 0) glUniform1f(lp.loc_yflip, yflip);
            if (lp.loc_alpha_test >= 0) glUniform1f(lp.loc_alpha_test, alpha_en);
            if (lp.loc_alpha_ref >= 0) glUniform1f(lp.loc_alpha_ref, alpha_ref);
            if (lp.loc_fog_enable >= 0) glUniform1f(lp.loc_fog_enable, render_states_[28] ? 1.0f : 0.0f);
            if (lp.loc_fog_color >= 0) {
                uint32_t fc = render_states_[34];
                glUniform4f(lp.loc_fog_color,
                            ((fc >> 16) & 0xFF) / 255.0f,
                            ((fc >> 8) & 0xFF) / 255.0f,
                            (fc & 0xFF) / 255.0f, 1.0f);
            }
            return;
        }
    }

    // Fixed-function pipeline fallback (2D menus, HUD, XYZRHW quads, FFP 3D)
    if (last_gl_prog_ != ffp_prog_) {
        glUseProgram(ffp_prog_);
        last_gl_prog_ = ffp_prog_;
    }
    glUniform1i(glGetUniformLocation(ffp_prog_, "u_is_rhw"), is_rhw ? 1 : 0);
    glUniform2f(glGetUniformLocation(ffp_prog_, "u_viewport_size"),
                static_cast<float>(vp_w_), static_cast<float>(vp_h_));
    glUniform1f(glGetUniformLocation(ffp_prog_, "u_yflip"), yflip);
    float wv[16], wvp[16];
    mat4_mul(world_mat_, view_mat_, wv);
    mat4_mul(wv, proj_mat_, wvp);
    glUniformMatrix4fv(glGetUniformLocation(ffp_prog_, "u_mvp"), 1, GL_FALSE, wvp);
    bool has_tex0 = (bound_textures_[0] != 0) && (tss_states_[0][1] != 1);
    glUniform1i(glGetUniformLocation(ffp_prog_, "u_tex0"), 0);
    glUniform1i(glGetUniformLocation(ffp_prog_, "u_use_tex0"), has_tex0 ? 1 : 0);
    glUniform1i(glGetUniformLocation(ffp_prog_, "u_color_op"), static_cast<int>(tss_states_[0][1]));
    glUniform1f(glGetUniformLocation(ffp_prog_, "u_alpha_test_enable"), alpha_en);
    glUniform1f(glGetUniformLocation(ffp_prog_, "u_alpha_ref"), alpha_ref);
}

void D3d9Backend::setup_vertex_attribs(const void* up_verts, uint32_t up_stride, uint32_t base_vertex, bool& out_is_rhw) {
    out_is_rhw = false;
    glBindVertexArray(vao_);
    for (GLuint loc = 0; loc < 8; ++loc) glDisableVertexAttribArray(loc);
    glVertexAttrib4f(2, 1.0f, 1.0f, 1.0f, 1.0f); // default COLOR0 = white
    glVertexAttrib4f(3, 0.0f, 0.0f, 0.0f, 1.0f); // default COLOR1 = black

    auto bind_stream_vbo = [&](uint32_t stream_idx, uint32_t& stride_out, uintptr_t& base_off_out) -> bool {
        if (up_verts) {
            glBindBuffer(GL_ARRAY_BUFFER, up_vbo_);
            stride_out = up_stride;
            base_off_out = static_cast<uintptr_t>(base_vertex) * up_stride;
            return true;
        }
        if (stream_idx >= 8 || !streams_[stream_idx].vb_id) return false;
        auto it = buffers_.find(streams_[stream_idx].vb_id);
        if (it == buffers_.end()) return false;
        auto& vb = *it->second;
        glBindBuffer(GL_ARRAY_BUFFER, vb.gl_bo);
        if (vb.dirty && vb.guest_data) {
            if (const void* p = mem_.to_host(vb.guest_data, vb.size)) {
                glBufferData(GL_ARRAY_BUFFER, vb.size, p, GL_DYNAMIC_DRAW);
            }
            vb.dirty = false;
        }
        stride_out = streams_[stream_idx].stride;
        base_off_out = streams_[stream_idx].offset + static_cast<uintptr_t>(base_vertex) * stride_out;
        return stride_out > 0;
    };

    bool has_color = false;
    if (cur_vdecl_id_) {
        auto it = vdecls_.find(cur_vdecl_id_);
        if (it != vdecls_.end()) {
            for (const auto& el : it->second->elements) {
                uint32_t stride = 0;
                uintptr_t base_off = 0;
                if (!bind_stream_vbo(el.stream, stride, base_off)) continue;

                int loc = -1;
                if (el.usage == 0) loc = 0;                             // POSITION
                else if (el.usage == 9) { loc = 0; out_is_rhw = true; } // POSITIONT
                else if (el.usage == 3) loc = 1;                        // NORMAL
                else if (el.usage == 10) { loc = (el.usage_index == 0) ? 2 : 3; has_color = true; } // COLOR
                else if (el.usage == 5) loc = 4 + el.usage_index;       // TEXCOORD
                if (loc < 0 || loc >= 8) continue;

                GLint comps = 4;
                GLenum gltype = GL_FLOAT;
                GLboolean norm = GL_FALSE;
                switch (el.type) {
                    case 0: comps = 1; gltype = GL_FLOAT; break;
                    case 1: comps = 2; gltype = GL_FLOAT; break;
                    case 2: comps = 3; gltype = GL_FLOAT; break;
                    case 3: comps = 4; gltype = GL_FLOAT; break;
                    case 4: comps = 4; gltype = GL_UNSIGNED_BYTE; norm = GL_TRUE; break; // D3DCOLOR
                    case 5: comps = 4; gltype = GL_UNSIGNED_BYTE; norm = GL_FALSE; break;
                    case 6: comps = 2; gltype = GL_SHORT; break;
                    case 7: comps = 4; gltype = GL_SHORT; break;
                    case 8: comps = 4; gltype = GL_UNSIGNED_BYTE; norm = GL_TRUE; break;
                    default: comps = 3; gltype = GL_FLOAT; break;
                }
                glEnableVertexAttribArray(static_cast<GLuint>(loc));
                glVertexAttribPointer(static_cast<GLuint>(loc), comps, gltype, norm,
                                      static_cast<GLsizei>(stride),
                                      reinterpret_cast<const void*>(base_off + el.offset));
            }
        }
    } else if (cur_fvf_) {
        uint32_t stride = 0;
        uintptr_t base_off = 0;
        if (bind_stream_vbo(0, stride, base_off)) {
            uint32_t off = 0;
            uint32_t pos_mask = cur_fvf_ & 0x0E;
            if (pos_mask == 0x04) { // D3DFVF_XYZRHW
                out_is_rhw = true;
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, static_cast<GLsizei>(stride),
                                      reinterpret_cast<const void*>(base_off + off));
                off += 16;
            } else if (pos_mask == 0x02) { // D3DFVF_XYZ
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, static_cast<GLsizei>(stride),
                                      reinterpret_cast<const void*>(base_off + off));
                off += 12;
            }
            if (cur_fvf_ & 0x10) { // D3DFVF_NORMAL
                glEnableVertexAttribArray(1);
                glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, static_cast<GLsizei>(stride),
                                      reinterpret_cast<const void*>(base_off + off));
                off += 12;
            }
            if (cur_fvf_ & 0x40) { // D3DFVF_DIFFUSE
                has_color = true;
                glEnableVertexAttribArray(2);
                glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, static_cast<GLsizei>(stride),
                                      reinterpret_cast<const void*>(base_off + off));
                off += 4;
            }
            if (cur_fvf_ & 0x80) { // D3DFVF_SPECULAR
                glEnableVertexAttribArray(3);
                glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, static_cast<GLsizei>(stride),
                                      reinterpret_cast<const void*>(base_off + off));
                off += 4;
            }
            uint32_t tex_cnt = (cur_fvf_ >> 8) & 0xF;
            for (uint32_t t = 0; t < std::min<uint32_t>(tex_cnt, 4); ++t) {
                glEnableVertexAttribArray(4 + t);
                glVertexAttribPointer(4 + t, 2, GL_FLOAT, GL_FALSE, static_cast<GLsizei>(stride),
                                      reinterpret_cast<const void*>(base_off + off));
                off += 8;
            }
        }
    }

    if (!cur_vs_id_ || !cur_ps_id_) {
        glUseProgram(ffp_prog_);
        glUniform1i(glGetUniformLocation(ffp_prog_, "u_has_color"), has_color ? 1 : 0);
    }
}

void D3d9Backend::draw_common(uint32_t prim_type, uint32_t prim_count,
                              const void* up_verts, uint32_t up_stride,
                              const void* up_indices, uint32_t idx_fmt,
                              uint32_t start_vertex, uint32_t base_vertex, uint32_t start_index) {
    if (!gl_ready_ || prim_count == 0) return;

    uint32_t vcount = prim_vertex_count(prim_type, prim_count);
    bool indexed = (up_indices != nullptr) || (idx_fmt != 0);

    if (up_verts && !indexed) {
        glBindBuffer(GL_ARRAY_BUFFER, up_vbo_);
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vcount) * up_stride, up_verts, GL_STREAM_DRAW);
    }

    bool is_rhw = false;
    setup_vertex_attribs(up_verts, up_stride, base_vertex, is_rhw);
    apply_render_states();
    apply_samplers();
    bind_program_and_uniforms(is_rhw);

    GLenum mode = map_prim_type(prim_type);
    if (!indexed) {
        glDrawArrays(mode, static_cast<GLint>(start_vertex), static_cast<GLsizei>(vcount));
    } else if (up_indices) {
        GLenum itype = (idx_fmt == D3DFMT_INDEX32) ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
        size_t isize = (itype == GL_UNSIGNED_INT) ? 4 : 2;
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, up_ibo_);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(vcount * isize), up_indices, GL_STREAM_DRAW);
        glDrawElements(mode, static_cast<GLsizei>(vcount), itype, nullptr);
    } else {
        auto it = buffers_.find(cur_ib_id_);
        if (it == buffers_.end()) return;
        auto& ib = *it->second;
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib.gl_bo);
        if (ib.dirty && ib.guest_data) {
            if (const void* p = mem_.to_host(ib.guest_data, ib.size)) {
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, ib.size, p, GL_DYNAMIC_DRAW);
            }
            ib.dirty = false;
        }
        GLenum itype = (ib.format == D3DFMT_INDEX32) ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
        size_t isize = (itype == GL_UNSIGNED_INT) ? 4 : 2;
        glDrawElements(mode, static_cast<GLsizei>(vcount), itype,
                       reinterpret_cast<const void*>(static_cast<uintptr_t>(start_index) * isize));
    }
}

bool D3d9Backend::init() {
    // LFS strictly filters EnumAdapterModes to Width >= 640 && Height >= 480 (0x280 x 0x1e0).
    // Normalize requested desktop mode while preserving widescreen aspect when height < 480.
    uint32_t req_w = win32_.platform().screen_width;
    uint32_t req_h = win32_.platform().screen_height;
    if (req_w < 640 || req_h < 480) {
        if (req_w > 0 && req_h > 0 && req_h < 480) {
            uint32_t scaled_w = static_cast<uint32_t>(std::lround(static_cast<double>(req_w) * 480.0 / req_h));
            scaled_w = (scaled_w + 1u) & ~1u; // even width
            desktop_w_ = std::max<uint32_t>(scaled_w, 640);
            desktop_h_ = 480;
        } else {
            desktop_w_ = std::max<uint32_t>(req_w, 640);
            desktop_h_ = std::max<uint32_t>(req_h, 480);
        }
        std::fprintf(stderr, "[D3D9] Requested %ux%u is below LFS minimum 640x480; exposing virtual desktop mode %ux%u\n",
                     req_w, req_h, desktop_w_, desktop_h_);
    } else {
        desktop_w_ = req_w;
        desktop_h_ = req_h;
    }

    backbuffer_w_ = desktop_w_;
    backbuffer_h_ = desktop_h_;
    vp_w_ = static_cast<int32_t>(backbuffer_w_);
    vp_h_ = static_cast<int32_t>(backbuffer_h_);

    // Build real deduplicated D3DFMT_X8R8G8B8 display mode table (all >= 640x480)
    adapter_modes_.clear();
    auto add_mode = [&](uint32_t w, uint32_t h) {
        if (w < 640 || h < 480) return;
        for (const auto& m : adapter_modes_) {
            if (m.width == w && m.height == h) return;
        }
        adapter_modes_.push_back(DisplayMode{w, h, 60, D3DFMT_X8R8G8B8});
    };
    add_mode(desktop_w_, desktop_h_);
    add_mode(640, 480);
    add_mode(800, 600);
    add_mode(854, 480);
    add_mode(960, 540);
    add_mode(1024, 576);
    add_mode(1280, 720);

    std::fprintf(stderr, "[D3D9] Virtual adapter 0 ready: desktop=%ux%u@60Hz X8R8G8B8, %zu modes enumerated\n",
                 desktop_w_, desktop_h_, adapter_modes_.size());

    using M = std::tuple<std::string, uint16_t, std::function<void(ThunkCall&)>>;
    auto noop_ok = [](ThunkCall& c) { c.set_ret(0); };
    auto ref_one = [](ThunkCall& c) { c.set_ret(1); };
    auto qi_self = [](ThunkCall& c) {
        if (!c.arg(2)) { c.set_ret(0x80004003u); return; } // E_POINTER
        c.mem.write<uint32_t>(c.arg(2), c.arg(0));
        c.set_ret(0);
    };

    // --- IDirect3DQuery9 (8 methods: QI, AddRef, Release, GetDevice, GetType, GetDataSize, Issue, GetData) ---
    vt_query_ = build_vtable("IDirect3DQuery9", {
        M{"QueryInterface", 3, qi_self},
        M{"AddRef", 1, ref_one},
        M{"Release", 1, [](ThunkCall& c) { c.set_ret(0); }},
        M{"GetDevice", 2, [this](ThunkCall& c) {
            if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), device_obj_va_);
            c.set_ret(0);
        }},
        M{"GetType", 1, [](ThunkCall& c) { c.set_ret(8); }}, // D3DQUERYTYPE_EVENT
        M{"GetDataSize", 1, [](ThunkCall& c) { c.set_ret(4); }},
        M{"Issue", 2, noop_ok},
        M{"GetData", 4, [](ThunkCall& c) {
            // (this, pData, dwSize, dwGetDataFlags) -> report event signaled immediately
            if (c.arg(1) && c.arg(2) >= 4) c.mem.write<uint32_t>(c.arg(1), 1);
            c.set_ret(0); // S_OK
        }},
    });

    // --- ID3DXBuffer (5) ---
    vt_d3dxbuf_ = build_vtable("ID3DXBuffer", {
        M{"QueryInterface", 3, qi_self},
        M{"AddRef", 1, ref_one},
        M{"Release", 1, [this](ThunkCall& c) {
            uint32_t id = get_host_id(c.arg(0));
            auto it = d3dx_bufs_.find(id);
            if (it != d3dx_bufs_.end()) {
                if (it->second->data_va) mem_.heap_free(it->second->data_va);
                d3dx_bufs_.erase(it);
            }
            c.set_ret(0);
        }},
        M{"GetBufferPointer", 1, [this](ThunkCall& c) {
            auto it = d3dx_bufs_.find(get_host_id(c.arg(0)));
            c.set_ret(it != d3dx_bufs_.end() ? it->second->data_va : 0);
        }},
        M{"GetBufferSize", 1, [this](ThunkCall& c) {
            auto it = d3dx_bufs_.find(get_host_id(c.arg(0)));
            c.set_ret(it != d3dx_bufs_.end() ? it->second->size : 0);
        }},
    });

    // --- IDirect3DVertexDeclaration9 (5) ---
    vt_vdecl_ = build_vtable("IDirect3DVertexDeclaration9", {
        M{"QueryInterface", 3, qi_self},
        M{"AddRef", 1, ref_one},
        M{"Release", 1, [](ThunkCall& c) { c.set_ret(0); }},
        M{"GetDevice", 2, [this](ThunkCall& c) { c.mem.write<uint32_t>(c.arg(1), device_obj_va_); c.set_ret(0); }},
        M{"GetDeclaration", 3, noop_ok},
    });

    // --- IDirect3DVertexShader9 (5) ---
    vt_vs_ = build_vtable("IDirect3DVertexShader9", {
        M{"QueryInterface", 3, qi_self},
        M{"AddRef", 1, ref_one},
        M{"Release", 1, [](ThunkCall& c) { c.set_ret(0); }},
        M{"GetDevice", 2, [this](ThunkCall& c) { c.mem.write<uint32_t>(c.arg(1), device_obj_va_); c.set_ret(0); }},
        M{"GetFunction", 3, noop_ok},
    });

    // --- IDirect3DPixelShader9 (5) ---
    vt_ps_ = build_vtable("IDirect3DPixelShader9", {
        M{"QueryInterface", 3, qi_self},
        M{"AddRef", 1, ref_one},
        M{"Release", 1, [](ThunkCall& c) { c.set_ret(0); }},
        M{"GetDevice", 2, [this](ThunkCall& c) { c.mem.write<uint32_t>(c.arg(1), device_obj_va_); c.set_ret(0); }},
        M{"GetFunction", 3, noop_ok},
    });

    // --- IDirect3DSurface9 (17) ---
    vt_surface_ = build_vtable("IDirect3DSurface9", {
        M{"QueryInterface", 3, qi_self},
        M{"AddRef", 1, ref_one},
        M{"Release", 1, [](ThunkCall& c) { c.set_ret(0); }},
        M{"GetDevice", 2, [this](ThunkCall& c) { c.mem.write<uint32_t>(c.arg(1), device_obj_va_); c.set_ret(0); }},
        M{"SetPrivateData", 5, noop_ok},
        M{"GetPrivateData", 4, noop_ok},
        M{"FreePrivateData", 2, noop_ok},
        M{"SetPriority", 2, noop_ok},
        M{"GetPriority", 1, noop_ok},
        M{"PreLoad", 1, noop_ok},
        M{"GetType", 1, [](ThunkCall& c) { c.set_ret(1); }}, // D3DRTYPE_SURFACE
        M{"GetContainer", 3, noop_ok},
        M{"GetDesc", 2, [this](ThunkCall& c) {
            D3dSurfaceObj* s = get_surface(c.arg(0));
            uint32_t dst = c.arg(1);
            if (s && dst && c.mem.to_host(dst, 32)) {
                c.mem.write<uint32_t>(dst + 0, s->format);
                c.mem.write<uint32_t>(dst + 4, 1); // D3DRTYPE_SURFACE
                c.mem.write<uint32_t>(dst + 8, s->usage);
                c.mem.write<uint32_t>(dst + 12, 0);
                c.mem.write<uint32_t>(dst + 16, 0);
                c.mem.write<uint32_t>(dst + 20, 0);
                c.mem.write<uint32_t>(dst + 24, s->width);
                c.mem.write<uint32_t>(dst + 28, s->height);
            }
            c.set_ret(0);
        }},
        M{"LockRect", 4, [this](ThunkCall& c) {
            D3dSurfaceObj* s = get_surface(c.arg(0));
            uint32_t lr = c.arg(1);
            if (!s || !lr) { c.set_ret(0x80070057u); return; }
            if (s->texture_id) {
                auto it = textures_.find(s->texture_id);
                if (it != textures_.end() && s->level < it->second->mip_levels.size()) {
                    auto& lv = it->second->mip_levels[s->level];
                    if (!lv.guest_buf) lv.guest_buf = mem_.heap_alloc(lv.pitch * lv.h, true);
                    c.mem.write<uint32_t>(lr + 0, lv.pitch);
                    c.mem.write<uint32_t>(lr + 4, lv.guest_buf);
                    c.set_ret(0);
                    return;
                }
            }
            if (!s->guest_buf) {
                s->pitch = s->width * format_bpp(s->format);
                s->guest_buf = mem_.heap_alloc(s->pitch * s->height, true);
            }
            c.mem.write<uint32_t>(lr + 0, s->pitch);
            c.mem.write<uint32_t>(lr + 4, s->guest_buf);
            c.set_ret(0);
        }},
        M{"UnlockRect", 1, [this](ThunkCall& c) {
            D3dSurfaceObj* s = get_surface(c.arg(0));
            if (s && s->texture_id) {
                auto it = textures_.find(s->texture_id);
                if (it != textures_.end()) upload_texture_level(*it->second, s->level);
            }
            c.set_ret(0);
        }},
        M{"GetDC", 2, noop_ok},
        M{"ReleaseDC", 2, noop_ok},
    });

    // --- IDirect3DTexture9 (22) ---
    vt_texture_ = build_vtable("IDirect3DTexture9", {
        M{"QueryInterface", 3, qi_self},
        M{"AddRef", 1, ref_one},
        M{"Release", 1, [this](ThunkCall& c) {
            uint32_t id = get_host_id(c.arg(0));
            auto it = textures_.find(id);
            if (it != textures_.end()) {
                if (it->second->ref_count > 1) { --it->second->ref_count; c.set_ret(it->second->ref_count); return; }
                for (auto& lv : it->second->mip_levels) if (lv.guest_buf) mem_.heap_free(lv.guest_buf);
                if (gl_ready_) {
                    if (it->second->gl_fbo) glDeleteFramebuffers(1, &it->second->gl_fbo);
                    if (it->second->gl_depth_rb) glDeleteRenderbuffers(1, &it->second->gl_depth_rb);
                    if (it->second->gl_tex) glDeleteTextures(1, &it->second->gl_tex);
                }
                textures_.erase(it);
            }
            c.set_ret(0);
        }},
        M{"GetDevice", 2, [this](ThunkCall& c) { c.mem.write<uint32_t>(c.arg(1), device_obj_va_); c.set_ret(0); }},
        M{"SetPrivateData", 5, noop_ok},
        M{"GetPrivateData", 4, noop_ok},
        M{"FreePrivateData", 2, noop_ok},
        M{"SetPriority", 2, noop_ok},
        M{"GetPriority", 1, noop_ok},
        M{"PreLoad", 1, noop_ok},
        M{"GetType", 1, [](ThunkCall& c) { c.set_ret(3); }}, // D3DRTYPE_TEXTURE
        M{"SetLOD", 2, noop_ok},
        M{"GetLOD", 1, noop_ok},
        M{"GetLevelCount", 1, [this](ThunkCall& c) {
            D3dTextureObj* t = get_texture(c.arg(0));
            c.set_ret(t ? static_cast<uint32_t>(t->mip_levels.size()) : 1);
        }},
        M{"SetAutoGenFilterType", 2, noop_ok},
        M{"GetAutoGenFilterType", 1, [](ThunkCall& c) { c.set_ret(2); }},
        M{"GenerateMipSubLevels", 1, [this](ThunkCall& c) {
            D3dTextureObj* t = get_texture(c.arg(0));
            if (gl_ready_ && t && t->gl_tex) {
                glBindTexture(GL_TEXTURE_2D, t->gl_tex);
                glGenerateMipmap(GL_TEXTURE_2D);
            }
        }},
        M{"GetLevelDesc", 3, [this](ThunkCall& c) {
            D3dTextureObj* t = get_texture(c.arg(0));
            uint32_t dst = c.arg(2);
            if (t && dst && c.mem.to_host(dst, 32)) {
                c.mem.write<uint32_t>(dst + 0, t->format);
                c.mem.write<uint32_t>(dst + 4, 1);
                c.mem.write<uint32_t>(dst + 8, t->usage);
                c.mem.write<uint32_t>(dst + 12, t->pool);
                c.mem.write<uint32_t>(dst + 16, 0);
                c.mem.write<uint32_t>(dst + 20, 0);
                c.mem.write<uint32_t>(dst + 24, t->width);
                c.mem.write<uint32_t>(dst + 28, t->height);
            }
            c.set_ret(0);
        }},
        M{"GetSurfaceLevel", 3, [this](ThunkCall& c) {
            D3dTextureObj* t = get_texture(c.arg(0));
            uint32_t level = c.arg(1), pp_surf = c.arg(2);
            if (!t || !pp_surf) { c.set_ret(0x80070057u); return; }
            if (level >= t->mip_levels.size()) level = 0;
            auto& lv = t->mip_levels[level];
            if (!lv.surface_va) {
                uint32_t sid = next_id_++;
                auto s = std::make_unique<D3dSurfaceObj>();
                s->id = sid;
                s->texture_id = t->id;
                s->level = level;
                s->width = lv.w;
                s->height = lv.h;
                s->format = t->format;
                s->usage = t->usage;
                s->gl_tex = t->gl_tex;
                s->gl_fbo = t->gl_fbo;
                s->gl_depth_rb = t->gl_depth_rb;
                s->guest_va = alloc_com_obj(vt_surface_, sid);
                lv.surface_va = s->guest_va;
                lv.surface_id = sid;
                surfaces_[sid] = std::move(s);
            }
            c.mem.write<uint32_t>(pp_surf, lv.surface_va);
            c.set_ret(0);
        }},
        M{"LockRect", 5, [this](ThunkCall& c) {
            D3dTextureObj* t = get_texture(c.arg(0));
            uint32_t level = c.arg(1), lr = c.arg(2);
            if (!t || !lr) { c.set_ret(0x80070057u); return; }
            if (level >= t->mip_levels.size()) level = 0;
            auto& lv = t->mip_levels[level];
            if (!lv.guest_buf) lv.guest_buf = mem_.heap_alloc(lv.pitch * lv.h, true);
            lv.locked = true;
            c.mem.write<uint32_t>(lr + 0, lv.pitch);
            c.mem.write<uint32_t>(lr + 4, lv.guest_buf);
            c.set_ret(0);
        }},
        M{"UnlockRect", 2, [this](ThunkCall& c) {
            D3dTextureObj* t = get_texture(c.arg(0));
            uint32_t level = c.arg(1);
            if (t && level < t->mip_levels.size()) {
                t->mip_levels[level].locked = false;
                upload_texture_level(*t, level);
            }
            c.set_ret(0);
        }},
        M{"AddDirtyRect", 2, noop_ok},
    });

    // --- IDirect3DVertexBuffer9 & IDirect3DIndexBuffer9 (14 each) ---
    auto make_buf_vtable = [&](const char* name, uint32_t rtype) {
        return build_vtable(name, {
            M{"QueryInterface", 3, qi_self},
            M{"AddRef", 1, ref_one},
            M{"Release", 1, [this](ThunkCall& c) {
                uint32_t id = get_host_id(c.arg(0));
                auto it = buffers_.find(id);
                if (it != buffers_.end()) {
                    if (it->second->guest_data) mem_.heap_free(it->second->guest_data);
                    if (gl_ready_ && it->second->gl_bo) glDeleteBuffers(1, &it->second->gl_bo);
                    buffers_.erase(it);
                }
                c.set_ret(0);
            }},
            M{"GetDevice", 2, [this](ThunkCall& c) { c.mem.write<uint32_t>(c.arg(1), device_obj_va_); c.set_ret(0); }},
            M{"SetPrivateData", 5, noop_ok},
            M{"GetPrivateData", 4, noop_ok},
            M{"FreePrivateData", 2, noop_ok},
            M{"SetPriority", 2, noop_ok},
            M{"GetPriority", 1, noop_ok},
            M{"PreLoad", 1, noop_ok},
            M{"GetType", 1, [rtype](ThunkCall& c) { c.set_ret(rtype); }},
            M{"Lock", 5, [this](ThunkCall& c) {
                auto it = buffers_.find(get_host_id(c.arg(0)));
                uint32_t off = c.arg(1), ppb = c.arg(3);
                if (it == buffers_.end() || !ppb) { c.set_ret(0x80070057u); return; }
                c.mem.write<uint32_t>(ppb, it->second->guest_data + off);
                c.set_ret(0);
            }},
            M{"Unlock", 1, [this](ThunkCall& c) {
                auto it = buffers_.find(get_host_id(c.arg(0)));
                if (it != buffers_.end()) it->second->dirty = true;
                c.set_ret(0);
            }},
            M{"GetDesc", 2, [this](ThunkCall& c) {
                auto it = buffers_.find(get_host_id(c.arg(0)));
                uint32_t dst = c.arg(1);
                if (it != buffers_.end() && dst && c.mem.to_host(dst, 24)) {
                    c.mem.write<uint32_t>(dst + 0, it->second->format);
                    c.mem.write<uint32_t>(dst + 4, it->second->is_index ? 7u : 6u);
                    c.mem.write<uint32_t>(dst + 8, it->second->usage);
                    c.mem.write<uint32_t>(dst + 12, 0);
                    c.mem.write<uint32_t>(dst + 16, it->second->size);
                    c.mem.write<uint32_t>(dst + 20, it->second->fvf);
                }
                c.set_ret(0);
            }},
        });
    };
    vt_vb_ = make_buf_vtable("IDirect3DVertexBuffer9", 6);
    vt_ib_ = make_buf_vtable("IDirect3DIndexBuffer9", 7);

    // Helper to fill D3DCAPS9 (304 bytes)
    auto fill_caps = [this](uint32_t caps_va) {
        if (!caps_va || !mem_.to_host(caps_va, 304)) return;
        std::memset(mem_.to_host(caps_va, 304), 0, 304);
        mem_.write<uint32_t>(caps_va + 0, 1);          // DeviceType = D3DDEVTYPE_HAL
        mem_.write<uint32_t>(caps_va + 4, 0);          // AdapterOrdinal
        mem_.write<uint32_t>(caps_va + 24, 0x00010000);// DevCaps: HWTRANSFORMANDLIGHT
        mem_.write<uint32_t>(caps_va + 28, 0x000000F2);// PrimitiveMiscCaps
        mem_.write<uint32_t>(caps_va + 32, 0x00000190);// RasterCaps: FOGVERTEX | MIPMAPLODBIAS | ANISOTROPY
        mem_.write<uint32_t>(caps_va + 36, 0x000000FF);// ZCmpCaps: all
        mem_.write<uint32_t>(caps_va + 40, 0x00003FFF);// SrcBlendCaps: all
        mem_.write<uint32_t>(caps_va + 44, 0x00003FFF);// DestBlendCaps: all
        mem_.write<uint32_t>(caps_va + 48, 0x000000FF);// AlphaCmpCaps: all
        mem_.write<uint32_t>(caps_va + 52, 0x00084208);// ShadeCaps
        mem_.write<uint32_t>(caps_va + 56, 0x00000003);// TextureCaps: PERSPECTIVE | ALPHA
        mem_.write<uint32_t>(caps_va + 60, 0x07030700);// TextureFilterCaps
        mem_.write<uint32_t>(caps_va + 72, 0x0000003F);// TextureAddressCaps
        mem_.write<uint32_t>(caps_va + 76, 0x000001FF);// StencilCaps: all (required for shadows!)
        mem_.write<uint32_t>(caps_va + 80, 0x00100008);// FVFCaps
        mem_.write<uint32_t>(caps_va + 84, 0x03FFFFFF);// TextureOpCaps: all
        mem_.write<uint32_t>(caps_va + 88, 4096);      // MaxTextureWidth
        mem_.write<uint32_t>(caps_va + 92, 4096);      // MaxTextureHeight
        mem_.write<uint32_t>(caps_va + 100, 4096);     // MaxTextureRepeat
        mem_.write<uint32_t>(caps_va + 104, 4096);     // MaxTextureAspectRatio
        mem_.write<uint32_t>(caps_va + 108, 16);       // MaxAnisotropy
        mem_.write<uint32_t>(caps_va + 144, 0x03FFFFFF);// TextureOpCaps (offset check)
        mem_.write<uint32_t>(caps_va + 152, 8);        // MaxTextureBlendStages
        mem_.write<uint32_t>(caps_va + 156, 8);        // MaxSimultaneousTextures
        mem_.write<uint32_t>(caps_va + 172, 8);        // MaxActiveLights
        mem_.write<uint32_t>(caps_va + 184, 0x000FFFFF);// MaxPrimitiveCount
        mem_.write<uint32_t>(caps_va + 188, 0x000FFFFF);// MaxVertexIndex
        mem_.write<uint32_t>(caps_va + 192, 8);        // MaxStreams
        mem_.write<uint32_t>(caps_va + 196, 256);      // MaxStreamStride -> Wait: offset 196 is VertexShaderVersion!
        // Verified exact offsets from mingw d3d9.h:
        // 188=MaxStreams, 192=MaxStreamStride, 196=VertexShaderVersion, 200=MaxVertexShaderConst, 204=PixelShaderVersion
        mem_.write<uint32_t>(caps_va + 188, 8);          // MaxStreams
        mem_.write<uint32_t>(caps_va + 192, 256);        // MaxStreamStride
        mem_.write<uint32_t>(caps_va + 196, 0xFFFE0300u);// VertexShaderVersion = vs_3_0
        mem_.write<uint32_t>(caps_va + 200, 256);        // MaxVertexShaderConst
        mem_.write<uint32_t>(caps_va + 204, 0xFFFF0300u);// PixelShaderVersion = ps_3_0
        mem_.write<float>(caps_va + 208, 1.0f);          // PixelShader1xMaxValue
        mem_.write<uint32_t>(caps_va + 224, 4);          // NumSimultaneousRTs
        mem_.write<uint32_t>(caps_va + 260, 512);        // MaxVShaderInstructionsExecuted
        mem_.write<uint32_t>(caps_va + 264, 512);        // MaxPShaderInstructionsExecuted
        mem_.write<uint32_t>(caps_va + 268, 512);        // MaxVertexShader30InstructionSlots
        mem_.write<uint32_t>(caps_va + 272, 512);        // MaxPixelShader30InstructionSlots
    };

    // --- IDirect3DDevice9 (119 methods, exact verified slots 0..118!) ---
    std::vector<M> dev_methods;
    dev_methods.reserve(119);
    auto add_dev = [&](const char* name, uint16_t nargs, std::function<void(ThunkCall&)> fn) {
        dev_methods.emplace_back(name, nargs, std::move(fn));
    };

    add_dev("QueryInterface", 3, qi_self);                                         // 0
    add_dev("AddRef", 1, ref_one);                                                 // 1
    add_dev("Release", 1, [](ThunkCall& c) { c.set_ret(0); });                     // 2
    add_dev("TestCooperativeLevel", 1, noop_ok);                                   // 3
    add_dev("GetAvailableTextureMem", 1, [](ThunkCall& c) { c.set_ret(256u * 1024 * 1024); }); // 4
    add_dev("EvictManagedResources", 1, noop_ok);                                  // 5
    add_dev("GetDirect3D", 2, [this](ThunkCall& c) { c.mem.write<uint32_t>(c.arg(1), d3d9_obj_va_); c.set_ret(0); }); // 6
    add_dev("GetDeviceCaps", 2, [fill_caps](ThunkCall& c) { fill_caps(c.arg(1)); c.set_ret(0); }); // 7
    add_dev("GetDisplayMode", 3, [this](ThunkCall& c) {                            // 8
        uint32_t dm = c.arg(2);
        if (dm) {
            c.mem.write<uint32_t>(dm + 0, backbuffer_w_);
            c.mem.write<uint32_t>(dm + 4, backbuffer_h_);
            c.mem.write<uint32_t>(dm + 8, 60);
            c.mem.write<uint32_t>(dm + 12, D3DFMT_X8R8G8B8);
        }
        c.set_ret(0);
    });
    add_dev("GetCreationParameters", 2, noop_ok);                                  // 9
    add_dev("SetCursorProperties", 4, noop_ok);                                    // 10
    add_dev("SetCursorPosition", 4, noop_ok);                                      // 11
    add_dev("ShowCursor", 2, [](ThunkCall& c) { c.set_ret(1); });                  // 12
    add_dev("CreateAdditionalSwapChain", 3, noop_ok);                              // 13
    add_dev("GetSwapChain", 3, noop_ok);                                           // 14
    add_dev("GetNumberOfSwapChains", 1, [](ThunkCall& c) { c.set_ret(1); });       // 15
    add_dev("Reset", 2, [this](ThunkCall& c) {                                     // 16
        uint32_t pp = c.arg(1);
        if (pp) {
            uint32_t w = c.mem.read<uint32_t>(pp + 0);
            uint32_t h = c.mem.read<uint32_t>(pp + 4);
            if (w > 0 && h > 0 && w <= 4096 && h <= 4096) {
                backbuffer_w_ = w;
                backbuffer_h_ = h;
                vp_w_ = static_cast<int32_t>(w);
                vp_h_ = static_cast<int32_t>(h);
            }
        }
        c.set_ret(0);
    });
    add_dev("Present", 5, [this](ThunkCall& c) {                                   // 17
        if (gl_ready_) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glFlush();
            if (win32_.platform().swap_buffers) win32_.platform().swap_buffers();
            ++frames_presented_;
            if (win32_.platform().on_frame_presented) {
                win32_.platform().on_frame_presented(frames_presented_);
            }
        }
        c.set_ret(0);
    });
    add_dev("GetBackBuffer", 5, [this](ThunkCall& c) {                             // 18
        if (c.arg(4)) c.mem.write<uint32_t>(c.arg(4), backbuffer_surf_va_);
        c.set_ret(0);
    });
    add_dev("GetRasterStatus", 3, noop_ok);                                        // 19
    add_dev("SetDialogBoxMode", 2, noop_ok);                                       // 20
    add_dev("SetGammaRamp", 4, noop_ok);                                           // 21
    add_dev("GetGammaRamp", 3, noop_ok);                                           // 22
    add_dev("CreateTexture", 9, [this](ThunkCall& c) {                             // 23
        uint32_t va = create_texture_internal(c.arg(1), c.arg(2), c.arg(3), c.arg(4), c.arg(5), c.arg(6));
        if (c.arg(7)) c.mem.write<uint32_t>(c.arg(7), va);
        c.set_ret(va ? 0u : 0x80004005u);
    });
    add_dev("CreateVolumeTexture", 10, noop_ok);                                   // 24
    add_dev("CreateCubeTexture", 8, noop_ok);                                      // 25
    add_dev("CreateVertexBuffer", 7, [this](ThunkCall& c) {                        // 26
        uint32_t sz = std::max<uint32_t>(c.arg(1), 16);
        uint32_t id = next_id_++;
        auto b = std::make_unique<D3dBufferObj>();
        b->id = id; b->size = sz; b->usage = c.arg(2); b->fvf = c.arg(3);
        b->is_index = false;
        b->guest_data = mem_.heap_alloc(sz, true);
        if (gl_ready_) glGenBuffers(1, &b->gl_bo);
        b->guest_va = alloc_com_obj(vt_vb_, id);
        if (c.arg(5)) c.mem.write<uint32_t>(c.arg(5), b->guest_va);
        buffers_[id] = std::move(b);
        c.set_ret(0);
    });
    add_dev("CreateIndexBuffer", 7, [this](ThunkCall& c) {                         // 27
        uint32_t sz = std::max<uint32_t>(c.arg(1), 16);
        uint32_t id = next_id_++;
        auto b = std::make_unique<D3dBufferObj>();
        b->id = id; b->size = sz; b->usage = c.arg(2); b->format = c.arg(3);
        b->is_index = true;
        b->guest_data = mem_.heap_alloc(sz, true);
        if (gl_ready_) glGenBuffers(1, &b->gl_bo);
        b->guest_va = alloc_com_obj(vt_ib_, id);
        if (c.arg(5)) c.mem.write<uint32_t>(c.arg(5), b->guest_va);
        buffers_[id] = std::move(b);
        c.set_ret(0);
    });
    add_dev("CreateRenderTarget", 9, [this](ThunkCall& c) {                        // 28
        uint32_t w = std::max<uint32_t>(c.arg(1), 1), h = std::max<uint32_t>(c.arg(2), 1);
        uint32_t id = next_id_++;
        auto s = std::make_unique<D3dSurfaceObj>();
        s->id = id; s->width = w; s->height = h; s->format = c.arg(3); s->usage = D3DUSAGE_RENDERTARGET;
        if (gl_ready_) {
            glGenTextures(1, &s->gl_tex);
            glBindTexture(GL_TEXTURE_2D, s->gl_tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glGenFramebuffers(1, &s->gl_fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, s->gl_fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->gl_tex, 0);
            glGenRenderbuffers(1, &s->gl_depth_rb);
            glBindRenderbuffer(GL_RENDERBUFFER, s->gl_depth_rb);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, s->gl_depth_rb);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        s->guest_va = alloc_com_obj(vt_surface_, id);
        if (c.arg(7)) c.mem.write<uint32_t>(c.arg(7), s->guest_va);
        surfaces_[id] = std::move(s);
        c.set_ret(0);
    });
    add_dev("CreateDepthStencilSurface", 9, [this](ThunkCall& c) {                 // 29
        uint32_t id = next_id_++;
        auto s = std::make_unique<D3dSurfaceObj>();
        s->id = id; s->width = std::max<uint32_t>(c.arg(1), 1); s->height = std::max<uint32_t>(c.arg(2), 1);
        s->format = c.arg(3); s->is_depth = true;
        s->guest_va = alloc_com_obj(vt_surface_, id);
        if (c.arg(7)) c.mem.write<uint32_t>(c.arg(7), s->guest_va);
        surfaces_[id] = std::move(s);
        c.set_ret(0);
    });
    add_dev("UpdateSurface", 5, noop_ok);                                          // 30
    add_dev("UpdateTexture", 3, [this](ThunkCall& c) {                             // 31
        D3dTextureObj* src = get_texture(c.arg(1));
        D3dTextureObj* dst = get_texture(c.arg(2));
        if (src && dst && !src->mip_levels.empty() && !dst->mip_levels.empty()) {
            auto& sl = src->mip_levels[0];
            auto& dl = dst->mip_levels[0];
            if (sl.guest_buf) {
                if (!dl.guest_buf) dl.guest_buf = mem_.heap_alloc(dl.pitch * dl.h, true);
                std::memcpy(mem_.to_host(dl.guest_buf, dl.pitch * dl.h),
                            mem_.to_host(sl.guest_buf, sl.pitch * sl.h),
                            std::min(dl.pitch * dl.h, sl.pitch * sl.h));
                upload_texture_level(*dst, 0);
            }
        }
        c.set_ret(0);
    });
    add_dev("GetRenderTargetData", 3, noop_ok);                                    // 32
    add_dev("GetFrontBufferData", 3, noop_ok);                                     // 33
    add_dev("StretchRect", 6, [this](ThunkCall& c) {                               // 34
        D3dSurfaceObj* src = get_surface(c.arg(1));
        D3dSurfaceObj* dst = get_surface(c.arg(3));
        if (gl_ready_ && src && dst) {
            GLuint src_fbo = src->is_backbuffer ? 0 : src->gl_fbo;
            GLuint dst_fbo = dst->is_backbuffer ? 0 : dst->gl_fbo;
            glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst_fbo);
            glBlitFramebuffer(0, 0, src->width, src->height, 0, 0, dst->width, dst->height,
                              GL_COLOR_BUFFER_BIT, GL_LINEAR);
            glBindFramebuffer(GL_FRAMEBUFFER, cur_rt_surf_id_ ? surfaces_[cur_rt_surf_id_]->gl_fbo : 0);
        }
        c.set_ret(0);
    });
    add_dev("ColorFill", 4, noop_ok);                                              // 35
    add_dev("CreateOffscreenPlainSurface", 7, [this](ThunkCall& c) {               // 36
        uint32_t id = next_id_++;
        auto s = std::make_unique<D3dSurfaceObj>();
        s->id = id; s->width = std::max<uint32_t>(c.arg(1), 1); s->height = std::max<uint32_t>(c.arg(2), 1);
        s->format = c.arg(3);
        s->guest_va = alloc_com_obj(vt_surface_, id);
        if (c.arg(5)) c.mem.write<uint32_t>(c.arg(5), s->guest_va);
        surfaces_[id] = std::move(s);
        c.set_ret(0);
    });
    add_dev("SetRenderTarget", 3, [this](ThunkCall& c) {                           // 37
        uint32_t idx = c.arg(1);
        D3dSurfaceObj* s = get_surface(c.arg(2));
        if (idx == 0 && gl_ready_) {
            rs_dirty_ = true;
            if (!s || s->is_backbuffer) {
                cur_rt_surf_id_ = 0;
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                vp_x_ = 0; vp_y_ = 0; vp_w_ = backbuffer_w_; vp_h_ = backbuffer_h_;
                glViewport(0, 0, vp_w_, vp_h_);
            } else if (s->gl_fbo) {
                cur_rt_surf_id_ = s->id;
                glBindFramebuffer(GL_FRAMEBUFFER, s->gl_fbo);
                vp_x_ = 0; vp_y_ = 0; vp_w_ = s->width; vp_h_ = s->height;
                glViewport(0, 0, vp_w_, vp_h_);
            }
        }
        c.set_ret(0);
    });
    add_dev("GetRenderTarget", 3, [this](ThunkCall& c) {                           // 38
        uint32_t va = backbuffer_surf_va_;
        if (cur_rt_surf_id_ && surfaces_.count(cur_rt_surf_id_)) va = surfaces_[cur_rt_surf_id_]->guest_va;
        if (c.arg(2)) c.mem.write<uint32_t>(c.arg(2), va);
        c.set_ret(0);
    });
    add_dev("SetDepthStencilSurface", 2, [this](ThunkCall& c) {                    // 39
        D3dSurfaceObj* s = get_surface(c.arg(1));
        cur_ds_surf_id_ = s ? s->id : 0;
        c.set_ret(0);
    });
    add_dev("GetDepthStencilSurface", 2, [this](ThunkCall& c) {                    // 40
        if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), depth_surf_va_);
        c.set_ret(0);
    });
    add_dev("BeginScene", 1, noop_ok);                                             // 41
    add_dev("EndScene", 1, noop_ok);                                               // 42
    add_dev("Clear", 7, [this](ThunkCall& c) {                                     // 43
        if (!gl_ready_) { c.set_ret(0); return; }
        uint32_t flags = c.arg(3), color = c.arg(4);
        float z = c.arg_f32(5);
        uint32_t stencil = c.arg(6);
        GLbitfield mask = 0;
        if (flags & 1) {
            mask |= GL_COLOR_BUFFER_BIT;
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glClearColor(((color >> 16) & 0xFF) / 255.0f,
                         ((color >> 8) & 0xFF) / 255.0f,
                         (color & 0xFF) / 255.0f,
                         ((color >> 24) & 0xFF) / 255.0f);
        }
        if (flags & 2) { mask |= GL_DEPTH_BUFFER_BIT; glDepthMask(GL_TRUE); glClearDepthf(z); }
        if (flags & 4) { mask |= GL_STENCIL_BUFFER_BIT; glClearStencil(static_cast<GLint>(stencil)); }
        glDisable(GL_SCISSOR_TEST);
        if (mask) glClear(mask);
        rs_dirty_ = true;
        c.set_ret(0);
    });
    add_dev("SetTransform", 3, [this](ThunkCall& c) {                              // 44
        uint32_t state = c.arg(1);
        const float* m = static_cast<const float*>(c.arg_ptr(2, 64));
        if (m) {
            if (state == 256) std::memcpy(world_mat_, m, 64);
            else if (state == 2) std::memcpy(view_mat_, m, 64);
            else if (state == 3) std::memcpy(proj_mat_, m, 64);
        }
        c.set_ret(0);
    });
    add_dev("GetTransform", 3, [this](ThunkCall& c) {                              // 45
        uint32_t state = c.arg(1);
        float* m = static_cast<float*>(c.arg_ptr(2, 64));
        if (m) {
            if (state == 256) std::memcpy(m, world_mat_, 64);
            else if (state == 2) std::memcpy(m, view_mat_, 64);
            else if (state == 3) std::memcpy(m, proj_mat_, 64);
        }
        c.set_ret(0);
    });
    add_dev("MultiplyTransform", 3, noop_ok);                                      // 46
    add_dev("SetViewport", 2, [this](ThunkCall& c) {                               // 47
        uint32_t vp = c.arg(1);
        if (vp && c.mem.to_host(vp, 24)) {
            vp_x_ = c.mem.read<int32_t>(vp + 0);
            vp_y_ = c.mem.read<int32_t>(vp + 4);
            vp_w_ = c.mem.read<int32_t>(vp + 8);
            vp_h_ = c.mem.read<int32_t>(vp + 12);
            vp_minz_ = c.mem.read<float>(vp + 16);
            vp_maxz_ = c.mem.read<float>(vp + 20);
            if (gl_ready_) {
                int32_t rt_h = cur_rt_surf_id_ ? static_cast<int32_t>(surfaces_[cur_rt_surf_id_]->height)
                                               : static_cast<int32_t>(backbuffer_h_);
                int32_t gl_y = cur_rt_surf_id_ ? vp_y_ : (rt_h - vp_y_ - vp_h_);
                glViewport(vp_x_, gl_y, vp_w_, vp_h_);
                glDepthRangef(vp_minz_, vp_maxz_);
            }
        }
        c.set_ret(0);
    });
    add_dev("GetViewport", 2, [this](ThunkCall& c) {                               // 48
        uint32_t vp = c.arg(1);
        if (vp && c.mem.to_host(vp, 24)) {
            c.mem.write<int32_t>(vp + 0, vp_x_);
            c.mem.write<int32_t>(vp + 4, vp_y_);
            c.mem.write<int32_t>(vp + 8, vp_w_);
            c.mem.write<int32_t>(vp + 12, vp_h_);
            c.mem.write<float>(vp + 16, vp_minz_);
            c.mem.write<float>(vp + 20, vp_maxz_);
        }
        c.set_ret(0);
    });
    add_dev("SetMaterial", 2, noop_ok);                                            // 49
    add_dev("GetMaterial", 2, noop_ok);                                            // 50
    add_dev("SetLight", 3, noop_ok);                                               // 51
    add_dev("GetLight", 3, noop_ok);                                               // 52
    add_dev("LightEnable", 3, noop_ok);                                            // 53
    add_dev("GetLightEnable", 3, noop_ok);                                         // 54
    add_dev("SetClipPlane", 3, noop_ok);                                           // 55
    add_dev("GetClipPlane", 3, noop_ok);                                           // 56
    add_dev("SetRenderState", 3, [this](ThunkCall& c) {                            // 57
        uint32_t rs = c.arg(1), val = c.arg(2);
        if (rs < 256 && render_states_[rs] != val) {
            render_states_[rs] = val;
            rs_dirty_ = true;
        }
        c.set_ret(0);
    });
    add_dev("GetRenderState", 3, [this](ThunkCall& c) {                            // 58
        uint32_t rs = c.arg(1);
        if (c.arg(2) && rs < 256) c.mem.write<uint32_t>(c.arg(2), render_states_[rs]);
        c.set_ret(0);
    });
    add_dev("CreateStateBlock", 3, noop_ok);                                       // 59
    add_dev("BeginStateBlock", 1, noop_ok);                                        // 60
    add_dev("EndStateBlock", 2, noop_ok);                                          // 61
    add_dev("SetClipStatus", 2, noop_ok);                                          // 62
    add_dev("GetClipStatus", 2, noop_ok);                                          // 63
    add_dev("GetTexture", 3, [this](ThunkCall& c) {                                // 64
        uint32_t st = c.arg(1), dst = c.arg(2);
        if (dst && st < 8) {
            uint32_t va = 0;
            if (bound_textures_[st] && textures_.count(bound_textures_[st])) va = textures_[bound_textures_[st]]->guest_va;
            c.mem.write<uint32_t>(dst, va);
        }
        c.set_ret(0);
    });
    add_dev("SetTexture", 3, [this](ThunkCall& c) {                                // 65
        uint32_t st = c.arg(1);
        if (st < 8) bound_textures_[st] = get_host_id(c.arg(2));
        c.set_ret(0);
    });
    add_dev("GetTextureStageState", 4, [this](ThunkCall& c) {                      // 66
        uint32_t st = c.arg(1), ty = c.arg(2);
        if (st < 8 && ty < 32 && c.arg(3)) c.mem.write<uint32_t>(c.arg(3), tss_states_[st][ty]);
        c.set_ret(0);
    });
    add_dev("SetTextureStageState", 4, [this](ThunkCall& c) {                      // 67
        uint32_t st = c.arg(1), ty = c.arg(2), val = c.arg(3);
        if (st < 8 && ty < 32) tss_states_[st][ty] = val;
        c.set_ret(0);
    });
    add_dev("GetSamplerState", 4, [this](ThunkCall& c) {                           // 68
        uint32_t st = c.arg(1), ty = c.arg(2);
        if (st < 8 && ty < 16 && c.arg(3)) c.mem.write<uint32_t>(c.arg(3), sampler_states_[st][ty]);
        c.set_ret(0);
    });
    add_dev("SetSamplerState", 4, [this](ThunkCall& c) {                           // 69
        uint32_t st = c.arg(1), ty = c.arg(2), val = c.arg(3);
        if (st < 8 && ty < 16 && sampler_states_[st][ty] != val) {
            sampler_states_[st][ty] = val;
            sampler_dirty_[st] = true;
        }
        c.set_ret(0);
    });
    add_dev("ValidateDevice", 2, [](ThunkCall& c) {                                // 70
        if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), 1);
        c.set_ret(0);
    });
    add_dev("SetPaletteEntries", 3, noop_ok);                                      // 71
    add_dev("GetPaletteEntries", 3, noop_ok);                                      // 72
    add_dev("SetCurrentTexturePalette", 2, noop_ok);                               // 73
    add_dev("GetCurrentTexturePalette", 2, noop_ok);                               // 74
    add_dev("SetScissorRect", 2, [this](ThunkCall& c) {                            // 75
        uint32_t r = c.arg(1);
        if (gl_ready_ && r && c.mem.to_host(r, 16)) {
            int32_t l = c.mem.read<int32_t>(r+0), t = c.mem.read<int32_t>(r+4);
            int32_t ri = c.mem.read<int32_t>(r+8), b = c.mem.read<int32_t>(r+12);
            int32_t rt_h = cur_rt_surf_id_ ? static_cast<int32_t>(surfaces_[cur_rt_surf_id_]->height)
                                           : static_cast<int32_t>(backbuffer_h_);
            int32_t gl_y = cur_rt_surf_id_ ? t : (rt_h - b);
            glScissor(l, gl_y, std::max(0, ri - l), std::max(0, b - t));
        }
        c.set_ret(0);
    });
    add_dev("GetScissorRect", 2, noop_ok);                                         // 76
    add_dev("SetSoftwareVertexProcessing", 2, noop_ok);                            // 77
    add_dev("GetSoftwareVertexProcessing", 1, [](ThunkCall& c) { c.set_ret(0); }); // 78
    add_dev("SetNPatchMode", 2, noop_ok);                                          // 79
    add_dev("GetNPatchMode", 1, [](ThunkCall& c) { c.set_ret(0); });               // 80
    add_dev("DrawPrimitive", 4, [this](ThunkCall& c) {                             // 81
        draw_common(c.arg(1), c.arg(3), nullptr, 0, nullptr, 0, c.arg(2), 0, 0);
        c.set_ret(0);
    });
    add_dev("DrawIndexedPrimitive", 7, [this](ThunkCall& c) {                      // 82
        // PrimType(1), BaseVertexIndex(2), MinVertexIndex(3), NumVertices(4), StartIndex(5), PrimCount(6)
        draw_common(c.arg(1), c.arg(6), nullptr, 0, nullptr, 1, 0, c.arg(2), c.arg(5));
        c.set_ret(0);
    });
    add_dev("DrawPrimitiveUP", 5, [this](ThunkCall& c) {                           // 83
        // PrimType(1), PrimCount(2), pVertexStreamZeroData(3), VertexStreamZeroStride(4)
        uint32_t ptype = c.arg(1), pcnt = c.arg(2), stride = c.arg(4);
        const void* verts = c.arg_ptr(3, static_cast<size_t>(prim_vertex_count(ptype, pcnt)) * stride);
        draw_common(ptype, pcnt, verts, stride, nullptr, 0, 0, 0, 0);
        c.set_ret(0);
    });
    add_dev("DrawIndexedPrimitiveUP", 9, [this](ThunkCall& c) {                    // 84
        // PrimType(1), MinVertexIndex(2), NumVertices(3), PrimCount(4), pIndexData(5),
        // IndexDataFormat(6), pVertexStreamZeroData(7), VertexStreamZeroStride(8)
        uint32_t ptype = c.arg(1), num_v = c.arg(3), pcnt = c.arg(4);
        uint32_t ifmt = c.arg(6), stride = c.arg(8);
        const void* verts = c.arg_ptr(7, static_cast<size_t>(num_v) * stride);
        const void* idxs = c.arg_ptr(5, static_cast<size_t>(prim_vertex_count(ptype, pcnt)) * (ifmt == D3DFMT_INDEX32 ? 4 : 2));
        if (gl_ready_ && verts && num_v > 0) {
            glBindBuffer(GL_ARRAY_BUFFER, up_vbo_);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(num_v) * stride, verts, GL_STREAM_DRAW);
        }
        draw_common(ptype, pcnt, verts, stride, idxs, ifmt, 0, 0, 0);
        c.set_ret(0);
    });
    add_dev("ProcessVertices", 7, noop_ok);                                        // 85
    add_dev("CreateVertexDeclaration", 3, [this](ThunkCall& c) {                   // 86
        uint32_t elems_va = c.arg(1), pp_decl = c.arg(2);
        uint32_t id = next_id_++;
        auto d = std::make_unique<D3dVertexDeclObj>();
        d->id = id;
        for (uint32_t i = 0; i < 32; ++i) {
            D3dVertexElem el = c.mem.read<D3dVertexElem>(elems_va + i * 8);
            if (el.stream == 0xFF) break; // D3DDECL_END
            d->elements.push_back(el);
        }
        d->guest_va = alloc_com_obj(vt_vdecl_, id);
        if (pp_decl) c.mem.write<uint32_t>(pp_decl, d->guest_va);
        vdecls_[id] = std::move(d);
        c.set_ret(0);
    });
    add_dev("SetVertexDeclaration", 2, [this](ThunkCall& c) {                      // 87
        cur_vdecl_id_ = get_host_id(c.arg(1));
        c.set_ret(0);
    });
    add_dev("GetVertexDeclaration", 2, [this](ThunkCall& c) {                      // 88
        uint32_t va = (cur_vdecl_id_ && vdecls_.count(cur_vdecl_id_)) ? vdecls_[cur_vdecl_id_]->guest_va : 0;
        if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), va);
        c.set_ret(0);
    });
    add_dev("SetFVF", 2, [this](ThunkCall& c) {                                    // 89
        cur_fvf_ = c.arg(1);
        cur_vdecl_id_ = 0;
        c.set_ret(0);
    });
    add_dev("GetFVF", 2, [this](ThunkCall& c) {                                    // 90
        if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), cur_fvf_);
        c.set_ret(0);
    });

    auto create_shader = [this](ThunkCall& c, bool is_pixel) {
        uint32_t fn_va = c.arg(1), pp_out = c.arg(2);
        uint32_t magic = c.mem.read<uint32_t>(fn_va);
        uint32_t id = next_id_++;
        auto sh = std::make_unique<D3dShaderObj>();
        sh->id = id;
        sh->is_pixel = is_pixel;
        if (magic == 0x5353464Cu) { // 'LFSS' blob from our D3DXCompileShader
            uint32_t pos = fn_va + 8;
            uint32_t n_samp = c.mem.read<uint32_t>(pos); pos += 4;
            for (uint32_t i = 0; i < n_samp; ++i) {
                uint32_t slen = c.mem.read<uint32_t>(pos); pos += 4;
                std::string sname(static_cast<const char*>(c.mem.to_host(pos, slen)), slen); pos += slen;
                int reg = static_cast<int>(c.mem.read<uint32_t>(pos)); pos += 4;
                sh->samplers.push_back({sname, reg});
            }
            uint32_t glen = c.mem.read<uint32_t>(pos); pos += 4;
            sh->glsl.assign(static_cast<const char*>(c.mem.to_host(pos, glen)), glen);
            if (gl_ready_) {
                sh->gl_shader = compile_gl_shader(is_pixel ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER,
                                                  sh->glsl, is_pixel ? "LFS_PS" : "LFS_VS");
            }
        }
        sh->guest_va = alloc_com_obj(is_pixel ? vt_ps_ : vt_vs_, id);
        if (pp_out) c.mem.write<uint32_t>(pp_out, sh->guest_va);
        shaders_[id] = std::move(sh);
        c.set_ret(0);
    };

    add_dev("CreateVertexShader", 3, [create_shader](ThunkCall& c) { create_shader(c, false); }); // 91
    add_dev("SetVertexShader", 2, [this](ThunkCall& c) { cur_vs_id_ = get_host_id(c.arg(1)); c.set_ret(0); }); // 92
    add_dev("GetVertexShader", 2, [this](ThunkCall& c) {                           // 93
        uint32_t va = (cur_vs_id_ && shaders_.count(cur_vs_id_)) ? shaders_[cur_vs_id_]->guest_va : 0;
        if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), va);
        c.set_ret(0);
    });
    add_dev("SetVertexShaderConstantF", 4, [this](ThunkCall& c) {                  // 94
        uint32_t start = c.arg(1), count = c.arg(3);
        if (start < 256 && count > 0) {
            uint32_t n = std::min<uint32_t>(count, 256 - start);
            if (const void* p = c.arg_ptr(2, n * 16)) {
                std::memcpy(&vs_consts_[start * 4], p, n * 16);
                vs_consts_dirty_ = true;
            }
        }
        c.set_ret(0);
    });
    add_dev("GetVertexShaderConstantF", 4, [this](ThunkCall& c) {                  // 95
        uint32_t start = c.arg(1), count = c.arg(3);
        if (start < 256 && count > 0) {
            uint32_t n = std::min<uint32_t>(count, 256 - start);
            if (void* p = c.arg_ptr(2, n * 16)) std::memcpy(p, &vs_consts_[start * 4], n * 16);
        }
        c.set_ret(0);
    });
    add_dev("SetVertexShaderConstantI", 4, noop_ok);                               // 96
    add_dev("GetVertexShaderConstantI", 4, noop_ok);                               // 97
    add_dev("SetVertexShaderConstantB", 4, noop_ok);                               // 98
    add_dev("GetVertexShaderConstantB", 4, noop_ok);                               // 99
    add_dev("SetStreamSource", 5, [this](ThunkCall& c) {                           // 100
        uint32_t s = c.arg(1);
        if (s < 8) {
            streams_[s].vb_id = get_host_id(c.arg(2));
            streams_[s].offset = c.arg(3);
            streams_[s].stride = c.arg(4);
        }
        c.set_ret(0);
    });
    add_dev("GetStreamSource", 5, noop_ok);                                        // 101
    add_dev("SetStreamSourceFreq", 3, noop_ok);                                    // 102
    add_dev("GetStreamSourceFreq", 3, noop_ok);                                    // 103
    add_dev("SetIndices", 2, [this](ThunkCall& c) { cur_ib_id_ = get_host_id(c.arg(1)); c.set_ret(0); }); // 104
    add_dev("GetIndices", 2, noop_ok);                                             // 105
    add_dev("CreatePixelShader", 3, [create_shader](ThunkCall& c) { create_shader(c, true); }); // 106
    add_dev("SetPixelShader", 2, [this](ThunkCall& c) { cur_ps_id_ = get_host_id(c.arg(1)); c.set_ret(0); }); // 107
    add_dev("GetPixelShader", 2, [this](ThunkCall& c) {                            // 108
        uint32_t va = (cur_ps_id_ && shaders_.count(cur_ps_id_)) ? shaders_[cur_ps_id_]->guest_va : 0;
        if (c.arg(1)) c.mem.write<uint32_t>(c.arg(1), va);
        c.set_ret(0);
    });
    add_dev("SetPixelShaderConstantF", 4, [this](ThunkCall& c) {                   // 109
        uint32_t start = c.arg(1), count = c.arg(3);
        if (start < 64 && count > 0) {
            uint32_t n = std::min<uint32_t>(count, 64 - start);
            if (const void* p = c.arg_ptr(2, n * 16)) {
                std::memcpy(&ps_consts_[start * 4], p, n * 16);
                ps_consts_dirty_ = true;
            }
        }
        c.set_ret(0);
    });
    add_dev("GetPixelShaderConstantF", 4, [this](ThunkCall& c) {                   // 110
        uint32_t start = c.arg(1), count = c.arg(3);
        if (start < 64 && count > 0) {
            uint32_t n = std::min<uint32_t>(count, 64 - start);
            if (void* p = c.arg_ptr(2, n * 16)) std::memcpy(p, &ps_consts_[start * 4], n * 16);
        }
        c.set_ret(0);
    });
    add_dev("SetPixelShaderConstantI", 4, noop_ok);                                // 111
    add_dev("GetPixelShaderConstantI", 4, noop_ok);                                // 112
    add_dev("SetPixelShaderConstantB", 4, noop_ok);                                // 113
    add_dev("GetPixelShaderConstantB", 4, noop_ok);                                // 114
    add_dev("DrawRectPatch", 4, noop_ok);                                          // 115
    add_dev("DrawTriPatch", 4, noop_ok);                                           // 116
    add_dev("DeletePatch", 2, noop_ok);                                            // 117
    add_dev("CreateQuery", 3, [this](ThunkCall& c) {                               // 118
        uint32_t qtype = c.arg(1), pp_query = c.arg(2);
        if (qtype == 8) { // D3DQUERYTYPE_EVENT
            if (!pp_query) { c.set_ret(0); return; } // capability check
            uint32_t va = alloc_com_obj(vt_query_, next_id_++);
            c.mem.write<uint32_t>(pp_query, va);
            c.set_ret(0);
            return;
        }
        c.set_ret(0x8876086Au); // D3DERR_NOTAVAILABLE
    });

    vt_device_ = build_vtable("IDirect3DDevice9", dev_methods);

    // --- IDirect3D9 (17 methods, exact verified slots 0..16!) ---
    auto is_supported_tex_or_rt_fmt = [](uint32_t fmt) -> bool {
        switch (fmt) {
            case D3DFMT_R8G8B8:
            case D3DFMT_A8R8G8B8:
            case D3DFMT_X8R8G8B8:
            case D3DFMT_R5G6B5:
            case D3DFMT_X1R5G5B5:
            case D3DFMT_A1R5G5B5:
            case D3DFMT_A4R4G4B4:
            case D3DFMT_A8:
            case D3DFMT_L8:
            case D3DFMT_A8L8:
            case D3DFMT_D16:
            case D3DFMT_D24S8:
            case D3DFMT_D24X8:
            case 0x31545844u: // DXT1
            case 0x33545844u: // DXT3
            case 0x35545844u: // DXT5
                return true;
            default:
                return false;
        }
    };

    vt_d3d9_ = build_vtable("IDirect3D9", {
        M{"QueryInterface", 3, qi_self},
        M{"AddRef", 1, ref_one},
        M{"Release", 1, [](ThunkCall& c) { c.set_ret(0); }},
        M{"RegisterSoftwareDevice", 2, noop_ok},
        M{"GetAdapterCount", 1, [](ThunkCall& c) { c.set_ret(1); }},
        M{"GetAdapterIdentifier", 4, [](ThunkCall& c) {
            uint32_t adapter = c.arg(1), id_va = c.arg(3);
            if (adapter != 0 || !id_va || !c.mem.to_host(id_va, 1100)) {
                c.set_ret(0x8876086Cu); // D3DERR_INVALIDCALL
                return;
            }
            std::memset(c.mem.to_host(id_va, 1100), 0, 1100);
            c.mem.write_cstr(id_va + 0, "lfs_gles3.dll", 512);
            c.mem.write_cstr(id_va + 512, "LFS-Android OpenGL ES 3.2 (Mali-G57)", 512);
            c.mem.write<uint32_t>(id_va + 1064, 0x13B5); // ARM Mali VendorId
            c.mem.write<uint32_t>(id_va + 1068, 0x9093); // Mali-G57
            c.set_ret(0);
        }},
        M{"GetAdapterModeCount", 3, [this](ThunkCall& c) {
            uint32_t adapter = c.arg(1), fmt = c.arg(2);
            uint32_t count = (adapter == 0 && fmt == D3DFMT_X8R8G8B8)
                                 ? static_cast<uint32_t>(adapter_modes_.size())
                                 : 0u;
            std::fprintf(stderr, "[D3D9] GetAdapterModeCount(adapter=%u, fmt=%u) -> %u\n", adapter, fmt, count);
            c.set_ret(count);
        }},
        M{"EnumAdapterModes", 5, [this](ThunkCall& c) {
            uint32_t adapter = c.arg(1), fmt = c.arg(2), idx = c.arg(3), mode_va = c.arg(4);
            if (adapter != 0 || fmt != D3DFMT_X8R8G8B8 || idx >= adapter_modes_.size() || !mode_va) {
                c.set_ret(0x8876086Cu); // D3DERR_INVALIDCALL
                return;
            }
            const auto& m = adapter_modes_[idx];
            c.mem.write<uint32_t>(mode_va + 0, m.width);
            c.mem.write<uint32_t>(mode_va + 4, m.height);
            c.mem.write<uint32_t>(mode_va + 8, m.refresh_rate);
            c.mem.write<uint32_t>(mode_va + 12, m.format);
            std::fprintf(stderr, "[D3D9] EnumAdapterModes(idx=%u, fmt=%u) -> %ux%u@%uHz\n",
                         idx, fmt, m.width, m.height, m.refresh_rate);
            c.set_ret(0);
        }},
        M{"GetAdapterDisplayMode", 3, [this](ThunkCall& c) {
            uint32_t adapter = c.arg(1), mode_va = c.arg(2);
            if (adapter != 0 || !mode_va) { c.set_ret(0x8876086Cu); return; }
            c.mem.write<uint32_t>(mode_va + 0, desktop_w_);
            c.mem.write<uint32_t>(mode_va + 4, desktop_h_);
            c.mem.write<uint32_t>(mode_va + 8, 60);
            c.mem.write<uint32_t>(mode_va + 12, D3DFMT_X8R8G8B8);
            std::fprintf(stderr, "[D3D9] GetAdapterDisplayMode(adapter=%u) -> %ux%u@60Hz fmt=%u\n",
                         adapter, desktop_w_, desktop_h_, D3DFMT_X8R8G8B8);
            c.set_ret(0);
        }},
        M{"CheckDeviceType", 6, [](ThunkCall& c) {
            // (this, Adapter, DevType, AdapterFormat, BackBufferFormat, bWindowed)
            uint32_t adapter = c.arg(1), dev_type = c.arg(2);
            uint32_t afmt = c.arg(3), bfmt = c.arg(4);
            bool ok = (adapter == 0) && (dev_type == 1) && (afmt == D3DFMT_X8R8G8B8) &&
                      (bfmt == D3DFMT_X8R8G8B8 || bfmt == D3DFMT_A8R8G8B8);
            c.set_ret(ok ? 0u : 0x8876086Au); // D3D_OK or D3DERR_NOTAVAILABLE
        }},
        M{"CheckDeviceFormat", 7, [is_supported_tex_or_rt_fmt](ThunkCall& c) {
            // (this, Adapter, DevType, AdapterFormat, Usage, RType, CheckFormat)
            uint32_t adapter = c.arg(1), dev_type = c.arg(2), afmt = c.arg(3), check_fmt = c.arg(6);
            bool ok = (adapter == 0) && (dev_type == 1) && (afmt == D3DFMT_X8R8G8B8) &&
                      is_supported_tex_or_rt_fmt(check_fmt);
            c.set_ret(ok ? 0u : 0x8876086Au);
        }},
        M{"CheckDeviceMultiSampleType", 7, [](ThunkCall& c) {
            uint32_t adapter = c.arg(1), dev_type = c.arg(2), fmt = c.arg(3), ms = c.arg(5);
            if (c.arg(6)) c.mem.write<uint32_t>(c.arg(6), 1);
            bool ok = (adapter == 0) && (dev_type == 1) && (ms <= 1) &&
                      (fmt == D3DFMT_X8R8G8B8 || fmt == D3DFMT_A8R8G8B8 ||
                       fmt == D3DFMT_D24S8 || fmt == D3DFMT_D24X8 || fmt == D3DFMT_D16);
            c.set_ret(ok ? 0u : 0x8876086Au);
        }},
        M{"CheckDepthStencilMatch", 6, [](ThunkCall& c) {
            // (this, Adapter, DevType, AdapterFormat, RenderTargetFormat, DepthStencilFormat)
            uint32_t adapter = c.arg(1), dev_type = c.arg(2), afmt = c.arg(3), rt_fmt = c.arg(4), ds_fmt = c.arg(5);
            bool ok = (adapter == 0) && (dev_type == 1) && (afmt == D3DFMT_X8R8G8B8) &&
                      (rt_fmt == D3DFMT_X8R8G8B8 || rt_fmt == D3DFMT_A8R8G8B8) &&
                      (ds_fmt == D3DFMT_D24S8 || ds_fmt == D3DFMT_D24X8 || ds_fmt == D3DFMT_D16);
            c.set_ret(ok ? 0u : 0x8876086Au);
        }},
        M{"CheckDeviceFormatConversion", 5, [](ThunkCall& c) {
            uint32_t adapter = c.arg(1), dev_type = c.arg(2);
            c.set_ret((adapter == 0 && dev_type == 1) ? 0u : 0x8876086Au);
        }},
        M{"GetDeviceCaps", 4, [fill_caps](ThunkCall& c) {
            if (c.arg(1) != 0 || c.arg(2) != 1) { c.set_ret(0x8876086Au); return; }
            fill_caps(c.arg(3));
            c.set_ret(0);
        }},
        M{"GetAdapterMonitor", 2, [](ThunkCall& c) { c.set_ret(c.arg(1) == 0 ? 0x00010010u : 0u); }},
        M{"CreateDevice", 7, [this](ThunkCall& c) {
            uint32_t pp_va = c.arg(5), pp_dev = c.arg(6);
            if (pp_va) {
                uint32_t w = c.mem.read<uint32_t>(pp_va + 0);
                uint32_t h = c.mem.read<uint32_t>(pp_va + 4);
                if (w > 0 && h > 0 && w <= 4096 && h <= 4096) {
                    backbuffer_w_ = w;
                    backbuffer_h_ = h;
                    vp_w_ = static_cast<int32_t>(w);
                    vp_h_ = static_cast<int32_t>(h);
                }
            }
            std::fprintf(stderr, "[D3D9] CreateDevice(%ux%u)!\n", backbuffer_w_, backbuffer_h_);
            if (!init_gl_resources()) { c.set_ret(0x80004005u); return; }

            if (!device_obj_va_) {
                device_obj_va_ = alloc_com_obj(vt_device_, 1);
                // Create backbuffer & depth surface objects
                uint32_t bbid = next_id_++;
                auto bb = std::make_unique<D3dSurfaceObj>();
                bb->id = bbid; bb->width = backbuffer_w_; bb->height = backbuffer_h_;
                bb->format = D3DFMT_X8R8G8B8; bb->is_backbuffer = true;
                bb->guest_va = alloc_com_obj(vt_surface_, bbid);
                backbuffer_surf_va_ = bb->guest_va;
                surfaces_[bbid] = std::move(bb);

                uint32_t dsid = next_id_++;
                auto ds = std::make_unique<D3dSurfaceObj>();
                ds->id = dsid; ds->width = backbuffer_w_; ds->height = backbuffer_h_;
                ds->format = D3DFMT_D24S8; ds->is_depth = true;
                ds->guest_va = alloc_com_obj(vt_surface_, dsid);
                depth_surf_va_ = ds->guest_va;
                surfaces_[dsid] = std::move(ds);
            }
            if (pp_dev) c.mem.write<uint32_t>(pp_dev, device_obj_va_);
            c.set_ret(0);
        }},
    });

    d3d9_obj_va_ = alloc_com_obj(vt_d3d9_, 1);

    // Register Direct3DCreate9 & D3DX9 exports
    thunks_.register_thunk(make_import_key("D3D9.DLL", "Direct3DCreate9"), 1, [this](ThunkCall& c) {
        std::fprintf(stderr, "[D3D9] Direct3DCreate9(SDK=0x%x) -> 0x%08x\n", c.arg(0), d3d9_obj_va_);
        c.set_ret(d3d9_obj_va_);
    });
    register_d3dx9();
    return true;
}

uint32_t D3d9Backend::resolve_proc(const std::string& dll_upper, const std::string& proc_name) {
    if (dll_upper == "D3D9.DLL" || dll_upper == "D3DX9_43.DLL" || dll_upper == "D3DCOMPILER_43.DLL") {
        // Direct3DCreate9Ex intentionally returns 0 so LFS cleanly uses standard D3D9!
        if (proc_name == "Direct3DCreate9Ex") return 0;
        return thunks_.find_by_name(dll_upper + "!" + proc_name);
    }
    return 0;
}

} // namespace lfs
