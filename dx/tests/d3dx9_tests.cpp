// D3DX9_40 guest ABI, arithmetic invariants and real DDS resource bytes.
#include "../dx.h"
#include "../d3dx9_support.h"
#include "../d3d9_api.h"
#include "../d3d9_pipeline.h"
#include "../d3d9_queue.h"
#include "../d3d9_shader.h"
#include "../d3d9_msl.h"
#include "../d3d9_glsl.h"
#include "../../runtime/memory.h"
#include "../../platform/os.h"
#include "../../runtime/win32.h"
#include "guest_abi.h"
#include <cmath>
#include <array>

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(x)) {                                                                                \
            ++g_failures;                                                                          \
            std::fprintf(stderr, "%d: %s\n", __LINE__, #x);                                        \
        }                                                                                          \
    } while (0)
static uint32_t bits(float f) {
    uint32_t n;
    std::memcpy(&n, &f, 4);
    return n;
}
static void floats(uint32_t p, std::initializer_list<float> v) {
    for (float f : v) {
        wr32(p, bits(f));
        p += 4;
    }
}
static float value(uint32_t p) {
    float f;
    uint32_t b = rd32(p);
    std::memcpy(&f, &b, 4);
    return f;
}
static void near(uint32_t p, std::initializer_list<float> v) {
    for (float f : v) {
        CHECK(std::abs(value(p) - f) < 2e-5f);
        p += 4;
    }
}
static uint32_t call(const char *name, std::initializer_list<uint32_t> a) {
    return call_shim(tramp("d3dx9_40.dll", name), a);
}
static void identity(uint32_t p) {
    floats(p, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
}
static void test_math() {
    const uint32_t a = sc(0), b = sc(128), o = sc(256), m = sc(512), n = sc(640);
    const float pi = 3.14159265358979323846f;
    floats(a, {3, 4, 99});
    wr32(o + 8, 0xdeadbeef);
    CHECK(call("D3DXVec2Normalize", {o, a}) == o);
    near(o, {0.6f, 0.8f});
    CHECK(rd32(o + 8) == 0xdeadbeef);
    floats(a, {3, 4, 0});
    CHECK(call("D3DXVec3Normalize", {a, a}) == a);
    near(a, {0.6f, 0.8f, 0});
    floats(a, {0, 0, 2});
    CHECK(call("D3DXQuaternionRotationAxis", {a, a, bits(pi / 2)}) == a);
    near(a, {0, 0, std::sqrt(0.5f), std::sqrt(0.5f)});
    CHECK(call("D3DXMatrixRotationQuaternion", {m, a}) == m);
    CHECK(call("D3DXQuaternionRotationMatrix", {o, m}) == o);
    near(o, {0, 0, std::sqrt(0.5f), std::sqrt(0.5f)});
    CHECK(call("D3DXMatrixRotationZ", {n, bits(pi / 2)}) == n);
    for (unsigned i = 0; i < 16; ++i)
        CHECK(std::abs(value(m + i * 4) - value(n + i * 4)) < 2e-5f);
    floats(a, {0, 2, 0});
    CHECK(call("D3DXMatrixRotationAxis", {m, a, bits(pi)}) == m);
    CHECK(call("D3DXQuaternionRotationMatrix", {o, m}) == o);
    CHECK(std::abs(std::abs(value(o + 4)) - 1) < 2e-5f);
    CHECK(call("D3DXMatrixRotationY", {n, bits(pi)}) == n);
    for (unsigned i = 0; i < 16; ++i)
        CHECK(std::abs(value(m + i * 4) - value(n + i * 4)) < 2e-5f);
    // Noncommuting quaternion composition must match row-matrix composition.
    CHECK(call("D3DXQuaternionRotationYawPitchRoll", {a, bits(0.6f), bits(0.2f), bits(-0.3f)}) ==
          a);
    CHECK(call("D3DXQuaternionRotationYawPitchRoll", {b, bits(-0.4f), bits(0.7f), bits(0.1f)}) ==
          b);
    call("D3DXMatrixRotationQuaternion", {m, a});
    call("D3DXMatrixRotationQuaternion", {n, b});
    call("D3DXMatrixMultiply", {m, m, n});
    call("D3DXQuaternionMultiply", {a, a, b});
    call("D3DXMatrixRotationQuaternion", {n, a});
    for (unsigned i = 0; i < 16; ++i)
        CHECK(std::abs(value(m + i * 4) - value(n + i * 4)) < 2e-5f);
    call("D3DXMatrixRotationYawPitchRoll", {n, bits(-0.4f), bits(0.7f), bits(0.1f)});
    call("D3DXMatrixRotationQuaternion", {m, b});
    for (unsigned i = 0; i < 16; ++i)
        CHECK(std::abs(value(m + i * 4) - value(n + i * 4)) < 2e-5f);
    floats(a, {0, 0, 2, 4});
    call("D3DXPlaneNormalize", {a, a});
    near(a, {0, 0, 1, 2});
    floats(a, {0, 0, 2});
    floats(b, {1, 0, 2});
    floats(o, {0, 1, 2});
    call("D3DXPlaneFromPoints", {o, a, b, o});
    near(o, {0, 0, 1, -2});
    // Centers and translations are copied before pOut aliases a component.
    floats(a, {1, 2, 3});
    floats(b, {2, 3, 4});
    floats(o, {5, 6, 7});
    CHECK(call("D3DXMatrixTransformation", {o, a, 0, b, 0, 0, o}) == o);
    near(o, {2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 4, 0, 4, 2, -2, 1});
    call("D3DXMatrixTransformation", {m, 0, 0, 0, 0, 0, 0});
    identity(n);
    CHECK(!std::memcmp(gm_ptr(m), gm_ptr(n), 64));
    floats(a, {2, 3, 4});
    call("D3DXMatrixAffineTransformation", {m, bits(2), 0, 0, a});
    near(m, {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 2, 3, 4, 1});
    call("D3DXMatrixInverse", {n, sc(800), m});
    call("D3DXMatrixMultiply", {o, n, m});
    for (unsigned i = 0; i < 16; ++i)
        CHECK(std::abs(value(o + i * 4) - (i % 5 == 0 ? 1.f : 0.f)) < 2e-5f);
    gm_zero(m, 64);
    std::memset(gm_ptr(n), 0xa5, 64);
    CHECK(call("D3DXMatrixInverse", {n, sc(800), m}) == 0);
    CHECK(rd32(n) == 0xa5a5a5a5);
    // Project/unproject exercise nonzero viewport origin, reversed Y and depth range.
    identity(m);
    identity(n);
    identity(o);
    wr32(sc(900), 11);
    wr32(sc(904), 23);
    wr32(sc(908), 800);
    wr32(sc(912), 600);
    floats(sc(916), {0.2f, 0.9f});
    floats(a, {0.25f, -0.4f, 0.6f});
    call("D3DXVec3Project", {a, a, sc(900), m, n, o});
    near(a, {511, 443, 0.62f});
    call("D3DXVec3Unproject", {a, a, sc(900), m, n, o});
    near(a, {0.25f, -0.4f, 0.6f});
    // Null matrices are identity, as in the SDK: Anno 1404 unprojects its
    // cursor ray with a null world matrix.
    floats(a, {0.25f, -0.4f, 0.6f});
    CHECK(call("D3DXVec3Project", {a, a, sc(900), m, n, 0}) == a);
    near(a, {511, 443, 0.62f});
    CHECK(call("D3DXVec3Unproject", {a, a, sc(900), 0, 0, 0}) == a);
    near(a, {0.25f, -0.4f, 0.6f});
}
static void dds(uint32_t p, uint32_t edge, bool cube = false) {
    gm_zero(p, 128 + (cube ? 6 : 1) * edge * edge * 4);
    wr32(p, 0x20534444);
    wr32(p + 4, 124);
    wr32(p + 8, 0x100f);
    wr32(p + 12, edge);
    wr32(p + 16, edge);
    wr32(p + 20, edge * 4);
    wr32(p + 76, 32);
    wr32(p + 80, 0x41);
    wr32(p + 88, 32);
    wr32(p + 92, 0xff0000);
    wr32(p + 96, 0xff00);
    wr32(p + 100, 0xff);
    wr32(p + 104, 0xff000000);
    wr32(p + 108, cube ? 0x1008 : 0x1000);
    if (cube)
        wr32(p + 112, 0xfe00);
    for (unsigned face = 0; face < (cube ? 6u : 1u); ++face)
        for (unsigned i = 0; i < edge * edge; ++i)
            wr32(p + 128 + (face * edge * edge + i) * 4, 0xff000000 | face << 16 | i);
}
static void test_render_target_getter() {
    ComObj *dev = com_new(K_D3D9DEVICE);
    dev->d3d_version = 9;
    uint32_t dv = d9_api_view(dev, IF_D3DDEVICE9), out = sc(0x900);
    CHECK(call_method(dv, 38, {0, out}) == 0);
    uint32_t back = rd32(out);
    CHECK(back && com_this(back)->id == dev->render_target);
    CHECK(call_method(dv, 38, {1, out}) == 0x88760866u);
    CHECK(rd32(out) == 0);
    CHECK(call_method(dv, 38, {4, out}) == 0x8876086cu);
    CHECK(call_method(dv, 38, {0, 0}) == 0x8876086cu);
    ComObj *surface = d9_api_surface(dev, 32, 16, 21, 0, 1, 0);
    uint32_t sv = d9_api_view(surface, IF_D3DSURFACE9);
    CHECK(call_method(dv, 37, {0, sv}) == 0);
    CHECK(call_method(dv, 38, {0, out}) == 0);
    CHECK(rd32(out) == sv);
    CHECK(call_method(sv, 2) >= 1); // getter retained the returned interface
    CHECK(call_method(dv, 37, {2, sv}) == 0);
    CHECK(call_method(dv, 38, {2, out}) == 0 && rd32(out) == sv);
    call_method(sv, 2);
    CHECK(call_method(dv, 37, {2, 0}) == 0);
    CHECK(call_method(dv, 38, {2, out}) == 0x88760866u && rd32(out) == 0);
    CHECK(call_method(dv, 37, {0, back}) == 0);
    call_method(sv, 2);
    call_method(back, 2);
    call_method(dv, 2);
}

static void test_adapter_display_mode() {
    uint32_t factory = call_shim(tramp("d3d9.dll", "Direct3DCreate9"), {32});
    uint32_t w, h, bpp;
    win32_display_mode(&w, &h, &bpp);
    CHECK(call_method(factory, 8, {0, sc(0x1800)}) == 0);
    CHECK(rd32(sc(0x1800)) == w && rd32(sc(0x1804)) == h);
    CHECK(call_method(factory, 7, {0, 22, 0, sc(0x1800)}) == 0);
    CHECK(rd32(sc(0x1800)) == w && rd32(sc(0x1804)) == h);
    call_method(factory, 2);
}

// ps_3_0 dsx/dsy (Anno 1404's terrain uses them): decoded rather than refused,
// which skipped every terrain draw, and spelled as each language's derivative.
static void test_shader_derivatives() {
    const uint32_t words[] = {0xffff0300u,                                        // ps_3_0
                              0x0200001fu, 0x80000005u, 0x900f0000u,              // dcl_texcoord v0
                              0x0200005bu, 0x800f0000u, 0x90e40000u,              // dsx r0, v0
                              0x0200005cu, 0x800f0001u, 0x90e40000u,              // dsy r1, v0
                              0x03000002u, 0x800f0800u, 0x80e40000u, 0x80e40001u, // add oC0, r0, r1
                              0x0000ffffu};
    std::vector<uint8_t> code(sizeof words);
    std::memcpy(code.data(), words, sizeof words);
    const d9sh::Program &p = d9sh::program_for(code);
    CHECK(p.ok);
    std::string msl, glsl, why;
    CHECK(d9msl::pixel_source(p, d9msl::PixelVariant{}, &msl, &why));
    CHECK(msl.find("dfdx(") != std::string::npos && msl.find("dfdy(") != std::string::npos);
    CHECK(d9glsl::pixel_source(p, d9msl::PixelVariant{}, &glsl, &why));
    CHECK(glsl.find("dFdx(") != std::string::npos && glsl.find("dFdy(") != std::string::npos);
}

// A shadow lookup on a depth texture samples with the stage's own sampler,
// so the game's addressing and border apply outside the shadow map rather
// than a fixed clamp-to-edge.
static void test_shadow_lookup_uses_stage_sampler() {
    const uint32_t words[] = {0xffff0200u,                           // ps_2_0
                              0x0200001fu, 0x80000000u, 0xb00f0000u, // dcl t0
                              0x0200001fu, 0x90000000u, 0xa00f0800u, // dcl_2d s0
                              0x03000042u, 0x800f0000u, 0xb0e40000u,
                              0xa0e40800u,                           // texld r0, t0, s0
                              0x02000001u, 0x800f0800u, 0x80e40000u, // mov oC0, r0
                              0x0000ffffu};
    std::vector<uint8_t> code(sizeof words);
    std::memcpy(code.data(), words, sizeof words);
    const d9sh::Program &p = d9sh::program_for(code);
    CHECK(p.ok);
    d9msl::PixelVariant v;
    v.depth_mask = 1;
    std::string msl, why;
    CHECK(d9msl::pixel_source(p, v, &msl, &why));
    CHECK(msl.find("d9_shadow(tx0, sm0, ") != std::string::npos);
    CHECK(msl.find("sample_compare(sm, ") != std::string::npos);
    CHECK(msl.find("clamp_to_edge") == std::string::npos);
}

// vs_3_0 texldl (Anno 1404's water displacement): the vertex function takes
// the sampler's texture and sampler state, rather than naming an undeclared tx0.
static void test_vertex_texture_fetch() {
    const uint32_t words[] = {0xfffe0300u,                           // vs_3_0
                              0x0200001fu, 0x80000000u, 0x900f0000u, // dcl_position v0
                              0x0200001fu, 0x90000000u, 0xa00f0800u, // dcl_2d s0
                              0x0200001fu, 0x80000000u, 0xe00f0000u, // dcl_position o0
                              0x0300005fu, 0x800f0000u, 0x90e40000u,
                              0xa0e40800u,                           // texldl r0, v0, s0
                              0x02000001u, 0xe00f0000u, 0x80e40000u, // mov o0, r0
                              0x0000ffffu};
    std::vector<uint8_t> code(sizeof words);
    std::memcpy(code.data(), words, sizeof words);
    const d9sh::Program &p = d9sh::program_for(code);
    CHECK(p.ok && !p.pixel);
    std::string msl, why;
    CHECK(d9msl::vertex_source(p, &msl, &why));
    CHECK(msl.find("texture2d<float> tx0 [[texture(0)]]") != std::string::npos &&
          msl.find("sampler sm0 [[sampler(0)]]") != std::string::npos);
    // D3DRS_DEPTHBIAS is an absolute depth offset: the vertex output adds it
    // (halfpix.z, times w) rather than Metal's format-relative constant bias.
    CHECK(msl.find("o.pos.z += P.halfpix.z * opos.w;") != std::string::npos);
    if (!p.ok || msl.empty())
        std::fprintf(stderr, "vertex texture fetch: %s\n", p.ok ? why.c_str() : p.why.c_str());
}

// SetStreamSourceFreq (slot 102) keeps each stream's instancing setting for
// the draw that repeats per instance; GetStreamSourceFreq (103) reads it back.
// Both bits at once, a zero setting and a ninth stream are invalid calls.
static void test_stream_frequency() {
    ComObj *dev = com_new(K_D3D9DEVICE);
    dev->d3d_version = 9;
    uint32_t dv = d9_api_view(dev, IF_D3DDEVICE9);
    CHECK(call_method(dv, 103, {0, sc(0x10)}) == 0 && rd32(sc(0x10)) == 1);
    CHECK(call_method(dv, 102, {0, 0x40000000u | 25}) == 0);
    CHECK(call_method(dv, 102, {1, 0x80000000u | 1}) == 0);
    CHECK(call_method(dv, 103, {0, sc(0x10)}) == 0 && rd32(sc(0x10)) == (0x40000000u | 25));
    CHECK(call_method(dv, 103, {1, sc(0x10)}) == 0 && rd32(sc(0x10)) == (0x80000000u | 1));
    CHECK(call_method(dv, 102, {1, 0xc0000001u}) == 0x8876086cu);
    CHECK(call_method(dv, 102, {1, 0}) == 0x8876086cu);
    CHECK(call_method(dv, 102, {8, 1}) == 0x8876086cu);
    call_method(dv, 2);
}

// 16x16 RGB from zlib: dynamic Huffman codes, and rows using all five filters.
static const uint8_t k_png_fixture[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x10, 0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x91, 0x68,
    0x36, 0x00, 0x00, 0x02, 0x73, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x85, 0x91, 0x41, 0x48, 0x93,
    0x61, 0x1c, 0xc6, 0xbf, 0xf5, 0x64, 0x6f, 0xfe, 0xe7, 0x36, 0x37, 0x37, 0x61, 0xec, 0x9b, 0x73,
    0x7e, 0xc9, 0x5e, 0x3e, 0x9a, 0xb2, 0x62, 0x35, 0x72, 0xf4, 0x99, 0xc6, 0x0e, 0xca, 0x10, 0x69,
    0x81, 0x30, 0x86, 0xb5, 0x59, 0xb0, 0x8b, 0x18, 0x11, 0x1d, 0xa2, 0x43, 0x65, 0x22, 0x5e, 0x4c,
    0x2a, 0x22, 0x06, 0x8b, 0xb0, 0xac, 0x0c, 0x3b, 0x94, 0x9a, 0x92, 0xd0, 0x21, 0x08, 0x89, 0x05,
    0xdd, 0xc4, 0xcc, 0x93, 0x95, 0x4d, 0xca, 0x40, 0x8b, 0x72, 0x6b, 0x2c, 0xf7, 0x35, 0x21, 0xe8,
    0x10, 0xbc, 0x3c, 0xfc, 0xfe, 0xcf, 0xe5, 0xe5, 0xc7, 0x23, 0x08, 0x02, 0x37, 0x96, 0xf0, 0x1a,
    0xe2, 0x7b, 0x0d, 0xfc, 0xb0, 0x99, 0x1f, 0xb5, 0xf2, 0x93, 0x55, 0xfc, 0xac, 0xc4, 0xfb, 0x39,
    0xbf, 0xe9, 0xe6, 0xa3, 0x7b, 0xf8, 0xb3, 0xfd, 0x3c, 0xe5, 0xe7, 0x8b, 0x87, 0xf8, 0x6a, 0x80,
    0xe7, 0x5b, 0xb9, 0x06, 0x76, 0x6e, 0xcc, 0x32, 0x63, 0x9e, 0x15, 0xf2, 0x07, 0x2b, 0x72, 0xc3,
    0x5f, 0xfc, 0xa7, 0x6f, 0x28, 0xf2, 0x36, 0xd8, 0x05, 0xb8, 0x18, 0xac, 0x7a, 0x48, 0x16, 0xd4,
    0x8a, 0x70, 0x48, 0x70, 0xca, 0x58, 0xf0, 0x60, 0xd1, 0x87, 0x65, 0x05, 0xf3, 0x01, 0x2c, 0x05,
    0xf1, 0x21, 0x04, 0x47, 0x18, 0xce, 0x28, 0x6c, 0x71, 0xec, 0x38, 0x60, 0x26, 0xa6, 0x27, 0xd1,
    0x44, 0x06, 0x0b, 0x09, 0x56, 0xb2, 0x89, 0x54, 0x5e, 0x4d, 0xcd, 0x12, 0xf9, 0x5d, 0x54, 0x2f,
    0xd3, 0xae, 0x3a, 0x72, 0x79, 0xc8, 0x37, 0x41, 0xc3, 0x53, 0x34, 0x3b, 0x33, 0xb0, 0xf0, 0x7c,
    0x7b, 0xe1, 0x87, 0x1c, 0x83, 0x4e, 0x8f, 0x9c, 0x05, 0x3b, 0x45, 0xe8, 0x44, 0xe4, 0x44, 0x2c,
    0x89, 0x28, 0x51, 0xe1, 0xcb, 0x66, 0x06, 0x0b, 0xec, 0x50, 0x4f, 0x9d, 0x28, 0x18, 0x86, 0x78,
    0xf5, 0xb5, 0x56, 0x4f, 0xa2, 0xbb, 0x29, 0x39, 0x74, 0xe4, 0xf2, 0x78, 0x57, 0xff, 0xdc, 0x99,
    0xc1, 0x4c, 0xdf, 0x63, 0xfb, 0x8d, 0xe9, 0xc6, 0xfb, 0x33, 0xb1, 0xe9, 0xe1, 0xbe, 0x57, 0x23,
    0x0f, 0x16, 0xc6, 0x52, 0x9f, 0xdf, 0x7c, 0xcd, 0xcd, 0x99, 0xf4, 0x6f, 0xbd, 0x1a, 0xd3, 0x23,
    0x6e, 0xcc, 0xc9, 0xc6, 0x0d, 0xb9, 0x90, 0x56, 0xb9, 0xc8, 0x8b, 0xff, 0x34, 0x91, 0x62, 0xa3,
    0x4a, 0x4b, 0x0c, 0xf6, 0x2d, 0x69, 0x9b, 0x84, 0x5a, 0x19, 0x61, 0x0f, 0x22, 0x3e, 0xc4, 0x14,
    0x44, 0x02, 0x88, 0x05, 0x71, 0x22, 0x84, 0x44, 0x18, 0x77, 0xa3, 0x48, 0xc4, 0xa1, 0xbf, 0x64,
    0x26, 0x53, 0x35, 0x69, 0x25, 0x32, 0xbb, 0xc8, 0x2a, 0x13, 0xd5, 0x51, 0x85, 0x87, 0xde, 0x79,
    0x29, 0xed, 0xa3, 0x35, 0x3f, 0x65, 0x15, 0xfa, 0xd6, 0x4c, 0xe9, 0x00, 0x65, 0x5a, 0x06, 0x2a,
    0x5e, 0x53, 0x59, 0xbb, 0x2a, 0x9d, 0x65, 0x30, 0xe8, 0x91, 0xb5, 0x80, 0x89, 0xd0, 0x4a, 0xc8,
    0xcb, 0xd0, 0x7a, 0xc0, 0x7c, 0xc8, 0x2a, 0x30, 0x28, 0x85, 0x64, 0x0a, 0xb4, 0x61, 0xe4, 0x37,
    0x53, 0x11, 0xaa, 0x6a, 0x78, 0xbd, 0xab, 0xbb, 0x91, 0x8f, 0xb7, 0xbb, 0x33, 0xd1, 0x7d, 0x8d,
    0xa7, 0x1b, 0xfa, 0x7a, 0xfd, 0xa9, 0xeb, 0x1a, 0xd3, 0x08, 0x75, 0x3c, 0x35, 0x24, 0x67, 0xcb,
    0xdf, 0xcf, 0x5b, 0xe4, 0x95, 0xaa, 0x9e, 0x6c, 0x6c, 0xb2, 0xac, 0xeb, 0x97, 0x3d, 0xde, 0xa4,
    0x71, 0x2a, 0x9b, 0x4b, 0x07, 0xff, 0xff, 0xce, 0x15, 0x41, 0x95, 0x76, 0x30, 0x38, 0x55, 0x69,
    0xfb, 0xd6, 0xd2, 0x31, 0x55, 0xba, 0x53, 0xc1, 0x71, 0x55, 0x3a, 0x12, 0xc2, 0xad, 0x30, 0x6e,
    0x47, 0x31, 0x1c, 0x87, 0xa5, 0xd5, 0x5c, 0xb0, 0x24, 0x2f, 0x55, 0x4c, 0x91, 0xde, 0x4f, 0x4c,
    0xa1, 0xca, 0x17, 0xb4, 0x1c, 0xa0, 0x95, 0x16, 0x5a, 0x0f, 0xd2, 0x4a, 0x3b, 0xad, 0x87, 0x68,
    0xb5, 0x63, 0x80, 0x85, 0xa9, 0xb2, 0x93, 0x58, 0x74, 0x6b, 0xe9, 0x52, 0x75, 0xe9, 0xb4, 0x88,
    0x1a, 0x09, 0x1b, 0x51, 0xb8, 0x3d, 0x28, 0xf5, 0x21, 0xa7, 0x20, 0x1d, 0x28, 0x2c, 0x5d, 0x1a,
    0x82, 0x3b, 0x5c, 0xe8, 0x75, 0x51, 0xc1, 0xfd, 0x84, 0x1f, 0x9c, 0x1c, 0x6a, 0x9b, 0xce, 0x1c,
    0x9b, 0x89, 0x9d, 0xba, 0x97, 0xba, 0x38, 0xea, 0xbd, 0x3a, 0x96, 0xbc, 0x73, 0x85, 0x4d, 0x24,
    0x7a, 0x5e, 0x26, 0xe7, 0xe7, 0x2e, 0x34, 0x7d, 0xea, 0x7d, 0xb8, 0x31, 0x68, 0xa6, 0xb5, 0xf3,
    0xb6, 0xef, 0x1f, 0x77, 0xff, 0x6c, 0xfb, 0x0d, 0xa4, 0xc8, 0xe6, 0x2d, 0x0c, 0xe7, 0xfc, 0xe3,
    0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
};
static void test_png_textures() {
    ComObj *dev = com_new(K_D3D9DEVICE);
    dev->d3d_version = 9;
    uint32_t dv = d9_api_view(dev, IF_D3DDEVICE9);
    const uint32_t size = sizeof k_png_fixture;
    uint32_t src = sc(0x1000), info = sc(0x800), out = sc(0x900);
    std::memcpy(gm_ptr(src), k_png_fixture, size);
    CHECK(call("D3DXGetImageInfoFromFileInMemory", {src, size, info}) == 0);
    CHECK(rd32(info) == 16 && rd32(info + 4) == 16 && rd32(info + 16) == 22 &&
          rd32(info + 20) == 3 && rd32(info + 24) == 3);
    CHECK(call("D3DXCreateTextureFromFileInMemoryEx",
               {dv, src, size, 0, 0, 1, 0, 21, 1, 3, 3, 0, 0, 0, out}) == 0);
    uint32_t from_view = rd32(out);
    ComObj *from = com_this(from_view);
    ComObj *level = from ? com_get(from->surfaces[0]) : nullptr;
    CHECK(level && level->blob.size() == 16 * 16 * 4);
    if (level) {
        const uint8_t *last = level->blob.data() + (15 * 16 + 15) * 4,
                      *inner = level->blob.data() + (7 * 16 + 3) * 4;
        CHECK(last[0] == 79 && last[1] == 248 && last[2] == 44 && last[3] == 255);
        CHECK(inner[0] == 187 && inner[1] == 196 && inner[2] == 72);
    }
    // A damaged stream is refused instead of read past its end.
    CHECK(call("D3DXCreateTextureFromFileInMemoryEx",
               {dv, src, 300, 0, 0, 1, 0, 21, 1, 3, 3, 0, 0, 0, out}) == 0x88760b59u);
    // UpdateTexture hands the pixels to a second texture of the same shape.
    CHECK(call_method(dv, 23, {16, 16, 1, 0, 21, 0, out, 0}) == 0);
    uint32_t to_view = rd32(out);
    CHECK(call_method(dv, 31, {from_view, to_view}) == 0);
    ComObj *to = com_this(to_view);
    ComObj *copied = to ? com_get(to->surfaces[0]) : nullptr;
    CHECK(level && copied && copied->blob == level->blob);
    if (to)
        com_release(to);
    if (from)
        com_release(from);
    com_release(dev);
}
static void test_resources() {
    ComObj *dev = com_new(K_D3D9DEVICE);
    dev->d3d_version = 9;
    uint32_t dv = d9_api_view(dev, IF_D3DDEVICE9), base = com_live_count();
    uint32_t src = sc(0x1000), info = sc(0x800), out = sc(0x900);
    dds(src, 4);
    wr32(info + 28, 0xdeadbeef);
    CHECK(call("D3DXGetImageInfoFromFileInMemory", {src, 192, info}) == 0);
    CHECK(rd32(info) == 4 && rd32(info + 4) == 4 && rd32(info + 16) == 21 && rd32(info + 20) == 3 &&
          rd32(info + 24) == 4 && rd32(info + 28) == 0xdeadbeef);
    CHECK(call("D3DXGetImageInfoFromFileInMemory", {src, 191, info}) == 0x88760b59u);
    CHECK(call("D3DXCreateTextureFromFileInMemoryEx", {dv, src, 192, 0xffffffff, 0xffffffff, 1, 0,
                                                       0xffffffff, 1, 3, 3, 0, info, 0, out}) == 0);
    uint32_t tex = rd32(out);
    ComObj *t = com_this(tex);
    CHECK(t && t->surfaces.size() == 1);
    ComObj *s = t ? com_get(t->surfaces[0]) : nullptr;
    CHECK(s && s->blob.size() == 64 && !std::memcmp(s->blob.data(), gm_ptr(src + 128), 64));
    uint32_t sv = d9_api_view(s, IF_D3DSURFACE9);
    CHECK(call("D3DXSaveSurfaceToFileInMemory", {out, 4, sv, 0, 0}) == 0);
    uint32_t buf = rd32(out);
    CHECK(call_method(buf, 4) == 192);
    uint32_t data = call_method(buf, 3);
    CHECK(rd32(data) == 0x20534444 && rd32(data + 128 + 60) == 0xff00000f);
    call_method(buf, 2);
    CHECK(call("D3DXLoadSurfaceFromSurface", {sv, 0, 0, sv, 0, 0, 1, 0}) == 0);
    CHECK(call("D3DXCreateTextureFromFileInMemoryEx",
               {dv, src, 192, 8, 8, 1, 0, 21, 1, 3, 3, 0, 0, 0, out}) == 0);
    ComObj *resized = com_this(rd32(out));
    CHECK(resized && resized->width == 8);
    if (resized)
        com_release(resized);
    CHECK(call("D3DXCreateTextureFromFileInMemoryEx",
               {dv, src, 192, 4, 4, 0, 0, 21, 1, 3, 0xffffffff, 0, 0, 0, out}) == 0);
    ComObj *mipped = com_this(rd32(out));
    CHECK(mipped && mipped->surfaces.size() == 3);
    if (mipped) {
        CHECK(com_get(mipped->surfaces[2])->blob.size() == 4);
        com_release(mipped);
    }
    // A DXT1 red block is decoded into real A8R8G8B8 texels, with generated mips.
    dds(src, 4);
    wr32(src + 80, 4);
    wr32(src + 84, 0x31545844);
    wr32(src + 128, 0x0000f800);
    wr32(src + 132, 0);
    CHECK(call("D3DXCreateTextureFromFileInMemoryEx",
               {dv, src, 136, 4, 4, 0, 0, 21, 1, 3, 3, 0, 0, 0, out}) == 0);
    ComObj *decoded = com_this(rd32(out));
    CHECK(decoded && decoded->surfaces.size() == 3);
    if (decoded) {
        for (uint32_t id : decoded->surfaces) {
            ComObj *level = com_get(id);
            uint32_t pixel;
            std::memcpy(&pixel, level->blob.data(), 4);
            CHECK(pixel == 0xffff0000u);
        }
        com_release(decoded);
    }
    com_release(t);
    CHECK(com_live_count() == base);
    dds(src, 2, true);
    CHECK(call("D3DXCreateCubeTextureFromFileInMemoryEx",
               {dv, src, 224, 2, 1, 0, 21, 1, 3, 3, 0, 0, 0, out}) == 0);
    t = com_this(rd32(out));
    CHECK(t && t->surfaces.size() == 6);
    if (t) {
        for (unsigned face = 0; face < 6; ++face) {
            s = com_get(t->surfaces[face]);
            CHECK(s && s->blob.size() == 16);
            uint32_t pixel = 0;
            if (s)
                std::memcpy(&pixel, s->blob.data(), 4);
            CHECK(pixel == (0xff000000u | face << 16));
        }
        com_release(t);
    }
    CHECK(com_live_count() == base);
    uint32_t profile = call("D3DXGetPixelShaderProfile", {dv});
    CHECK(gm_str(profile) == "ps_3_0");
    CHECK(call("D3DXGetPixelShaderProfile", {dv}) == profile);
    CHECK(gm_str(call("D3DXGetVertexShaderProfile", {dv})) == "vs_3_0");
    // Unsupported volume creation fails with a cleared object output
    // and the published argument count, preventing guest stack corruption.
    CHECK(call("D3DXCreateVolumeTextureFromFileInMemoryEx",
               {dv, src, 224, 2, 2, 1, 1, 0, 21, 1, 3, 3, 0, 0, 0, out}) == 0x80004001u &&
          rd32(out) == 0);
    // A font has real metrics and draws pixels into a real native surface.
    uint32_t fd = sc(0xa00);
    gm_zero(fd, 88);
    wr32(fd, 16);
    wr32(fd + 8, 400);
    CHECK(call("D3DXCreateFontIndirectW", {dv, fd, out}) == 0);
    uint32_t font = rd32(out);
    CHECK(dev->refs == 2);
    CHECK(call_method(font, 5, {info}) == 0 && rd32(info) == 16);
    CHECK(call_method(font, 7, {info}) == 1 && rd32(info) > 0);
    ComObj *target = d9_api_surface(dev, 64, 32, 21, 0, 0, 0);
    dev->render_target = target->id;
    uint32_t text = sc(0xb00), rp = sc(0xb80);
    wr16(text, 'A');
    wr16(text + 2, 0);
    gm_zero(rp, 16);
    wr32(rp + 8, 64);
    wr32(rp + 12, 32);
    CHECK(call_method(font, 15, {0, text, 1, rp, 0x20, 0xffff0000}) > 0);
    bool red = false;
    for (size_t i = 0; i < target->blob.size(); i += 4)
        red |= target->blob[i + 2] > 0;
    CHECK(red);
    CHECK(call_method(font, 15, {0, text, 1, rp, 0x420, 0xffffffff}) > 0 && rd32(rp + 8) > 0 &&
          rd32(rp + 12) > 0);
    CHECK(call_method(font, 9, {1, out, 0, 0}) == 0x80004001u && rd32(out) == 0);
    call_method(font, 2);
    CHECK(dev->refs == 1);
    com_release(target);
    dev->render_target = 0;
    // The empty compiled effect tests real parsing and retained device lifetime.
    gm_zero(src, 32);
    wr32(src, 0xfeff0901);
    uint32_t err = sc(0x904);
    CHECK(call("D3DXCreateEffect", {dv, src, 32, 0, 0, 0, 0, out, err}) == 0 && rd32(err) == 0);
    uint32_t effect = rd32(out);
    CHECK(dev->refs == 2);
    CHECK(call_method(effect, 3, {info}) == 0 && rd32(info + 4) == 0 && rd32(info + 8) == 0);
    call_method(effect, 2);
    CHECK(dev->refs == 1);
    CHECK(call("D3DXCreateEffect", {dv, src, 12, 0, 0, 0, 0, out, err}) == 0x88760b59u &&
          rd32(out) == 0);
    buf = rd32(err);
    CHECK(buf != 0);
    if (buf)
        call_method(buf, 2);
    gm_put_str(src, "technique T {}", 64);
    uint32_t hr = call("D3DXCreateEffectCompiler", {src, 14, 0, 0, 0, out, err});
    CHECK(hr == (d3dx9_hlsl_available() ? 0 : 0x80004001u));
    if (!hr) {
        uint32_t compiler = rd32(out);
        CHECK(call_method(compiler, 3, {info}) == 0 && rd32(info + 8) == 1);
        CHECK(call_method(compiler, 59, {0, out, err}) == 0);
        buf = rd32(out);
        CHECK(buf && rd32(call_method(buf, 3)) == 0xfeff0901);
        if (buf)
            call_method(buf, 2);
        call_method(compiler, 2);
    }
    buf = rd32(err);
    if (buf)
        call_method(buf, 2);
    CHECK(com_live_count() == base);
    com_release(dev);
}
static unsigned include_opens = 0, include_closes = 0;
static void include_open(X86 *c) {
    CHECK(gm_str(arg(c, 2)) == "color.fx" && arg(c, 1) == 0 &&
          (arg(c, 3) == 0 || arg(c, 3) == sc(0x5000)));
    wr32(arg(c, 4), sc(0x6000));
    wr32(arg(c, 5), uint32_t(std::strlen((char *)gm_ptr(sc(0x6000)))));
    ++include_opens;
    set_eax(c, 0);
    c->r[R_EBX] = 0xbad;
}
static void include_close(X86 *c) {
    CHECK(arg(c, 1) == sc(0x6000));
    ++include_closes;
    set_eax(c, 0);
}
// Anno 1404's ocean: its include handler answers "../include/noise.fxh" with
// S_OK and no bytes, which D3DX compiles as an empty file, and its Fresnel
// term folds pow(0, 2) and a division by zero in shader model 3 code that
// fxc only warns about.
static int empty_opens = 0, empty_closes = 0;
static void include_open_empty(X86 *c) {
    wr32(arg(c, 4), 0);
    wr32(arg(c, 5), 0);
    ++empty_opens;
    set_eax(c, 0);
}
static void include_close_empty(X86 *c) {
    ++empty_closes;
    set_eax(c, 0);
}
static void test_compiler_fxc_compat() {
    if (!d3dx9_hlsl_available())
        return;
    const char *source =
        "#include \"../include/noise.fxh\"\n"
        "float fresnel(const float n) { float r0 = pow(1.0 - n, 2.0) / pow(1.0 + n, 2.0); "
        "return r0; }\n"
        "float4 PS() : COLOR { return fresnel(1.0) + fresnel(-1.0) * 0.0; }\n"
        "technique T { pass P { StencilEnable = 1; StencilPass = REPLACE; "
        "AlphaFunc = GREATER; PixelShader = compile ps_3_0 PS(); } }";
    gm_put_str(sc(0x5000), source, 2048);
    uint32_t table = sc(0x6600), object = table + 16, out = sc(0x7000), err = out + 4;
    wr32(table, imports_alloc_trampoline("test-d3dx", "OpenEmpty", include_open_empty, 6));
    wr32(table + 4, imports_alloc_trampoline("test-d3dx", "CloseEmpty", include_close_empty, 2));
    wr32(object, table);
    uint32_t hr = call("D3DXCreateEffectCompiler",
                       {sc(0x5000), uint32_t(std::strlen(source)), 0, object, 0, out, err});
    if (hr && rd32(err))
        std::fprintf(stderr, "effect compiler %08x: %s\n", hr,
                     gm_str(call_method(rd32(err), 3)).c_str());
    CHECK(hr == 0);
    CHECK(empty_opens == 1 && empty_closes == 1);
    if (rd32(out))
        call_method(rd32(out), 2);
    if (rd32(err))
        call_method(rd32(err), 2);
}

// An initialised static const and an uninitialised parameter, as Anno 1404's
// projected-grid ocean uses them: the static's value has to reach the vertex
// shader (vkd3d keeps it as a uniform with a constant-table default, where
// fxc folds it into a literal), and the parameter starts at zero.
static bool vs_has_value(const D9Pipeline &pl, const float v[4]) {
    const d9sh::Program &vs = d9sh::program_for(pl.vs.vec());
    for (const auto &def : vs.defs)
        if (!std::memcmp(def.second.data(), v, 16))
            return true;
    for (int r = 0; r < 256; ++r)
        if (!std::memcmp(pl.vconst[r], v, 16))
            return true;
    return false;
}
static void test_compiler_static_defaults() {
    if (!d3dx9_hlsl_available())
        return;
    ComObj *dev = com_new(K_D3D9DEVICE);
    dev->d3d_version = 9;
    uint32_t dv = d9_api_view(dev, IF_D3DDEVICE9), out = sc(0x7000), err = out + 4;
    const char *source =
        "static const float4 kScale = float4(1.5, 2.5, 3.5, 4.5);\n"
        "float4 Unset;\n"
        "float4 VS(float4 p : POSITION) : POSITION { return p * kScale + Unset; }\n"
        "float4 PS() : COLOR { return 1; }\n"
        "technique T { pass P { VertexShader = compile vs_2_0 VS(); "
        "PixelShader = compile ps_2_0 PS(); } }";
    gm_put_str(sc(0x5000), source, 2048);
    uint32_t hr = call("D3DXCreateEffectCompiler",
                       {sc(0x5000), uint32_t(std::strlen(source)), 0, 0, 0, out, err});
    CHECK(hr == 0);
    uint32_t compiler = rd32(out);
    if (!compiler)
        return;
    CHECK(call_method(compiler, 59, {0, out, err}) == 0);
    uint32_t buffer = rd32(out);
    if (buffer) {
        uint32_t bytes = call_method(buffer, 3), n = call_method(buffer, 4);
        CHECK(call("D3DXCreateEffect", {dv, bytes, n, 0, 0, 0, 0, out, err}) == 0);
        if (uint32_t effect = rd32(out)) {
            CHECK(call_method(effect, 58, {call_method(effect, 12, {0})}) == 0);
            CHECK(call_method(effect, 63, {sc(0x7100), 0}) == 0);
            CHECK(call_method(effect, 64, {0}) == 0);
            const float scale[4] = {1.5f, 2.5f, 3.5f, 4.5f};
            CHECK(vs_has_value(d9_pipeline(dev->id), scale));
            // Unset reads zero: its value block exists and is zero.
            gm_put_str(sc(0x7200), "Unset", 16);
            uint32_t unset = call_method(effect, 9, {0, sc(0x7200)});
            CHECK(unset != 0 && call_method(effect, 35, {unset, sc(0x7300)}) == 0 &&
                  rd32(sc(0x7300)) == 0 && rd32(sc(0x730c)) == 0);
            call_method(effect, 66);
            call_method(effect, 67);
            call_method(effect, 2);
        }
        call_method(buffer, 2);
    }
    call_method(compiler, 2);
}

// Unchanged parameters are not copied again on a commit, so whatever else
// writes the registers has to make the next bind a full one.
static void test_commit_skips_only_what_still_holds() {
    if (!d3dx9_hlsl_available())
        return;
    ComObj *dev = com_new(K_D3D9DEVICE);
    dev->d3d_version = 9;
    uint32_t dv = d9_api_view(dev, IF_D3DDEVICE9), out = sc(0x7000), err = out + 4;
    const char *source =
        "float4 A; float4 B;\n"
        "float4 VS(float4 p : POSITION) : POSITION { return p * A + B; }\n"
        "float4 VS2(float4 p : POSITION) : POSITION { return p * B + A; }\n"
        "float4 PS() : COLOR { return 1; }\n"
        "technique T { pass P { VertexShader = compile vs_2_0 VS(); "
        "PixelShader = compile ps_2_0 PS(); } pass Q { VertexShader = compile vs_2_0 VS2(); "
        "PixelShader = compile ps_2_0 PS(); } }";
    gm_put_str(sc(0x5000), source, 2048);
    CHECK(call("D3DXCreateEffectCompiler",
               {sc(0x5000), uint32_t(std::strlen(source)), 0, 0, 0, out, err}) == 0);
    uint32_t compiler = rd32(out);
    if (!compiler)
        return;
    CHECK(call_method(compiler, 59, {0, out, err}) == 0);
    uint32_t buffer = rd32(out);
    if (buffer) {
        uint32_t bytes = call_method(buffer, 3), n = call_method(buffer, 4);
        CHECK(call("D3DXCreateEffect", {dv, bytes, n, 0, 0, 0, 0, out, err}) == 0);
        if (uint32_t effect = rd32(out)) {
            D9Pipeline &pl = d9_pipeline(dev->id);
            gm_put_str(sc(0x7200), "A", 16);
            gm_put_str(sc(0x7210), "B", 16);
            uint32_t a = call_method(effect, 9, {0, sc(0x7200)});
            uint32_t b = call_method(effect, 9, {0, sc(0x7210)});
            CHECK(a != 0 && b != 0);
            auto set_vector = [&](uint32_t h, float x, float y, float z, float w) {
                const float v[4] = {x, y, z, w};
                for (uint32_t i = 0; i < 4; ++i) {
                    uint32_t bits;
                    std::memcpy(&bits, &v[i], 4);
                    wr32(sc(0x7300) + 4 * i, bits);
                }
                CHECK(call_method(effect, 34, {h, sc(0x7300)}) == 0);
            };
            auto holds = [&](float x, float y, float z, float w) {
                d3d9_queue_drain();
                const float v[4] = {x, y, z, w};
                for (int r = 0; r < 256; ++r)
                    if (!std::memcmp(pl.vconst[r], v, 16))
                        return r;
                return -1;
            };
            CHECK(call_method(effect, 58, {call_method(effect, 12, {0})}) == 0);
            pl.vconst[200][0] = 77.0f; // End puts back what Begin found
            set_vector(a, 1, 2, 3, 4);
            set_vector(b, 5, 6, 7, 8);
            CHECK(call_method(effect, 63, {sc(0x7100), 0}) == 0);
            CHECK(call_method(effect, 64, {0}) == 0);
            int ra = holds(1, 2, 3, 4), rb = holds(5, 6, 7, 8);
            CHECK(ra >= 0 && rb >= 0);
            // A commit copies what changed and leaves the rest.
            set_vector(a, 9, 10, 11, 12);
            CHECK(call_method(effect, 65) == 0);
            CHECK(holds(9, 10, 11, 12) == ra && holds(5, 6, 7, 8) == rb);
            // Somebody else writing the registers makes the next bind a full one.
            const uint32_t zeros = sc(0x7400);
            for (uint32_t i = 0; i < 4; ++i)
                wr32(zeros + 4 * i, 0);
            CHECK(call_method(dv, 94, {uint32_t(rb), zeros, 1}) == 0);
            CHECK(holds(5, 6, 7, 8) < 0);
            CHECK(call_method(effect, 65) == 0);
            CHECK(holds(5, 6, 7, 8) == rb && holds(9, 10, 11, 12) == ra);
            // So does another shader of the same effect.
            CHECK(call_method(effect, 66) == 0);
            CHECK(call_method(effect, 64, {1}) == 0);
            CHECK(call_method(effect, 66) == 0);
            CHECK(call_method(effect, 64, {0}) == 0);
            CHECK(holds(5, 6, 7, 8) == rb && holds(9, 10, 11, 12) == ra);
            // End restores what Begin found, and the bind after it starts over.
            CHECK(call_method(effect, 66) == 0);
            CHECK(call_method(effect, 67) == 0);
            d3d9_queue_drain();
            CHECK(pl.vconst[200][0] == 77.0f);
            CHECK(holds(5, 6, 7, 8) != rb);
            CHECK(call_method(effect, 63, {sc(0x7100), 0}) == 0);
            CHECK(call_method(effect, 64, {0}) == 0);
            CHECK(holds(5, 6, 7, 8) == rb && holds(9, 10, 11, 12) == ra);
            call_method(effect, 66);
            call_method(effect, 67);
            call_method(effect, 2);
        }
        call_method(buffer, 2);
    }
    call_method(compiler, 2);
}

static void test_compiler() {
    if (!d3dx9_hlsl_available())
        return;
    ComObj *dev = com_new(K_D3D9DEVICE);
    dev->d3d_version = 9;
    uint32_t dv = d9_api_view(dev, IF_D3DDEVICE9), out = sc(0x7000), err = out + 4;
    const char *source =
        "#include \"color.fx\"\ntexture Tex; "
        "sampler Sam = sampler_state { Texture = <Tex>; MinFilter = LINEAR; "
        "AddressU = CLAMP; }; "
        "float4 PS(float2 uv: TEXCOORD0): COLOR { return tex2D(Sam, uv) * Color; } "
        "float4 VS(float4 p: POSITION): POSITION { return p * 2.0 + Color * 0.01; } "
        "stateblock GUI = stateblock_state { ZWRITEENABLE = FALSE; "
        "ALPHABLENDENABLE = TRUE; SRCBLEND = SRCALPHA; CULLMODE = CW; }; technique T "
        "{ pass P { StateBlock = <GUI>; VertexShader = compile vs_2_0 VS(); "
        "PixelShader = compile ps_2_0 PS(); } pass Q { StateBlock = <GUI>; "
        "VertexShader = compile vs_2_0 VS(); PixelShader = compile ps_2_0 PS(); } }";
    gm_put_str(sc(0x5000), source, 1024);
    gm_put_str(sc(0x6000), "float4 Color = float4(RED,0.5,0.75,1);", 512);
    gm_put_str(sc(0x6400), "RED", 32);
    gm_put_str(sc(0x6420), "0.25", 32);
    wr32(sc(0x6500), sc(0x6400));
    wr32(sc(0x6504), sc(0x6420));
    wr32(sc(0x6508), 0);
    wr32(sc(0x650c), 0);
    uint32_t table = sc(0x6600), object = table + 16;
    wr32(table, imports_alloc_trampoline("test-d3dx", "Open", include_open, 6));
    wr32(table + 4, imports_alloc_trampoline("test-d3dx", "Close", include_close, 2));
    wr32(object, table);
    uint32_t ebx = g_cpu.r[R_EBX];
    uint32_t hr = call("D3DXCreateEffectCompiler", {sc(0x5000), uint32_t(std::strlen(source)),
                                                    sc(0x6500), object, 0, out, err});
    if (hr && rd32(err)) {
        uint32_t diagnostic = rd32(err);
        std::fprintf(stderr, "effect compiler %08x: %s\n", hr,
                     gm_str(call_method(diagnostic, 3)).c_str());
    }
    CHECK(hr == 0);
    CHECK(include_opens == 1 && include_closes == 1 && g_cpu.r[R_EBX] == ebx);
    uint32_t compiler = rd32(out), diagnostic = rd32(err);
    if (diagnostic)
        call_method(diagnostic, 2);
    CHECK(compiler != 0);
    if (compiler) {
        CHECK(call_method(compiler, 59, {0, out, err}) == 0);
        uint32_t buffer = rd32(out);
        CHECK(buffer != 0);
        if (buffer) {
            uint32_t bytes = call_method(buffer, 3), n = call_method(buffer, 4);
            CHECK(n > 32 && rd32(bytes) == 0xfeff0901);
            CHECK(call("D3DXCreateEffect", {dv, bytes, n, 0, 0, 0, 0, out, err}) == 0);
            uint32_t effect = rd32(out);
            CHECK(effect != 0);
            if (effect) {
                ComObj *tex = com_new(K_D3D9TEXTURE);
                uint32_t texture = d9_api_view(tex, IF_D3DTEXTURE9);
                gm_put_str(sc(0x7200), "Tex", 16);
                uint32_t parameter = call_method(effect, 9, {0, sc(0x7200)});
                CHECK(parameter != 0);
                CHECK(call_method(effect, 52, {parameter, texture}) == 0);
                uint32_t technique = call_method(effect, 12, {0});
                CHECK(technique != 0);
                CHECK(call_method(effect, 58, {technique}) == 0);
                CHECK(call_method(effect, 63, {sc(0x7100), 0}) == 0 && rd32(sc(0x7100)) == 2);
                CHECK(call_method(effect, 64, {1}) == 0);
                CHECK(!d9_pipeline(dev->id).ps.empty());
                CHECK(!d9_pipeline(dev->id).vs.empty());
                CHECK(d9sh::program_for(d9_pipeline(dev->id).ps.vec()).defs.count(0) == 0);
                CHECK(d9sh::program_for(d9_pipeline(dev->id).vs.vec()).defs.count(0) == 0);
                CHECK(d9_pipeline(dev->id).rs_set[14] && d9_pipeline(dev->id).rs[14] == 0);
                CHECK(d9_pipeline(dev->id).rs_set[27] && d9_pipeline(dev->id).rs[27] == 1);
                CHECK(d9_pipeline(dev->id).rs[22] == 2);
                CHECK(d9_pipeline(dev->id).sampler_tex[0] == tex->id);
                CHECK(d9_pipeline(dev->id).sampler_state[0][1] == 3); // D3DTADDRESS_CLAMP
                CHECK(d9_pipeline(dev->id).sampler_state[0][6] == 2); // D3DTEXF_LINEAR
                call_method(effect, 66);
                call_method(effect, 67);
                CHECK(d9_pipeline(dev->id).rs[22] == 3);
                CHECK(d9_pipeline(dev->id).sampler_tex[0] == 0);
                CHECK(call_method(effect, 63, {sc(0x7100), 1}) == 0); // DONOTSAVESTATE
                CHECK(call_method(effect, 64, {1}) == 0);
                call_method(effect, 66);
                call_method(effect, 67);
                CHECK(d9_pipeline(dev->id).rs[22] == 2);
                call_method(effect, 2);
                com_release(tex);
            }
            call_method(buffer, 2);
        }
        call_method(compiler, 2);
    }
    com_release(dev);
}
// Optional independent Microsoft-DLL oracle packets remain private local
// inputs. Compare results numerically and check every call's stdcall cleanup.
static void test_reference(const char *input_path, const char *reference_path) {
    FILE *in = std::fopen(input_path, "rb"), *ref = std::fopen(reference_path, "rb");
    CHECK(in && ref);
    if (!in || !ref) {
        if (in)
            std::fclose(in);
        if (ref)
            std::fclose(ref);
        return;
    }
    uint32_t count = 0, expected_count = 0;
    CHECK(std::fread(&count, 4, 1, in) == 1 && std::fread(&expected_count, 4, 1, ref) == 1 &&
          count == expected_count && count < 10000);
    struct Test {
        char name[64];
        uint32_t argc, args[7], out, bytes;
        uint8_t memory[2048];
    };
    unsigned mismatches = 0;
    uint32_t data = sc(0x3000);
    for (unsigned i = 0; i < count; ++i) {
        Test t{};
        uint32_t ret = 0;
        uint8_t expected[2048];
        if (std::fread(&t, sizeof(t), 1, in) != 1 || std::fread(&ret, 4, 1, ref) != 1 ||
            std::fread(expected, sizeof(expected), 1, ref) != 1) {
            CHECK(false);
            break;
        }
        if (t.argc > 7 || t.out + t.bytes > 2048 || t.bytes % 4 || !std::memchr(t.name, 0, 64)) {
            CHECK(false);
            break;
        }
        std::memcpy(gm_ptr(data), t.memory, 2048);
        uint32_t sp = g_cpu.r[R_ESP];
        for (unsigned j = t.argc; j-- > 0;) {
            uint32_t a = t.args[j];
            if ((a & 0xfffff000u) == 0x80000000u)
                a = data + (a & 0xfff);
            g_cpu.r[R_ESP] -= 4;
            wr32(g_cpu.r[R_ESP], a);
        }
        g_cpu.r[R_ESP] -= 4;
        wr32(g_cpu.r[R_ESP], 0x00401000);
        CHECK(imports_dispatch(&g_cpu, tramp("d3dx9_40.dll", t.name)));
        CHECK(g_cpu.r[R_ESP] == sp && g_cpu.eip == 0x00401000);
        g_cpu.r[R_ESP] = sp;
        uint32_t actual = g_cpu.r[R_EAX] ? g_cpu.r[R_EAX] - data : 0xffffffffu;
        CHECK(actual == ret);
        for (unsigned j = 0; j < t.bytes; j += 4) {
            float a = value(data + t.out + j), b;
            std::memcpy(&b, expected + t.out + j, 4);
            bool ok = std::isnan(a) && std::isnan(b);
            ok |= a == b || std::abs(a - b) <= 2e-5f * std::max(1.f, std::abs(b));
            ++g_checks;
            if (!ok) {
                ++g_failures;
                if (mismatches++ < 12)
                    std::fprintf(stderr, "oracle %u %s[%u]: %.9g expected %.9g\n", i, t.name, j / 4,
                                 a, b);
            }
        }
    }
    std::fclose(in);
    std::fclose(ref);
    std::printf("Microsoft D3DX9_40 oracle: %u cases, %u differing floats\n", count, mismatches);
}
int main(int argc, char **argv) {
    // These read the pipeline and probe bad arguments directly, so they start
    // with the game's device thread off and turn it on where they test it.
    if (!getenv("RECOMP_D3D9_DEFERRED"))
        os_setenv("RECOMP_D3D9_DEFERRED", "0");
    mem_init();
    imports_init();
    dx_register_shims();
    g_stack_top = STACK_TOP - 0x1000;
    g_scratch = heap_alloc(0x8000, true, 16);
    cpu_reset();
    test_math();
    test_render_target_getter();
    test_adapter_display_mode();
    test_resources();
    test_png_textures();
    test_stream_frequency();
    test_shader_derivatives();
    test_shadow_lookup_uses_stage_sampler();
    test_vertex_texture_fetch();
    test_compiler();
    test_compiler_fxc_compat();
    test_compiler_static_defaults();
    test_commit_skips_only_what_still_holds();
    // The same calls again, by way of the device thread.
    d3d9_queue_enable();
    test_commit_skips_only_what_still_holds();
    CHECK(d3d9_queue_deferred() > 0);
    if (argc == 3)
        test_reference(argv[1], argv[2]);
    std::printf("d3dx9_40: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
