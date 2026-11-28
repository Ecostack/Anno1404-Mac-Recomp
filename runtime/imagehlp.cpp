// Read-only PE file mappings. All pointers remain guest offsets and all file
// operations use the existing Win32 path/handle services under the guest baton.
#include "imports.h"
#include "memory.h"
#include "kernel32_internal.h"
#include "win32.h"
#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <initializer_list>
#include <iterator>

namespace {
struct ImageMapping {
    std::string key;
    uint32_t file, mapping, view;
};
std::map<uint32_t, ImageMapping> images;

uint32_t call(X86 *c, const char *name, std::initializer_list<uint32_t> args) {
    return guest_call(c, imports_resolve("KERNEL32.dll", name), args.begin(), int(args.size()));
}
void relink() {
    if (images.empty())
        return;
    for (auto it = images.begin(); it != images.end(); ++it) {
        auto next = std::next(it), previous = it;
        if (next == images.end())
            next = images.begin();
        if (previous == images.begin())
            previous = images.end();
        --previous;
        wr32(it->first + 36, next->first + 36);
        wr32(it->first + 40, previous->first + 36);
    }
}

void image_load(X86 *c) {
    std::string name = gm_str(arg(c, 0)), path = gm_str(arg(c, 1));
    if (name.empty()) {
        set_last_error(87);
        set_eax(c, 0);
        return;
    }
    const size_t slash = name.find_last_of("/\\");
    if (name.find('.', slash == std::string::npos ? 0 : slash + 1) == std::string::npos)
        name += ".dll";
    std::string candidate = name;
    if (win32_host_path(candidate).empty() && !path.empty() &&
        !(name.size() >= 2 && name[1] == ':') && name[0] != '\\' && name[0] != '/')
        candidate = path + "\\" + name;
    std::string key = full_path_named(candidate);
    std::replace(key.begin(), key.end(), '/', '\\');
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char ch) { return char(std::tolower(ch)); });
    for (const auto &entry : images) {
        if (entry.second.key == key) {
            set_eax(c, entry.first);
            return;
        }
    }
    uint32_t filename = heap_alloc(uint32_t(candidate.size()) + 1);
    if (!filename) {
        set_last_error(8);
        set_eax(c, 0);
        return;
    }
    gm_put_str(filename, candidate.c_str(), uint32_t(candidate.size()) + 1);
    uint32_t file = call(c, "CreateFileA", {filename, 0x80000000u, 1, 0, 3, 0, 0});
    heap_free(filename);
    if (file == 0xffffffffu) {
        set_eax(c, 0);
        return;
    }
    uint32_t size = call(c, "GetFileSize", {file, 0}), mapping = 0, view = 0;
    auto fail = [&](uint32_t error) {
        if (view)
            call(c, "UnmapViewOfFile", {view});
        if (mapping)
            call(c, "CloseHandle", {mapping});
        call(c, "CloseHandle", {file});
        set_last_error(error);
        set_eax(c, 0);
    };
    if (size < 64 || size == 0xffffffffu) {
        fail(193 /* ERROR_BAD_EXE_FORMAT */);
        return;
    }
    mapping = call(c, "CreateFileMappingA", {file, 0, 2 /* PAGE_READONLY */, 0, 0, 0});
    if (!mapping) {
        uint32_t error = get_last_error();
        fail(error);
        return;
    }
    view = call(c, "MapViewOfFile", {mapping, 4 /* FILE_MAP_READ */, 0, 0, 0});
    if (!view) {
        uint32_t error = get_last_error();
        fail(error);
        return;
    }
    call(c, "SetFilePointer", {file, 0, 0, 0});
    uint32_t nt = rd32(view + 60);
    if (rd16(view) != 0x5a4d || nt > size - 24 || rd32(view + nt) != 0x4550) {
        fail(193);
        return;
    }
    uint32_t sections = rd16(view + nt + 6), optional = rd16(view + nt + 20);
    uint64_t section_offset = uint64_t(nt) + 24 + optional;
    if (optional < 70 || section_offset > size || uint64_t(sections) * 40 > size - section_offset ||
        (rd16(view + nt + 24) != 0x10b && rd16(view + nt + 24) != 0x20b)) {
        fail(193);
        return;
    }
    uint32_t record = heap_alloc(48 + uint32_t(candidate.size()) + 1, true);
    if (!record) {
        fail(8);
        return;
    }
    gm_put_str(record + 48, candidate.c_str(), uint32_t(candidate.size()) + 1);
    wr32(record, record + 48);
    wr32(record + 4, file);
    wr32(record + 8, view);
    wr32(record + 12, view + nt);
    wr32(record + 16, sections ? view + uint32_t(section_offset) : 0);
    wr32(record + 20, sections);
    wr32(record + 24, sections ? view + uint32_t(section_offset) : 0);
    wr32(record + 28, rd16(view + nt + 22));
    wr8(record + 32, rd16(view + nt + 24 + 68) == 1);
    wr8(record + 34, 1); // fReadOnly
    wr32(record + 44, size);
    images[record] = {key, file, mapping, view};
    relink();
    set_eax(c, record);
}

void image_unload(X86 *c) {
    uint32_t record = arg(c, 0);
    auto it = images.find(record);
    if (it == images.end()) {
        set_last_error(87);
        set_eax(c, 0);
        return;
    }
    ImageMapping image = it->second;
    images.erase(it);
    relink();
    call(c, "UnmapViewOfFile", {image.view});
    call(c, "CloseHandle", {image.mapping});
    call(c, "CloseHandle", {image.file});
    heap_free(record);
    set_eax(c, 1);
}
} // namespace

void imagehlp_register() {
    const ImportShim shims[] = {{"imagehlp.dll", "ImageLoad", 2, image_load},
                                {"imagehlp.dll", "ImageUnload", 1, image_unload}};
    imports_register(shims, 2);
}
void imagehlp_reset() {
    // The enclosing runtime reset owns handle and guest-memory teardown.
    images.clear();
}
