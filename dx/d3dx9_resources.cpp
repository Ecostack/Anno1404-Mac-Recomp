// D3DX9_40 DDS image, texture and surface adapters. DDS dimensions, mip chains
// and cube faces are bounded before allocation; unsupported conversions fail
// explicitly rather than handing the game an empty successful resource.
#include "d3dx9_support.h"
#include "com.h"
#include "d3d9_api.h"
#include "d3d9_raster.h"
#include "../runtime/memory.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace {
constexpr uint32_t INVALID = 0x8876086c, INVALIDDATA = 0x88760b59, NOTIMPL = 0x80004001;
bool span(uint32_t p, uint32_t n) {
    return p && gm_valid(p, n);
}
uint32_t word(const uint8_t *p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
void put(std::vector<uint8_t> &b, unsigned off, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i)
        b[off + i] = uint8_t(v >> (8 * i));
}
uint32_t block_bytes(uint32_t fmt) {
    if (fmt == 0x31545844)
        return 8;
    if (fmt >= 0x32545844 && fmt <= 0x35545844 && (fmt & 0xffffff) == 0x545844)
        return 16;
    return 0;
}
uint32_t pixel_bytes(uint32_t fmt) {
    switch (fmt) {
    case 20:
        return 3;
    case 21:
    case 22:
    case 32:
    case 33:
        return 4;
    case 23:
    case 24:
    case 25:
    case 26:
    case 51:
        return 2;
    case 28:
    case 50:
        return 1;
    default:
        return 0;
    }
}
struct Image {
    uint32_t w = 0, h = 0, d = 1, mips = 1, format = 0, type = 3, faces = 1, file = 4;
    struct Level {
        uint32_t w, h, d, pitch, rows;
        size_t offset, size;
    };
    std::vector<Level> levels;
    std::vector<uint8_t> decoded; // a PNG's pixels; a DDS's levels are in the file
    uint8_t *pixels(uint8_t *file) {
        return decoded.empty() ? file : decoded.data();
    }
};
// DEFLATE (RFC 1951), canonical Huffman codes read a bit at a time.
class Inflate {
  public:
    Inflate(const uint8_t *p, size_t n) : p_(p), n_(n) {}
    bool run(std::vector<uint8_t> &out, size_t size) {
        out.reserve(size);
        for (bool last = false; !last;) {
            last = bits(1) != 0;
            const uint32_t type = bits(2);
            if (bad_ || type == 3)
                return false;
            if (type == 0 ? !stored(out, size) : !coded(out, size, type == 2))
                return false;
        }
        return out.size() == size;
    }

  private:
    struct Codes {
        uint16_t count[16], symbol[320];
    };
    uint32_t bits(unsigned count) {
        uint32_t v = 0;
        for (unsigned i = 0; i < count; ++i) {
            if (pos_ >= n_) {
                bad_ = true;
                return 0;
            }
            v |= uint32_t(p_[pos_] >> bit_ & 1) << i;
            if (++bit_ == 8) {
                bit_ = 0;
                ++pos_;
            }
        }
        return v;
    }
    static void build(Codes &c, const uint8_t *lengths, unsigned n) {
        uint16_t offset[16] = {};
        std::memset(c.count, 0, sizeof c.count);
        for (unsigned i = 0; i < n; ++i)
            ++c.count[lengths[i]];
        c.count[0] = 0;
        for (unsigned i = 1; i < 15; ++i)
            offset[i + 1] = uint16_t(offset[i] + c.count[i]);
        for (unsigned i = 0; i < n; ++i)
            if (lengths[i])
                c.symbol[offset[lengths[i]]++] = uint16_t(i);
    }
    int decode(const Codes &c) {
        int code = 0, first = 0, index = 0;
        for (unsigned length = 1; length <= 15; ++length) {
            code |= int(bits(1));
            if (bad_)
                return -1;
            const int count = c.count[length];
            if (code - count < first)
                return c.symbol[index + (code - first)];
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }
    bool stored(std::vector<uint8_t> &out, size_t size) {
        if (bit_) {
            bit_ = 0;
            ++pos_;
        }
        if (pos_ + 4 > n_)
            return false;
        const size_t length = size_t(p_[pos_] | p_[pos_ + 1] << 8);
        pos_ += 4;
        if (length > n_ - pos_ || length > size - out.size())
            return false;
        out.insert(out.end(), p_ + pos_, p_ + pos_ + length);
        pos_ += length;
        return true;
    }
    bool coded(std::vector<uint8_t> &out, size_t size, bool dynamic) {
        static const uint16_t length_base[29] = {3,  4,  5,  6,   7,   8,   9,   10,  11, 13,
                                                 15, 17, 19, 23,  27,  31,  35,  43,  51, 59,
                                                 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const uint8_t length_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                                 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const uint16_t distance_base[30] = {
            1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
            193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static const uint8_t distance_extra[30] = {0, 0, 0,  0,  1,  1,  2,  2,  3,  3,
                                                   4, 4, 5,  5,  6,  6,  7,  7,  8,  8,
                                                   9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        Codes literals, distances;
        uint8_t lengths[320] = {};
        if (dynamic) {
            static const uint8_t order[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                              11, 4,  12, 3, 13, 2, 14, 1, 15};
            const unsigned nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
            if (bad_ || nlen > 286 || ndist > 30)
                return false;
            for (unsigned i = 0; i < ncode; ++i)
                lengths[order[i]] = uint8_t(bits(3));
            Codes header;
            build(header, lengths, 19);
            std::memset(lengths, 0, sizeof lengths);
            for (unsigned i = 0; i < nlen + ndist;) {
                const int symbol = decode(header);
                if (symbol < 0)
                    return false;
                if (symbol < 16) {
                    lengths[i++] = uint8_t(symbol);
                    continue;
                }
                if (symbol == 16 && i == 0)
                    return false;
                const uint8_t value = symbol == 16 ? lengths[i - 1] : 0;
                const unsigned repeat = symbol == 16   ? 3 + bits(2)
                                        : symbol == 17 ? 3 + bits(3)
                                                       : 11 + bits(7);
                if (i + repeat > nlen + ndist)
                    return false;
                std::memset(lengths + i, value, repeat);
                i += repeat;
            }
            build(literals, lengths, nlen);
            build(distances, lengths + nlen, ndist);
        } else {
            for (unsigned i = 0; i < 288; ++i)
                lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            build(literals, lengths, 288);
            std::memset(lengths, 5, 30);
            build(distances, lengths, 30);
        }
        for (;;) {
            int symbol = decode(literals);
            if (symbol < 0)
                return false;
            if (symbol == 256)
                return true;
            if (out.size() >= size)
                return false;
            if (symbol < 256) {
                out.push_back(uint8_t(symbol));
                continue;
            }
            symbol -= 257;
            if (symbol >= 29)
                return false;
            const size_t length = length_base[symbol] + bits(length_extra[symbol]);
            symbol = decode(distances);
            if (symbol < 0 || symbol >= 30)
                return false;
            const size_t distance = distance_base[symbol] + bits(distance_extra[symbol]);
            if (bad_ || distance > out.size() || length > size - out.size())
                return false;
            for (size_t i = 0; i < length; ++i)
                out.push_back(out[out.size() - distance]);
        }
    }

    const uint8_t *p_;
    size_t n_, pos_ = 0;
    unsigned bit_ = 0;
    bool bad_ = false;
};
uint32_t big(const uint8_t *p) {
    return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3];
}
// PNG, for textures a game ships that way: 8-bit RGB or RGBA, not interlaced.
// The pixels end up as A8R8G8B8, or X8R8G8B8 for RGB: D3DX's
// own R8G8B8 is a format no device texture has.
bool png(const uint8_t *p, size_t n, Image &im, bool pixels) {
    if (n < 33 || big(p + 12) != 0x49484452) // IHDR
        return false;
    im.w = big(p + 16);
    im.h = big(p + 20);
    const uint8_t depth = p[24], colour = p[25];
    if (!im.w || !im.h || im.w > 16384 || im.h > 16384 || depth != 8 ||
        (colour != 2 && colour != 6) || p[26] || p[27] || p[28])
        return false;
    im.format = colour == 6 ? 21 : 22;
    im.file = 3;
    im.levels.push_back({im.w, im.h, 1, im.w * 4, im.h, 0, size_t(im.w) * im.h * 4});
    if (!pixels)
        return true;
    std::vector<uint8_t> packed;
    for (size_t at = 8; at + 12 <= n;) {
        const size_t length = big(p + at);
        if (length > n - at - 12)
            return false;
        if (big(p + at + 4) == 0x49444154) // IDAT
            packed.insert(packed.end(), p + at + 8, p + at + 8 + length);
        at += 12 + length;
    }
    if (packed.size() < 2)
        return false;
    const unsigned channels = colour == 6 ? 4 : 3;
    const size_t stride = size_t(im.w) * channels;
    std::vector<uint8_t> raw;
    if (!Inflate(packed.data() + 2, packed.size() - 2).run(raw, (stride + 1) * im.h))
        return false;
    // Undo each row's filter, in place, then swap to the D3D byte order.
    im.decoded.resize(size_t(im.w) * im.h * 4);
    for (uint32_t y = 0; y < im.h; ++y) {
        uint8_t *row = raw.data() + y * (stride + 1) + 1;
        const uint8_t *up = y ? row - stride - 1 : nullptr;
        for (size_t x = 0; x < stride; ++x) {
            const int a = x >= channels ? row[x - channels] : 0, b = up ? up[x] : 0,
                      c = up && x >= channels ? up[x - channels] : 0;
            int predicted = 0;
            switch (row[-1]) {
            case 0:
                break;
            case 1:
                predicted = a;
                break;
            case 2:
                predicted = b;
                break;
            case 3:
                predicted = (a + b) / 2;
                break;
            case 4: {
                const int pa = std::abs(b - c), pb = std::abs(a - c), pc = std::abs(a + b - 2 * c);
                predicted = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
                break;
            }
            default:
                return false;
            }
            row[x] = uint8_t(row[x] + predicted);
        }
        uint8_t *o = im.decoded.data() + size_t(y) * im.w * 4;
        for (uint32_t x = 0; x < im.w; ++x) {
            const uint8_t *in = row + size_t(x) * channels;
            o[x * 4] = in[2];
            o[x * 4 + 1] = in[1];
            o[x * 4 + 2] = in[0];
            o[x * 4 + 3] = channels == 4 ? in[3] : 255;
        }
    }
    return true;
}
// DDS and PNG are the containers used by the D3DX texture path. Recognize the
// legacy D3D9 formats without reading a DX10 header as pixel data. `pixels`
// false stops at what D3DXIMAGE_INFO needs.
bool image(const uint8_t *p, size_t n, Image &im, bool pixels = true) {
    if (n >= 8 && std::memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0)
        return png(p, n, im, pixels);
    if (n < 128 || word(p) != 0x20534444 || word(p + 4) != 124 || word(p + 76) != 32)
        return false;
    im.w = word(p + 16);
    im.h = word(p + 12);
    im.d = std::max(word(p + 24), 1u);
    im.mips = std::max(word(p + 28), 1u);
    if (!im.w || !im.h || im.w > 16384 || im.h > 16384 || im.d > 2048 || im.mips > 15)
        return false;
    uint32_t flags = word(p + 80), bits = word(p + 88), r = word(p + 92), g = word(p + 96),
             b = word(p + 100), a = word(p + 104);
    if (flags & 4) {
        im.format = word(p + 84);
        if (!block_bytes(im.format))
            return false;
    } else if ((flags & 0x40) && bits == 32 && r == 0xff0000 && g == 0xff00 && b == 0xff)
        im.format = a == 0xff000000 ? 21 : 22;
    else if ((flags & 0x40) && bits == 32 && r == 0xff && g == 0xff00 && b == 0xff0000)
        im.format = a == 0xff000000 ? 32 : 33;
    else if ((flags & 0x40) && bits == 24 && r == 0xff0000 && g == 0xff00 && b == 0xff)
        im.format = 20;
    else if ((flags & 0x40) && bits == 16 && r == 0xf800 && g == 0x7e0 && b == 0x1f)
        im.format = 23;
    else if ((flags & 0x40) && bits == 16 && r == 0x7c00 && g == 0x3e0 && b == 0x1f)
        im.format = a == 0x8000 ? 25 : 24;
    else if ((flags & 0x40) && bits == 16 && r == 0xf00 && g == 0xf0 && b == 0xf && a == 0xf000)
        im.format = 26;
    else if ((flags & 0x20000) && bits == 8 && r == 0xff)
        im.format = 50;
    else if ((flags & 2) && bits == 8 && a == 0xff)
        im.format = 28;
    else
        return false;
    uint32_t caps = word(p + 112);
    if (caps & 0x200) {
        if ((caps & 0xfc00) != 0xfc00 || im.d != 1 || im.w != im.h)
            return false;
        im.type = 5;
        im.faces = 6;
    } else if (caps & 0x200000)
        im.type = 4;
    else if (im.d != 1)
        return false;
    unsigned maxlevels = 1;
    for (uint32_t d = std::max({im.w, im.h, im.d}); d > 1; d >>= 1)
        ++maxlevels;
    if (im.mips > maxlevels)
        return false;
    size_t off = 128;
    for (unsigned face = 0; face < im.faces; ++face)
        for (unsigned mip = 0; mip < im.mips; ++mip) {
            uint32_t w = std::max(im.w >> mip, 1u), h = std::max(im.h >> mip, 1u),
                     d = std::max(im.d >> mip, 1u);
            uint32_t block = block_bytes(im.format),
                     pitch = block ? ((w + 3) / 4) * block : w * pixel_bytes(im.format),
                     rows = block ? (h + 3) / 4 : h;
            size_t bytes = size_t(pitch) * rows * d;
            if (off > n || bytes > n - off)
                return false;
            im.levels.push_back({w, h, d, pitch, rows, off, bytes});
            off += bytes;
        }
    return true;
}
void info(uint32_t out, const Image &im) {
    if (!out)
        return;
    uint32_t v[] = {im.w, im.h, im.d, im.mips, im.format, im.type, im.file};
    std::memcpy(gm_ptr(out), v, sizeof v);
}
void get_info(X86 *c) {
    Image im;
    uint32_t src = arg(c, 0), n = arg(c, 1), out = arg(c, 2);
    if (!span(src, n) || (out && !span(out, 28)) || !n) {
        set_eax(c, INVALID);
        return;
    }
    if (!image(gm_ptr(src), n, im, false)) {
        set_eax(c, INVALIDDATA);
        return;
    }
    info(out, im);
    set_eax(c, 0);
}
void buffer_destroy(ComObj *o) {
    if (o->pixels)
        heap_free(o->pixels);
    o->pixels = 0;
}
void buffer_pointer(X86 *c) {
    ComObj *o = com_this_arg(c);
    set_eax(c, o ? o->pixels : 0);
}
void buffer_size(X86 *c) {
    ComObj *o = com_this_arg(c);
    set_eax(c, o ? o->pixels_bytes : 0);
}
// Texture creation uses the same device frontend as an ordinary guest call;
// a temporary stack belongs to this call and is restored without dispatching
// guest instructions or changing the import's callee-cleanup contract.
uint32_t create_texture(X86 *c, const char *method, const std::vector<uint32_t> &args) {
    const ComMethod *m = d9_api_method(IF_D3DDEVICE9, method);
    if (!m || !m->fn)
        return NOTIMPL;
    uint32_t saved = c->r[R_ESP], sp = saved - uint32_t(4 * (args.size() + 1));
    if (!span(sp, uint32_t(4 * (args.size() + 1))))
        return INVALID;
    wr32(sp, 0);
    for (size_t i = 0; i < args.size(); ++i)
        wr32(sp + 4 + uint32_t(i * 4), args[i]);
    c->r[R_ESP] = sp;
    m->fn(c);
    uint32_t hr = c->r[R_EAX];
    c->r[R_ESP] = saved;
    return hr;
}
// Convert decoded texels into the formats used by the shared D3D9 renderer.
// Point and bilinear filters use texel centers; box filtering integrates the
// exact source footprint, which supplies missing uncompressed mip levels.
bool convert_image(const D9SurfaceInfo &source, ComObj *dst, uint32_t filter, uint32_t key) {
    uint32_t mode = filter & 0xffff;
    if (filter == 0xffffffffu)
        mode = 5;
    if (filter != 0xffffffffu && (filter & 0xffff0000u))
        return false;
    if (mode < 1 || mode > 5 || mode == 4 || (!pixel_bytes(dst->rmask)))
        return false;
    if (mode == 1 && (source.width != dst->width || source.height != dst->height))
        return false;
    std::vector<uint8_t> rgba;
    if (!d9_decode_image(source, rgba))
        return false;
    if (key)
        for (size_t i = 0; i < rgba.size(); i += 4) {
            uint32_t color = uint32_t(rgba[i + 3]) << 24 | uint32_t(rgba[i]) << 16 |
                             uint32_t(rgba[i + 1]) << 8 | rgba[i + 2];
            if (color == key)
                std::memset(rgba.data() + i, 0, 4);
        }
    auto pixel = [&](int x, int y, unsigned k) {
        x = std::clamp(x, 0, int(source.width) - 1);
        y = std::clamp(y, 0, int(source.height) - 1);
        return float(rgba[(size_t(y) * source.width + x) * 4 + k]);
    };
    uint32_t bytes = pixel_bytes(dst->rmask);
    if (dst->blob.size() < size_t(dst->pitch) * dst->height)
        return false;
    for (unsigned y = 0; y < dst->height; ++y)
        for (unsigned x = 0; x < dst->width; ++x) {
            uint8_t v[4];
            float sx = (x + 0.5f) * source.width / dst->width - 0.5f,
                  sy = (y + 0.5f) * source.height / dst->height - 0.5f;
            for (unsigned k = 0; k < 4; ++k) {
                float f = 0;
                if (mode == 1 || mode == 2)
                    f = pixel(int(std::floor(sx + 0.5f)), int(std::floor(sy + 0.5f)), k);
                else if (mode == 5 && source.width >= dst->width && source.height >= dst->height) {
                    double sum = 0, total = 0;
                    double left = double(x) * source.width / dst->width,
                           right = double(x + 1) * source.width / dst->width,
                           top = double(y) * source.height / dst->height,
                           bottom = double(y + 1) * source.height / dst->height;
                    for (int yy = int(std::floor(top)); yy < int(std::ceil(bottom)); ++yy)
                        for (int xx = int(std::floor(left)); xx < int(std::ceil(right)); ++xx) {
                            double weight =
                                (std::min(right, double(xx + 1)) - std::max(left, double(xx))) *
                                (std::min(bottom, double(yy + 1)) - std::max(top, double(yy)));
                            sum += pixel(xx, yy, k) * weight;
                            total += weight;
                        }
                    f = float(sum / total);
                } else {
                    int ix = int(std::floor(sx)), iy = int(std::floor(sy));
                    float fx = sx - ix, fy = sy - iy;
                    f = (pixel(ix, iy, k) * (1 - fx) + pixel(ix + 1, iy, k) * fx) * (1 - fy) +
                        (pixel(ix, iy + 1, k) * (1 - fx) + pixel(ix + 1, iy + 1, k) * fx) * fy;
                }
                v[k] = uint8_t(std::clamp(std::lround(f), 0l, 255l));
            }
            uint8_t *o = dst->blob.data() + size_t(y) * dst->pitch + x * bytes;
            switch (dst->rmask) {
            case 20:
                o[0] = v[2];
                o[1] = v[1];
                o[2] = v[0];
                break;
            case 21:
            case 22:
                o[0] = v[2];
                o[1] = v[1];
                o[2] = v[0];
                o[3] = dst->rmask == 21 ? v[3] : 255;
                break;
            case 32:
            case 33:
                o[0] = v[0];
                o[1] = v[1];
                o[2] = v[2];
                o[3] = dst->rmask == 32 ? v[3] : 255;
                break;
            case 28:
                o[0] = v[3];
                break;
            case 50:
            case 51:
                o[0] = uint8_t(
                    (uint32_t(v[0]) * 299 + uint32_t(v[1]) * 587 + uint32_t(v[2]) * 114 + 500) /
                    1000);
                if (dst->rmask == 51)
                    o[1] = v[3];
                break;
            default:
                return false;
            }
        }
    return true;
}
template <bool Cube> void texture(X86 *c) {
    constexpr unsigned oi = Cube ? 13 : 14, ii = Cube ? 11 : 12, fi = Cube ? 6 : 7,
                       mi = Cube ? 4 : 5;
    uint32_t out = arg(c, oi), src = arg(c, 1), n = arg(c, 2), ip = arg(c, ii);
    if (!span(out, 4)) {
        set_eax(c, INVALID);
        return;
    }
    wr32(out, 0);
    ComObj *dev = com_this(arg(c, 0));
    Image im;
    if (!dev || dev->kind != K_D3D9DEVICE || !span(src, n) || (ip && !span(ip, 28)) || !n) {
        set_eax(c, INVALID);
        return;
    }
    if (!image(gm_ptr(src), n, im) || im.type != (Cube ? 5u : 3u)) {
        set_eax(c, INVALIDDATA);
        return;
    }
    info(ip, im);
    uint32_t w = arg(c, 3), h = Cube ? w : arg(c, 4), mips = arg(c, mi), fmt = arg(c, fi);
    if (!w || w >= 0xfffffffdu)
        w = im.w;
    if (!h || h >= 0xfffffffdu)
        h = im.h;
    uint32_t full = 1;
    for (uint32_t d = std::max(w, h); d > 1; d >>= 1)
        ++full;
    if (mips == 0xfffffffdu)
        mips = im.mips;
    else if (!mips || mips == 0xffffffffu)
        mips = full;
    if (!fmt || fmt >= 0xfffffffdu)
        fmt = im.format;
    if (!w || !h || w > 16384 || h > 16384 || !mips || mips > full) {
        set_eax(c, INVALID);
        return;
    }
    if (arg(c, Cube ? 12 : 13)) {
        set_eax(c, NOTIMPL);
        return;
    }
    // Compressed output can be copied losslessly; recompression and missing
    // compressed mip generation require a separate encoder.
    if (block_bytes(fmt) &&
        (fmt != im.format || w != im.w || h != im.h || mips > im.mips || arg(c, Cube ? 10 : 11))) {
        set_eax(c, NOTIMPL);
        return;
    }
    if (!pixel_bytes(fmt) && !block_bytes(fmt)) {
        set_eax(c, NOTIMPL);
        return;
    }
    std::vector<uint32_t> args;
    if constexpr (Cube)
        args = {arg(c, 0), w, mips, arg(c, 5), fmt, arg(c, 7), out, 0};
    else
        args = {arg(c, 0), w, h, mips, arg(c, 6), fmt, arg(c, 8), out, 0};
    uint32_t hr = create_texture(c, Cube ? "CreateCubeTexture" : "CreateTexture", args);
    if (hr) {
        set_eax(c, hr);
        return;
    }
    ComObj *tex = com_this(rd32(out));
    bool ok = tex;
    for (unsigned face = 0; ok && face < im.faces; ++face)
        for (unsigned l = 0; ok && l < mips; ++l) {
            uint32_t surface = 0;
            if constexpr (Cube) {
                uint32_t temporary = heap_alloc(4, true);
                if (!temporary) {
                    ok = false;
                    break;
                }
                const ComMethod *m = d9_api_method(IF_D3DCUBETEXTURE9, "GetCubeMapSurface");
                uint32_t saved = c->r[R_ESP], sp = saved - 20;
                wr32(sp, 0);
                wr32(sp + 4, rd32(out));
                wr32(sp + 8, face);
                wr32(sp + 12, l);
                wr32(sp + 16, temporary);
                c->r[R_ESP] = sp;
                m->fn(c);
                c->r[R_ESP] = saved;
                surface = rd32(temporary);
                heap_free(temporary);
            } else
                surface = d9_api_view(com_get(tex->surfaces[l]), IF_D3DSURFACE9);
            ComObj *s = com_this(surface);
            if (!s)
                ok = false;
            else if (l < im.mips) {
                const auto &level = im.levels[face * im.mips + l];
                if (fmt == im.format && s->width == level.w && s->height == level.h &&
                    !arg(c, Cube ? 10 : 11) && s->blob.size() == level.size)
                    std::memcpy(s->blob.data(), im.pixels(gm_ptr(src)) + level.offset, level.size);
                else {
                    D9SurfaceInfo source{im.pixels(gm_ptr(src)) + level.offset,
                                         level.size,
                                         level.w,
                                         level.h,
                                         level.pitch,
                                         im.format};
                    ok = convert_image(source, s, arg(c, Cube ? 8 : 9), arg(c, Cube ? 10 : 11));
                }
            } else {
                unsigned slot = Cube ? face + 6 * (l - 1) : l - 1;
                ComObj *previous = com_get(tex->surfaces[slot]);
                D9SurfaceInfo source{};
                ok = previous && d9_surface_info(previous->id, &source) &&
                     convert_image(source, s, arg(c, Cube ? 9 : 10), 0);
            }
            if constexpr (Cube)
                if (s) {
                    com_release(s);
                    com_release(tex);
                }
        }
    if (!ok) {
        if (tex)
            com_release(tex);
        wr32(out, 0);
        set_eax(c, INVALIDDATA);
        return;
    }
    set_eax(c, 0);
}
void volume(X86 *c) {
    uint32_t out = arg(c, 15);
    if (span(out, 4))
        wr32(out, 0);
    log_once("d3dx9.volume",
             "d3dx9: volume textures require a native D3D9 volume resource implementation");
    set_eax(c, span(out, 4) ? NOTIMPL : INVALID);
}
struct Rect {
    uint32_t x, y, w, h;
};
bool rect(uint32_t p, const ComObj *s, Rect &r) {
    r = {0, 0, s->width, s->height};
    if (!p)
        return true;
    if (!span(p, 16))
        return false;
    int32_t x = int32_t(rd32(p)), y = int32_t(rd32(p + 4)), x2 = int32_t(rd32(p + 8)),
            y2 = int32_t(rd32(p + 12));
    if (x < 0 || y < 0 || x2 <= x || y2 <= y || uint32_t(x2) > s->width || uint32_t(y2) > s->height)
        return false;
    r = {uint32_t(x), uint32_t(y), uint32_t(x2 - x), uint32_t(y2 - y)};
    return true;
}
void load_surface(X86 *c) {
    ComObj *dst = com_this(arg(c, 0)), *src = com_this(arg(c, 3));
    Rect d{}, s{};
    if (!dst || !src || dst->kind != K_D3D9SURFACE || src->kind != K_D3D9SURFACE ||
        !rect(arg(c, 2), dst, d) || !rect(arg(c, 5), src, s)) {
        set_eax(c, INVALID);
        return;
    }
    if (dst->rmask != src->rmask || arg(c, 1) || arg(c, 4) || arg(c, 7) || dst->lock_count ||
        src->lock_count) {
        set_eax(c, NOTIMPL);
        return;
    }
    uint32_t bytes = pixel_bytes(src->rmask), block = block_bytes(src->rmask);
    if (!bytes && !block) {
        set_eax(c, NOTIMPL);
        return;
    }
    if (block) {
        if (d.w != s.w || d.h != s.h || d.x % 4 || d.y % 4 || s.x % 4 || s.y % 4) {
            set_eax(c, NOTIMPL);
            return;
        }
        d.x /= 4;
        d.y /= 4;
        s.x /= 4;
        s.y /= 4;
        d.w = (d.w + 3) / 4;
        d.h = (d.h + 3) / 4;
        s.w = d.w;
        s.h = d.h;
        bytes = block;
    } else if ((d.w != s.w || d.h != s.h) && arg(c, 6) != 2) {
        set_eax(c, NOTIMPL);
        return;
    }
    // Snapshot protects an overlapping self-copy and avoids corrupting source
    // texels while the point-resampling loop writes destination rows.
    d9_api_surface_sync(src, false);
    d9_api_surface_sync(dst, false);
    std::vector<uint8_t> snapshot = src->blob;
    for (unsigned y = 0; y < d.h; ++y)
        for (unsigned x = 0; x < d.w; ++x) {
            size_t from =
                size_t(s.y + y * s.h / d.h) * src->pitch + size_t(s.x + x * s.w / d.w) * bytes;
            size_t to = size_t(d.y + y) * dst->pitch + size_t(d.x + x) * bytes;
            if (from + bytes > snapshot.size() || to + bytes > dst->blob.size()) {
                set_eax(c, INVALID);
                return;
            }
            std::memcpy(dst->blob.data() + to, snapshot.data() + from, bytes);
        }
    d9_api_surface_sync(dst, true);
    set_eax(c, 0);
}
void save_surface(X86 *c) {
    uint32_t out = arg(c, 0);
    if (!span(out, 4)) {
        set_eax(c, INVALID);
        return;
    }
    wr32(out, 0);
    ComObj *s = com_this(arg(c, 2));
    Rect r{};
    if (!s || s->kind != K_D3D9SURFACE || !rect(arg(c, 4), s, r)) {
        set_eax(c, INVALID);
        return;
    }
    if (arg(c, 1) != 4 || arg(c, 3) || r.x || r.y || r.w != s->width || r.h != s->height ||
        s->lock_count) {
        set_eax(c, NOTIMPL);
        return;
    }
    uint32_t block = block_bytes(s->rmask), bytes = pixel_bytes(s->rmask);
    if (!block && s->rmask != 21 && s->rmask != 22) {
        set_eax(c, NOTIMPL);
        return;
    }
    d9_api_surface_sync(s, false);
    std::vector<uint8_t> data(128 + s->blob.size(), 0);
    put(data, 0, 0x20534444);
    put(data, 4, 124);
    put(data, 8, 0x1007 | 8);
    put(data, 12, s->height);
    put(data, 16, s->width);
    put(data, 20, s->pitch);
    put(data, 76, 32);
    put(data, 108, 0x1000);
    if (block) {
        put(data, 8, 0x81007);
        put(data, 20, uint32_t(s->blob.size()));
        put(data, 80, 4);
        put(data, 84, s->rmask);
    } else {
        put(data, 80, s->rmask == 21 ? 0x41 : 0x40);
        put(data, 88, bytes * 8);
        put(data, 92, 0xff0000);
        put(data, 96, 0xff00);
        put(data, 100, 0xff);
        put(data, 104, s->rmask == 21 ? 0xff000000 : 0);
    }
    std::memcpy(data.data() + 128, s->blob.data(), s->blob.size());
    uint32_t view = d3dx9_buffer(data.data(), uint32_t(data.size()));
    wr32(out, view);
    set_eax(c, view ? 0 : 0x8007000e);
}
void shader_profile(X86 *c, bool vertex) {
    ComObj *o = com_this(arg(c, 0));
    if (!o || o->kind != K_D3D9DEVICE) {
        set_eax(c, 0);
        return;
    }
    const char *s = vertex ? "vs_3_0" : "ps_3_0";
    static uint32_t strings[2]{};
    uint32_t &p = strings[vertex ? 1 : 0];
    if (!p || !heap_owns(p) || std::memcmp(gm_ptr(p), s, 7)) {
        p = heap_alloc(8, true);
        if (p)
            std::memcpy(gm_ptr(p), s, 7);
    }
    set_eax(c, p);
}
void pixel_profile(X86 *c) {
    shader_profile(c, false);
}
void vertex_profile(X86 *c) {
    shader_profile(c, true);
}
} // namespace
uint32_t d3dx9_buffer(const void *data, uint32_t size) {
    ComObj *o = com_new(K_D3DXBUFFER);
    if (!o)
        return 0;
    o->pixels = heap_alloc(std::max(size, 1u), true);
    o->pixels_bytes = size;
    uint32_t view = o->pixels ? com_view(o, IF_D3DXBUFFER) : 0;
    if (!view) {
        com_release(o);
        return 0;
    }
    if (size)
        std::memcpy(gm_ptr(o->pixels), data, size);
    return view;
}
void d3dx9_resources_register() {
    static const ComMethod buffer[] = {{"QueryInterface", 3, com_QueryInterface},
                                       {"AddRef", 1, com_AddRef},
                                       {"Release", 1, com_Release},
                                       {"GetBufferPointer", 1, buffer_pointer},
                                       {"GetBufferSize", 1, buffer_size}};
    com_define(IF_D3DXBUFFER, "d3dx9_40.dll", "ID3DXBuffer", buffer, std::size(buffer));
    com_bind(IF_D3DXBUFFER, K_D3DXBUFFER);
    com_set_destructor(K_D3DXBUFFER, buffer_destroy);
    static const ImportShim shims[] = {
        {"d3dx9_40.dll", "D3DXGetImageInfoFromFileInMemory", 3, get_info},
        {"d3dx9_40.dll", "D3DXCreateTextureFromFileInMemoryEx", 15, texture<false>},
        {"d3dx9_40.dll", "D3DXCreateCubeTextureFromFileInMemoryEx", 14, texture<true>},
        {"d3dx9_40.dll", "D3DXCreateVolumeTextureFromFileInMemoryEx", 16, volume},
        {"d3dx9_40.dll", "D3DXLoadSurfaceFromSurface", 8, load_surface},
        {"d3dx9_40.dll", "D3DXSaveSurfaceToFileInMemory", 5, save_surface},
        {"d3dx9_40.dll", "D3DXGetPixelShaderProfile", 1, pixel_profile},
        {"d3dx9_40.dll", "D3DXGetVertexShaderProfile", 1, vertex_profile}};
    imports_register(shims, std::size(shims));
}
