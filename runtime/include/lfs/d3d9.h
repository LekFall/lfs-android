#pragma once

#include <GLES3/gl3.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lfs {

class GuestMemory;
class ThunkTable;
class Win32State;

struct D3dVertexElem {
    uint16_t stream;
    uint16_t offset;
    uint8_t  type;
    uint8_t  method;
    uint8_t  usage;
    uint8_t  usage_index;
};

struct D3dTextureObj {
    uint32_t id = 0;
    uint32_t guest_va = 0;
    uint32_t width = 1;
    uint32_t height = 1;
    uint32_t levels = 1;
    uint32_t usage = 0;
    uint32_t format = 21; // D3DFMT_A8R8G8B8
    uint32_t pool = 0;
    GLuint gl_tex = 0;
    GLuint gl_fbo = 0;
    GLuint gl_depth_rb = 0;

    // CPU lock staging per mip level (for LockRect/UnlockRect)
    struct Level {
        uint32_t w = 1, h = 1;
        uint32_t guest_buf = 0;
        uint32_t pitch = 0;
        uint32_t surface_va = 0;
        uint32_t surface_id = 0;
        bool locked = false;
    };
    std::vector<Level> mip_levels;
    uint32_t ref_count = 1;
};

struct D3dSurfaceObj {
    uint32_t id = 0;
    uint32_t guest_va = 0;
    uint32_t texture_id = 0; // 0 if standalone (backbuffer / offscreen / depth)
    uint32_t level = 0;
    uint32_t width = 1;
    uint32_t height = 1;
    uint32_t format = 21;
    uint32_t usage = 0;
    bool is_backbuffer = false;
    bool is_depth = false;
    GLuint gl_tex = 0;
    GLuint gl_fbo = 0;
    GLuint gl_depth_rb = 0;
    uint32_t guest_buf = 0;
    uint32_t pitch = 0;
    uint32_t ref_count = 1;
};

struct D3dBufferObj {
    uint32_t id = 0;
    uint32_t guest_va = 0;
    uint32_t size = 0;
    uint32_t usage = 0;
    uint32_t fvf = 0;
    uint32_t format = 101; // D3DFMT_INDEX16
    bool is_index = false;
    uint32_t guest_data = 0;
    GLuint gl_bo = 0;
    bool dirty = true;
    uint32_t ref_count = 1;
};

struct D3dVertexDeclObj {
    uint32_t id = 0;
    uint32_t guest_va = 0;
    std::vector<D3dVertexElem> elements;
    uint32_t ref_count = 1;
};

struct D3dShaderObj {
    uint32_t id = 0;
    uint32_t guest_va = 0;
    bool is_pixel = false;
    GLuint gl_shader = 0;
    std::string glsl;
    std::vector<std::pair<std::string, int>> samplers;
    uint32_t ref_count = 1;
};

struct D3dxBufferObj {
    uint32_t id = 0;
    uint32_t guest_va = 0;
    uint32_t data_va = 0;
    uint32_t size = 0;
    uint32_t ref_count = 1;
};

struct LinkedProgram {
    GLuint prog = 0;
    GLint loc_vc = -1;
    GLint loc_pc = -1;
    GLint loc_yflip = -1;
    GLint loc_alpha_test = -1;
    GLint loc_alpha_ref = -1;
    GLint loc_fog_enable = -1;
    GLint loc_fog_color = -1;
};

class D3d9Backend {
public:
    D3d9Backend(GuestMemory& mem, ThunkTable& thunks, Win32State& win32);
    ~D3d9Backend();

    bool init();
    void shutdown();

    // Dynamic GetProcAddress handler for D3D9.DLL, D3DX9_43.DLL, D3DCOMPILER_43.DLL
    uint32_t resolve_proc(const std::string& dll_upper, const std::string& proc_name);

    uint32_t frames_presented() const { return frames_presented_; }
    uint64_t shader_draws() const { return shader_draws_; }

    // Internal COM creation helpers (shared between d3d9_gles3.cpp and d3dx9.cpp)
    uint32_t create_texture_internal(uint32_t w, uint32_t h, uint32_t levels,
                                     uint32_t usage, uint32_t fmt, uint32_t pool);
    uint32_t upload_rgba_texture(uint32_t w, uint32_t h, const uint8_t* rgba, uint32_t usage = 0);
    uint32_t create_d3dx_buffer(const void* data, uint32_t size);
    D3dTextureObj* get_texture(uint32_t obj_va);
    D3dSurfaceObj* get_surface(uint32_t obj_va);
    void upload_texture_level(D3dTextureObj& tex, uint32_t level);

    // Registration helpers
    void register_d3dx9();

private:
    uint32_t build_vtable(const std::string& iface_name,
                          const std::vector<std::tuple<std::string, uint16_t, std::function<void(struct ThunkCall&)>>>& methods);
    uint32_t alloc_com_obj(uint32_t vtable_va, uint32_t host_id);
    uint32_t get_host_id(uint32_t obj_va) const;

    bool init_gl_resources();
    void apply_render_states();
    void apply_samplers();
    void bind_program_and_uniforms(bool is_rhw);
    void setup_vertex_attribs(const void* up_verts, uint32_t up_stride, uint32_t base_vertex, bool& out_is_rhw);
    void draw_common(uint32_t prim_type, uint32_t prim_count,
                     const void* up_verts, uint32_t up_stride,
                     const void* up_indices, uint32_t idx_fmt,
                     uint32_t start_vertex, uint32_t base_vertex, uint32_t start_index);

    GuestMemory& mem_;
    ThunkTable& thunks_;
    Win32State& win32_;

    // Shared COM vtables in guest COM_BASE memory
    uint32_t vt_d3d9_ = 0;
    uint32_t vt_device_ = 0;
    uint32_t vt_texture_ = 0;
    uint32_t vt_surface_ = 0;
    uint32_t vt_vb_ = 0;
    uint32_t vt_ib_ = 0;
    uint32_t vt_vdecl_ = 0;
    uint32_t vt_vs_ = 0;
    uint32_t vt_ps_ = 0;
    uint32_t vt_d3dxbuf_ = 0;
    uint32_t vt_query_ = 0;

    uint32_t d3d9_obj_va_ = 0;
    uint32_t device_obj_va_ = 0;
    uint32_t backbuffer_surf_va_ = 0;
    uint32_t depth_surf_va_ = 0;
    uint32_t backbuffer_w_ = 960;
    uint32_t backbuffer_h_ = 540;
    uint32_t desktop_w_ = 960;
    uint32_t desktop_h_ = 540;
    struct DisplayMode {
        uint32_t width;
        uint32_t height;
        uint32_t refresh_rate;
        uint32_t format;
    };
    std::vector<DisplayMode> adapter_modes_;
    bool gl_ready_ = false;
    uint32_t frames_presented_ = 0;
    uint64_t shader_draws_ = 0;

    uint32_t next_id_ = 1;
    std::unordered_map<uint32_t, std::unique_ptr<D3dTextureObj>> textures_;
    std::unordered_map<uint32_t, std::unique_ptr<D3dSurfaceObj>> surfaces_;
    std::unordered_map<uint32_t, std::unique_ptr<D3dBufferObj>> buffers_;
    std::unordered_map<uint32_t, std::unique_ptr<D3dVertexDeclObj>> vdecls_;
    std::unordered_map<uint32_t, std::unique_ptr<D3dShaderObj>> shaders_;
    std::unordered_map<uint32_t, std::unique_ptr<D3dxBufferObj>> d3dx_bufs_;

    // GLES 3.2 pipeline objects
    GLuint vao_ = 0;
    GLuint up_vbo_ = 0;
    GLuint up_ibo_ = 0;
    GLuint white_tex_ = 0;
    GLuint ffp_prog_ = 0;
    std::unordered_map<uint64_t, LinkedProgram> prog_cache_;

    // D3D9 device state
    uint32_t cur_rt_surf_id_ = 0; // 0 = backbuffer
    uint32_t cur_ds_surf_id_ = 0;
    uint32_t cur_vs_id_ = 0;
    uint32_t cur_ps_id_ = 0;
    uint32_t cur_vdecl_id_ = 0;
    uint32_t cur_fvf_ = 0;
    uint32_t cur_ib_id_ = 0;

    struct StreamBinding {
        uint32_t vb_id = 0;
        uint32_t offset = 0;
        uint32_t stride = 0;
    };
    StreamBinding streams_[8] = {};
    uint32_t bound_textures_[8] = {}; // texture host_id per stage

    float vs_consts_[256 * 4] = {};
    float ps_consts_[64 * 4] = {};
    float world_mat_[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    float view_mat_[16]  = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    float proj_mat_[16]  = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};

    uint32_t render_states_[256] = {};
    uint32_t sampler_states_[8][16] = {};
    uint32_t tss_states_[8][32] = {};

    // Mali-G57 state-change dirty tracking (avoids redundant GLES driver validation)
    bool rs_dirty_ = true;
    bool sampler_dirty_[8] = {true, true, true, true, true, true, true, true};
    GLuint last_gl_tex_[8] = {};
    GLuint last_gl_prog_ = 0;
    bool vs_consts_dirty_ = true;
    bool ps_consts_dirty_ = true;

    int32_t vp_x_ = 0, vp_y_ = 0, vp_w_ = 960, vp_h_ = 540;
    float vp_minz_ = 0.0f, vp_maxz_ = 1.0f;
};

} // namespace lfs
