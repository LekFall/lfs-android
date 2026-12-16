#pragma once

#include <string>
#include <utility>
#include <vector>

namespace lfs {

enum class ShaderStage {
    Vertex,
    Pixel
};

struct HlslCompileResult {
    bool ok = false;
    std::string glsl;
    std::string error;
    // Sampler name -> D3D register index (s0..s7)
    std::vector<std::pair<std::string, int>> samplers;
};

// Translate D3D9 HLSL (SM2/SM3) source + entry point + preprocessor macros into GLSL ES 3.00.
HlslCompileResult translate_hlsl_to_glsl(
    const std::string& hlsl_source,
    const std::string& entry_point,
    ShaderStage stage,
    const std::vector<std::pair<std::string, std::string>>& macros);

} // namespace lfs
