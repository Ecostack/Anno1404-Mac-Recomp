// Portable D3DX9_40 arithmetic. All inputs are copied before any output write,
// including optional transformation components, so guest buffers may alias.
// D3DX uses row vectors, row-major matrices and Q2*Q1 quaternion composition.
#include "dx.h"
#include "../runtime/guest.h"
#include "../runtime/imports.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace {
using M = std::array<float, 16>;
using V = std::array<float, 4>;
bool span(uint32_t p, uint32_t n) {
    return p && gm_valid(p, n);
}
float scalar(X86 *c, unsigned n) {
    uint32_t bits = arg(c, n);
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}
V vector(uint32_t p, unsigned n) {
    V v{};
    if (p)
        std::memcpy(v.data(), gm_ptr(p), n * 4);
    return v;
}
M matrix(uint32_t p) {
    M m{};
    std::memcpy(m.data(), gm_ptr(p), 64);
    return m;
}
void result(X86 *c, const float *v, unsigned n) {
    uint32_t out = arg(c, 0);
    if (!span(out, n * 4)) {
        set_eax(c, 0);
        return;
    }
    std::memcpy(gm_ptr(out), v, n * 4);
    set_eax(c, out);
}
bool inputs(X86 *c, std::initializer_list<std::pair<unsigned, unsigned>> args) {
    for (auto [i, bytes] : args)
        if (!span(arg(c, i), bytes)) {
            set_eax(c, 0);
            return false;
        }
    return true;
}
M identity() {
    M m{};
    m[0] = m[5] = m[10] = m[15] = 1;
    return m;
}
M mul(const M &a, const M &b) {
    M r{};
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x)
            for (unsigned k = 0; k < 4; ++k)
                r[4 * y + x] += a[4 * y + k] * b[4 * k + x];
    return r;
}
M translation(const V &v, float sign = 1) {
    M m = identity();
    for (unsigned i = 0; i < 3; ++i)
        m[12 + i] = sign * v[i];
    return m;
}
V normalized(V v, unsigned n) {
    float len = 0;
    for (unsigned i = 0; i < n; ++i)
        len += v[i] * v[i];
    len = std::sqrt(len);
    if (len)
        for (unsigned i = 0; i < n; ++i)
            v[i] /= len;
    else
        v = {};
    return v;
}
V quaternion_axis(V axis, float angle) {
    axis = normalized(axis, 3);
    float s = std::sin(angle / 2);
    return {axis[0] * s, axis[1] * s, axis[2] * s, std::cos(angle / 2)};
}
V quaternion_ypr(float yaw, float pitch, float roll) {
    float sy = std::sin(yaw / 2), cy = std::cos(yaw / 2), sp = std::sin(pitch / 2),
          cp = std::cos(pitch / 2);
    float sr = std::sin(roll / 2), cr = std::cos(roll / 2);
    return {cr * sp * cy + sr * cp * sy, cr * cp * sy - sr * sp * cy, sr * cp * cy - cr * sp * sy,
            cr * cp * cy + sr * sp * sy};
}
M rotation(const V &q) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    return {1 - 2 * y * y - 2 * z * z,
            2 * x * y + 2 * z * w,
            2 * x * z - 2 * y * w,
            0,
            2 * x * y - 2 * z * w,
            1 - 2 * x * x - 2 * z * z,
            2 * y * z + 2 * x * w,
            0,
            2 * x * z + 2 * y * w,
            2 * y * z - 2 * x * w,
            1 - 2 * x * x - 2 * y * y,
            0,
            0,
            0,
            0,
            1};
}
void quaternion_multiply(X86 *c) {
    if (!inputs(c, {{1, 16}, {2, 16}}))
        return;
    V a = vector(arg(c, 1), 4), b = vector(arg(c, 2), 4);
    V q = {b[3] * a[0] + b[0] * a[3] + b[1] * a[2] - b[2] * a[1],
           b[3] * a[1] - b[0] * a[2] + b[1] * a[3] + b[2] * a[0],
           b[3] * a[2] + b[0] * a[1] - b[1] * a[0] + b[2] * a[3],
           b[3] * a[3] - b[0] * a[0] - b[1] * a[1] - b[2] * a[2]};
    result(c, q.data(), 4);
}
void quaternion_rotation_axis(X86 *c) {
    if (!inputs(c, {{1, 12}}))
        return;
    V q = quaternion_axis(vector(arg(c, 1), 3), scalar(c, 2));
    result(c, q.data(), 4);
}
void quaternion_rotation_ypr(X86 *c) {
    V q = quaternion_ypr(scalar(c, 1), scalar(c, 2), scalar(c, 3));
    result(c, q.data(), 4);
}
void quaternion_rotation_matrix(X86 *c) {
    if (!inputs(c, {{1, 64}}))
        return;
    M m = matrix(arg(c, 1));
    V q{};
    float trace = m[0] + m[5] + m[10];
    if (trace > 0) {
        float s = 2 * std::sqrt(trace + 1);
        q = {(m[6] - m[9]) / s, (m[8] - m[2]) / s, (m[1] - m[4]) / s, s / 4};
    } else {
        unsigned i = m[5] > m[0] ? 1 : 0;
        if (m[10] > m[5 * i])
            i = 2;
        unsigned j = (i + 1) % 3, k = (j + 1) % 3;
        float s = 2 * std::sqrt(1 + m[5 * i] - m[5 * j] - m[5 * k]);
        q[i] = s / 4;
        q[j] = (m[4 * i + j] + m[4 * j + i]) / s;
        q[k] = (m[4 * i + k] + m[4 * k + i]) / s;
        q[3] = (m[4 * j + k] - m[4 * k + j]) / s;
    }
    result(c, q.data(), 4);
}
void matrix_rotation_quaternion(X86 *c) {
    if (!inputs(c, {{1, 16}}))
        return;
    M m = rotation(vector(arg(c, 1), 4));
    result(c, m.data(), 16);
}
void matrix_rotation_axis(X86 *c) {
    if (!inputs(c, {{1, 12}}))
        return;
    M m = rotation(quaternion_axis(vector(arg(c, 1), 3), scalar(c, 2)));
    result(c, m.data(), 16);
}
template <unsigned Axis> void matrix_rotation(X86 *c) {
    V v{};
    v[Axis] = 1;
    M m = rotation(quaternion_axis(v, scalar(c, 1)));
    result(c, m.data(), 16);
}
void matrix_rotation_ypr(X86 *c) {
    M m = rotation(quaternion_ypr(scalar(c, 1), scalar(c, 2), scalar(c, 3)));
    result(c, m.data(), 16);
}
void normalize2(X86 *c) {
    if (!inputs(c, {{1, 8}}))
        return;
    V v = normalized(vector(arg(c, 1), 2), 2);
    result(c, v.data(), 2);
}
void plane_normalize(X86 *c) {
    if (!inputs(c, {{1, 16}}))
        return;
    V v = vector(arg(c, 1), 4);
    float n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (n)
        for (float &f : v)
            f /= n;
    else
        v = {};
    result(c, v.data(), 4);
}
void plane_from_points(X86 *c) {
    if (!inputs(c, {{1, 12}, {2, 12}, {3, 12}}))
        return;
    V a = vector(arg(c, 1), 3), b = vector(arg(c, 2), 3), d = vector(arg(c, 3), 3);
    for (unsigned i = 0; i < 3; ++i) {
        b[i] -= a[i];
        d[i] -= a[i];
    }
    V v = normalized(
        {b[1] * d[2] - b[2] * d[1], b[2] * d[0] - b[0] * d[2], b[0] * d[1] - b[1] * d[0], 0}, 3);
    v[3] = -v[0] * a[0] - v[1] * a[1] - v[2] * a[2];
    result(c, v.data(), 4);
}
// The inverse uses pivoting and leaves output untouched for a singular input.
bool inverse(const M &m, M &out) {
    double a[4][8]{};
    for (unsigned y = 0; y < 4; ++y) {
        for (unsigned x = 0; x < 4; ++x)
            a[y][x] = m[4 * y + x];
        a[y][y + 4] = 1;
    }
    for (unsigned i = 0; i < 4; ++i) {
        unsigned p = i;
        for (unsigned j = i + 1; j < 4; ++j)
            if (std::abs(a[j][i]) > std::abs(a[p][i]))
                p = j;
        if (!a[p][i])
            return false;
        for (unsigned k = 0; k < 8; ++k)
            std::swap(a[i][k], a[p][k]);
        double s = a[i][i];
        for (double &v : a[i])
            v /= s;
        for (unsigned j = 0; j < 4; ++j)
            if (j != i) {
                double f = a[j][i];
                for (unsigned k = 0; k < 8; ++k)
                    a[j][k] -= f * a[i][k];
            }
    }
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x)
            out[4 * y + x] = float(a[y][x + 4]);
    return true;
}
// The projection, view and world matrices may each be null, meaning identity,
// as in the SDK. Anno 1404 unprojects its cursor ray with a null world
// matrix; refusing that left every ground and sea pick without a target.
M optional_matrix(uint32_t p) {
    return p ? matrix(p) : identity();
}
template <bool Unproject> void project(X86 *c) {
    if (!inputs(c, {{1, 12}, {2, 24}}))
        return;
    for (unsigned i = 3; i <= 5; ++i)
        if (arg(c, i) && !span(arg(c, i), 64)) {
            set_eax(c, 0);
            return;
        }
    V v = vector(arg(c, 1), 3);
    uint32_t vp = arg(c, 2);
    float x = float(rd32(vp)), y = float(rd32(vp + 4)), w = float(rd32(vp + 8)),
          h = float(rd32(vp + 12));
    V z = vector(vp + 16, 2);
    M m = mul(mul(optional_matrix(arg(c, 5)), optional_matrix(arg(c, 4))),
              optional_matrix(arg(c, 3)));
    if constexpr (Unproject) {
        M inv{};
        if (!inverse(m, inv)) {
            set_eax(c, 0);
            return;
        }
        m = inv;
        v[0] = 2 * (v[0] - x) / w - 1;
        v[1] = 1 - 2 * (v[1] - y) / h;
        v[2] = (v[2] - z[0]) / (z[1] - z[0]);
    }
    V r{};
    for (unsigned j = 0; j < 4; ++j)
        r[j] = v[0] * m[j] + v[1] * m[4 + j] + v[2] * m[8 + j] + m[12 + j];
    for (unsigned j = 0; j < 3; ++j)
        r[j] /= r[3];
    if constexpr (!Unproject) {
        r[0] = x + (1 + r[0]) * w / 2;
        r[1] = y + (1 - r[1]) * h / 2;
        r[2] = z[0] + r[2] * (z[1] - z[0]);
    }
    result(c, r.data(), 3);
}
// Optional centers, scale, quaternions and translation follow the SDK's
// documented concatenation order. A null component supplies its identity.
void transformation(X86 *c) {
    for (unsigned i = 1; i <= 6; ++i)
        if (arg(c, i) && !span(arg(c, i), i == 2 || i == 5 ? 16 : 12)) {
            set_eax(c, 0);
            return;
        }
    V sc = vector(arg(c, 1), 3), rc = vector(arg(c, 4), 3), t = vector(arg(c, 6), 3);
    M sr = arg(c, 2) ? rotation(vector(arg(c, 2), 4)) : identity(), sr_inv{};
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x)
            sr_inv[4 * y + x] = sr[4 * x + y];
    M s = identity();
    if (arg(c, 3)) {
        V v = vector(arg(c, 3), 3);
        for (unsigned i = 0; i < 3; ++i)
            s[5 * i] = v[i];
    }
    M r = arg(c, 5) ? rotation(vector(arg(c, 5), 4)) : identity();
    M m = mul(mul(mul(mul(mul(mul(mul(mul(translation(sc, -1), sr_inv), s), sr), translation(sc)),
                          translation(rc, -1)),
                      r),
                  translation(rc)),
              translation(t));
    result(c, m.data(), 16);
}
void affine_transformation(X86 *c) {
    for (unsigned i = 2; i <= 4; ++i)
        if (arg(c, i) && !span(arg(c, i), i == 3 ? 16 : 12)) {
            set_eax(c, 0);
            return;
        }
    V rc = vector(arg(c, 2), 3), t = vector(arg(c, 4), 3);
    M s = identity();
    s[0] = s[5] = s[10] = scalar(c, 1);
    M r = arg(c, 3) ? rotation(vector(arg(c, 3), 4)) : identity();
    M m = mul(mul(mul(mul(s, translation(rc, -1)), r), translation(rc)), translation(t));
    result(c, m.data(), 16);
}
} // namespace

// The existing arithmetic exports have the same ABI across D3DX9 versions.
extern void X_D3DXMatrixMultiply(X86 *);
extern void X_D3DXMatrixInverse(X86 *);
extern void X_D3DXVec3Normalize(X86 *);
void d3dx9_math_register() {
    static const ImportShim shims[] = {
        {"d3dx9_40.dll", "D3DXQuaternionMultiply", 3, quaternion_multiply},
        {"d3dx9_40.dll", "D3DXQuaternionRotationAxis", 3, quaternion_rotation_axis},
        {"d3dx9_40.dll", "D3DXQuaternionRotationMatrix", 2, quaternion_rotation_matrix},
        {"d3dx9_40.dll", "D3DXQuaternionRotationYawPitchRoll", 4, quaternion_rotation_ypr},
        {"d3dx9_40.dll", "D3DXMatrixRotationAxis", 3, matrix_rotation_axis},
        {"d3dx9_40.dll", "D3DXMatrixRotationY", 2, matrix_rotation<1>},
        {"d3dx9_40.dll", "D3DXMatrixRotationZ", 2, matrix_rotation<2>},
        {"d3dx9_40.dll", "D3DXMatrixRotationYawPitchRoll", 4, matrix_rotation_ypr},
        {"d3dx9_40.dll", "D3DXMatrixRotationQuaternion", 2, matrix_rotation_quaternion},
        {"d3dx9_40.dll", "D3DXVec3Normalize", 2, X_D3DXVec3Normalize},
        {"d3dx9_40.dll", "D3DXVec2Normalize", 2, normalize2},
        {"d3dx9_40.dll", "D3DXPlaneNormalize", 2, plane_normalize},
        {"d3dx9_40.dll", "D3DXPlaneFromPoints", 4, plane_from_points},
        {"d3dx9_40.dll", "D3DXMatrixMultiply", 3, X_D3DXMatrixMultiply},
        {"d3dx9_40.dll", "D3DXMatrixInverse", 3, X_D3DXMatrixInverse},
        {"d3dx9_40.dll", "D3DXMatrixTransformation", 7, transformation},
        {"d3dx9_40.dll", "D3DXMatrixAffineTransformation", 5, affine_transformation},
        {"d3dx9_40.dll", "D3DXVec3Project", 6, project<false>},
        {"d3dx9_40.dll", "D3DXVec3Unproject", 6, project<true>}};
    imports_register(shims, std::size(shims));
    // Arithmetic on the guest memory the arguments name, nothing else.
    for (const ImportShim &s : shims)
        imports_mark_pure(s.fn);
}
