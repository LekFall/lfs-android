#include "lfs/hlsl_to_glsl.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <vector>

using namespace lfs;

static std::string read_file_str(const std::string& path) {
    std::ifstream ifs(path);
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

static bool test_gl_compile(const std::string& glsl, GLenum type, const char* label) {
    GLuint s = glCreateShader(type);
    const char* src = glsl.c_str();
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::fprintf(stderr, "[FAIL] %s:\n%s\n--- GLSL ---\n%s\n", label, log, glsl.c_str());
        glDeleteShader(s);
        return false;
    }
    glDeleteShader(s);
    return true;
}

int main() {
    // Initialize headless surfaceless EGL + OpenGL ES 3.0 context
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY) {
        std::fprintf(stderr, "eglGetDisplay failed\n");
        return 1;
    }
    EGLint maj = 0, min = 0;
    if (!eglInitialize(dpy, &maj, &min)) {
        std::fprintf(stderr, "eglInitialize failed\n");
        return 1;
    }
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint cfg_attrs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg;
    EGLint ncfg = 0;
    if (!eglChooseConfig(dpy, cfg_attrs, &cfg, 1, &ncfg) || ncfg == 0) {
        std::fprintf(stderr, "eglChooseConfig failed\n");
        return 1;
    }
    const EGLint pb_attrs[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
    EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pb_attrs);
    const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
    if (!eglMakeCurrent(dpy, surf, surf, ctx)) {
        std::fprintf(stderr, "eglMakeCurrent failed\n");
        return 1;
    }
    std::printf("EGL %d.%d | GLES: %s (%s)\n", maj, min,
                glGetString(GL_VERSION), glGetString(GL_RENDERER));

    struct Case {
        const char* file;
        const char* entry;
        ShaderStage stage;
        std::vector<std::pair<std::string, std::string>> macros;
    };

    std::vector<Case> cases = {
        {"Interface.vsh", "vs_i_prelit_world", ShaderStage::Vertex, {}},
        {"Interface.psh", "ps_i_no_texture", ShaderStage::Pixel, {}},
        {"Interface.psh", "ps_i_simple_1", ShaderStage::Pixel, {}},
        {"CarToShadow.vsh", "vs_main", ShaderStage::Vertex, {}},
        {"CarToShadow.psh", "ps_main", ShaderStage::Pixel, {}},
        {"PostProcess.psh", "ps_main", ShaderStage::Pixel, {}},
        {"Car3.vsh", "vs_prelit_car", ShaderStage::Vertex, {}},
        {"Car3.vsh", "vs_main", ShaderStage::Vertex, {}},
        {"Car3.vsh", "vs_main", ShaderStage::Vertex, {{"SHINY", "1"}}},
        {"Car3.vsh", "vs_main", ShaderStage::Vertex, {{"SHINY", "1"}, {"ALPHA", "1"}}},
        {"Car3.psh", "ps_car_simple_2", ShaderStage::Pixel, {}},
        {"Car3.psh", "ps_car_matt", ShaderStage::Pixel, {}},
        {"Car3.psh", "ps_car_matt", ShaderStage::Pixel, {{"ALPHA", "1"}}},
        {"Car3.psh", "ps_car_atest", ShaderStage::Pixel, {}},
        {"Car3.psh", "ps_car_shiny", ShaderStage::Pixel, {{"SHINY", "1"}, {"VARIABLE_SHINE", "1"}, {"HIGHLIGHT_EXP", "32.0"}, {"HIGHLIGHT_MUL", "1.5"}}},
        {"Car3.psh", "ps_car_shiny", ShaderStage::Pixel, {{"SHINY", "1"}, {"VARIABLE_SHINE", "1"}, {"HIGHLIGHT_EXP", "24"}, {"HIGHLIGHT_MUL", "2"}}},
        {"Car3.psh", "ps_car_shiny", ShaderStage::Pixel, {{"SHINY", "1"}, {"ALPHA", "1"}, {"HIGHLIGHT_EXP", "16"}, {"HIGHLIGHT_MUL", "3"}}},
        {"Car3.psh", "ps_car_reflect_plain", ShaderStage::Pixel, {{"SHINY", "1"}}},
        {"Car3.psh", "ps_car_reflect_overlay", ShaderStage::Pixel, {{"SHINY", "1"}, {"ALPHA", "1"}}},
        {"World2.vsh", "vs_prelit_view", ShaderStage::Vertex, {}},
        {"World2.vsh", "vs_prelit_world", ShaderStage::Vertex, {}},
        {"World2.vsh", "vs_plain_black", ShaderStage::Vertex, {}},
        {"World2.vsh", "vs_light_only", ShaderStage::Vertex, {}},
        {"World2.vsh", "vs_matt_add_ambient", ShaderStage::Vertex, {}},
        {"World2.vsh", "vs_shiny_add_ambient", ShaderStage::Vertex, {}},
        {"World2.psh", "ps_no_texture", ShaderStage::Pixel, {}},
        {"World2.psh", "ps_simple_1", ShaderStage::Pixel, {}},
        {"World2.psh", "ps_simple_2", ShaderStage::Pixel, {}},
        {"World2.psh", "ps_overlay_only", ShaderStage::Pixel, {}},
        {"World2.psh", "ps_reflect_plain", ShaderStage::Pixel, {{"HIGHLIGHT_EXP", "32.0"}, {"HIGHLIGHT_MUL", "1.0"}}},
        {"World2.psh", "ps_reflect_plain", ShaderStage::Pixel, {{"HIGHLIGHT_EXP", "20"}, {"HIGHLIGHT_MUL", "2"}}},
        {"World2.psh", "ps_reflect_overlay", ShaderStage::Pixel, {}},
        {"World2.psh", "ps_world_shiny", ShaderStage::Pixel, {{"VARIABLE_SHINE", "1"}, {"ALPHA", "1"}}},
        {"ShadowToWorld.vsh", "vs_1_shadow_main", ShaderStage::Vertex, {}},
        {"ShadowToWorld.vsh", "vs_4_shadow_main", ShaderStage::Vertex, {}},
        {"ShadowToWorld.psh", "ps_1_shadow_ambient", ShaderStage::Pixel, {}},
        {"ShadowToWorld.psh", "ps_4_shadow_ambient", ShaderStage::Pixel, {}},
        {"ShadowToWorld.psh", "ps_4_shadow_direct", ShaderStage::Pixel, {}},
    };

    int passed = 0, failed = 0;
    for (const auto& tc : cases) {
        std::string src = read_file_str(std::string("work/game/data/shaders/") + tc.file);
        auto res = translate_hlsl_to_glsl(src, tc.entry, tc.stage, tc.macros);
        std::string label = std::string(tc.file) + ":" + tc.entry;
        if (!res.ok) {
            std::fprintf(stderr, "[TRANSLATE FAIL] %s: %s\n", label.c_str(), res.error.c_str());
            ++failed;
            continue;
        }
        GLenum gltype = (tc.stage == ShaderStage::Vertex) ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;
        if (tc.stage == ShaderStage::Vertex) {
            if (res.glsl.find("invariant gl_Position;") == std::string::npos) {
                std::fprintf(stderr, "[FAIL] %s missing invariant gl_Position;\n", label.c_str());
                ++failed;
                continue;
            }
        } else {
            if (res.glsl.find("discard") != std::string::npos) {
                std::fprintf(stderr, "[FAIL] %s opaque PS must not contain discard (kills Mali Early-Z)\n", label.c_str());
                ++failed;
                continue;
            }
            if (res.glsl_alpha_test.empty() || res.glsl_alpha_test.find("discard") == std::string::npos) {
                std::fprintf(stderr, "[FAIL] %s missing alpha-test discard variant\n", label.c_str());
                ++failed;
                continue;
            }
        }
        bool ok_main = test_gl_compile(res.glsl, gltype, label.c_str());
        bool ok_atest = (tc.stage == ShaderStage::Vertex) ||
                        test_gl_compile(res.glsl_alpha_test, gltype, (label + " [ATEST]").c_str());
        if (ok_main && ok_atest) {
            ++passed;
        } else {
            ++failed;
        }
    }

    std::printf("Shader suite: %d/%d passed (%d failed)\n", passed, passed + failed, failed);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    eglTerminate(dpy);
    return failed == 0 ? 0 : 1;
}
