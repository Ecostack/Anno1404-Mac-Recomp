// Portable source-effect compilation. Guest include callbacks retain their
// original this/data pointers; the compiler reads owned host copies and cannot
// fall through to unrestricted host filesystem include handling.
#include "d3dx9_support.h"
#include "../runtime/guest.h"
#include "../runtime/memory.h"
#include "../platform/os.h"
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <regex>
#include <string>
#include <vector>
#ifdef RECOMP_HAS_HLSL
#include <vkd3d_shader.h>
namespace {
// FX 2 accepts named stateblock_state declarations and applies them from a
// pass with StateBlock = <name>. vkd3d's HLSL parser does not yet accept that
// legacy syntax. Expand the preprocessed assignments in place so their order
// relative to the other pass states remains unchanged.
bool expand_legacy_stateblocks(std::string &source, std::string &error) {
    static const std::regex definition(
        R"(\bstateblock\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*stateblock_state\s*\{([^{}]*)\}\s*;)");
    static const std::regex use(R"(\bStateBlock\s*=\s*<\s*([A-Za-z_][A-Za-z0-9_]*)\s*>\s*;)");
    std::map<std::string, std::string> blocks;
    static const std::regex true_value(R"(\bTRUE\b)", std::regex::icase);
    static const std::regex false_value(R"(\bFALSE\b)", std::regex::icase);
    std::smatch m;
    std::string result, remaining = source;
    while (std::regex_search(remaining, m, definition)) {
        std::string states = std::regex_replace(m[2].str(), true_value, "1");
        states = std::regex_replace(states, false_value, "0");
        if (!blocks.emplace(m[1].str(), std::move(states)).second) {
            error = "Duplicate named state block.";
            return false;
        }
        result += m.prefix().str();
        remaining = m.suffix().str();
    }
    result += remaining;
    remaining = std::move(result);
    result.clear();
    while (std::regex_search(remaining, m, use)) {
        auto found = blocks.find(m[1].str());
        if (found == blocks.end()) {
            error = "Unknown named state block: " + m[1].str();
            return false;
        }
        result += m.prefix().str();
        result += found->second;
        remaining = m.suffix().str();
    }
    result += remaining;
    source = std::move(result);
    return true;
}
struct Included {
    uint32_t guest = 0;
    std::vector<uint8_t> bytes;
};
struct Includes {
    X86 *cpu;
    uint32_t object;
    const void *root;
    uint32_t guest_root;
    std::map<const void *, std::unique_ptr<Included>> files;
};
int open_include(const char *filename, bool local, const char *parent, void *context,
                 vkd3d_shader_code *out) {
    auto &i = *static_cast<Includes *>(context);
    if (!i.object || !gm_valid(i.object, 4) || !gm_valid(rd32(i.object), 8))
        return VKD3D_ERROR_NOT_FOUND;
    uint32_t name = heap_alloc(uint32_t(std::strlen(filename)) + 1, true),
             result = heap_alloc(8, true);
    if (!name || !result) {
        if (name)
            heap_free(name);
        if (result)
            heap_free(result);
        return VKD3D_ERROR_OUT_OF_MEMORY;
    }
    std::memcpy(gm_ptr(name), filename, std::strlen(filename) + 1);
    uint32_t parent_guest = parent == i.root ? i.guest_root : 0;
    auto found = i.files.find(parent);
    if (found != i.files.end())
        parent_guest = found->second->guest;
    uint32_t args[] = {i.object, local ? 0u : 1u, name, parent_guest, result, result + 4};
    X86 callback = *i.cpu;
    uint32_t hr = guest_call(&callback, rd32(rd32(i.object)), args, 6), data = rd32(result),
             size = rd32(result + 4);
    heap_free(name);
    heap_free(result);
    // S_OK with no bytes is an empty file, as D3DX takes it: Anno 1404
    // answers its "../include/noise.fxh" that way.
    if (int32_t(hr) >= 0 && !size) {
        auto file = std::make_unique<Included>();
        file->guest = data;
        out->code = file.get(); // a distinct key for close_include; no bytes are read
        out->size = 0;
        i.files[out->code] = std::move(file);
        return VKD3D_OK;
    }
    if (int32_t(hr) < 0 || !data || size > 32 * 1024 * 1024 || !gm_valid(data, size)) {
        LOGW("d3dx9: the guest include handler %08x refused \"%s\" (%s, hr %08x, %u bytes)",
             rd32(rd32(i.object)), filename, local ? "local" : "system", hr, size);
        return VKD3D_ERROR_NOT_FOUND;
    }
    auto file = std::make_unique<Included>();
    file->guest = data;
    file->bytes.assign(gm_ptr(data), gm_ptr(data) + size);
    static bool dumped = false;
    const char *dump = recomp_env("DUMP_EFFECT_INCLUDE");
    const char *match = recomp_env("DUMP_EFFECT_INCLUDE_MATCH");
    if (!dumped && dump && *dump && (!match || strstr(filename, match))) {
        if (FILE *f = fopen(dump, "wb")) {
            fwrite(file->bytes.data(), 1, file->bytes.size(), f);
            fclose(f);
            dumped = true;
        }
    }
    out->code = file->bytes.data();
    out->size = size;
    i.files[out->code] = std::move(file);
    return VKD3D_OK;
}
void close_include(const vkd3d_shader_code *code, void *context) {
    auto &i = *static_cast<Includes *>(context);
    auto found = i.files.find(code->code);
    if (found == i.files.end())
        return;
    X86 callback = *i.cpu;
    guest_call(&callback, rd32(rd32(i.object) + 4), i.object, found->second->guest);
    i.files.erase(found);
}
} // namespace
#endif
uint32_t d3dx9_compile_effect(X86 *cpu, uint32_t src, uint32_t bytes, uint32_t defines,
                              uint32_t include, uint32_t flags, std::vector<uint8_t> &out,
                              std::string &error) {
#ifdef RECOMP_HAS_HLSL
    if (!src || !bytes || !gm_valid(src, bytes)) {
        error = "Invalid effect source buffer.";
        return 0x8876086c;
    }
    std::vector<std::string> names, values;
    bool terminated = !defines;
    for (unsigned n = 0; defines && n < 256; ++n) {
        uint32_t p = defines + n * 8;
        if (!gm_valid(p, 8)) {
            error = "Invalid effect macro array.";
            return 0x8876086c;
        }
        uint32_t name = rd32(p), value = rd32(p + 4);
        if (!name) {
            terminated = true;
            break;
        }
        if (!gm_valid(name, 1) || (value && !gm_valid(value, 1))) {
            error = "Invalid effect macro string.";
            return 0x8876086c;
        }
        names.push_back(gm_str(name, 4096));
        values.push_back(value ? gm_str(value, 4096) : "");
    }
    if (!terminated) {
        error = "Effect macro array is not terminated.";
        return 0x8876086c;
    }
    std::vector<vkd3d_shader_macro> macros;
    for (size_t n = 0; n < names.size(); ++n)
        macros.push_back({names[n].c_str(), values[n].c_str()});
    std::vector<uint8_t> source(gm_ptr(src), gm_ptr(src) + bytes);
    Includes includes{cpu, include, source.data(), src, {}};
    vkd3d_shader_preprocess_info pre{};
    pre.type = VKD3D_SHADER_STRUCTURE_TYPE_PREPROCESS_INFO;
    pre.macros = macros.data();
    pre.macro_count = unsigned(macros.size());
    pre.pfn_open_include = open_include;
    pre.pfn_close_include = close_include;
    pre.include_context = &includes;
    vkd3d_shader_hlsl_source_info hlsl{};
    hlsl.type = VKD3D_SHADER_STRUCTURE_TYPE_HLSL_SOURCE_INFO;
    hlsl.next = &pre;
    hlsl.profile = "fx_2_0";
    vkd3d_shader_compile_option options[] = {
        {VKD3D_SHADER_COMPILE_OPTION_API_VERSION, VKD3D_SHADER_API_VERSION_2_1},
        {VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_ORDER,
         (flags & 8) ? VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_ROW_MAJOR
                     : VKD3D_SHADER_COMPILE_OPTION_PACK_MATRIX_COLUMN_MAJOR},
        {VKD3D_SHADER_COMPILE_OPTION_STRIP_DEBUG, (flags & 1) ? 0u : 1u}};
    vkd3d_shader_compile_info info{};
    info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
    info.next = &hlsl;
    info.source = {source.data(), source.size()};
    info.source_type = VKD3D_SHADER_SOURCE_HLSL;
    info.target_type = VKD3D_SHADER_TARGET_FX;
    info.options = options;
    info.option_count = unsigned(std::size(options));
    info.log_level = VKD3D_SHADER_LOG_WARNING;
    info.source_name = "memory.fx";
    vkd3d_shader_code preprocessed{};
    char *messages = nullptr;
    int status = vkd3d_shader_preprocess(&info, &preprocessed, &messages);
    if (messages) {
        error = messages;
        vkd3d_shader_free_messages(messages);
        messages = nullptr;
    }
    if (status < 0 || !preprocessed.code) {
        vkd3d_shader_free_shader_code(&preprocessed);
        return status == VKD3D_ERROR_OUT_OF_MEMORY ? 0x8007000e : 0x88760b59;
    }
    std::string expanded(static_cast<const char *>(preprocessed.code), preprocessed.size);
    vkd3d_shader_free_shader_code(&preprocessed);
    if (!expand_legacy_stateblocks(expanded, error))
        return 0x88760b59;
    info.source = {expanded.data(), expanded.size()};
    hlsl.next = nullptr; // macros and guest includes were already expanded
    vkd3d_shader_code code{};
    status = vkd3d_shader_compile(&info, &code, &messages);
    if (messages) {
        error = messages;
        vkd3d_shader_free_messages(messages);
    }
    if (status >= 0 && code.code && code.size) {
        const auto *p = static_cast<const uint8_t *>(code.code);
        out.assign(p, p + code.size);
    } else if (const char *dump = recomp_env("DUMP_EFFECT_EXPANDED"); dump && *dump) {
        // The preprocessed text the diagnostics' line numbers refer to; a
        // name with %d numbers each failure.
        static unsigned failures = 0;
        char name[1024];
        snprintf(name, sizeof name, dump, failures++);
        if (FILE *f = fopen(name, "wb")) {
            fwrite(expanded.data(), 1, expanded.size(), f);
            fclose(f);
        }
    }
    vkd3d_shader_free_shader_code(&code);
    if (status == VKD3D_ERROR_OUT_OF_MEMORY)
        return 0x8007000e;
    if (status == VKD3D_ERROR_NOT_IMPLEMENTED)
        return 0x80004001;
    if (status < 0 || out.empty())
        return 0x88760b59;
    return 0;
#else
    (void)cpu;
    (void)src;
    (void)bytes;
    (void)defines;
    (void)include;
    (void)flags;
    (void)out;
    error = "This build has no native HLSL compiler (RECOMP_HLSL=OFF).";
    return 0x80004001;
#endif
}

bool d3dx9_hlsl_available() {
#ifdef RECOMP_HAS_HLSL
    return true;
#else
    return false;
#endif
}
