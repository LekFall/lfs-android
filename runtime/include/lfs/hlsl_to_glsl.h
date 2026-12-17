#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace lfs {

enum class ShaderStage {
    Vertex,
    Pixel
};

// Varying bitmask shared between VS and PS (matches canonical varyings in hlsl_to_glsl.cpp)
constexpr uint32_t VARYING_BIT_COLOR0    = 1u << 0;
constexpr uint32_t VARYING_BIT_COLOR1    = 1u << 1;
constexpr uint32_t VARYING_BIT_TEXCOORD0 = 1u << 2;
constexpr uint32_t VARYING_BIT_TEXCOORD1 = 1u << 3;
constexpr uint32_t VARYING_BIT_TEXCOORD2 = 1u << 4;
constexpr uint32_t VARYING_BIT_TEXCOORD3 = 1u << 5;
constexpr uint32_t VARYING_BIT_TEXCOORD4 = 1u << 6;
constexpr uint32_t VARYING_BIT_FOG       = 1u << 7;

struct HlslCompileResult {
    bool ok = false;
    std::string glsl;            // VS GLSL, or opaque PS GLSL (no discard -> Mali Early-Z/FPK)
    std::string glsl_alpha_test; // Pixel stage only: alpha-tested PS GLSL with discard
    std::string error;
    // Sampler name -> D3D register index (s0..s7)
    std::vector<std::pair<std::string, int>> samplers;
    uint32_t varying_mask = 0;
    uint32_t const_reg_start = 0; // First constant register used (cN)
    uint32_t const_reg_count = 0; // Number of vec4 constant registers used (0 = none)
};

// Translate D3D9 HLSL (SM2/SM3) source + entry point + preprocessor macros into GLSL ES 3.00.
HlslCompileResult translate_hlsl_to_glsl(
    const std::string& hlsl_source,
    const std::string& entry_point,
    ShaderStage stage,
    const std::vector<std::pair<std::string, std::string>>& macros);

} // namespace lfs
