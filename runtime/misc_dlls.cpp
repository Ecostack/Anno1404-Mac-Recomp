// Small DLL probes for a runtime with no printer, workstation service or tray.
#include "imports.h"
#include "user32_internal.h"
#include "win32.h"
#include "../platform/os.h"
#include <algorithm>
#include <cstring>
#include <vector>
#include <cstdio>
#include "memory.h"

namespace {
// Return a pointer into the original guest string, as SHLWAPI does.
void path_filename(X86 *c, bool wide) {
    uint32_t p = arg(c, 0), result = p, step = wide ? 2 : 1;
    if (!p) {
        set_eax(c, 0);
        return;
    }
    for (uint32_t i = p; gm_valid(i, step); i += step) {
        uint32_t ch = wide ? rd16(i) : rd8(i);
        if (!ch) {
            set_eax(c, result);
            return;
        }
        if ((ch == '\\' || ch == '/' || ch == ':') && gm_valid(i + step, step)) {
            uint32_t next = wide ? rd16(i + step) : rd8(i + step);
            if (next && next != '\\' && next != '/')
                result = i + step;
        }
        if (i > GUEST_SIZE - 2 * step)
            break;
    }
    set_last_error(87);
    set_eax(c, 0);
}
void path_filename_a(X86 *c) {
    path_filename(c, false);
}
void path_filename_w(X86 *c) {
    path_filename(c, true);
}
// The SHLWAPI path editors work in place on code units, so A and W share
// them; a path is at most MAX_PATH units including its NUL.
const uint32_t MAX_PATH_UNITS = 260;
struct PathText {
    uint32_t base, step;
    std::vector<uint32_t> units; // without the NUL
    bool ok = false;
};
PathText path_read(uint32_t p, bool wide) {
    PathText t{p, wide ? 2u : 1u, {}};
    for (uint32_t n = 0; p && n < 0x8000; ++n) {
        uint32_t at = p + n * t.step;
        if (!gm_valid(at, t.step))
            return t;
        uint32_t ch = wide ? rd16(at) : rd8(at);
        if (!ch) {
            t.ok = true;
            return t;
        }
        t.units.push_back(ch);
    }
    return t;
}
void path_write(const PathText &t, const std::vector<uint32_t> &units) {
    for (size_t i = 0; i <= units.size(); ++i) {
        uint32_t ch = i < units.size() ? units[i] : 0, at = t.base + (uint32_t)i * t.step;
        if (t.step == 2)
            wr16(at, (uint16_t)ch);
        else
            wr8(at, (uint8_t)ch);
    }
}
bool path_sep(uint32_t ch) {
    return ch == '\\' || ch == '/';
}
// Relative unless it starts at a root ("\\x", "\\\\server") or a drive ("C:").
void path_is_relative(X86 *c, bool wide) {
    PathText t = path_read(arg(c, 0), wide);
    bool absolute = t.ok && !t.units.empty() &&
                    (path_sep(t.units[0]) || (t.units.size() >= 2 && t.units[1] == ':'));
    set_eax(c, absolute ? 0 : 1);
}
// The last '.' after the last separator, or the terminating NUL.
void path_find_extension(X86 *c, bool wide) {
    PathText t = path_read(arg(c, 0), wide);
    if (!t.ok) {
        set_eax(c, 0);
        return;
    }
    size_t dot = t.units.size();
    for (size_t i = 0; i < t.units.size(); ++i) {
        if (path_sep(t.units[i]) || t.units[i] == ' ')
            dot = t.units.size();
        else if (t.units[i] == '.')
            dot = i;
    }
    set_eax(c, t.base + (uint32_t)dot * t.step);
}
// Cuts the path at what PathFindExtension finds. Returns nothing.
void path_remove_extension(X86 *c, bool wide) {
    PathText t = path_read(arg(c, 0), wide);
    if (!t.ok)
        return;
    size_t dot = t.units.size();
    for (size_t i = 0; i < t.units.size(); ++i) {
        if (path_sep(t.units[i]) || t.units[i] == ' ')
            dot = t.units.size();
        else if (t.units[i] == '.')
            dot = i;
    }
    path_write(t, std::vector<uint32_t>(t.units.begin(), t.units.begin() + (ptrdiff_t)dot));
}
// Appends a backslash unless the path is empty or ends in one; returns the
// NUL's address, or NULL when the result would not fit MAX_PATH.
void path_add_backslash(X86 *c, bool wide) {
    PathText t = path_read(arg(c, 0), wide);
    if (!t.ok) {
        set_eax(c, 0);
        return;
    }
    std::vector<uint32_t> u = t.units;
    if (!u.empty() && u.back() != '\\') {
        if (u.size() + 2 > MAX_PATH_UNITS) {
            set_eax(c, 0);
            return;
        }
        u.push_back('\\');
        path_write(t, u);
    }
    set_eax(c, t.base + (uint32_t)u.size() * t.step);
}
// Joins with one backslash; a leading backslash on the tail is dropped.
void path_append(X86 *c, bool wide) {
    PathText t = path_read(arg(c, 0), wide), more = path_read(arg(c, 1), wide);
    if (!t.ok || !more.ok) {
        set_eax(c, 0);
        return;
    }
    std::vector<uint32_t> u = t.units;
    size_t skip = 0;
    while (skip < more.units.size() && path_sep(more.units[skip]))
        ++skip;
    if (!u.empty() && !path_sep(u.back()) && skip < more.units.size())
        u.push_back('\\');
    u.insert(u.end(), more.units.begin() + (ptrdiff_t)skip, more.units.end());
    if (u.size() + 1 > MAX_PATH_UNITS) {
        set_eax(c, 0);
        return;
    }
    path_write(t, u);
    set_eax(c, 1);
}
// Drops the last component: "C:\\a\\b" -> "C:\\a", "C:\\a" -> "C:\\",
// "\\a" -> "\\", "a" -> "". TRUE when anything was removed.
void path_remove_file_spec(X86 *c, bool wide) {
    PathText t = path_read(arg(c, 0), wide);
    if (!t.ok) {
        set_eax(c, 0);
        return;
    }
    std::vector<uint32_t> u = t.units;
    size_t root = u.size() >= 2 && u[1] == ':' ? 2 : 0;
    size_t cut = root;
    bool sep_at_root = false;
    for (size_t i = root; i < u.size(); ++i)
        if (path_sep(u[i])) {
            cut = i;
            sep_at_root = i == root;
        }
    if (sep_at_root)
        ++cut; // keep the root's own separator
    if (cut >= u.size()) {
        set_eax(c, 0);
        return;
    }
    u.resize(cut);
    path_write(t, u);
    set_eax(c, 1);
}
void path_is_relative_w(X86 *c) {
    path_is_relative(c, true);
}
void path_find_extension_w(X86 *c) {
    path_find_extension(c, true);
}
void path_add_backslash_a(X86 *c) {
    path_add_backslash(c, false);
}
void path_append_a(X86 *c) {
    path_append(c, false);
}
void path_remove_file_spec_w(X86 *c) {
    path_remove_file_spec(c, true);
}
void path_remove_extension_w(X86 *c) {
    path_remove_extension(c, true);
}

// Nothing is launched from the runtime; SE_ERR_FNF in hInstApp, as the
// ANSI ShellExecute answers.
void shell_execute_ex_a(X86 *c) {
    uint32_t info = arg(c, 0);
    if (info && gm_valid(info, 36)) {
        LOGW("ShellExecuteExA(\"%s\"): nothing is launched from the runtime",
             gm_str(rd32(info + 16), 260).c_str());
        wr32(info + 32, 2);
    }
    set_last_error(2);
    set_eax(c, 0);
}

// The machine is offline: every WinHTTP session fails to open or connect
// with ERROR_WINHTTP_CANNOT_CONNECT, and closing a handle succeeds.
void winhttp_offline(X86 *c) {
    set_last_error(12029);
    set_eax(c, 0);
}
void winhttp_no_callback(X86 *c) {
    set_last_error(12029);
    set_eax(c, 0xffffffffu); // WINHTTP_INVALID_STATUS_CALLBACK
}

// The Direct3D 10 helpers have no device behind them: E_NOTIMPL with the
// interface out-pointer cleared, so a renderer probing for D3D10 falls back.
template <int Out> void d3dx10_unavailable(X86 *c) {
    if (Out >= 0 && arg(c, Out) && gm_valid(arg(c, Out), 4))
        wr32(arg(c, Out), 0);
    set_eax(c, 0x80004001u);
}

// UUIDs retain the Windows mixed-endian 16-byte layout in guest memory.
void uuid_create(X86 *c) {
    uint32_t p = arg(c, 0);
    if (!p || !gm_valid(p, 16)) {
        set_eax(c, 87);
        return;
    }
    uint8_t uuid[16];
    if (os_random_bytes(uuid, sizeof uuid)) {
        set_eax(c, 14);
        return;
    }
    uuid[7] = uint8_t((uuid[7] & 15) | 0x40);
    uuid[8] = uint8_t((uuid[8] & 63) | 0x80);
    memcpy(g_mem + p, uuid, sizeof uuid);
    set_eax(c, 0);
}
void uuid_string(X86 *c, bool wide) {
    uint32_t p = arg(c, 0), out = arg(c, 1);
    if (!out || !gm_valid(out, 4)) {
        set_eax(c, 87);
        return;
    }
    wr32(out, 0);
    if (p && !gm_valid(p, 16)) {
        set_eax(c, 87);
        return;
    }
    char text[37];
    if (!p)
        strcpy(text, "00000000-0000-0000-0000-000000000000");
    else
        snprintf(text, sizeof text, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", rd32(p),
                 rd16(p + 4), rd16(p + 6), rd8(p + 8), rd8(p + 9), rd8(p + 10), rd8(p + 11),
                 rd8(p + 12), rd8(p + 13), rd8(p + 14), rd8(p + 15));
    uint32_t result = heap_alloc(wide ? 74 : 37);
    if (!result) {
        set_eax(c, 14);
        return;
    }
    if (wide)
        gm_put_wstr(result, text, 37);
    else
        gm_put_str(result, text, 37);
    wr32(out, result);
    set_eax(c, 0);
}
void uuid_string_a(X86 *c) {
    uuid_string(c, false);
}
void uuid_string_w(X86 *c) {
    uuid_string(c, true);
}
void rpc_string_free(X86 *c) {
    uint32_t p = arg(c, 0);
    if (!p || !gm_valid(p, 4)) {
        set_eax(c, 87);
        return;
    }
    uint32_t value = rd32(p);
    if (value && !heap_owns(value)) {
        set_eax(c, 87);
        return;
    }
    if (value)
        heap_free(value);
    wr32(p, 0);
    set_eax(c, 0);
}
// This runtime exposes no NetBIOS LAN adapters. Enumeration can accurately
// return an empty list; commands needing an adapter are unavailable.
void netbios(X86 *c) {
    uint32_t ncb = arg(c, 0);
    if (!ncb || !gm_valid(ncb, 64)) {
        set_eax(c, 0x39);
        return;
    } // NRC_INVADDRESS
    uint8_t status = 3;     // NRC_ILLCMD: unsupported command/async service
    if (rd8(ncb) == 0x37) { // synchronous NCBENUM
        uint32_t data = rd32(ncb + 4);
        if (rd16(ncb + 8) < 1 || !data || !gm_valid(data, 1))
            status = 1; // NRC_BUFLEN
        else {
            wr8(data, 0);
            wr16(ncb + 8, 1);
            status = 0;
        }
    }
    wr8(ncb + 1, status);
    wr8(ncb + 49, status);
    set_eax(c, status);
}
void process_query_unavailable(X86 *c) {
    // Native host processes/modules are not exposed as Windows process objects.
    // BOOL/DWORD zero is the documented failure result for these queries.
    set_last_error(120);
    set_eax(c, 0);
}
void zero_out(uint32_t p) {
    if (p && gm_valid(p, 4))
        wr32(p, 0);
}
void yes(X86 *c) {
    set_eax(c, 1);
}
void zero(X86 *c) {
    set_eax(c, 0);
}
void session_service_unavailable(X86 *c) {
    // No Remote Desktop Services endpoint is running in the guest runtime.
    // Expose the exports so callers receive the service error as a BOOL result.
    set_last_error(1702); // RPC_S_INVALID_BINDING
    set_eax(c, 0);
}
void buffered_paint_unavailable(X86 *c) {
    set_eax(c, 0x80004001u); // E_NOTIMPL: use the caller's ordinary GDI path.
}
// Visual styles are on, as on every Windows since Vista, but there is no theme
// data: OpenThemeData finds none, so a program draws its controls the classic
// way, and the per-part queries fail with E_HANDLE as they do for a NULL theme.
// A VCL program binds every export at start and calls through the pointers,
// so each one is here. DrawThemeParentBackground is the one that does work.
void e_handle(X86 *c) {
    set_eax(c, 0x80070006u); // E_HANDLE
}
void theme_app_properties(X86 *c) {
    set_eax(c, 7); // STAP_ALLOW_NONCLIENT | STAP_ALLOW_CONTROLS | STAP_ALLOW_WEBCONTENT
}
// With no theme, the system metric queries answer from the system settings.
void theme_sys_value(X86 *c, const char *user32_export) {
    set_eax(c, guest_call(c, imports_resolve("USER32.dll", user32_export), arg(c, 1)));
}
void theme_sys_color(X86 *c) {
    theme_sys_value(c, "GetSysColor");
}
void theme_sys_color_brush(X86 *c) {
    theme_sys_value(c, "GetSysColorBrush");
}
void theme_sys_size(X86 *c) {
    theme_sys_value(c, "GetSystemMetrics");
}
// With no theme data, themed text is drawn the classic way: the DC's font, the
// colour DTTOPTS names if it names one, and no background, as themed text never
// has one. Windows answers a NULL theme with E_HANDLE, but a VCL program with
// styles on draws its captions through these calls, and would lose them all.
uint32_t theme_text(uint32_t hdc, uint32_t text, uint32_t count, uint32_t flags, uint32_t rect,
                    uint32_t options) {
    auto *dc = gdi::dc_of(hdc);
    if (!dc || !text || !rect)
        return 0x80070057u; // E_INVALIDARG
    const uint32_t option_flags = options && gm_valid(options, 12) ? rd32(options + 4) : 0;
    const uint32_t old_color = dc->text_color;
    const int old_mode = dc->bk_mode;
    if (option_flags & 0x1) // DTT_TEXTCOLOR
        dc->text_color = rd32(options + 8);
    if (option_flags & 0x200) // DTT_CALCRECT
        flags |= 0x400;       // DT_CALCRECT
    dc->bk_mode = 1;          // TRANSPARENT
    gdi::draw_text(hdc, text, count, rect, flags);
    if (auto *after = gdi::dc_of(hdc)) {
        after->text_color = old_color;
        after->bk_mode = old_mode;
    }
    return 0;
}
// DrawThemeText(hTheme, hdc, part, state, text, count, flags, flags2, rect)
void draw_theme_text(X86 *c) {
    set_eax(c, theme_text(arg(c, 1), arg(c, 4), arg(c, 5), arg(c, 6), arg(c, 8), 0));
}
// DrawThemeTextEx(hTheme, hdc, part, state, text, count, flags, rect, options)
void draw_theme_text_ex(X86 *c) {
    set_eax(c, theme_text(arg(c, 1), arg(c, 4), arg(c, 5), arg(c, 6), arg(c, 7), arg(c, 8)));
}
// No paint buffer and no animation: the caller paints its target directly.
void begin_buffered_paint(X86 *c) {
    if (recomp_env("TRACE_GDI")) {
        const uint32_t rc = arg(c, 1);
        LOGW("gdi: BeginBufferedPaint target=%08x rect=%d,%d,%d,%d format=%u", arg(c, 0),
             rc && gm_valid(rc, 16) ? (int)rd32(rc) : -1,
             rc && gm_valid(rc, 16) ? (int)rd32(rc + 4) : -1,
             rc && gm_valid(rc, 16) ? (int)rd32(rc + 8) : -1,
             rc && gm_valid(rc, 16) ? (int)rd32(rc + 12) : -1, arg(c, 2));
    }
    zero_out(arg(c, 4)); // *phdc
    set_eax(c, 0);
}
void begin_buffered_animation(X86 *c) {
    zero_out(arg(c, 6)); // *phdcFrom
    zero_out(arg(c, 7)); // *phdcTo
    set_eax(c, 0);
}
// DrawThemeParentBackground(hwnd, hdc, prc): the parent paints its background
// into the child's DC, the DC's origin moved so the parent's coordinates land
// on the child, through WM_ERASEBKGND and then WM_PRINTCLIENT. A transparent
// control - the VCL's TStaticText - draws its text over what that leaves.
void draw_parent_background(X86 *c) {
    uint32_t hwnd = arg(c, 0), hdc = arg(c, 1), rect = arg(c, 2);
    auto *w = user32::find_window(hwnd);
    auto *dc = gdi::dc_of(hdc);
    if (!w || !dc) {
        set_eax(c, 0x80070006u); // E_HANDLE
        return;
    }
    const uint32_t parent = w->parent;
    if (!parent) {
        set_eax(c, 0);
        return;
    }
    int32_t cx = 0, cy = 0, px = 0, py = 0;
    user32::client_origin(hwnd, &cx, &cy);
    user32::client_origin(parent, &px, &py);
    const gdi::DcState saved = *dc;
    if (rect && gm_valid(rect, 16)) { // prc limits the paint, in the child's coordinates
        gdi::Rect cut = gdi::to_device(hdc, {int32_t(rd32(rect)), int32_t(rd32(rect + 4)),
                                             int32_t(rd32(rect + 8)), int32_t(rd32(rect + 12))});
        std::vector<gdi::Rect> clip;
        for (gdi::Rect r : dc->clipped ? dc->clip : std::vector<gdi::Rect>{cut}) {
            gdi::Rect hit{std::max(r.l, cut.l), std::max(r.t, cut.t), std::min(r.r, cut.r),
                          std::min(r.b, cut.b)};
            if (hit.l < hit.r && hit.t < hit.b)
                clip.push_back(hit);
        }
        dc->clip = std::move(clip);
        dc->clipped = true;
    }
    dc->org_x += cx - px;
    dc->org_y += cy - py;
    host_dispatch_to_wndproc(c, parent, 0x0014 /* WM_ERASEBKGND */, hdc, 0);
    host_dispatch_to_wndproc(c, parent, 0x0318 /* WM_PRINTCLIENT */, hdc, 4 /* PRF_CLIENT */);
    if (auto *after = gdi::dc_of(hdc)) // the window procedures may have changed it
        static_cast<gdi::DcState &>(*after) = saved;
    set_eax(c, 0);
}
void composition_enabled(X86 *c) {
    uint32_t out = arg(c, 0);
    if (!out || !gm_valid(out, 4)) {
        set_eax(c, 0x80070057u); // E_INVALIDARG
        return;
    }
    wr32(out, 0); // No desktop composition or glass frame in the guest model.
    set_eax(c, 0);
}
void enum_printers(X86 *c) {
    zero_out(arg(c, 5));
    zero_out(arg(c, 6));
    set_eax(c, 1);
}
void default_printer(X86 *c) {
    zero_out(arg(c, 1));
    set_last_error(2);
    set_eax(c, 0);
}
void open_printer(X86 *c) {
    zero_out(arg(c, 1));
    set_last_error(1801); // ERROR_INVALID_PRINTER_NAME
    set_eax(c, 0);
}
void document_properties(X86 *c) {
    set_eax(c, 0xffffffffu);
}
// The Win32 prototype has three arguments, not four: server, level, buffer.
void workstation_info(X86 *c) {
    zero_out(arg(c, 2));
    set_eax(c, 50);
}
void crt_memcpy(X86 *c) {
    uint32_t dst = arg(c, 0), src = arg(c, 1), size = arg(c, 2);
    if (gm_valid(dst, size) && gm_valid(src, size) && size)
        memcpy(g_mem + dst, g_mem + src, size);
    set_eax(c, dst);
}
void crt_memset(X86 *c) {
    uint32_t dst = arg(c, 0), size = arg(c, 2);
    if (gm_valid(dst, size) && size)
        memset(g_mem + dst, int(arg(c, 1)), size);
    set_eax(c, dst);
}
// Use the same per-folder guest paths as the ANSI exports; the file overlay
// decides where each settings location resides in the writable profile.
void folder_path(X86 *c) {
    uint32_t csidl = arg(c, 1), out = arg(c, 4);
    switch (csidl & 0xff) {
    case 5:
    case 26:
    case 28:
    case 35:
        break;
    default:
        if (out && gm_valid(out, 2))
            wr16(out, 0);
        set_eax(c, 0x80070057u);
        return;
    }
    if (!out || !gm_valid(out, 520)) {
        set_eax(c, 0x80070057u);
        return;
    }
    gm_put_wstr(out, shell_folder_guest_path(csidl, (csidl & 0x8000) != 0), 260);
    set_eax(c, 0);
}
const ImportShim shims[] = {
    {"PSAPI.dll", "EnumProcesses", 3, process_query_unavailable},
    {"PSAPI.dll", "EnumProcessModules", 4, process_query_unavailable},
    {"PSAPI.dll", "GetModuleBaseNameA", 4, process_query_unavailable},
    {"PSAPI.dll", "GetProcessMemoryInfo", 3, process_query_unavailable},
    {"NETAPI32.dll", "Netbios", 1, netbios},
    {"RPCRT4.dll", "UuidCreate", 1, uuid_create},
    {"RPCRT4.dll", "UuidToStringA", 2, uuid_string_a},
    {"RPCRT4.dll", "UuidToStringW", 2, uuid_string_w},
    {"RPCRT4.dll", "RpcStringFreeA", 1, rpc_string_free},
    {"RPCRT4.dll", "RpcStringFreeW", 1, rpc_string_free},
    {"SHLWAPI.dll", "PathFindFileNameA", 1, path_filename_a},
    {"SHLWAPI.dll", "PathFindFileNameW", 1, path_filename_w},
    {"SHLWAPI.dll", "PathIsRelativeW", 1, path_is_relative_w},
    {"SHLWAPI.dll", "PathFindExtensionW", 1, path_find_extension_w},
    {"SHLWAPI.dll", "PathAddBackslashA", 1, path_add_backslash_a},
    {"SHLWAPI.dll", "PathAppendA", 2, path_append_a},
    {"SHLWAPI.dll", "PathRemoveFileSpecW", 1, path_remove_file_spec_w},
    {"SHLWAPI.dll", "PathRemoveExtensionW", 1, path_remove_extension_w},
    {"SHELL32.dll", "ShellExecuteExA", 1, shell_execute_ex_a},
    {"WINHTTP.dll", "WinHttpOpen", 5, winhttp_offline},
    {"WINHTTP.dll", "WinHttpConnect", 4, winhttp_offline},
    {"WINHTTP.dll", "WinHttpOpenRequest", 7, winhttp_offline},
    {"WINHTTP.dll", "WinHttpAddRequestHeaders", 4, winhttp_offline},
    {"WINHTTP.dll", "WinHttpSendRequest", 7, winhttp_offline},
    {"WINHTTP.dll", "WinHttpWriteData", 4, winhttp_offline},
    {"WINHTTP.dll", "WinHttpReceiveResponse", 2, winhttp_offline},
    {"WINHTTP.dll", "WinHttpQueryHeaders", 6, winhttp_offline},
    {"WINHTTP.dll", "WinHttpQueryDataAvailable", 2, winhttp_offline},
    {"WINHTTP.dll", "WinHttpReadData", 4, winhttp_offline},
    {"WINHTTP.dll", "WinHttpSetOption", 4, winhttp_offline},
    {"WINHTTP.dll", "WinHttpSetTimeouts", 5, winhttp_offline},
    {"WINHTTP.dll", "WinHttpCrackUrl", 4, winhttp_offline},
    {"WINHTTP.dll", "WinHttpGetIEProxyConfigForCurrentUser", 1, winhttp_offline},
    {"WINHTTP.dll", "WinHttpSetStatusCallback", 4, winhttp_no_callback},
    {"WINHTTP.dll", "WinHttpCloseHandle", 1, yes},
    {"d3dx10_40.dll", "D3DX10SaveTextureToMemory", 4, d3dx10_unavailable<2>},
    {"d3dx10_40.dll", "D3DX10GetImageInfoFromMemory", 5, d3dx10_unavailable<-1>},
    {"d3dx10_40.dll", "D3DX10CreateTextureFromMemory", 7, d3dx10_unavailable<5>},
    {"d3dx10_40.dll", "D3DX10CreateFontIndirectW", 3, d3dx10_unavailable<2>},
    {"d3dx10_40.dll", "D3DX10CompileFromMemory", 13, d3dx10_unavailable<10>},
    {"d3dx10_40.dll", "D3DX10CreateEffectFromMemory", 14, d3dx10_unavailable<11>},
    {"d3dx10_40.dll", "D3DX10CreateEffectPoolFromMemory", 13, d3dx10_unavailable<10>},
    {"DWMAPI.dll", "DwmIsCompositionEnabled", 1, composition_enabled},
    {"DWMAPI.dll", "DwmExtendFrameIntoClientArea", 2, buffered_paint_unavailable},
    {"UXTHEME.dll", "IsThemeActive", 0, yes},
    {"UXTHEME.dll", "IsAppThemed", 0, yes},
    {"UXTHEME.dll", "OpenThemeData", 2, zero},
    {"UXTHEME.dll", "GetWindowTheme", 1, zero},
    {"UXTHEME.dll", "CloseThemeData", 1, zero},
    {"UXTHEME.dll", "SetWindowTheme", 3, zero},
    {"UXTHEME.dll", "EnableThemeDialogTexture", 2, zero},
    {"UXTHEME.dll", "IsThemeDialogTextureEnabled", 1, zero},
    {"UXTHEME.dll", "EnableTheming", 1, zero},
    {"UXTHEME.dll", "GetThemeAppProperties", 0, theme_app_properties},
    {"UXTHEME.dll", "SetThemeAppProperties", 1, zero},
    {"UXTHEME.dll", "IsThemePartDefined", 3, zero},
    {"UXTHEME.dll", "IsThemeBackgroundPartiallyTransparent", 3, zero},
    {"UXTHEME.dll", "GetThemeSysBool", 2, zero},
    {"UXTHEME.dll", "GetThemeSysColor", 2, theme_sys_color},
    {"UXTHEME.dll", "GetThemeSysColorBrush", 2, theme_sys_color_brush},
    {"UXTHEME.dll", "GetThemeSysSize", 2, theme_sys_size},
    {"UXTHEME.dll", "GetThemeSysFont", 3, e_handle},
    {"UXTHEME.dll", "GetThemeSysString", 4, e_handle},
    {"UXTHEME.dll", "GetThemeSysInt", 3, e_handle},
    {"UXTHEME.dll", "DrawThemeBackground", 6, e_handle},
    {"UXTHEME.dll", "DrawThemeText", 9, draw_theme_text},
    {"UXTHEME.dll", "DrawThemeTextEx", 9, draw_theme_text_ex},
    {"UXTHEME.dll", "OpenThemeDataForDpi", 3, zero},
    {"UXTHEME.dll", "BeginBufferedPaint", 5, begin_buffered_paint},
    {"UXTHEME.dll", "EndBufferedPaint", 2, buffered_paint_unavailable},
    {"UXTHEME.dll", "BufferedPaintSetAlpha", 3, buffered_paint_unavailable},
    {"UXTHEME.dll", "BeginBufferedAnimation", 8, begin_buffered_animation},
    {"UXTHEME.dll", "EndBufferedAnimation", 2, buffered_paint_unavailable},
    {"UXTHEME.dll", "BufferedPaintRenderAnimation", 2, zero},
    {"UXTHEME.dll", "BufferedPaintStopAllAnimations", 1, zero},
    {"UXTHEME.dll", "GetThemeBackgroundContentRect", 6, e_handle},
    {"UXTHEME.dll", "GetThemeBackgroundExtent", 6, e_handle},
    {"UXTHEME.dll", "GetThemePartSize", 7, e_handle},
    {"UXTHEME.dll", "GetThemeTextExtent", 9, e_handle},
    {"UXTHEME.dll", "GetThemeTextMetrics", 5, e_handle},
    {"UXTHEME.dll", "GetThemeBackgroundRegion", 6, e_handle},
    {"UXTHEME.dll", "HitTestThemeBackground", 10, e_handle},
    {"UXTHEME.dll", "DrawThemeEdge", 8, e_handle},
    {"UXTHEME.dll", "DrawThemeIcon", 7, e_handle},
    {"UXTHEME.dll", "GetThemeColor", 5, e_handle},
    {"UXTHEME.dll", "GetThemeMetric", 6, e_handle},
    {"UXTHEME.dll", "GetThemeString", 6, e_handle},
    {"UXTHEME.dll", "GetThemeBool", 5, e_handle},
    {"UXTHEME.dll", "GetThemeInt", 5, e_handle},
    {"UXTHEME.dll", "GetThemeEnumValue", 5, e_handle},
    {"UXTHEME.dll", "GetThemePosition", 5, e_handle},
    {"UXTHEME.dll", "GetThemeFont", 6, e_handle},
    {"UXTHEME.dll", "GetThemeRect", 5, e_handle},
    {"UXTHEME.dll", "GetThemeMargins", 7, e_handle},
    {"UXTHEME.dll", "GetThemeIntList", 5, e_handle},
    {"UXTHEME.dll", "GetThemePropertyOrigin", 5, e_handle},
    {"UXTHEME.dll", "GetThemeFilename", 6, e_handle},
    {"UXTHEME.dll", "GetCurrentThemeName", 6, e_handle},
    {"UXTHEME.dll", "GetThemeDocumentationProperty", 4, e_handle},
    {"UXTHEME.dll", "DrawThemeParentBackground", 3, draw_parent_background},
    {"UXTHEME.dll", "BufferedPaintInit", 0, buffered_paint_unavailable},
    {"UXTHEME.dll", "BufferedPaintUnInit", 0, zero},
    {"WTSAPI32.dll", "WTSRegisterSessionNotification", 2, session_service_unavailable},
    {"WTSAPI32.dll", "WTSUnRegisterSessionNotification", 1, session_service_unavailable},
    {"WINSPOOL.DRV", "EnumPrintersW", 7, enum_printers},
    {"WINSPOOL.DRV", "GetDefaultPrinterW", 2, default_printer},
    {"WINSPOOL.DRV", "OpenPrinterW", 3, open_printer},
    {"WINSPOOL.DRV", "ClosePrinter", 1, yes},
    {"WINSPOOL.DRV", "DocumentPropertiesW", 6, document_properties},
    {"NETAPI32.dll", "NetWkstaGetInfo", 3, workstation_info},
    {"NETAPI32.dll", "NetApiBufferFree", 1, zero},
    {"msvcrt.dll", "memcpy", ARGC_CDECL, crt_memcpy},
    {"msvcrt.dll", "memset", ARGC_CDECL, crt_memset},
    {"SHFOLDER.dll", "SHGetFolderPathW", 5, folder_path},
    {"SHELL32.dll", "SHGetFolderPathW", 5, folder_path},
    {"SHELL32.dll", "Shell_NotifyIconW", 2, yes},
    {"SHELL32.dll", "SHAppBarMessage", 2, zero},
    {"SHELL32.dll", "ShellExecuteW", 6, zero},
    {"URLMON.dll", "URLDownloadToFileW", 5, nullptr},
};
} // namespace
void misc_dlls_register() {
    imports_register(shims, sizeof shims / sizeof shims[0]);
}
