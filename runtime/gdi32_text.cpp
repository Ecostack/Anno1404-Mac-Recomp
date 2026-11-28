// Text for guest canvases: a TrueType face the program registered when its font
// names one, the bundled stand-in when it names a Windows interface face, else
// fixed 8x16 bitmap cells. No host font services or guest
// pointers escape this file; callbacks receive temporary guest-heap records.
#include "gdi32_internal.h"
#include <cstdlib>
#include "../platform/os.h"
#include "gdi32_font8x16.h"
#include "gdi32_truetype.h"
#include "kernel32_internal.h"
#include "memory.h"
#include "win32.h"
#include <algorithm>
#include <cstring>
#include <climits>
#include <cmath>
#include <cstdio>
using namespace gdi;
namespace {
uint32_t font_word(const Object &font, int offset) {
    uint32_t v;
    memcpy(&v, font.logfont.data() + offset, 4);
    return v;
}
int32_t font_scale(uint32_t dc) {
    auto *d = dc_of(dc);
    auto it = objects().find(d ? d->font : 0);
    int64_t height = it == objects().end() ? 16 : int32_t(font_word(it->second, 0));
    return int32_t(std::max<int64_t>(1, std::abs(height) / 16));
}
void create_font(X86 *c) {
    uint32_t p = arg(c, 0);
    if (!p || !gm_valid(p, 92)) {
        set_eax(c, 0);
        return;
    }
    Object font;
    font.kind = Object::Font;
    memcpy(font.logfont.data(), g_mem + p, 92);
    set_eax(c, make_object(font));
}
// TEXTMETRICW is 60 bytes on x86: eleven DWORDs, four UTF-16
// characters, five BYTE fields and three bytes of trailing padding.
void metrics(uint32_t out, int32_t scale, uint32_t weight) {
    memset(g_mem + out, 0, 60);
    wr32(out, 16u * scale);
    wr32(out + 4, 13u * scale);
    wr32(out + 8, 3u * scale);
    wr32(out + 20, 8u * scale);
    wr32(out + 24, 8u * scale);
    wr32(out + 28, weight);
    wr32(out + 36, 96);
    wr32(out + 40, 96);
    wr16(out + 44, 32);
    wr16(out + 46, 127);
    wr16(out + 48, '?');
    wr16(out + 50, ' ');
    wr8(out + 55, 0x30);
    wr8(out + 56, 0);
}
// All wide text entry points share these bitmap glyphs and DC colour/clip rules.
void glyph(uint32_t hdc, int64_t x, int64_t y, uint32_t ch, bool underline = false) {
    auto *dc = dc_of(hdc);
    if (ch < 32 || ch > 127)
        ch = '?';
    int64_t scale = font_scale(hdc), width = 8 * scale, height = 16 * scale;
    Rect clip = clip_box(hdc);
    uint32_t fg = argb(dc->text_color), bg = argb(dc->bk_color);
    for (int64_t yy = std::max<int64_t>(y, clip.t); yy < std::min<int64_t>(y + height, clip.b);
         ++yy)
        for (int64_t xx = std::max<int64_t>(x, clip.l); xx < std::min<int64_t>(x + width, clip.r);
             ++xx) {
            uint8_t row = recomp_font::font8x16[ch - 32][size_t((yy - y) / scale)];
            if ((row & (0x80 >> ((xx - x) / scale))) || (underline && yy - y >= 14 * scale))
                write_pixel(hdc, xx, yy, fg);
            else if (dc->bk_mode == 2)
                write_pixel(hdc, xx, yy, bg);
        }
}
// How one DC's text is measured and drawn: from the registered TrueType face
// its font names, or from the bitmap cells.
struct Pen {
    const TrueTypeFace *face = nullptr;
    double scale = 0;
    int64_t cells = 1;
    TrueTypeMetrics metrics;
    int64_t advance(uint32_t ch) const {
        return face ? truetype_advance(face, scale, ch) : 8 * cells;
    }
    int64_t height() const {
        return face ? metrics.height : 16 * cells;
    }
    void draw(uint32_t hdc, int64_t x, int64_t y, uint32_t ch, bool underline) const {
        if (!face) {
            glyph(hdc, x, y, ch, underline);
            return;
        }
        auto *dc = dc_of(hdc);
        if (!dc)
            return;
        const uint32_t fg = argb(dc->text_color) & 0xffffffu;
        const int64_t width = advance(ch);
        if (dc->bk_mode == 2)
            fill(hdc, {int32_t(x), int32_t(y), int32_t(x + width), int32_t(y + metrics.height)},
                 argb(dc->bk_color));
        const TrueTypeGlyph &g = truetype_glyph(face, scale, ch);
        const int64_t baseline = y + metrics.ascent;
        // Only the character cell's rows. Windows hints a descender to end
        // inside tmDescent; unhinted coverage spills a row past it, and a
        // program that packs glyphs tmHeight apart (Anno 1404's font atlas)
        // then shows that row above the glyph below.
        for (int32_t j = 0; j < g.h; ++j) {
            const int64_t row = baseline + g.y + j;
            if (row < y || row >= y + metrics.height)
                continue;
            for (int32_t i = 0; i < g.w; ++i)
                if (uint8_t cover = g.coverage[size_t(j) * size_t(g.w) + size_t(i)])
                    write_pixel(hdc, x + g.x + i, row, (uint32_t(cover) << 24) | fg, true);
        }
        if (underline)
            for (int64_t yy = baseline + 1;
                 yy <= baseline + std::max<int64_t>(1, metrics.height / 16); ++yy)
                for (int64_t xx = x; xx < x + width; ++xx)
                    write_pixel(hdc, xx, yy, 0xff000000u | fg);
    }
};
Pen pen_of(uint32_t hdc) {
    Pen pen;
    pen.cells = font_scale(hdc);
    auto *dc = dc_of(hdc);
    auto it = objects().find(dc ? dc->font : 0);
    if (it == objects().end() || it->second.kind != Object::Font)
        return pen;
    std::string family;
    for (size_t i = 0; i < 32; ++i) {
        uint16_t unit =
            uint16_t(it->second.logfont[28 + 2 * i] | (it->second.logfont[29 + 2 * i] << 8));
        if (!unit)
            break;
        family.push_back(unit < 128 ? char(unit) : '?');
    }
    if (family.empty())
        return pen;
    pen.face = truetype_find(family);
    if (!pen.face) {
        pen.face = truetype_host_face(family, int32_t(font_word(it->second, 16)),
                                      it->second.logfont[20] != 0);
        if (pen.face)
            log_once(("gdi-host-font:" + family).c_str(),
                     "gdi: \"%s\" is a Windows font the program did not register; drawing it "
                     "with the host's copy",
                     family.c_str());
    }
    if (!pen.face) {
        // A face every Windows has and the program never supplied: what it
        // gets with no font of its own set, from the VCL's default font.
        const int32_t weight = int32_t(font_word(it->second, 16));
        pen.face = truetype_windows_substitute(family, weight);
        if (pen.face)
            log_once(("gdi-font:" + family).c_str(),
                     "gdi: \"%s\" is a Windows font the program did not register; drawing it "
                     "with the bundled Open Sans",
                     family.c_str());
    }
    if (!pen.face) {
        log_once(("gdi-font-cells:" + family).c_str(),
                 "gdi: no TrueType face for \"%s\"; drawing it with the 8x16 cells",
                 family.c_str());
        return pen;
    }
    pen.scale = truetype_scale(pen.face, int32_t(font_word(it->second, 0)));
    pen.metrics = truetype_metrics(pen.face, pen.scale);
    return pen;
}
// Width arrays come from the same selected face and scale used to paint text.
uint32_t ansi_codepoint(uint32_t ch) {
    static const uint16_t high[] = {0x20ac, 0x81,   0x201a, 0x192,  0x201e, 0x2026, 0x2020, 0x2021,
                                    0x2c6,  0x2030, 0x160,  0x2039, 0x152,  0x8d,   0x17d,  0x8f,
                                    0x90,   0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
                                    0x2dc,  0x2122, 0x161,  0x203a, 0x153,  0x9d,   0x17e,  0x178};
    return ch >= 128 && ch < 160 ? high[ch - 128] : ch;
}
void widths(X86 *c, bool abc, bool wide) {
    uint32_t dc = arg(c, 0), first = arg(c, 1), last = arg(c, 2), out = arg(c, 3),
             stride = abc ? 12 : 4;
    if (!dc_of(dc) || first > last || last > 0xffff || (!wide && last > 255) || !out ||
        !gm_valid(out, (last - first + 1) * stride)) {
        set_eax(c, 0);
        return;
    }
    Pen pen = pen_of(dc);
    if (abc && !pen.face) {
        set_eax(c, 0);
        return;
    }
    for (uint32_t ch = first; ch <= last; ++ch) {
        uint32_t codepoint = wide ? ch : ansi_codepoint(ch);
        int64_t advance = pen.advance(codepoint);
        uint32_t p = out + (ch - first) * stride;
        if (abc) {
            const auto &g = truetype_glyph(pen.face, pen.scale, codepoint);
            wr32(p, uint32_t(g.x));
            wr32(p + 4, uint32_t(g.w));
            wr32(p + 8, uint32_t(advance - g.x - g.w));
        } else
            wr32(p, uint32_t(advance));
    }
    set_eax(c, 1);
}
void abc_widths_w(X86 *c) {
    widths(c, true, true);
}
void char_widths_a(X86 *c) {
    widths(c, false, false);
}
void char_widths_w(X86 *c) {
    widths(c, false, true);
}
// GetGlyphOutlineW(hdc, ch, format, GLYPHMETRICS*, size, buffer, MAT2*) for
// the selected TrueType face: GGO_METRICS and GGO_NATIVE. A program that
// builds its own text from the contours (Anno 1404 tessellates them) gets
// the font's unhinted outline in device pixels, y up from the glyph origin,
// through the MAT2. The bitmap formats stay unavailable.
void glyph_outline(X86 *c) {
    const uint32_t GDI_ERROR = 0xffffffffu, GGO_METRICS = 0, GGO_NATIVE = 2, GGO_GLYPH_INDEX = 0x80,
                   GGO_UNHINTED = 0x100;
    uint32_t format = arg(c, 2), metrics_out = arg(c, 3), size = arg(c, 4), out = arg(c, 5),
             mat = arg(c, 6);
    const uint32_t kind = format & ~(GGO_GLYPH_INDEX | GGO_UNHINTED);
    Pen pen = pen_of(arg(c, 0));
    if (!pen.face || (kind != GGO_METRICS && kind != GGO_NATIVE) || !metrics_out ||
        !gm_valid(metrics_out, 20) || !mat || !gm_valid(mat, 16)) {
        if (kind != GGO_METRICS && kind != GGO_NATIVE)
            log_once("gdi-glyph-format", "gdi: GetGlyphOutline format %u is unavailable", kind);
        set_last_error(87);
        set_eax(c, GDI_ERROR);
        return;
    }
    // MAT2 holds 16.16 FIXED values: eM11, eM12, eM21, eM22.
    double m[4];
    for (int i = 0; i < 4; ++i)
        m[i] = int32_t(rd32(mat + 4 * i)) / 65536.0;
    const double s = pen.scale;
    auto device = [&](double x, double y, double &dx, double &dy) {
        dx = (m[0] * x + m[2] * y) * s;
        dy = (m[1] * x + m[3] * y) * s;
    };
    const TrueTypeOutline o =
        truetype_outline(pen.face, arg(c, 1), (format & GGO_GLYPH_INDEX) != 0);

    // GLYPHMETRICS: the black box and its upper-left corner, y up, and the
    // advance, all through the matrix. An empty glyph (a space) is 1x1.
    double bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    bool first = true;
    for (int corner = 0; corner < 4 && o.x1 > o.x0; ++corner) {
        double x, y;
        device(corner & 1 ? o.x1 : o.x0, corner & 2 ? o.y1 : o.y0, x, y);
        bx0 = first ? x : std::min(bx0, x);
        bx1 = first ? x : std::max(bx1, x);
        by0 = first ? y : std::min(by0, y);
        by1 = first ? y : std::max(by1, y);
        first = false;
    }
    // Whole pixels around the box; the slack keeps an edge that scaling
    // puts a rounding error past a pixel boundary from growing it by one.
    const double slack = 1e-4;
    const int32_t left = int32_t(std::floor(bx0 + slack)), top = int32_t(std::ceil(by1 - slack));
    const uint32_t width = first ? 1 : uint32_t(std::max(1.0, std::ceil(bx1 - slack) - left));
    const uint32_t height = first ? 1 : uint32_t(std::max(1.0, top - std::floor(by0 + slack)));
    double ax, ay;
    device(o.advance, 0, ax, ay);
    wr32(metrics_out, width);
    wr32(metrics_out + 4, height);
    wr32(metrics_out + 8, uint32_t(left));
    wr32(metrics_out + 12, uint32_t(top));
    wr16(metrics_out + 16, uint16_t(int16_t(std::lround(ax))));
    wr16(metrics_out + 18, uint16_t(int16_t(std::lround(ay))));
    if (kind == GGO_METRICS) {
        set_eax(c, 0);
        return;
    }

    // TTPOLYGONHEADER {cb, TT_POLYGON_TYPE, start} per contour, then
    // TTPOLYCURVE {type, count, points} records: runs of lines, and each
    // curve as its control point(s) and end point. Points are 16.16 FIXED.
    std::vector<uint32_t> words;
    auto fixed = [](double v) { return uint32_t(int32_t(std::lround(v * 65536.0))); };
    auto point = [&](int32_t x, int32_t y) {
        double dx, dy;
        device(x, y, dx, dy);
        words.push_back(fixed(dx));
        words.push_back(fixed(dy));
    };
    size_t header = 0, curve = 0;
    uint32_t curve_kind = 0;
    auto close_contour = [&]() {
        curve_kind = 0;
        words[header] = uint32_t((words.size() - header) * 4); // the header's cb
    };
    bool open = false;
    for (const auto &v : o.vertices) {
        if (v.kind == TrueTypeOutline::Move) {
            if (open)
                close_contour();
            header = words.size();
            words.push_back(0);
            words.push_back(24); // TT_POLYGON_TYPE
            point(v.x, v.y);
            open = true;
            continue;
        }
        if (!open)
            continue;
        const uint32_t type = v.kind == TrueTypeOutline::Line        ? 1  // TT_PRIM_LINE
                              : v.kind == TrueTypeOutline::Quadratic ? 2  // TT_PRIM_QSPLINE
                                                                     : 3; // TT_PRIM_CSPLINE
        if (type != 1 || curve_kind != 1) {
            curve = words.size();
            words.push_back(type); // wType, cpfx in the high word
            curve_kind = type;
        }
        if (type == 2)
            point(v.cx, v.cy);
        else if (type == 3) {
            point(v.cx, v.cy);
            point(v.cx1, v.cy1);
        }
        point(v.x, v.y);
        const uint32_t count = uint32_t((words.size() - curve - 1) / 2);
        words[curve] = type | (count << 16);
    }
    if (open)
        close_contour();
    const uint32_t bytes = uint32_t(words.size() * 4);
    if (!size || !out) {
        set_eax(c, bytes);
        return;
    }
    if (size < bytes || !gm_valid(out, bytes)) {
        set_last_error(122);
        set_eax(c, GDI_ERROR);
        return;
    }
    for (size_t i = 0; i < words.size(); ++i)
        wr32(out + uint32_t(i * 4), words[i]);
    set_eax(c, bytes);
}
void get_metrics(X86 *c) {
    auto *dc = dc_of(arg(c, 0));
    uint32_t out = arg(c, 1);
    if (!dc || !out || !gm_valid(out, 60)) {
        set_eax(c, 0);
        return;
    }
    auto font = objects().find(dc->font);
    uint32_t weight = font == objects().end() ? 400 : font_word(font->second, 16);
    if (!weight)
        weight = 400;
    metrics(out, font_scale(arg(c, 0)), weight);
    const Pen pen = pen_of(arg(c, 0));
    if (pen.face) {
        wr32(out, uint32_t(pen.metrics.height));
        wr32(out + 4, uint32_t(pen.metrics.ascent));
        wr32(out + 8, uint32_t(pen.metrics.descent));
        wr32(out + 12, uint32_t(pen.metrics.internal));
        wr32(out + 20, uint32_t(pen.metrics.average));
        wr32(out + 24, uint32_t(pen.metrics.maximum));
    }
    set_eax(c, 1);
}
void extent(X86 *c) {
    uint32_t dc = arg(c, 0), text = arg(c, 1), n = arg(c, 2), out = arg(c, 3);
    if (!dc_of(dc) || !out || !gm_valid(out, 8) || n > GUEST_SIZE / 2 ||
        (n && (!text || !gm_valid(text, n * 2)))) {
        set_eax(c, 0);
        return;
    }
    const Pen pen = pen_of(dc);
    uint64_t width = 0;
    for (uint32_t i = 0; i < n; ++i)
        width += uint64_t(pen.advance(rd16(text + 2 * i)));
    if (width > INT_MAX) {
        set_eax(c, 0);
        return;
    }
    wr32(out, uint32_t(width));
    wr32(out + 4, uint32_t(pen.height()));
    set_eax(c, 1);
}
void text_out(X86 *c) {
    uint32_t hdc = arg(c, 0), flags = arg(c, 3), rp = arg(c, 4), text = arg(c, 5), n = arg(c, 6),
             dx = arg(c, 7);
    auto *dc = dc_of(hdc);
    int w, h;
    if (!dc || !dc_size(hdc, &w, &h) || n > GUEST_SIZE / 4 ||
        (n && (!text || !gm_valid(text, n * 2))) || (dx && !gm_valid(dx, n * 4)) ||
        ((flags & 6) && (!rp || !gm_valid(rp, 16)))) {
        set_eax(c, 0);
        return;
    }
    bool old_clipped = dc->clipped;
    std::vector<Rect> old_clip = dc->clip;
    Rect rect{};
    if (flags & 6)
        rect = {int32_t(rd32(rp)), int32_t(rd32(rp + 4)), int32_t(rd32(rp + 8)),
                int32_t(rd32(rp + 12))};
    if (flags & 4) {
        Rect cut = to_device(hdc, rect);
        std::vector<Rect> source = dc->clipped ? dc->clip : std::vector<Rect>{{0, 0, w, h}};
        dc->clip.clear();
        dc->clipped = true;
        for (Rect r : source) {
            Rect hit{std::max(r.l, cut.l), std::max(r.t, cut.t), std::min(r.r, cut.r),
                     std::min(r.b, cut.b)};
            if (hit.l < hit.r && hit.t < hit.b)
                dc->clip.push_back(hit);
        }
    }
    uint32_t bg = argb(dc->bk_color);
    if (flags & 2)
        fill(hdc, rect, bg);
    const Pen pen = pen_of(hdc);
    int64_t x = int32_t(arg(c, 1)), y = int32_t(arg(c, 2));
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t unit = rd16(text + 2 * i);
        pen.draw(hdc, x, y, unit, false);
        x += dx ? int32_t(rd32(dx + 4 * i)) : pen.advance(unit);
    }
    dc->clip = std::move(old_clip);
    dc->clipped = old_clipped;
    set_eax(c, 1);
}
// The fonts are kept, so a DC whose font names one of them draws with it. Data
// the rasterizer cannot read still gets a handle, as it always has here.
void memory_font(X86 *c) {
    uint32_t data = arg(c, 0), size = arg(c, 1), count = arg(c, 3);
    if (count && !gm_valid(count, 4)) {
        set_eax(c, 0);
        return;
    }
    uint32_t fonts =
        data && size && gm_valid(data, size) ? truetype_add_memory(g_mem + data, size) : 0;
    Object font;
    font.kind = Object::Font;
    uint32_t handle = make_object(font);
    if (count)
        wr32(count, std::max<uint32_t>(fonts, 1));
    set_eax(c, handle);
}
void enumerate(X86 *c) {
    uint32_t cb = arg(c, 2), param = arg(c, 3);
    if (!dc_of(arg(c, 0)) || !cb) {
        set_eax(c, 0);
        return;
    }
    uint32_t data = heap_alloc(92 + 60, true);
    if (!data) {
        set_eax(c, 0);
        return;
    }
    wr32(data, 16);
    wr32(data + 4, 8);
    wr32(data + 16, 400);
    wr8(data + 27, 0x30);
    gm_put_wstr(data + 28, "recomp", 32);
    metrics(data + 92, 1, 400);
    uint32_t result = guest_call(c, cb, data, data + 92, 1, param);
    heap_free(data);
    set_eax(c, result);
}
void unsupported(X86 *c) {
    set_eax(c, 0);
}
} // namespace
namespace gdi {
// TEXTMETRICA is 56 bytes: the same eleven DWORDs, then four one-byte
// characters and the five BYTE fields. A program that sizes a glyph atlas from
// it (Anno 1404) must get the face's own height, not the bitmap cells'.
bool text_metrics_a(uint32_t hdc, uint32_t out) {
    const Pen pen = pen_of(hdc);
    auto *dc = dc_of(hdc);
    if (!pen.face || !dc)
        return false;
    auto font = objects().find(dc->font);
    uint32_t weight = font == objects().end() ? 400 : font_word(font->second, 16);
    if (!weight)
        weight = 400;
    memset(g_mem + out, 0, 56);
    wr32(out, uint32_t(pen.metrics.height));
    wr32(out + 4, uint32_t(pen.metrics.ascent));
    wr32(out + 8, uint32_t(pen.metrics.descent));
    wr32(out + 12, uint32_t(pen.metrics.internal));
    wr32(out + 20, uint32_t(pen.metrics.average));
    wr32(out + 24, uint32_t(pen.metrics.maximum));
    wr32(out + 28, weight);
    wr32(out + 36, 96);
    wr32(out + 40, 96);
    wr8(out + 44, 0x20); // tmFirstChar
    wr8(out + 45, 0xff); // tmLastChar
    wr8(out + 46, '?');  // tmDefaultChar
    wr8(out + 47, ' ');  // tmBreakChar
    if (font != objects().end()) {
        wr8(out + 48, font->second.logfont[20]); // tmItalic
        wr8(out + 49, font->second.logfont[21]); // tmUnderlined
        wr8(out + 50, font->second.logfont[22]); // tmStruckOut
    }
    wr8(out + 51, 0x06); // TMPF_VECTOR | TMPF_TRUETYPE, variable pitch
    return true;
}
// DrawText's basic VCL layout uses the same fixed font as ExtTextOutW.
// Measurement must use that font too; CALCRECT never mutates canvas pixels.
uint32_t draw_text(uint32_t hdc, uint32_t text, uint32_t count, uint32_t rp, uint32_t flags) {
    auto *dc = dc_of(hdc);
    if (recomp_env("TRACE_GDI")) {
        int dw = -1, dh = -1;
        dc_size(hdc, &dw, &dh);
        LOGW("gdi: DrawText hdc=%08x(%dx%d)%s flags=%08x \"%s\"", hdc, dw, dh,
             dc ? "" : " NO SUCH DC", flags, gm_wstr(text, 64).c_str());
    }
    if (!dc || !rp || !gm_valid(rp, 16) || !text)
        return 0;
    if (count == UINT32_MAX) {
        count = 0;
        while (uint64_t(text) + 2ull * count + 2 <= GUEST_SIZE && gm_valid(text + count * 2, 2) &&
               rd16(text + count * 2))
            ++count;
    }
    if (!count || count > GUEST_SIZE / 2 || !gm_valid(text, count * 2))
        return 0;
    Rect rect{int32_t(rd32(rp)), int32_t(rd32(rp + 4)), int32_t(rd32(rp + 8)),
              int32_t(rd32(rp + 12))};
    const Pen pen = pen_of(hdc);
    const int64_t ch = pen.height();
    struct Cell {
        uint16_t ch;
        bool underline;
    };
    std::vector<std::vector<Cell>> lines(1);
    auto width_of = [&](const std::vector<Cell> &line) {
        int64_t width = 0;
        for (Cell cell : line)
            width += pen.advance(cell.ch);
        return width;
    };
    bool prefix = false;
    for (uint32_t i = 0; i < count; ++i) {
        uint16_t unit = rd16(text + 2 * i);
        if (!(flags & 0x800) && unit == '&') { // DT_NOPREFIX
            if (i + 1 < count && rd16(text + 2 * (i + 1)) == '&')
                ++i;
            else {
                prefix = true;
                continue;
            }
        }
        if (unit == '\r' || unit == '\n') {
            if (unit == '\r' && i + 1 < count && rd16(text + 2 * (i + 1)) == '\n')
                ++i;
            if (!(flags & 0x20)) {
                lines.emplace_back();
                prefix = false;
                continue;
            }
            unit = ' ';
        }
        if (unit == '\t' && (flags & 0x40)) {
            size_t spaces = 8 - lines.back().size() % 8;
            lines.back().insert(lines.back().end(), spaces, Cell{' ', false});
        } else
            lines.back().push_back({unit, prefix && !(flags & 0x100000)});
        prefix = false;
    }
    if ((flags & 0x10) && !(flags & 0x20) && rect.r > rect.l) { // DT_WORDBREAK
        const int64_t limit = int64_t(rect.r) - rect.l;
        for (size_t i = 0; i < lines.size(); ++i) {
            auto &line = lines[i];
            size_t cols = 0; // how many characters fit the width
            for (int64_t used = 0; cols < line.size(); ++cols) {
                used += pen.advance(line[cols].ch);
                if (used > limit)
                    break;
            }
            if (!cols || cols >= line.size())
                continue;
            size_t split = std::min(cols, line.size() - 1);
            while (split && line[split].ch != ' ')
                --split;
            if (!split) { // A long word is never split in the middle.
                split = cols;
                while (split < line.size() && line[split].ch != ' ')
                    ++split;
            }
            if (split < line.size()) {
                std::vector<Cell> tail(line.begin() + split + 1, line.end());
                line.resize(split);
                lines.insert(lines.begin() + i + 1, std::move(tail));
            }
        }
    }
    int64_t height = ch * lines.size(), maxwidth = 0;
    for (const auto &line : lines)
        maxwidth = std::max(maxwidth, width_of(line));
    if (height > INT_MAX || maxwidth > INT_MAX)
        return 0;
    if (flags & 0x400) {
        wr32(rp + 8, uint32_t(int64_t(rect.l) + maxwidth));
        wr32(rp + 12, uint32_t(int64_t(rect.t) + height));
        return uint32_t(height);
    }
    int w, h;
    if (!dc_size(hdc, &w, &h))
        return 0;
    bool old_clipped = dc->clipped;
    std::vector<Rect> old_clip = dc->clip;
    if (!(flags & 0x100)) { // DT_NOCLIP
        Rect cut = to_device(hdc, rect);
        std::vector<Rect> source = dc->clipped ? dc->clip : std::vector<Rect>{{0, 0, w, h}};
        dc->clip.clear();
        dc->clipped = true;
        for (Rect r : source) {
            Rect hit{std::max(r.l, cut.l), std::max(r.t, cut.t), std::min(r.r, cut.r),
                     std::min(r.b, cut.b)};
            if (hit.l < hit.r && hit.t < hit.b)
                dc->clip.push_back(hit);
        }
    }
    int64_t y = rect.t;
    if (flags & 0x20) {
        if (flags & 4)
            y += (int64_t(rect.b) - rect.t - height) / 2;
        else if (flags & 8)
            y = int64_t(rect.b) - height;
    }
    for (const auto &line : lines) {
        int64_t x = rect.l, width = width_of(line);
        if (flags & 1)
            x += (int64_t(rect.r) - rect.l - width) / 2;
        else if (flags & 2)
            x = int64_t(rect.r) - width;
        for (Cell cell : line) {
            pen.draw(hdc, x, y, cell.ch, cell.underline);
            x += pen.advance(cell.ch);
        }
        y += ch;
    }
    dc->clip = std::move(old_clip);
    dc->clipped = old_clipped;
    return uint32_t(y - rect.t);
}
// Fonts from game files use the same owned TrueType storage as memory fonts.
static void file_font(X86 *c, bool wide) {
    if (arg(c, 2) || (arg(c, 1) & ~0x30u)) {
        set_last_error(87);
        set_eax(c, 0);
        return;
    }
    const std::string guest = wide ? gm_wstr(arg(c, 0)) : gm_str(arg(c, 0));
    // Resolved as CreateFileA resolves it: a relative path from the current
    // directory, with overlays, drive mapping and case folding.
    std::string path = win32_host_path_op(full_path_named(guest), WIN32_FILE_READ);
    FILE *f = path.empty() ? nullptr : fopen(path.c_str(), "rb");
    if (!f) {
        // A face the program names but cannot find draws with a substitute
        // or the 8x16 cells; say which file it was.
        log_once(("gdi-font-file:" + guest).c_str(),
                 "gdi: AddFontResourceEx(\"%s\"): no file at %s", guest.c_str(),
                 path.empty() ? "(unmapped)" : path.c_str());
        set_eax(c, 0);
        return;
    }
    bool sized = fseek(f, 0, SEEK_END) == 0;
    long size = sized ? ftell(f) : -1;
    if (size < 12 || size > (64 << 20) || fseek(f, 0, SEEK_SET)) {
        fclose(f);
        set_eax(c, 0);
        return;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    bool read = fread(bytes.data(), 1, bytes.size(), f) == bytes.size();
    fclose(f);
    set_eax(c, read ? truetype_add_memory(bytes.data(), bytes.size()) : 0);
}
static void file_font_a(X86 *c) {
    file_font(c, false);
}
static void file_font_w(X86 *c) {
    file_font(c, true);
}
void register_text() {
#define G(n, a, f)                                                                                 \
    {                                                                                              \
        "GDI32.dll", n, a, f                                                                       \
    }
    static const ImportShim shims[] = {G("CreateFontIndirectW", 1, create_font),
                                       G("ExtTextOutW", 8, text_out),
                                       G("GetTextExtentPoint32W", 4, extent),
                                       G("GetTextExtentPointW", 4, extent),
                                       G("GetTextMetricsW", 2, get_metrics),
                                       G("GetCharABCWidthsW", 4, abc_widths_w),
                                       G("GetCharWidth32A", 4, char_widths_a),
                                       G("GetCharWidth32W", 4, char_widths_w),
                                       G("GetGlyphOutlineW", 7, glyph_outline),
                                       G("AddFontMemResourceEx", 4, memory_font),
                                       G("AddFontResourceExA", 3, file_font_a),
                                       G("AddFontResourceExW", 3, file_font_w),
                                       G("RemoveFontResourceExA", 3, unsupported),
                                       G("RemoveFontResourceExW", 3, unsupported),
                                       G("EnumFontsW", 4, enumerate),
                                       G("EnumFontFamiliesExW", 5, enumerate),
                                       G("CreateEnhMetaFileW", 4, unsupported),
                                       G("CreateEnhMetaFileA", 4, unsupported),
                                       G("CloseEnhMetaFile", 1, unsupported),
                                       G("DeleteEnhMetaFile", 1, unsupported),
                                       G("GetEnhMetaFileW", 1, unsupported),
                                       G("GetEnhMetaFileA", 1, unsupported),
                                       G("GetEnhMetaFileBits", 3, unsupported),
                                       G("GetEnhMetaFileHeader", 3, unsupported),
                                       G("GetEnhMetaFileDescriptionW", 3, unsupported),
                                       G("GetEnhMetaFileDescriptionA", 3, unsupported),
                                       G("GetEnhMetaFilePaletteEntries", 3, unsupported),
                                       G("GetEnhMetaFilePixelFormat", 3, unsupported),
                                       G("SetEnhMetaFileBits", 2, unsupported),
                                       G("SetWinMetaFileBits", 4, unsupported),
                                       G("GetWinMetaFileBits", 5, unsupported),
                                       G("PlayEnhMetaFile", 3, unsupported),
                                       G("CopyEnhMetaFileW", 2, unsupported),
                                       G("CreateDCW", 4, unsupported),
                                       G("CreateICW", 4, unsupported),
                                       G("StartDocW", 2, unsupported),
                                       G("EndDoc", 1, unsupported),
                                       G("StartPage", 1, unsupported),
                                       G("EndPage", 1, unsupported),
                                       G("AbortDoc", 1, unsupported),
                                       G("SetAbortProc", 2, unsupported)};
#undef G
    imports_register(shims, sizeof(shims) / sizeof(shims[0]));
}
} // namespace gdi
