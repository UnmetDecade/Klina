#pragma once

// Minimal, deterministic linear algebra for the KHSE runtime.
//
// The runtime must stay GL-free (it is validated and tested headlessly and
// runs inside the MCP tool), so it cannot depend on glm. Mat4 is
// column-major exactly like glm, which makes the boundary conversion a
// straight copy when the renderer builds a Frame3D.
//
// Conventions:
//   * right-handed, Y up, forward -Z;
//   * euler_deg is applied X first, then Y, then Z: R = Rz * Ry * Rx;
//   * a local transform is T * R * S;
//   * projection uses OpenGL clip space (z in [-1, 1]).

#include <cmath>

#include "frontend/khse/KhseDocument.h"

namespace klina::khse
{

inline Vec3 Add(const Vec3& a, const Vec3& b)
{
    return Vec3{a.x + b.x, a.y + b.y, a.z + b.z};
}

inline Vec3 Sub(const Vec3& a, const Vec3& b)
{
    return Vec3{a.x - b.x, a.y - b.y, a.z - b.z};
}

inline Vec3 Scale(const Vec3& v, float s)
{
    return Vec3{v.x * s, v.y * s, v.z * s};
}

inline Vec3 Mul(const Vec3& a, const Vec3& b)
{
    return Vec3{a.x * b.x, a.y * b.y, a.z * b.z};
}

inline float Dot(const Vec3& a, const Vec3& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 Cross(const Vec3& a, const Vec3& b)
{
    return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
                a.x * b.y - a.y * b.x};
}

inline float Length(const Vec3& v)
{
    return std::sqrt(Dot(v, v));
}

inline Vec3 Normalize(const Vec3& v)
{
    const float length = Length(v);
    if (length <= 1.0e-8f)
    {
        return Vec3{0.0f, 0.0f, 0.0f};
    }
    return Scale(v, 1.0f / length);
}

inline Vec3 Lerp(const Vec3& a, const Vec3& b, float t)
{
    return Vec3{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                a.z + (b.z - a.z) * t};
}

// Column-major 4x4: m[column * 4 + row], matching glm::mat4's storage.
struct Mat4
{
    float m[16] = {1.0f, 0.0f, 0.0f, 0.0f,
                   0.0f, 1.0f, 0.0f, 0.0f,
                   0.0f, 0.0f, 1.0f, 0.0f,
                   0.0f, 0.0f, 0.0f, 1.0f};
};

inline Mat4 Identity()
{
    return Mat4{};
}

inline Mat4 Multiply(const Mat4& a, const Mat4& b)
{
    Mat4 out;
    for (int column = 0; column < 4; ++column)
    {
        for (int row = 0; row < 4; ++row)
        {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k)
            {
                sum += a.m[k * 4 + row] * b.m[column * 4 + k];
            }
            out.m[column * 4 + row] = sum;
        }
    }
    return out;
}

inline Vec3 TransformPoint(const Mat4& matrix, const Vec3& p)
{
    return Vec3{
        matrix.m[0] * p.x + matrix.m[4] * p.y + matrix.m[8] * p.z
            + matrix.m[12],
        matrix.m[1] * p.x + matrix.m[5] * p.y + matrix.m[9] * p.z
            + matrix.m[13],
        matrix.m[2] * p.x + matrix.m[6] * p.y + matrix.m[10] * p.z
            + matrix.m[14]};
}

inline Vec3 TransformDirection(const Mat4& matrix, const Vec3& d)
{
    return Vec3{
        matrix.m[0] * d.x + matrix.m[4] * d.y + matrix.m[8] * d.z,
        matrix.m[1] * d.x + matrix.m[5] * d.y + matrix.m[9] * d.z,
        matrix.m[2] * d.x + matrix.m[6] * d.y + matrix.m[10] * d.z};
}

inline Mat4 TranslationMatrix(const Vec3& t)
{
    Mat4 out;
    out.m[12] = t.x;
    out.m[13] = t.y;
    out.m[14] = t.z;
    return out;
}

inline Mat4 ScaleMatrix(const Vec3& s)
{
    Mat4 out;
    out.m[0] = s.x;
    out.m[5] = s.y;
    out.m[10] = s.z;
    return out;
}

inline Mat4 RotationX(float radians)
{
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    Mat4 out;
    out.m[5] = c;
    out.m[6] = s;
    out.m[9] = -s;
    out.m[10] = c;
    return out;
}

inline Mat4 RotationY(float radians)
{
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    Mat4 out;
    out.m[0] = c;
    out.m[2] = -s;
    out.m[8] = s;
    out.m[10] = c;
    return out;
}

inline Mat4 RotationZ(float radians)
{
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    Mat4 out;
    out.m[0] = c;
    out.m[1] = s;
    out.m[4] = -s;
    out.m[5] = c;
    return out;
}

// Rodrigues rotation about an arbitrary axis (axis need not be normalized).
inline Mat4 RotationAxis(const Vec3& axis, float radians)
{
    const Vec3 n = Normalize(axis);
    if (Length(n) <= 0.0f)
    {
        return Identity();
    }
    const float c = std::cos(radians);
    const float s = std::sin(radians);
    const float t = 1.0f - c;
    Mat4 out;
    out.m[0] = t * n.x * n.x + c;
    out.m[1] = t * n.x * n.y + s * n.z;
    out.m[2] = t * n.x * n.z - s * n.y;
    out.m[4] = t * n.x * n.y - s * n.z;
    out.m[5] = t * n.y * n.y + c;
    out.m[6] = t * n.y * n.z + s * n.x;
    out.m[8] = t * n.x * n.z + s * n.y;
    out.m[9] = t * n.y * n.z - s * n.x;
    out.m[10] = t * n.z * n.z + c;
    return out;
}

inline Mat4 EulerMatrixDegrees(const Vec3& eulerDeg)
{
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    return Multiply(Multiply(RotationZ(eulerDeg.z * kDegToRad),
                             RotationY(eulerDeg.y * kDegToRad)),
                    RotationX(eulerDeg.x * kDegToRad));
}

inline Mat4 LocalMatrix(const Transform& transform)
{
    return Multiply(Multiply(TranslationMatrix(transform.translation),
                             EulerMatrixDegrees(transform.rotationEulerDeg)),
                    ScaleMatrix(transform.scale));
}

inline Mat4 LookAt(const Vec3& eye, const Vec3& target, const Vec3& upHint)
{
    const Vec3 forward = Normalize(Sub(target, eye));
    if (Length(forward) <= 0.0f)
    {
        return Identity();
    }
    Vec3 up = Normalize(upHint);
    if (Length(up) <= 0.0f)
    {
        up = Vec3{0.0f, 1.0f, 0.0f};
    }
    Vec3 side = Cross(forward, up);
    if (Length(side) <= 0.0f)
    {
        // Looking straight along the up axis: pick a stable fallback side.
        side = Cross(forward, Vec3{1.0f, 0.0f, 0.0f});
        if (Length(side) <= 0.0f)
        {
            side = Cross(forward, Vec3{0.0f, 0.0f, 1.0f});
        }
    }
    side = Normalize(side);
    const Vec3 trueUp = Cross(side, forward);

    Mat4 out;
    out.m[0] = side.x;
    out.m[1] = trueUp.x;
    out.m[2] = -forward.x;
    out.m[4] = side.y;
    out.m[5] = trueUp.y;
    out.m[6] = -forward.y;
    out.m[8] = side.z;
    out.m[9] = trueUp.z;
    out.m[10] = -forward.z;
    out.m[12] = -Dot(side, eye);
    out.m[13] = -Dot(trueUp, eye);
    out.m[14] = Dot(forward, eye);
    return out;
}

inline Mat4 Perspective(float fovDegrees, float aspect, float nearPlane,
                        float farPlane)
{
    Mat4 out;
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float f = 1.0f / std::tan(fovDegrees * kDegToRad * 0.5f);
    const float safeAspect = aspect > 1.0e-4f ? aspect : 1.0f;
    const float safeNear = nearPlane > 1.0e-4f ? nearPlane : 0.05f;
    const float safeFar = farPlane > safeNear ? farPlane : safeNear + 1.0f;
    for (float& value : out.m)
    {
        value = 0.0f;
    }
    out.m[0] = f / safeAspect;
    out.m[5] = f;
    out.m[10] = (safeFar + safeNear) / (safeNear - safeFar);
    out.m[11] = -1.0f;
    out.m[14] = 2.0f * safeFar * safeNear / (safeNear - safeFar);
    return out;
}

inline Mat4 Orthographic(float height, float aspect, float nearPlane,
                         float farPlane)
{
    Mat4 out;
    const float safeHeight = height > 1.0e-4f ? height : 4.0f;
    const float safeAspect = aspect > 1.0e-4f ? aspect : 1.0f;
    const float safeNear = nearPlane > 1.0e-4f ? nearPlane : 0.05f;
    const float safeFar = farPlane > safeNear ? farPlane : safeNear + 1.0f;
    const float halfHeight = safeHeight * 0.5f;
    const float halfWidth = halfHeight * safeAspect;
    for (float& value : out.m)
    {
        value = 0.0f;
    }
    out.m[0] = 1.0f / halfWidth;
    out.m[5] = 1.0f / halfHeight;
    out.m[10] = -2.0f / (safeFar - safeNear);
    out.m[14] = -(safeFar + safeNear) / (safeFar - safeNear);
    out.m[15] = 1.0f;
    return out;
}

inline float Ease(Easing easing, float t)
{
    if (t <= 0.0f)
    {
        return 0.0f;
    }
    if (t >= 1.0f)
    {
        return 1.0f;
    }
    switch (easing)
    {
    case Easing::Linear:
        return t;
    case Easing::EaseIn:
        return t * t;
    case Easing::EaseOut:
        return 1.0f - (1.0f - t) * (1.0f - t);
    case Easing::EaseInOut:
        return t * t * (3.0f - 2.0f * t);
    case Easing::Step:
        return 0.0f;
    }
    return t;
}

} // namespace klina::khse
