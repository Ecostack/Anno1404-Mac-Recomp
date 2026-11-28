// Win32 RECT geometry; coordinates are signed LONGs and additions wrap at 32 bits.
#include "imports.h"
#include "memory.h"
#include "../platform/os.h"
#include <cstdio>
#include <cstdlib>
#include <algorithm>

namespace {
struct Rect {
    int32_t l, t, r, b;
};
bool valid(uint32_t p) {
    return p && gm_valid(p, 16);
}
Rect read(uint32_t p) {
    return {int32_t(rd32(p)), int32_t(rd32(p + 4)), int32_t(rd32(p + 8)), int32_t(rd32(p + 12))};
}
void write(uint32_t p, Rect r) {
    wr32(p, uint32_t(r.l));
    wr32(p + 4, uint32_t(r.t));
    wr32(p + 8, uint32_t(r.r));
    wr32(p + 12, uint32_t(r.b));
}
bool empty(Rect r) {
    return r.l >= r.r || r.t >= r.b;
}
Rect intersect(Rect a, Rect b) {
    Rect r{std::max(a.l, b.l), std::max(a.t, b.t), std::min(a.r, b.r), std::min(a.b, b.b)};
    return empty(r) ? Rect{} : r;
}
void set_empty(X86 *c) {
    if (valid(arg(c, 0)))
        write(arg(c, 0), {});
    set_eax(c, valid(arg(c, 0)));
}
void is_empty(X86 *c) {
    uint32_t p = arg(c, 0);
    bool result = !valid(p) || empty(read(p));
    set_eax(c, result);
    // A debugger may select the guest caller of a small rectangle wrapper.
    // Report changes only; this is disabled in ordinary gameplay.
    static const char *filter = recomp_env("TRACE_RECT_CALLER");
    static bool seen = false, previous_empty = false;
    static Rect previous{};
    if (filter && valid(p) && gm_valid(c->r[R_ESP] + 8, 4) &&
        rd32(c->r[R_ESP] + 8) == std::strtoul(filter, nullptr, 16)) {
        Rect r = read(p);
        if (!seen || result != previous_empty || r.l != previous.l || r.t != previous.t ||
            r.r != previous.r || r.b != previous.b) {
            fprintf(stderr, "guest-rect caller=%08x rect=(%d,%d,%d,%d) empty=%d\n",
                    rd32(c->r[R_ESP] + 8), r.l, r.t, r.r, r.b, result);
            seen = true;
            previous = r;
            previous_empty = result;
        }
    }
}
void copy(X86 *c) {
    bool ok = valid(arg(c, 0)) && valid(arg(c, 1));
    if (ok)
        write(arg(c, 0), read(arg(c, 1)));
    set_eax(c, ok);
}
void equal(X86 *c) {
    bool ok = valid(arg(c, 0)) && valid(arg(c, 1));
    if (ok) {
        Rect a = read(arg(c, 0)), b = read(arg(c, 1));
        ok = a.l == b.l && a.t == b.t && a.r == b.r && a.b == b.b;
    }
    set_eax(c, ok);
}
void offset(X86 *c) {
    uint32_t p = arg(c, 0), x = arg(c, 1), y = arg(c, 2);
    if (!valid(p)) {
        set_eax(c, 0);
        return;
    }
    for (unsigned i = 0; i < 4; ++i)
        wr32(p + 4 * i, rd32(p + 4 * i) + (i % 2 ? y : x));
    set_eax(c, 1);
}
void inflate(X86 *c) {
    uint32_t p = arg(c, 0), x = arg(c, 1), y = arg(c, 2);
    if (!valid(p)) {
        set_eax(c, 0);
        return;
    }
    wr32(p, rd32(p) - x);
    wr32(p + 4, rd32(p + 4) - y);
    wr32(p + 8, rd32(p + 8) + x);
    wr32(p + 12, rd32(p + 12) + y);
    set_eax(c, 1);
}
void point(X86 *c) {
    uint32_t p = arg(c, 0);
    if (!valid(p)) {
        set_eax(c, 0);
        return;
    }
    Rect r = read(p);
    int32_t x = int32_t(arg(c, 1)), y = int32_t(arg(c, 2));
    set_eax(c, x >= r.l && x < r.r && y >= r.t && y < r.b);
}
void combine(X86 *c, int operation) {
    uint32_t out = arg(c, 0), pa = arg(c, 1), pb = arg(c, 2);
    if (!valid(out) || !valid(pa) || !valid(pb)) {
        set_eax(c, 0);
        return;
    }
    Rect a = read(pa), b = read(pb), r{};
    if (operation == 0)
        r = intersect(a, b);
    else if (operation == 1) {
        if (empty(a))
            r = empty(b) ? Rect{} : b;
        else if (empty(b))
            r = a;
        else
            r = {std::min(a.l, b.l), std::min(a.t, b.t), std::max(a.r, b.r), std::max(a.b, b.b)};
    } else if (!empty(a)) {
        r = a;
        Rect cut = intersect(a, b);
        if (!empty(cut)) {
            if (cut.l == a.l && cut.r == a.r) {
                if (cut.t == a.t)
                    r.t = cut.b;
                else if (cut.b == a.b)
                    r.b = cut.t;
            }
            if (cut.t == a.t && cut.b == a.b) {
                if (cut.l == a.l)
                    r.l = cut.r;
                else if (cut.r == a.r)
                    r.r = cut.l;
            }
        }
    }
    if (empty(r))
        r = {};
    write(out, r);
    set_eax(c, !empty(r));
}
void intersection(X86 *c) {
    combine(c, 0);
}
void union_rect(X86 *c) {
    combine(c, 1);
}
void subtract(X86 *c) {
    combine(c, 2);
}
} // namespace
void user32_rects_register() {
    static const ImportShim shims[] = {
        {"USER32.dll", "SetRectEmpty", 1, set_empty},
        {"USER32.dll", "IsRectEmpty", 1, is_empty},
        {"USER32.dll", "CopyRect", 2, copy},
        {"USER32.dll", "EqualRect", 2, equal},
        {"USER32.dll", "OffsetRect", 3, offset},
        {"USER32.dll", "InflateRect", 3, inflate},
        {"USER32.dll", "PtInRect", 3, point},
        {"USER32.dll", "IntersectRect", 3, intersection},
        {"USER32.dll", "UnionRect", 3, union_rect},
        {"USER32.dll", "SubtractRect", 3, subtract},
    };
    imports_register(shims, sizeof shims / sizeof shims[0]);
    // Arithmetic on the RECTs the arguments name, nothing else.
    for (const ImportShim &s : shims)
        imports_mark_pure(s.fn);
}
