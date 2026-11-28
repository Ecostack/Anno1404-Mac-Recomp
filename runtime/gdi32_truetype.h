// TrueType fonts a program registers from memory (AddFontMemResourceEx),
// rasterized with stb_truetype. The kit carries one family of its own, Open
// Sans, which stands in for the sans-serif faces every Windows installation
// has (truetype_windows_substitute). Any other face the program did not supply
// is not found, and its text keeps the 8x16 bitmap cells.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
namespace gdi {
struct TrueTypeFace;
struct TrueTypeMetrics {
    int32_t ascent = 0, descent = 0, height = 0, internal = 0, average = 0, maximum = 0;
};
struct TrueTypeGlyph {
    int32_t w = 0, h = 0, x = 0, y = 0; // offset from the pen on the baseline
    std::vector<uint8_t> coverage;
};
// Registers every font in `data` and returns how many could be read.
uint32_t truetype_add_memory(const uint8_t *data, size_t size);
// The registered face with this family name, compared without case, or null.
const TrueTypeFace *truetype_find(const std::string &family);
// The bundled face that stands in for this Windows face, or null when the name
// is not one of Windows' sans-serif interface faces. A weight of 600 or more
// takes the semibold. Only for a family truetype_find does not know: what a
// program registers itself always wins.
const TrueTypeFace *truetype_windows_substitute(const std::string &family, int32_t weight);
// A Windows core font (Georgia, Times New Roman, Arial, Courier New...) read
// from the host's own copy, in the style nearest the weight and italic flag,
// or null when the host has none. Windows has these whether or not a program
// registers them, so a program names them freely: Anno 1404 asks for Georgia
// after failing to register its own copy. Preferred over the bundled
// substitute, below what the program registers itself.
const TrueTypeFace *truetype_host_face(const std::string &family, int32_t weight, bool italic);
// The scale for a LOGFONT height: negative is the em in pixels, positive the
// cell height, zero a 16-pixel cell.
double truetype_scale(const TrueTypeFace *face, int32_t lf_height);
TrueTypeMetrics truetype_metrics(const TrueTypeFace *face, double scale);
int32_t truetype_advance(const TrueTypeFace *face, double scale, uint32_t codepoint);
// One glyph's outline in font units, y up, as the font stores it: a move
// starts each contour, then lines, quadratic curves (one control point) and,
// in a CFF font, cubic ones (two). `glyph_index` names a glyph rather than a
// character, as GetGlyphOutline's GGO_GLYPH_INDEX does.
struct TrueTypeOutline {
    enum Kind : uint8_t { Move = 1, Line = 2, Quadratic = 3, Cubic = 4 };
    struct Vertex {
        Kind kind;
        int32_t x, y, cx, cy, cx1, cy1;
    };
    std::vector<Vertex> vertices;
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0; // bounding box
    int32_t advance = 0;
};
TrueTypeOutline truetype_outline(const TrueTypeFace *face, uint32_t ch, bool glyph_index);
// One glyph's coverage, cached; valid until the next call.
const TrueTypeGlyph &truetype_glyph(const TrueTypeFace *face, double scale, uint32_t codepoint);
} // namespace gdi
