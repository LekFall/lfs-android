#include "lfs/hlsl_to_glsl.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <regex>
#include <sstream>
#include <unordered_map>

namespace lfs {

namespace {

struct FieldDecl {
    std::string type;
    std::string name;
    std::string semantic; // uppercase canonical e.g. POSITION, COLOR0, TEXCOORD0, FOG
};

struct StructDecl {
    std::string name;
    std::vector<FieldDecl> fields;
};

struct VaryingInfo {
    uint32_t bit;
    const char* semantic;
    const char* var_name;
    const char* default_val;
};

constexpr VaryingInfo kCanonicalVaryings[] = {
    {VARYING_BIT_COLOR0,    "COLOR0",    "v_COLOR0",    "vec4(1.0)"},
    {VARYING_BIT_COLOR1,    "COLOR1",    "v_COLOR1",    "vec4(0.0)"},
    {VARYING_BIT_TEXCOORD0, "TEXCOORD0", "v_TEXCOORD0", "vec4(0.0)"},
    {VARYING_BIT_TEXCOORD1, "TEXCOORD1", "v_TEXCOORD1", "vec4(0.0)"},
    {VARYING_BIT_TEXCOORD2, "TEXCOORD2", "v_TEXCOORD2", "vec4(0.0)"},
    {VARYING_BIT_TEXCOORD3, "TEXCOORD3", "v_TEXCOORD3", "vec4(0.0)"},
    {VARYING_BIT_TEXCOORD4, "TEXCOORD4", "v_TEXCOORD4", "vec4(0.0)"},
    {VARYING_BIT_FOG,       "FOG",       "v_FOG",       "vec4(1.0)"},
};

uint32_t semantic_to_varying_bit(const std::string& sem) {
    for (const auto& vi : kCanonicalVaryings) {
        if (sem == vi.semantic) return vi.bit;
    }
    return 0;
}

std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string to_upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string canonical_semantic(const std::string& raw) {
    std::string s = to_upper(trim(raw));
    if (s == "POSITION0") return "POSITION";
    if (s == "NORMAL0") return "NORMAL";
    if (s == "COLOR") return "COLOR0";
    if (s == "TEXCOORD") return "TEXCOORD0";
    if (s == "FOG0") return "FOG";
    return s;
}

std::string map_type(const std::string& t) {
    if (t == "float") return "float";
    if (t == "float2") return "vec2";
    if (t == "float3") return "vec3";
    if (t == "float4") return "vec4";
    if (t == "float3x3") return "mat3";
    if (t == "float4x4") return "mat4";
    if (t == "int") return "int";
    if (t == "int2") return "ivec2";
    if (t == "int3") return "ivec3";
    if (t == "int4") return "ivec4";
    return t;
}

int type_components(const std::string& t) {
    if (t == "float" || t == "int") return 1;
    if (t == "float2" || t == "vec2") return 2;
    if (t == "float3" || t == "vec3") return 3;
    if (t == "float4" || t == "vec4") return 4;
    return 4;
}

bool contains_word(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return false;
    size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        bool left_ok = (pos == 0) || !(std::isalnum(static_cast<unsigned char>(haystack[pos - 1])) || haystack[pos - 1] == '_');
        size_t end = pos + needle.size();
        bool right_ok = (end == haystack.size()) || !(std::isalnum(static_cast<unsigned char>(haystack[end])) || haystack[end] == '_');
        if (left_ok && right_ok) return true;
        pos = end;
    }
    return false;
}

std::string strip_comments(const std::string& src) {
    std::string out;
    out.reserve(src.size());
    size_t i = 0;
    while (i < src.size()) {
        if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '/') {
            while (i < src.size() && src[i] != '\n') ++i;
        } else if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) {
                if (src[i] == '\n') out.push_back('\n');
                ++i;
            }
            if (i + 1 < src.size()) i += 2;
        } else {
            out.push_back(src[i++]);
        }
    }
    return out;
}

// Preprocess #ifdef / #ifndef / #else / #endif / #define / macro expansion
std::string preprocess(const std::string& src,
                       const std::vector<std::pair<std::string, std::string>>& macros) {
    std::unordered_map<std::string, std::string> defs;
    for (const auto& kv : macros) {
        if (!kv.first.empty()) defs[kv.first] = kv.second;
    }

    std::istringstream iss(src);
    std::ostringstream oss;
    std::string line;
    std::vector<bool> active_stack;
    auto is_active = [&]() {
        for (bool b : active_stack) if (!b) return false;
        return true;
    };

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = trim(line);
        if (!t.empty() && t[0] == '#') {
            std::istringstream ls(t.substr(1));
            std::string dir;
            ls >> dir;
            if (dir == "ifdef") {
                std::string name;
                ls >> name;
                active_stack.push_back(defs.count(name) > 0);
                continue;
            } else if (dir == "ifndef") {
                std::string name;
                ls >> name;
                active_stack.push_back(defs.count(name) == 0);
                continue;
            } else if (dir == "if") {
                std::string expr;
                std::getline(ls, expr);
                expr = trim(expr);
                bool cond = false;
                if (expr == "1" || expr == "true") cond = true;
                else if (defs.count(expr)) cond = (defs[expr] != "0");
                active_stack.push_back(cond);
                continue;
            } else if (dir == "else") {
                if (!active_stack.empty()) active_stack.back() = !active_stack.back();
                continue;
            } else if (dir == "endif") {
                if (!active_stack.empty()) active_stack.pop_back();
                continue;
            } else if (dir == "define") {
                if (is_active()) {
                    std::string name, val;
                    ls >> name;
                    std::getline(ls, val);
                    defs[name] = trim(val);
                }
                continue;
            }
        }
        if (!is_active()) continue;

        // Expand object-like value macros (e.g. HIGHLIGHT_EXP, HIGHLIGHT_MUL)
        std::string expanded = line;
        for (const auto& kv : defs) {
            if (kv.second.empty()) continue;
            // GLSL ES 3.00 disallows implicit int-to-float conversion in arithmetic/pow().
            std::string rep = kv.second;
            {
                size_t k = (!rep.empty() && (rep[0] == '+' || rep[0] == '-')) ? 1 : 0;
                bool all_digits = (k < rep.size());
                for (; k < rep.size(); ++k) {
                    if (!std::isdigit(static_cast<unsigned char>(rep[k]))) { all_digits = false; break; }
                }
                if (all_digits) rep += ".0";
            }
            std::string& s = expanded;
            size_t pos = 0;
            while ((pos = s.find(kv.first, pos)) != std::string::npos) {
                bool left_ok = (pos == 0) || !(std::isalnum(static_cast<unsigned char>(s[pos - 1])) || s[pos - 1] == '_');
                size_t end = pos + kv.first.size();
                bool right_ok = (end == s.size()) || !(std::isalnum(static_cast<unsigned char>(s[end])) || s[end] == '_');
                if (left_ok && right_ok) {
                    s.replace(pos, kv.first.size(), rep);
                    pos += rep.size();
                } else {
                    pos = end;
                }
            }
        }
        oss << expanded << "\n";
    }
    return oss.str();
}

std::string replace_word(const std::string& src, const std::string& from, const std::string& to) {
    std::string out;
    out.reserve(src.size() + 64);
    size_t i = 0;
    while (i < src.size()) {
        if (src.compare(i, from.size(), from) == 0) {
            bool left_ok = (i == 0) || !(std::isalnum(static_cast<unsigned char>(src[i - 1])) || src[i - 1] == '_');
            size_t end = i + from.size();
            bool right_ok = (end == src.size()) || !(std::isalnum(static_cast<unsigned char>(src[end])) || src[end] == '_');
            if (left_ok && right_ok) {
                out += to;
                i = end;
                continue;
            }
        }
        out.push_back(src[i++]);
    }
    return out;
}

std::string convert_body_hlsl_to_glsl(std::string body) {
    static const std::regex re_float_f(R"(([0-9]+\.[0-9]+|\.[0-9]+|[0-9]+\.)[fF]\b)");
    body = std::regex_replace(body, re_float_f, "$1");

    static const std::regex re_pow_int(R"(pow\s*\(([^,]+),\s*([0-9]+)\s*\))");
    body = std::regex_replace(body, re_pow_int, "hlsl_pow($1, $2.0)");
    static const std::regex re_pow_any(R"(\bpow\s*\()");
    body = std::regex_replace(body, re_pow_any, "hlsl_pow(");

    body = replace_word(body, "const", "");
    body = replace_word(body, "float4x4", "mat4");
    body = replace_word(body, "float3x3", "mat3");
    body = replace_word(body, "float4", "vec4");
    body = replace_word(body, "float3", "vec3");
    body = replace_word(body, "float2", "vec2");
    body = replace_word(body, "tex2D", "texture");
    body = replace_word(body, "lerp", "mix");
    body = replace_word(body, "frac", "fract");
    body = replace_word(body, "ddx", "dFdx");
    body = replace_word(body, "ddy", "dFdy");
    body = replace_word(body, "mul", "hlsl_mul");
    body = replace_word(body, "saturate", "hlsl_saturate");
    return body;
}

std::unordered_map<std::string, StructDecl> parse_structs(const std::string& src) {
    std::unordered_map<std::string, StructDecl> result;
    static const std::regex re_struct(R"(struct\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{([^}]*)\}\s*;)");
    static const std::regex re_field(R"(([A-Za-z0-9_]+)\s+([A-Za-z_][A-Za-z0-9_]*)\s*:\s*([A-Za-z0-9_]+)\s*;)");

    for (std::sregex_iterator it(src.begin(), src.end(), re_struct), end; it != end; ++it) {
        StructDecl sd;
        sd.name = (*it)[1].str();
        std::string body = (*it)[2].str();
        for (std::sregex_iterator fit(body.begin(), body.end(), re_field); fit != end; ++fit) {
            FieldDecl fd;
            fd.type = (*fit)[1].str();
            fd.name = (*fit)[2].str();
            fd.semantic = canonical_semantic((*fit)[3].str());
            sd.fields.push_back(std::move(fd));
        }
        result[sd.name] = std::move(sd);
    }
    return result;
}

struct UniformDecl {
    std::string type;
    std::string name;
    int reg = -1;
    bool is_sampler = false;
};

struct FuncDecl {
    std::string ret_type;
    std::string name;
    std::string params;
    std::string body;
};

std::vector<FuncDecl> parse_functions(const std::string& src) {
    std::vector<FuncDecl> funcs;
    static const std::regex re_sig(
        R"((?:^|\n)\s*([A-Za-z_][A-Za-z0-9_]*)\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(([^)]*)\)\s*(?::\s*[A-Za-z0-9_]+\s*)?\{)");

    for (std::sregex_iterator it(src.begin(), src.end(), re_sig), end; it != end; ++it) {
        std::string ret = (*it)[1].str();
        std::string name = (*it)[2].str();
        if (ret == "struct" || ret == "if" || ret == "for" || ret == "while" || ret == "return") continue;

        size_t brace_open = static_cast<size_t>((*it).position() + (*it).length() - 1);
        int depth = 1;
        size_t pos = brace_open + 1;
        while (pos < src.size() && depth > 0) {
            if (src[pos] == '{') ++depth;
            else if (src[pos] == '}') --depth;
            ++pos;
        }
        if (depth == 0) {
            FuncDecl f;
            f.ret_type = ret;
            f.name = name;
            f.params = trim((*it)[3].str());
            f.body = src.substr(brace_open + 1, (pos - 1) - (brace_open + 1));
            funcs.push_back(std::move(f));
        }
    }
    return funcs;
}

int semantic_to_attrib_loc(const std::string& sem) {
    if (sem == "POSITION")  return 0;
    if (sem == "NORMAL")    return 1;
    if (sem == "COLOR0")    return 2;
    if (sem == "COLOR1")    return 3;
    if (sem == "TEXCOORD0") return 4;
    if (sem == "TEXCOORD1") return 5;
    if (sem == "TEXCOORD2") return 6;
    if (sem == "TEXCOORD3") return 7;
    return 4;
}

std::string pad_to_vec4(const std::string& expr, const std::string& hlsl_type) {
    int n = type_components(hlsl_type);
    if (n == 1) return "vec4(" + expr + ", 0.0, 0.0, 1.0)";
    if (n == 2) return "vec4(" + expr + ", 0.0, 1.0)";
    if (n == 3) return "vec4(" + expr + ", 1.0)";
    return expr;
}

std::string swizzle_from_vec4(const std::string& var, const std::string& hlsl_type) {
    int n = type_components(hlsl_type);
    if (n == 1) return var + ".x";
    if (n == 2) return var + ".xy";
    if (n == 3) return var + ".xyz";
    return var;
}

} // namespace

HlslCompileResult translate_hlsl_to_glsl(
    const std::string& hlsl_source,
    const std::string& entry_point,
    ShaderStage stage,
    const std::vector<std::pair<std::string, std::string>>& macros) {
    HlslCompileResult res;

    std::string clean = strip_comments(hlsl_source);
    std::string pre = preprocess(clean, macros);

    auto structs = parse_structs(pre);
    auto funcs = parse_functions(pre);

    const FuncDecl* entry = nullptr;
    for (const auto& f : funcs) {
        if (f.name == entry_point) {
            entry = &f;
            break;
        }
    }
    if (!entry) {
        res.error = "Entry point not found: " + entry_point;
        return res;
    }

    // Extract top-level (brace-depth == 0) text for uniform declarations
    std::string top_level;
    top_level.reserve(pre.size());
    {
        int depth = 0;
        for (char ch : pre) {
            if (ch == '{') { ++depth; }
            else if (ch == '}') { if (depth > 0) --depth; }
            else if (depth == 0) { top_level.push_back(ch); }
        }
    }

    std::vector<UniformDecl> uniforms;
    {
        static const std::regex re_reg(
            R"((?:^|\n)\s*(float4x4|float4|float3|float2|float|sampler2D)\s+([A-Za-z_][A-Za-z0-9_]*)\s*(?::\s*register\s*\(\s*([cs])([0-9]+)\s*\))?\s*;)");
        int auto_sampler = 0;
        for (std::sregex_iterator it(top_level.begin(), top_level.end(), re_reg), end; it != end; ++it) {
            UniformDecl u;
            u.type = (*it)[1].str();
            u.name = (*it)[2].str();
            u.is_sampler = (u.type == "sampler2D");
            if ((*it)[4].matched) {
                u.reg = std::stoi((*it)[4].str());
            } else if (u.is_sampler) {
                u.reg = auto_sampler++;
            } else {
                u.reg = 0;
            }
            uniforms.push_back(u);
        }
    }

    // Parse entry parameter: e.g. `in VS_INPUT In` or `VS_OUTPUT In`
    std::string in_type, in_name;
    {
        static const std::regex re_param(R"((?:in\s+)?([A-Za-z_][A-Za-z0-9_]*)\s+([A-Za-z_][A-Za-z0-9_]*))");
        std::smatch m;
        if (std::regex_search(entry->params, m, re_param)) {
            in_type = m[1].str();
            in_name = m[2].str();
        }
    }

    // Pre-convert helper functions and entry body so we know exact uniform/constant usage
    std::ostringstream funcs_glsl;
    std::string all_body_text;
    for (const auto& f : funcs) {
        if (f.name == entry_point) continue;
        if (f.params.find("VS_INPUT") != std::string::npos ||
            f.params.find("VS_OUTPUT") != std::string::npos) {
            continue;
        }
        // Only emit helper functions actually referenced (directly or transitively) by entry
        // For safety and simplicity, emit all non-entry helpers (LFS files have 0..3 tiny helpers).
        std::string ret_g = map_type(f.ret_type);
        std::string params_g = convert_body_hlsl_to_glsl(f.params);
        std::string body_g = convert_body_hlsl_to_glsl(f.body);
        funcs_glsl << ret_g << " " << f.name << "(" << params_g << ") {\n" << body_g << "\n}\n\n";
        all_body_text += body_g;
        all_body_text.push_back('\n');
    }

    std::string entry_ret_g = map_type(entry->ret_type);
    std::string entry_params_g = in_type.empty() ? "" : (in_type + " " + in_name);
    std::string entry_body_g = convert_body_hlsl_to_glsl(entry->body);
    funcs_glsl << entry_ret_g << " _entry(" << entry_params_g << ") {\n" << entry_body_g << "\n}\n\n";
    all_body_text += entry_body_g;

    // Determine exact varying_mask used by this shader stage
    uint32_t varying_mask = 0;
    if (stage == ShaderStage::Vertex) {
        auto it_out = structs.find(entry->ret_type);
        if (it_out != structs.end()) {
            for (const auto& f : it_out->second.fields) {
                varying_mask |= semantic_to_varying_bit(f.semantic);
            }
        }
    } else {
        auto it_in = structs.find(in_type);
        if (it_in != structs.end()) {
            for (const auto& f : it_in->second.fields) {
                varying_mask |= semantic_to_varying_bit(f.semantic);
            }
        }
    }
    res.varying_mask = varying_mask;

    // Determine exact constant register window [min_reg, max_reg_end) actually referenced
    int min_reg = 100000;
    int max_reg_end = 0;
    std::vector<const UniformDecl*> used_uniforms;
    for (const auto& u : uniforms) {
        if (!contains_word(all_body_text, u.name)) continue;
        used_uniforms.push_back(&u);
        if (!u.is_sampler && u.reg >= 0) {
            int span = (u.type == "float4x4") ? 4 : 1;
            min_reg = std::min(min_reg, u.reg);
            max_reg_end = std::max(max_reg_end, u.reg + span);
        }
    }
    const int max_bank_limit = (stage == ShaderStage::Vertex) ? 256 : 64;
    if (max_reg_end > min_reg && min_reg >= 0) {
        max_reg_end = std::min(max_reg_end, max_bank_limit);
        if (min_reg < max_reg_end) {
            res.const_reg_start = static_cast<uint32_t>(min_reg);
            res.const_reg_count = static_cast<uint32_t>(max_reg_end - min_reg);
        }
    }

    for (const auto* u : used_uniforms) {
        if (u->is_sampler) {
            res.samplers.push_back({u->name, u->reg});
        }
    }

    auto emit_glsl = [&](bool with_alpha_test) -> std::string {
        std::ostringstream gl;
        gl << "#version 300 es\n";
        gl << "precision highp float;\n";
        gl << "precision highp int;\n\n";

        if (stage == ShaderStage::Vertex) {
            // Guarantees bit-exact gl_Position across multipass GL_EQUAL shadow/overlay draws on Mali-G57!
            gl << "invariant gl_Position;\n\n";
        }

        // Common HLSL helper intrinsics
        gl << "float hlsl_saturate(float x) { return clamp(x, 0.0, 1.0); }\n";
        gl << "vec2  hlsl_saturate(vec2 x)  { return clamp(x, 0.0, 1.0); }\n";
        gl << "vec3  hlsl_saturate(vec3 x)  { return clamp(x, 0.0, 1.0); }\n";
        gl << "vec4  hlsl_saturate(vec4 x)  { return clamp(x, 0.0, 1.0); }\n";
        gl << "float hlsl_pow(float a, float b) { return pow(max(a, 0.00001), b); }\n";
        gl << "vec4  hlsl_pow(vec4 a, float b)  { return pow(max(a, vec4(0.00001)), vec4(b)); }\n";
        gl << "vec4  hlsl_mul(vec4 v, mat4 m)   { return v * m; }\n";
        gl << "vec3  hlsl_mul(vec3 v, mat3 m)   { return v * m; }\n\n";

        const char* bank = (stage == ShaderStage::Vertex) ? "u_vc" : "u_pc";
        if (res.const_reg_count > 0) {
            gl << "uniform vec4 " << bank << "[" << res.const_reg_count << "];\n";
        }
        if (stage == ShaderStage::Vertex) {
            gl << "uniform float u_yflip;\n";
        } else {
            if (with_alpha_test) {
                gl << "uniform float u_alpha_ref;\n";
            }
            if (varying_mask & VARYING_BIT_FOG) {
                gl << "uniform float u_fog_enable;\n";
                gl << "uniform vec4 u_fog_color;\n";
            }
        }

        // Bind used HLSL globals to sliced u_vc / u_pc / sampler2D
        for (const auto* u : used_uniforms) {
            if (u->is_sampler) {
                gl << "uniform sampler2D " << u->name << ";\n";
            } else {
                int rel = u->reg - static_cast<int>(res.const_reg_start);
                if (u->type == "float4x4") {
                    gl << "#define " << u->name << " mat4("
                       << bank << "[" << rel << "], "
                       << bank << "[" << (rel + 1) << "], "
                       << bank << "[" << (rel + 2) << "], "
                       << bank << "[" << (rel + 3) << "])\n";
                } else if (u->type == "float4") {
                    gl << "#define " << u->name << " (" << bank << "[" << rel << "])\n";
                } else if (u->type == "float3") {
                    gl << "#define " << u->name << " (" << bank << "[" << rel << "].xyz)\n";
                } else if (u->type == "float2") {
                    gl << "#define " << u->name << " (" << bank << "[" << rel << "].xy)\n";
                } else {
                    gl << "#define " << u->name << " (" << bank << "[" << rel << "].x)\n";
                }
            }
        }
        gl << "\n";

        // Emit structs
        for (const auto& kv : structs) {
            gl << "struct " << kv.second.name << " {\n";
            for (const auto& f : kv.second.fields) {
                gl << "    " << map_type(f.type) << " " << f.name << ";\n";
            }
            gl << "};\n\n";
        }

        const char* qual = (stage == ShaderStage::Vertex) ? "out" : "in";
        if (stage == ShaderStage::Vertex) {
            auto it_in = structs.find(in_type);
            if (it_in != structs.end()) {
                for (const auto& f : it_in->second.fields) {
                    int loc = semantic_to_attrib_loc(f.semantic);
                    gl << "layout(location = " << loc << ") in " << map_type(f.type)
                       << " a_" << f.semantic << ";\n";
                }
                gl << "\n";
            }
        } else {
            gl << "out vec4 o_fragColor;\n";
        }
        // Emit ONLY the varyings actually used by this shader stage!
        for (const auto& vi : kCanonicalVaryings) {
            if (varying_mask & vi.bit) {
                gl << qual << " vec4 " << vi.var_name << ";\n";
            }
        }
        gl << "\n";

        gl << funcs_glsl.str();

        gl << "void main() {\n";
        if (stage == ShaderStage::Vertex) {
            auto it_in = structs.find(in_type);
            if (it_in != structs.end()) {
                gl << "    " << in_type << " _in;\n";
                for (const auto& f : it_in->second.fields) {
                    if (f.semantic == "COLOR0" || f.semantic == "COLOR1") {
                        gl << "    _in." << f.name << " = a_" << f.semantic << ".bgra"
                           << (type_components(f.type) == 3 ? ".rgb" : "") << ";\n";
                    } else {
                        gl << "    _in." << f.name << " = a_" << f.semantic << ";\n";
                    }
                }
                gl << "    " << entry->ret_type << " _out = _entry(_in);\n";
            } else {
                gl << "    " << entry->ret_type << " _out = _entry();\n";
            }

            auto it_out = structs.find(entry->ret_type);
            if (it_out != structs.end()) {
                for (const auto& f : it_out->second.fields) {
                    if (f.semantic == "POSITION") {
                        gl << "    gl_Position = vec4(_out." << f.name << ".x, _out." << f.name
                           << ".y * u_yflip, _out." << f.name << ".z * 2.0 - _out." << f.name
                           << ".w, _out." << f.name << ".w);\n";
                    } else if (semantic_to_varying_bit(f.semantic)) {
                        gl << "    v_" << f.semantic << " = " << pad_to_vec4("_out." + f.name, f.type) << ";\n";
                    }
                }
            }
        } else {
            auto it_in = structs.find(in_type);
            if (it_in != structs.end()) {
                gl << "    " << in_type << " _in;\n";
                for (const auto& f : it_in->second.fields) {
                    if (f.semantic == "POSITION") {
                        gl << "    _in." << f.name << " = gl_FragCoord;\n";
                    } else if (semantic_to_varying_bit(f.semantic)) {
                        gl << "    _in." << f.name << " = " << swizzle_from_vec4("v_" + f.semantic, f.type) << ";\n";
                    }
                }
                gl << "    vec4 _col = _entry(_in);\n";
            } else {
                gl << "    vec4 _col = _entry();\n";
            }
            if (with_alpha_test) {
                gl << "    if (_col.a < u_alpha_ref) discard;\n";
            }
            if (varying_mask & VARYING_BIT_FOG) {
                gl << "    if (u_fog_enable > 0.5) _col.rgb = mix(u_fog_color.rgb, _col.rgb, clamp(v_FOG.x, 0.0, 1.0));\n";
            }
            gl << "    o_fragColor = _col;\n";
        }
        gl << "}\n";
        return gl.str();
    };

    res.ok = true;
    res.glsl = emit_glsl(false);
    if (stage == ShaderStage::Pixel) {
        res.glsl_alpha_test = emit_glsl(true);
    }
    return res;
}

} // namespace lfs
