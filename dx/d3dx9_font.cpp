// D3DX9 font objects use the runtime's registered TrueType/bitmap fonts.
// DrawText without an external sprite is rasterized into the active D3D9
// target and published through the same CPU/GPU surface synchronization.
#include "com.h"
#include "d3d9_api.h"
#include "d3d9_pipeline.h"
#include "../runtime/gdi32_internal.h"
#include "../runtime/memory.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <string>
namespace {
constexpr uint32_t INVALID = 0x8876086c, NOTIMPL = 0x80004001;
struct Font {
    std::array<uint8_t, 88> desc{};
    uint32_t dc = 0, font = 0, device = 0;
};
std::map<uint32_t, Font> fonts;
bool span(uint32_t p, uint32_t n) {
    return p && gm_valid(p, n);
}
Font *font(X86 *c) {
    ComObj *o = com_this_arg(c);
    auto i = o ? fonts.find(o->id) : fonts.end();
    return i == fonts.end() ? nullptr : &i->second;
}
void destroy(ComObj *o) {
    auto i = fonts.find(o->id);
    if (i == fonts.end())
        return;
    gdi::dcs().erase(i->second.dc);
    gdi::objects().erase(i->second.font);
    if (ComObj *dev = com_get(i->second.device))
        com_release(dev);
    fonts.erase(i);
}
void device(X86 *c) {
    Font *f = font(c);
    uint32_t out = arg(c, 1);
    ComObj *dev = f ? com_get(f->device) : nullptr;
    if (!dev || !span(out, 4)) {
        set_eax(c, INVALID);
        return;
    }
    com_addref(dev);
    wr32(out, d9_api_view(dev, IF_D3DDEVICE9));
    set_eax(c, 0);
}
template <bool Wide> void desc(X86 *c) {
    Font *f = font(c);
    uint32_t out = arg(c, 1);
    if (!f || !span(out, Wide ? 88 : 56)) {
        set_eax(c, INVALID);
        return;
    }
    std::memcpy(gm_ptr(out), f->desc.data(), 24);
    if constexpr (Wide)
        std::memcpy(gm_ptr(out + 24), f->desc.data() + 24, 64);
    else
        for (unsigned i = 0; i < 32; ++i) {
            uint16_t ch = uint16_t(f->desc[24 + 2 * i]) | uint16_t(f->desc[25 + 2 * i]) << 8;
            wr8(out + 24 + i, ch <= 255 ? uint8_t(ch) : '?');
        }
    set_eax(c, 0);
}
void dc(X86 *c) {
    Font *f = font(c);
    set_eax(c, f ? f->dc : 0);
}
// Call the existing GDI metrics implementation with a private argument frame;
// the enclosing D3DX method retains its own published stack-cleanup contract.
void metrics(X86 *c) {
    Font *f = font(c);
    uint32_t out = arg(c, 1);
    if (!f || !span(out, 60)) {
        set_eax(c, 0);
        return;
    }
    uint32_t saved = c->r[R_ESP], eip = c->eip, sp = saved - 12;
    wr32(sp, eip);
    wr32(sp + 4, f->dc);
    wr32(sp + 8, out);
    c->r[R_ESP] = sp;
    imports_dispatch(c, imports_resolve("gdi32.dll", "GetTextMetricsW"));
    c->r[R_ESP] = saved;
    c->eip = eip;
}
void metrics_a(X86 *c) {
    uint32_t out = arg(c, 1);
    if (!span(out, 56)) {
        set_eax(c, 0);
        return;
    }
    // TEXTMETRICA has byte characters at 44..47, W has WCHARs at 44..51.
    uint32_t temp = heap_alloc(60, true);
    if (!temp) {
        set_eax(c, 0);
        return;
    }
    uint32_t saved = arg(c, 1);
    wr32(c->r[R_ESP] + 8, temp);
    metrics(c);
    wr32(c->r[R_ESP] + 8, saved);
    if (c->r[R_EAX]) {
        std::memcpy(gm_ptr(out), gm_ptr(temp), 44);
        for (unsigned i = 0; i < 4; ++i)
            wr8(out + 44 + i, uint8_t(rd16(temp + 44 + 2 * i)));
        std::memcpy(gm_ptr(out + 48), gm_ptr(temp + 52), 5);
    }
    heap_free(temp);
}
void unsupported_glyph(X86 *c) {
    if (span(arg(c, 2), 4))
        wr32(arg(c, 2), 0);
    set_eax(c, NOTIMPL);
}
void preload_range(X86 *c) {
    set_eax(c, font(c) && arg(c, 1) <= arg(c, 2) ? 0 : INVALID);
}
void preload_text(X86 *c) {
    Font *f = font(c);
    set_eax(c, f && arg(c, 1) ? 0 : INVALID);
}
void lost_reset(X86 *c) {
    set_eax(c, font(c) ? 0 : INVALID);
}
template <bool Wide> void draw(X86 *c) {
    Font *f = font(c);
    uint32_t text = arg(c, 2), count = arg(c, 3), rect = arg(c, 4), flags = arg(c, 5),
             color = arg(c, 6);
    if (!f || arg(c, 1) || !text || (rect && !span(rect, 16))) {
        set_eax(c, 0);
        return;
    }
    uint32_t temporary_text = 0, temporary_rect = 0;
    if constexpr (!Wide) {
        if (count == 0xffffffffu) {
            count = 0;
            while (gm_valid(text + count, 1) && rd8(text + count))
                ++count;
        }
        if (count > 0x100000 || !gm_valid(text, count)) {
            set_eax(c, 0);
            return;
        }
        temporary_text = heap_alloc((count + 1) * 2, true);
        if (!temporary_text) {
            set_eax(c, 0);
            return;
        }
        static const uint16_t cp1252[32] = {
            0x20ac, 0x81,   0x201a, 0x192,  0x201e, 0x2026, 0x2020, 0x2021, 0x2c6,  0x2030, 0x160,
            0x2039, 0x152,  0x8d,   0x17d,  0x8f,   0x90,   0x2018, 0x2019, 0x201c, 0x201d, 0x2022,
            0x2013, 0x2014, 0x2dc,  0x2122, 0x161,  0x203a, 0x153,  0x9d,   0x17e,  0x178};
        for (unsigned i = 0; i < count; ++i) {
            uint8_t ch = rd8(text + i);
            wr16(temporary_text + i * 2, ch >= 128 && ch < 160 ? cp1252[ch - 128] : ch);
        }
        text = temporary_text;
    }
    ComObj *dev = com_get(f->device);
    D9Pipeline &pipeline = d9_pipeline(f->device);
    ComObj *target = com_get(pipeline.color_target[0]);
    if (!target && dev)
        target = com_get(dev->render_target);
    bool measure = (flags & 0x400) != 0;
    if (!rect) {
        temporary_rect = heap_alloc(16, true);
        rect = temporary_rect;
        if (rect && target) {
            wr32(rect + 8, target->width);
            wr32(rect + 12, target->height);
        }
    }
    uint32_t result = 0;
    if (measure) {
        if (rect)
            result = gdi::draw_text(f->dc, text, count, rect, flags | 0x800);
    } else if (target && (target->rmask == 21 || target->rmask == 22) && !target->lock_count &&
               target->blob.size() == size_t(target->pitch) * target->height && rect) {
        uint32_t bytes = uint32_t(target->blob.size()), pixels = heap_alloc(bytes, true);
        if (pixels) {
            uint32_t hdc = gdi_new_dc();
            gdi_bind_surface_dc(hdc, int(target->width), int(target->height), 32, target->pitch,
                                pixels, nullptr);
            auto *state = gdi::dc_of(hdc);
            state->font = f->font;
            state->text_color = 0xffffff;
            state->bk_mode = 1;
            result = gdi::draw_text(hdc, text, count, rect, flags | 0x800);
            d9_api_surface_sync(target, false);
            for (size_t i = 0; i + 4 <= bytes; i += 4) {
                uint32_t coverage = rd32(pixels + uint32_t(i)) & 255u;
                unsigned alpha = (coverage * (color >> 24) + 127) / 255;
                if (!alpha)
                    continue;
                uint8_t *p = target->blob.data() + i;
                for (unsigned k = 0; k < 3; ++k) {
                    unsigned v = (color >> (8 * k)) & 255;
                    p[k] = uint8_t((v * alpha + p[k] * (255 - alpha) + 127) / 255);
                }
                p[3] = uint8_t(std::min(255u, alpha + (p[3] * (255 - alpha) + 127) / 255));
            }
            gdi_unbind_surface_dc(hdc);
            heap_free(pixels);
            d9_api_surface_sync(target, true);
        }
    }
    if (temporary_text)
        heap_free(temporary_text);
    if (temporary_rect)
        heap_free(temporary_rect);
    set_eax(c, result);
}
void create(X86 *c) {
    uint32_t out = arg(c, 2), desc = arg(c, 1);
    if (!span(out, 4)) {
        set_eax(c, INVALID);
        return;
    }
    wr32(out, 0);
    ComObj *dev = com_this(arg(c, 0));
    if (!dev || dev->kind != K_D3D9DEVICE || !span(desc, 88)) {
        set_eax(c, INVALID);
        return;
    }
    ComObj *o = com_new(K_D3DXFONT);
    uint32_t view = o ? com_view(o, IF_D3DXFONT) : 0;
    if (!view) {
        if (o)
            com_release(o);
        set_eax(c, 0x8007000e);
        return;
    }
    Font f;
    std::memcpy(f.desc.data(), gm_ptr(desc), 88);
    f.desc[86] = f.desc[87] = 0;
    f.device = dev->id;
    f.dc = gdi_new_dc();
    gdi::Object object;
    object.kind = gdi::Object::Font;
    std::memcpy(object.logfont.data(), f.desc.data(), 8);
    std::memcpy(object.logfont.data() + 16, f.desc.data() + 8, 4);
    object.logfont[20] = rd32(desc + 16) ? 1 : 0;
    object.logfont[23] = f.desc[20];
    object.logfont[24] = f.desc[21];
    object.logfont[26] = f.desc[22];
    object.logfont[27] = f.desc[23];
    std::memcpy(object.logfont.data() + 28, f.desc.data() + 24, 64);
    f.font = gdi::make_object(object);
    gdi::dc_of(f.dc)->font = f.font;
    std::string face;
    for (unsigned i = 0; i < 32 && f.desc[24 + 2 * i]; ++i)
        face.push_back(char(f.desc[24 + 2 * i]));
    log_once(("d3dx9-font:" + face).c_str(), "d3dx9: font \"%s\", height %d, weight %u",
             face.c_str(), int32_t(rd32(desc)), rd32(desc + 8));
    fonts[o->id] = f;
    com_addref(dev);
    wr32(out, view);
    set_eax(c, 0);
}
} // namespace
void d3dx9_font_register() {
    static const ComMethod methods[] = {{"QueryInterface", 3, com_QueryInterface},
                                        {"AddRef", 1, com_AddRef},
                                        {"Release", 1, com_Release},
                                        {"GetDevice", 2, device},
                                        {"GetDescA", 2, desc<false>},
                                        {"GetDescW", 2, desc<true>},
                                        {"GetTextMetricsA", 2, metrics_a},
                                        {"GetTextMetricsW", 2, metrics},
                                        {"GetDC", 1, dc},
                                        {"GetGlyphData", 5, unsupported_glyph},
                                        {"PreloadCharacters", 3, preload_range},
                                        {"PreloadGlyphs", 3, preload_range},
                                        {"PreloadTextA", 3, preload_text},
                                        {"PreloadTextW", 3, preload_text},
                                        {"DrawTextA", 7, draw<false>},
                                        {"DrawTextW", 7, draw<true>},
                                        {"OnLostDevice", 1, lost_reset},
                                        {"OnResetDevice", 1, lost_reset}};
    com_define(IF_D3DXFONT, "d3dx9_40.dll", "ID3DXFont", methods, std::size(methods));
    com_bind(IF_D3DXFONT, K_D3DXFONT);
    com_set_destructor(K_D3DXFONT, destroy);
    static const uint8_t iid[] = {0x70, 0xbb, 0x9d, 0xd7, 0x21, 0x5f, 0x36, 0x4d,
                                  0xbb, 0xc2, 0xff, 0x52, 0x5c, 0x21, 0x3c, 0xdc};
    com_register_iid(IF_D3DXFONT, iid);
    static const ImportShim shims[] = {{"d3dx9_40.dll", "D3DXCreateFontIndirectW", 3, create}};
    imports_register(shims, std::size(shims));
}

void d3dx9_font_reset() {
    fonts.clear();
}
