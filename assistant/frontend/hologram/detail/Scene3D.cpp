#include "frontend/hologram/detail/Scene3D.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

#include <glm/gtc/matrix_transform.hpp>

#include "engine/Renderer/Camera.h"
#include "frontend/hologram/detail/HologramInternal.h"

namespace klina::hologram::detail
{

namespace
{

constexpr float kProjectionDepth = 1.0f / 0.22f; // StageProjector's focal term

std::shared_ptr<const MeshResource3D> BuildUvSphere()
{
    // 32 longitudes and 16 latitude bands. Chosen so sixteen bodies still fit
    // the 9000-vertex sanity ceiling (16 * 561 = 8976) while the silhouette
    // reads round under the scanline treatment.
    constexpr int kLongitudes = 32;
    constexpr int kLatitudes = 16;

    auto resource = std::make_shared<MeshResource3D>();
    resource->vertices.reserve(
        static_cast<std::size_t>(kLatitudes + 1)
        * static_cast<std::size_t>(kLongitudes + 1));
    resource->indices.reserve(
        static_cast<std::size_t>(kLatitudes) * kLongitudes * 6u);

    for (int lat = 0; lat <= kLatitudes; ++lat)
    {
        const float v = static_cast<float>(lat)
            / static_cast<float>(kLatitudes);
        const float theta = v * glm::pi<float>();
        const float sinTheta = std::sin(theta);
        const float cosTheta = std::cos(theta);
        for (int lon = 0; lon <= kLongitudes; ++lon)
        {
            const float u = static_cast<float>(lon)
                / static_cast<float>(kLongitudes);
            const float phi = u * 2.0f * glm::pi<float>();
            Vertex vertex;
            vertex.position = {sinTheta * std::cos(phi), cosTheta,
                               sinTheta * std::sin(phi)};
            vertex.normal = vertex.position;
            vertex.texCoord = {u, 1.0f - v};
            resource->vertices.push_back(vertex);
        }
    }

    const auto indexOf = [](int lat, int lon)
    {
        return static_cast<uint32_t>(lat * (kLongitudes + 1) + lon);
    };
    for (int lat = 0; lat < kLatitudes; ++lat)
    {
        for (int lon = 0; lon < kLongitudes; ++lon)
        {
            const uint32_t a = indexOf(lat, lon);
            const uint32_t b = indexOf(lat + 1, lon);
            const uint32_t c = indexOf(lat + 1, lon + 1);
            const uint32_t d = indexOf(lat, lon + 1);
            resource->indices.push_back(a);
            resource->indices.push_back(b);
            resource->indices.push_back(c);
            resource->indices.push_back(a);
            resource->indices.push_back(c);
            resource->indices.push_back(d);
        }
    }
    resource->wireShape = WireShape::Sphere;
    return resource;
}

std::shared_ptr<const MeshResource3D> BuildUnitCube()
{
    auto resource = std::make_shared<MeshResource3D>();
    const glm::vec3 corners[8] = {
        {-1.0f, -1.0f, -1.0f}, {1.0f, -1.0f, -1.0f},
        {1.0f, 1.0f, -1.0f},   {-1.0f, 1.0f, -1.0f},
        {-1.0f, -1.0f, 1.0f},  {1.0f, -1.0f, 1.0f},
        {1.0f, 1.0f, 1.0f},    {-1.0f, 1.0f, 1.0f},
    };
    for (const glm::vec3& corner : corners)
    {
        Vertex vertex;
        vertex.position = corner;
        // The box is only a march volume; its normal is not used for shading.
        vertex.normal = glm::normalize(corner);
        resource->vertices.push_back(vertex);
    }
    const uint32_t faces[36] = {
        0, 1, 2, 0, 2, 3, // -z
        4, 6, 5, 4, 7, 6, // +z
        0, 4, 5, 0, 5, 1, // -y
        3, 2, 6, 3, 6, 7, // +y
        0, 3, 7, 0, 7, 4, // -x
        1, 5, 6, 1, 6, 2, // +x
    };
    resource->indices.assign(faces, faces + 36);
    return resource;
}

// Lit unit box: four vertices per face so every face carries its own normal.
// UnitCubeResource3D shares corner normals because it only seeds an SDF march;
// a chart bar scaled from that cube would shade like a sphere. This is the
// resource used for true-3D bars and the integral recipe rectangles.
std::shared_ptr<const MeshResource3D> BuildUnitBox()
{
    auto resource = std::make_shared<MeshResource3D>();
    // position corners of the unit box, then one quad per face.
    const glm::vec3 corners[8] = {
        {-1.0f, -1.0f, -1.0f}, {1.0f, -1.0f, -1.0f},
        {1.0f, 1.0f, -1.0f},   {-1.0f, 1.0f, -1.0f},
        {-1.0f, -1.0f, 1.0f},  {1.0f, -1.0f, 1.0f},
        {1.0f, 1.0f, 1.0f},    {-1.0f, 1.0f, 1.0f},
    };
    // Each face lists its four corners counter-clockwise seen from outside.
    const int faces[6][4] = {
        {4, 5, 6, 7}, // +z
        {1, 0, 3, 2}, // -z
        {5, 1, 2, 6}, // +x
        {0, 4, 7, 3}, // -x
        {3, 7, 6, 2}, // +y
        {0, 1, 5, 4}, // -y
    };
    const glm::vec3 normals[6] = {
        {0.0f, 0.0f, 1.0f},  {0.0f, 0.0f, -1.0f},
        {1.0f, 0.0f, 0.0f},  {-1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},  {0.0f, -1.0f, 0.0f},
    };
    for (int face = 0; face < 6; ++face)
    {
        const uint32_t base = static_cast<uint32_t>(resource->vertices.size());
        for (int corner = 0; corner < 4; ++corner)
        {
            Vertex vertex;
            vertex.position = corners[faces[face][corner]];
            vertex.normal = normals[face];
            vertex.texCoord = {static_cast<float>(corner & 1),
                               static_cast<float>((corner >> 1) & 1)};
            resource->vertices.push_back(vertex);
        }
        resource->indices.push_back(base);
        resource->indices.push_back(base + 1u);
        resource->indices.push_back(base + 2u);
        resource->indices.push_back(base);
        resource->indices.push_back(base + 2u);
        resource->indices.push_back(base + 3u);
    }
    resource->wireShape = WireShape::Box;
    return resource;
}

// Unit cylinder along +Y: radius 1, y in [-1, 1], 28 radial segments, with
// flat caps. Mechanisms are made of shafts, rods, pistons, wheels and
// nacelles, and every one of them is this resource under a different model
// matrix. Deterministic: no randomness, built once per process.
std::shared_ptr<const MeshResource3D> BuildUnitCylinder()
{
    auto resource = std::make_shared<MeshResource3D>();
    constexpr int kSegments = 28;
    constexpr float kPi = 3.14159265358979f;

    // Side wall: one quad per segment, with the radial normal shared by the
    // two vertices of each column.
    const uint32_t sideBase =
        static_cast<uint32_t>(resource->vertices.size());
    for (int i = 0; i <= kSegments; ++i)
    {
        const float angle = 2.0f * kPi * static_cast<float>(i)
            / static_cast<float>(kSegments);
        const float cosA = std::cos(angle);
        const float sinA = std::sin(angle);
        for (int ring = 0; ring < 2; ++ring)
        {
            Vertex vertex;
            vertex.position = {cosA, ring == 0 ? -1.0f : 1.0f, sinA};
            vertex.normal = {cosA, 0.0f, sinA};
            vertex.texCoord = {static_cast<float>(i) / kSegments,
                               static_cast<float>(ring)};
            resource->vertices.push_back(vertex);
        }
    }
    for (int i = 0; i < kSegments; ++i)
    {
        const uint32_t a = sideBase + static_cast<uint32_t>(i * 2);
        const uint32_t b = a + 2u;
        resource->indices.push_back(a);
        resource->indices.push_back(b);
        resource->indices.push_back(b + 1u);
        resource->indices.push_back(a);
        resource->indices.push_back(b + 1u);
        resource->indices.push_back(a + 1u);
    }

    // Caps: a centre vertex plus one ring per cap, wound to face outward.
    for (int cap = 0; cap < 2; ++cap)
    {
        const float y = cap == 0 ? -1.0f : 1.0f;
        const glm::vec3 normal(0.0f, cap == 0 ? -1.0f : 1.0f, 0.0f);
        const uint32_t centre =
            static_cast<uint32_t>(resource->vertices.size());
        Vertex middle;
        middle.position = {0.0f, y, 0.0f};
        middle.normal = normal;
        middle.texCoord = {0.5f, 0.5f};
        resource->vertices.push_back(middle);
        for (int i = 0; i <= kSegments; ++i)
        {
            const float angle = 2.0f * kPi * static_cast<float>(i)
                / static_cast<float>(kSegments);
            Vertex vertex;
            vertex.position = {std::cos(angle), y, std::sin(angle)};
            vertex.normal = normal;
            vertex.texCoord = {0.5f + 0.5f * std::cos(angle),
                               0.5f + 0.5f * std::sin(angle)};
            resource->vertices.push_back(vertex);
        }
        for (int i = 0; i < kSegments; ++i)
        {
            const uint32_t a = centre + 1u + static_cast<uint32_t>(i);
            const uint32_t b = a + 1u;
            resource->indices.push_back(centre);
            if (cap == 0)
            {
                resource->indices.push_back(b);
                resource->indices.push_back(a);
            }
            else
            {
                resource->indices.push_back(a);
                resource->indices.push_back(b);
            }
        }
    }
    resource->wireShape = WireShape::Cylinder;
    return resource;
}

// Unit device badge. A flat disc (normal toward the camera), an
// outer fresnel torus, an inner guide torus and a broken ring of radial
// ticks. Everything is analytic and built once, so every frame draws the same
// triangles; per-node state lives in the material and the 2D overlays.
std::shared_ptr<const MeshResource3D> BuildDeviceBadge()
{
    auto resource = std::make_shared<MeshResource3D>();
    constexpr float kPi = 3.14159265358979f;

    const auto addTorus = [&resource](float major, float minor,
                                      int majorSegments, int minorSegments)
    {
        const uint32_t base =
            static_cast<uint32_t>(resource->vertices.size());
        for (int i = 0; i <= majorSegments; ++i)
        {
            const float u = static_cast<float>(i)
                / static_cast<float>(majorSegments);
            const float theta = u * 2.0f * kPi;
            const float cosTheta = std::cos(theta);
            const float sinTheta = std::sin(theta);
            for (int j = 0; j <= minorSegments; ++j)
            {
                const float v = static_cast<float>(j)
                    / static_cast<float>(minorSegments);
                const float phi = v * 2.0f * kPi;
                const float cosPhi = std::cos(phi);
                const float sinPhi = std::sin(phi);
                Vertex vertex;
                const float ring = major + minor * cosPhi;
                vertex.position = {ring * cosTheta, ring * sinTheta,
                                   minor * sinPhi};
                vertex.normal = {cosPhi * cosTheta, cosPhi * sinTheta,
                                 sinPhi};
                vertex.texCoord = {u, v};
                resource->vertices.push_back(vertex);
            }
        }
        for (int i = 0; i < majorSegments; ++i)
        {
            for (int j = 0; j < minorSegments; ++j)
            {
                const uint32_t a = base
                    + static_cast<uint32_t>(i * (minorSegments + 1) + j);
                const uint32_t b = a
                    + static_cast<uint32_t>(minorSegments + 1);
                const uint32_t c = b + 1u;
                const uint32_t d = a + 1u;
                resource->indices.push_back(a);
                resource->indices.push_back(b);
                resource->indices.push_back(c);
                resource->indices.push_back(a);
                resource->indices.push_back(c);
                resource->indices.push_back(d);
            }
        }
    };

    // Disc: a soft filled plate. Its normal points toward the stage camera
    // (-Z), so the fresnel term is near zero at the centre and bright at the
    // rim: the badge reads as a lit hologram plate, not a flat circle.
    {
        constexpr int kSegments = 56;
        constexpr float kRadius = 0.94f;
        const uint32_t center =
            static_cast<uint32_t>(resource->vertices.size());
        Vertex middle;
        middle.position = {0.0f, 0.0f, 0.0f};
        middle.normal = {0.0f, 0.0f, -1.0f};
        middle.texCoord = {0.5f, 0.5f};
        resource->vertices.push_back(middle);
        for (int i = 0; i <= kSegments; ++i)
        {
            const float angle = 2.0f * kPi * static_cast<float>(i)
                / static_cast<float>(kSegments);
            Vertex rim;
            rim.position = {std::cos(angle) * kRadius,
                            std::sin(angle) * kRadius, 0.0f};
            rim.normal = {0.0f, 0.0f, -1.0f};
            rim.texCoord = {0.5f + 0.5f * std::cos(angle),
                            0.5f + 0.5f * std::sin(angle)};
            resource->vertices.push_back(rim);
        }
        for (int i = 0; i < kSegments; ++i)
        {
            resource->indices.push_back(center);
            resource->indices.push_back(center + 1u
                                        + static_cast<uint32_t>(i));
            resource->indices.push_back(center + 2u
                                        + static_cast<uint32_t>(i));
        }
    }

    // Outer edge and inner guide ring.
    addTorus(1.0f, 0.055f, 56, 6);
    addTorus(0.70f, 0.022f, 48, 5);

    // Broken tick ring: 24 radial marks, every fifth missing and every sixth
    // longer. The gaps are deterministic and make the ring read as a rotating
    // instrument bezel instead of a closed circle.
    {
        constexpr int kTicks = 24;
        for (int k = 0; k < kTicks; ++k)
        {
            if (k % 5 == 0)
            {
                continue;
            }
            const float angle = 2.0f * kPi * static_cast<float>(k)
                / static_cast<float>(kTicks);
            const float dirX = std::cos(angle);
            const float dirY = std::sin(angle);
            const float tanX = -dirY;
            const float tanY = dirX;
            const float inner = 1.10f;
            const float outer = (k % 6 == 0) ? 1.34f : 1.24f;
            const float halfWidth = (k % 6 == 0) ? 0.026f : 0.017f;
            const uint32_t base =
                static_cast<uint32_t>(resource->vertices.size());
            const glm::vec2 corners[4] = {
                {dirX * inner - tanX * halfWidth,
                 dirY * inner - tanY * halfWidth},
                {dirX * inner + tanX * halfWidth,
                 dirY * inner + tanY * halfWidth},
                {dirX * outer + tanX * halfWidth,
                 dirY * outer + tanY * halfWidth},
                {dirX * outer - tanX * halfWidth,
                 dirY * outer - tanY * halfWidth},
            };
            for (const glm::vec2& corner : corners)
            {
                Vertex vertex;
                vertex.position = {corner.x, corner.y, 0.0f};
                vertex.normal = {0.0f, 0.0f, -1.0f};
                vertex.texCoord = {corner.x, corner.y};
                resource->vertices.push_back(vertex);
            }
            resource->indices.push_back(base);
            resource->indices.push_back(base + 1u);
            resource->indices.push_back(base + 2u);
            resource->indices.push_back(base);
            resource->indices.push_back(base + 2u);
            resource->indices.push_back(base + 3u);
        }
    }

    return resource;
}

} // namespace

const std::shared_ptr<const MeshResource3D>& UnitSphereResource3D()
{
    static const std::shared_ptr<const MeshResource3D> resource =
        BuildUvSphere();
    return resource;
}

const std::shared_ptr<const MeshResource3D>& UnitCubeResource3D()
{
    static const std::shared_ptr<const MeshResource3D> resource =
        BuildUnitCube();
    return resource;
}

const std::shared_ptr<const MeshResource3D>& UnitBoxResource3D()
{
    static const std::shared_ptr<const MeshResource3D> resource =
        BuildUnitBox();
    return resource;
}

const std::shared_ptr<const MeshResource3D>& UnitCylinderResource3D()
{
    static const std::shared_ptr<const MeshResource3D> resource =
        BuildUnitCylinder();
    return resource;
}

const std::shared_ptr<const MeshResource3D>& DeviceBadgeResource3D()
{
    static const std::shared_ptr<const MeshResource3D> resource =
        BuildDeviceBadge();
    return resource;
}

Camera3D MakeStageCamera3D(const StageProjector& stage, int width, int height)
{
    const float safeWidth = static_cast<float>(std::max(width, 1));
    const float safeHeight = static_cast<float>(std::max(height, 1));
    const float aspect = safeWidth / safeHeight;

    // Engine camera: sits one focal length in front of the stage and looks
    // along +Z. The scene's yaw and the projector's vertical shear are
    // composed in front of its view matrix.
    Camera camera(glm::vec3(0.0f, 0.0f, -kProjectionDepth), 90.0f, 0.0f);

    glm::mat4 yaw(1.0f);
    yaw[0][0] = stage.cosYaw;
    yaw[0][2] = stage.sinYaw;
    yaw[2][0] = -stage.sinYaw;
    yaw[2][2] = stage.cosYaw;

    glm::mat4 shear(1.0f);
    shear[1][1] = 0.94f;
    shear[2][1] = stage.depthScale;

    Camera3D out;
    out.view = camera.GetViewMatrix() * shear * yaw;

    // The engine projection is a normal 45-degree perspective. Scaling and
    // shifting its NDC is exactly equivalent to StageProjector's hand-written
    // perspective once depth is linear:
    //   ndc.x = -(2*D*scale/H) * rx / Z
    //   ndc.y =  (2*D*scale/H) * (0.94y + depthScale*rz) / Z + offset
    // The x scale is negative because the engine camera looks along +Z and
    // therefore mirrors the stage's x axis.
    const float tanHalf =
        std::tan(glm::radians(camera.GetZoom() * 0.5f));
    const float yScale =
        2.0f * kProjectionDepth * stage.scale * tanHalf / safeHeight;
    const float xScale = -yScale;
    // StageProjector puts world (0,0,0) at `ground` in pixels. The vertical
    // shift is always present; the horizontal one is zero for every stage the
    // renderer currently builds, but keeping the general form means a future
    // off-centre stage stays aligned without touching the camera.
    const float xOffset =
        2.0f * stage.ground.x / safeWidth - 1.0f;
    const float yOffset =
        1.0f - 2.0f * stage.ground.y / safeHeight;

    glm::mat4 correction(1.0f);
    correction[0][0] = xScale;
    correction[1][1] = yScale;
    correction[3][0] = xOffset;
    correction[3][1] = yOffset;

    out.viewProjection =
        correction * camera.GetProjectionMatrix(aspect) * out.view;
    out.eyeWorld = glm::vec3(glm::inverse(out.view) * glm::vec4(0.0f, 0.0f,
                                                                0.0f, 1.0f));
    out.nearPlane = camera.GetNearPlane();
    out.farPlane = camera.GetFarPlane();
    return out;
}

Camera3D MakeGeometryCamera3D(int width, int height)
{
    // The default geometry framing: the stage GeometryRenderer builds when a
    // plan authors no camera animation. KHSE documents bring their own camera
    // shots, so this is the neutral camera the ribbon primitives fall back to.
    StageProjector stage = MakeWorldStage(width, height, 0.0f, 0.50f, 0.40f,
                                          0.88f, 0.42f, 0.0f);
    stage.linearDepth = true;
    return MakeStageCamera3D(stage, width, height);
}

void PushWorldLine3D(Frame3D& frame,
                     const Camera3D& camera,
                     int width,
                     int height,
                     const std::vector<LineVertex3D>& points,
                     float widthPx,
                     float glow,
                     bool closed)
{
    if (points.size() < 2u || width <= 0 || height <= 0
        || !(widthPx > 0.0f))
    {
        return;
    }

    LineBatch3D& batch = frame.lines;
    batch.camera = camera;
    const glm::mat4& viewProjection = camera.viewProjection;
    const float alphaCeiling = 1.0f;

    const auto projectNdc = [&viewProjection](const glm::vec3& world,
                                              glm::vec2& ndc,
                                              float& clipW)
    {
        const glm::vec4 clip = viewProjection * glm::vec4(world, 1.0f);
        clipW = clip.w;
        if (!(clipW > 1.0e-4f))
        {
            return false;
        }
        ndc = glm::vec2(clip.x / clipW, clip.y / clipW);
        return true;
    };

    const auto appendQuad = [&batch, &alphaCeiling](
                                const glm::vec3& a0,
                                const glm::vec3& a1,
                                const glm::vec3& b0,
                                const glm::vec3& b1,
                                const glm::vec4& ca,
                                const glm::vec4& cb,
                                float alphaScale)
    {
        if (batch.vertices.size() + 6u > kMaxLine3DVertices)
        {
            return false;
        }
        const glm::vec4 left(ca.r, ca.g, ca.b,
                             std::min(ca.a * alphaScale, alphaCeiling));
        const glm::vec4 right(cb.r, cb.g, cb.b,
                              std::min(cb.a * alphaScale, alphaCeiling));
        // Two triangles; endpoint colours keep the ribbon's per-vertex tint
        // (a gradient travels along the line, not across it).
        batch.vertices.push_back({a0, left});
        batch.vertices.push_back({a1, right});
        batch.vertices.push_back({b0, left});
        batch.vertices.push_back({a1, right});
        batch.vertices.push_back({b1, right});
        batch.vertices.push_back({b0, left});
        return true;
    };

    const std::size_t segments =
        points.size() - 1u + (closed ? 1u : 0u);
    const float clampedGlow = std::clamp(glow, 0.0f, 1.0f);
    const float eps = 1.0e-3f;
    for (std::size_t i = 0; i < segments; ++i)
    {
        const LineVertex3D& start = points[i];
        const LineVertex3D& end = points[(i + 1u) % points.size()];
        const glm::vec3 delta = end.position - start.position;
        const float length = glm::length(delta);
        if (!(length > 1.0e-6f))
        {
            continue;
        }
        const glm::vec3 direction = delta / length;
        const glm::vec3 mid = 0.5f * (start.position + end.position);
        glm::vec3 toEye = camera.eyeWorld - mid;
        if (glm::length(toEye) < 1.0e-5f)
        {
            toEye = glm::vec3(0.0f, 0.0f, 1.0f);
        }
        glm::vec3 side = glm::cross(direction, glm::normalize(toEye));
        if (glm::length(side) < 1.0e-5f)
        {
            side = glm::cross(direction, glm::vec3(0.0f, 1.0f, 0.0f));
        }
        if (glm::length(side) < 1.0e-5f)
        {
            continue;
        }
        side = glm::normalize(side);

        // Pixel scale at the segment: project the midpoint and a world-space
        // probe one step along `side`. Perspective makes the width shrink
        // with distance automatically, exactly like the projected stage.
        glm::vec2 midNdc;
        glm::vec2 probeNdc;
        float midW = 0.0f;
        float probeW = 0.0f;
        if (!projectNdc(mid, midNdc, midW)
            || !projectNdc(mid + side * eps, probeNdc, probeW))
        {
            continue;
        }
        const float dxPixels =
            (probeNdc.x - midNdc.x) * 0.5f * static_cast<float>(width);
        const float dyPixels =
            (probeNdc.y - midNdc.y) * 0.5f * static_cast<float>(height);
        const float pixelsPerWorld =
            std::sqrt(dxPixels * dxPixels + dyPixels * dyPixels) / eps;
        if (!(pixelsPerWorld > 1.0e-5f))
        {
            continue;
        }

        const float halfWorld = 0.5f * widthPx / pixelsPerWorld;
        const glm::vec3 offset = side * halfWorld;
        const glm::vec3 a0 = start.position + offset;
        const glm::vec3 a1 = start.position - offset;
        const glm::vec3 b0 = end.position + offset;
        const glm::vec3 b1 = end.position - offset;

        // Outer bloom, inner halo, crisp core: the same three-strand language
        // the 2D curve used, now depth-tested.
        bool ok = true;
        if (clampedGlow > 0.01f)
        {
            ok = appendQuad(a0 + side * halfWorld * 2.6f,
                            a1 - side * halfWorld * 2.6f,
                            b0 + side * halfWorld * 2.6f,
                            b1 - side * halfWorld * 2.6f,
                            start.color, end.color,
                            0.10f * clampedGlow)
                && appendQuad(a0 + side * halfWorld * 1.1f,
                             a1 - side * halfWorld * 1.1f,
                             b0 + side * halfWorld * 1.1f,
                             b1 - side * halfWorld * 1.1f,
                             start.color, end.color,
                             0.20f * clampedGlow);
        }
        if (ok)
        {
            appendQuad(a0, a1, b0, b1, start.color, end.color, 1.0f);
        }
        if (batch.vertices.size() >= kMaxLine3DVertices)
        {
            break;
        }
    }
}

namespace
{

// Appends one local-space polyline transformed by `model` as a world ribbon.
// `glow` stays 0: structural edges rely on the HDR bloom instead of per-line
// halo strands, which keeps a whole wireframe scene inside the line budget.
void PushLocalWire(Frame3D& frame,
                   const Camera3D& camera,
                   int width,
                   int height,
                   const glm::mat4& model,
                   const std::vector<glm::vec3>& local,
                   const glm::vec4& color,
                   float widthPx,
                   bool closed)
{
    if (local.size() < 2)
    {
        return;
    }
    std::vector<LineVertex3D> points;
    points.reserve(local.size());
    for (const glm::vec3& point : local)
    {
        points.push_back(
            {glm::vec3(model * glm::vec4(point, 1.0f)), color});
    }
    PushWorldLine3D(frame, camera, width, height, points, widthPx, 0.0f,
                    closed);
}

} // namespace

namespace
{

// Core wire emitter. Colors are already linear RGBA (a = additive weight).
void PushWireShape3D(Frame3D& frame,
                     const Camera3D& camera,
                     int width,
                     int height,
                     const MeshResource3D& mesh,
                     const glm::mat4& model,
                     const glm::vec4& color,
                     const glm::vec4& silhouetteColor,
                     float dpr,
                     float density,
                     float widthScale = 1.0f)
{
    if (color.a <= 0.001f || mesh.wireShape == WireShape::None)
    {
        return;
    }
    const float d = std::clamp(density, 0.4f, 1.6f);
    // The stroke follows the display scale so a hairline stays a hairline on a
    // Retina panel; `widthScale` carries the scene's semantic hierarchy.
    const float weight = std::clamp(widthScale, 0.4f, 2.0f);
    const float widthPx = 1.25f * dpr * weight;
    const float silhouettePx = 1.9f * dpr * weight;
    constexpr int kRingSegments = 40;
    constexpr int kCylinderSegments = 28;

    if (mesh.wireShape == WireShape::Edges)
    {
        // KHSE runtime edges are already the feature set; draw them verbatim
        // (two-point world polylines), deduplicated by the runtime. No
        // per-line glow: the HDR bloom supplies the halo for the whole frame.
        for (const auto& edge : mesh.edges)
        {
            if (edge.first >= mesh.vertices.size()
                || edge.second >= mesh.vertices.size())
            {
                continue;
            }
            const std::vector<glm::vec3> local = {
                mesh.vertices[edge.first].position,
                mesh.vertices[edge.second].position};
            PushLocalWire(frame, camera, width, height, model, local, color,
                          widthPx, false);
            if (frame.lines.vertices.size() >= kMaxLine3DVertices)
            {
                return;
            }
        }
        return;
    }

    switch (mesh.wireShape)
    {
    case WireShape::Sphere:
    {
        // Latitude rings, evenly spaced in polar angle and skipping the
        // poles. Seven at density 1 matches the classic globe: enough rings
        // that the spacing reads as uniform instead of one crowded band at
        // the equator with bare caps above and below.
        const int latRings =
            std::max(3, static_cast<int>(std::lround(7.0f * d)));
        for (int ring = 1; ring <= latRings; ++ring)
        {
            const float v = static_cast<float>(ring)
                / static_cast<float>(latRings + 1);
            const float theta = v * glm::pi<float>();
            const float y = std::cos(theta);
            const float radius = std::sin(theta);
            std::vector<glm::vec3> points;
            points.reserve(kRingSegments);
            for (int s = 0; s < kRingSegments; ++s)
            {
                const float a = 2.0f * glm::pi<float>()
                    * static_cast<float>(s)
                    / static_cast<float>(kRingSegments);
                points.push_back({radius * std::cos(a), y, radius * std::sin(a)});
            }
            PushLocalWire(frame, camera, width, height, model, points, color,
                          widthPx, true);
        }
        // Meridians: eight half-circles at density 1 (pole to pole), the
        // count that pairs with seven latitude rings into even quads. A body
        // that should stay sparse asks for a lower wire density.
        const int meridians =
            std::max(4, static_cast<int>(std::lround(8.0f * d)));
        const int meridianSteps = 32;
        for (int m = 0; m < meridians; ++m)
        {
            const float phi = 2.0f * glm::pi<float>()
                * static_cast<float>(m) / static_cast<float>(meridians);
            const float cosPhi = std::cos(phi);
            const float sinPhi = std::sin(phi);
            std::vector<glm::vec3> points;
            points.reserve(meridianSteps + 1);
            for (int s = 0; s <= meridianSteps; ++s)
            {
                const float theta = glm::pi<float>() * static_cast<float>(s)
                    / static_cast<float>(meridianSteps);
                const float sinTheta = std::sin(theta);
                points.push_back({sinTheta * cosPhi, std::cos(theta),
                                  sinTheta * sinPhi});
            }
            PushLocalWire(frame, camera, width, height, model, points, color,
                          widthPx, false);
        }
        // Silhouette: the great circle whose transformed normal faces the
        // camera. Under orthographic view a unit sphere's silhouette is
        // p · (M⁻¹ d) = 0, so a circle perpendicular to the camera direction
        // mapped into local space lands exactly on the visible outline after
        // the ellipsoid transform.
        const glm::vec3 center(model[3]);
        glm::vec3 viewDir = camera.eyeWorld - center;
        if (glm::length(viewDir) < 1.0e-5f)
        {
            viewDir = glm::vec3(0.0f, 0.0f, -1.0f);
        }
        glm::vec3 localNormal =
            glm::mat3(glm::inverse(model)) * glm::normalize(viewDir);
        if (glm::length(localNormal) < 1.0e-5f)
        {
            localNormal = glm::vec3(0.0f, 0.0f, -1.0f);
        }
        localNormal = glm::normalize(localNormal);
        glm::vec3 tangent = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f),
                                       localNormal);
        if (glm::length(tangent) < 1.0e-4f)
        {
            tangent = glm::cross(glm::vec3(1.0f, 0.0f, 0.0f), localNormal);
        }
        tangent = glm::normalize(tangent);
        const glm::vec3 bitangent = glm::cross(localNormal, tangent);
        std::vector<glm::vec3> outline;
        outline.reserve(kRingSegments);
        for (int s = 0; s < kRingSegments; ++s)
        {
            const float a = 2.0f * glm::pi<float>()
                * static_cast<float>(s)
                / static_cast<float>(kRingSegments);
            outline.push_back(tangent * std::cos(a) + bitangent * std::sin(a));
        }
        PushLocalWire(frame, camera, width, height, model, outline,
                      silhouetteColor, silhouettePx, true);
        break;
    }
    case WireShape::Box:
    {
        static const float kCorners[8][3] = {
            {-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
            {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1}};
        static const int kEdges[12][2] = {
            {0, 1}, {1, 2}, {2, 3}, {3, 0}, {4, 5}, {5, 6},
            {6, 7}, {7, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};

        // A flat plate — runway slab, wing, fin, threshold bar — has two
        // rectangles that land on nearly the same pixels; drawing both turns
        // the bloom into a spurious surface. Keep only the camera-facing face of
        // the thinnest axis. Edge-on views keep all twelve edges (there the
        // faces separate on screen).
        const glm::mat3 linear(model);
        const glm::vec3 extents(glm::length(linear * glm::vec3(1, 0, 0)),
                                glm::length(linear * glm::vec3(0, 1, 0)),
                                glm::length(linear * glm::vec3(0, 0, 1)));
        int thinAxis = 0;
        if (extents.y <= extents[thinAxis])
        {
            thinAxis = 1;
        }
        if (extents.z <= extents[thinAxis])
        {
            thinAxis = 2;
        }
        const float thin = extents[thinAxis];
        const float thick = std::max(extents.x, std::max(extents.y, extents.z));
        glm::vec3 axisDir = linear * (thinAxis == 0   ? glm::vec3(1, 0, 0)
                                      : thinAxis == 1 ? glm::vec3(0, 1, 0)
                                                      : glm::vec3(0, 0, 1));
        const glm::vec3 center(model[3]);
        const float facing = glm::dot(glm::normalize(axisDir),
                                      glm::normalize(camera.eyeWorld - center));
        const bool plate = thin < 0.14f * thick && std::abs(facing) > 0.35f;
        const float keepSign = facing >= 0.0f ? 1.0f : -1.0f;

        for (const auto& edge : kEdges)
        {
            const float* a = kCorners[edge[0]];
            const float* b = kCorners[edge[1]];
            if (plate)
            {
                // Only the four edges lying in the chosen face.
                const bool onFace = a[thinAxis] == keepSign
                    && b[thinAxis] == keepSign;
                if (!onFace)
                {
                    continue;
                }
            }
            std::vector<glm::vec3> points;
            points.reserve(2);
            points.push_back({a[0], a[1], a[2]});
            points.push_back({b[0], b[1], b[2]});
            PushLocalWire(frame, camera, width, height, model, points,
                          silhouetteColor, silhouettePx, false);
        }
        break;
    }
    case WireShape::Cylinder:
    {
        // A strut, gear leg or fuel line projects only a few pixels wide; its
        // rim ellipses would bloom into dots. Draw just the two camera-facing
        // silhouette lines for those.
        const glm::mat4 mvp = camera.viewProjection * model;
        const glm::vec4 centerClip = mvp * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        float pxRadius = 0.0f;
        if (centerClip.w > 1.0e-4f)
        {
            const float halfHeight = 0.5f * static_cast<float>(height);
            const glm::vec4 xClip = mvp * glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
            const glm::vec4 zClip = mvp * glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
            const glm::vec2 dx((xClip.x - centerClip.x) / centerClip.w,
                               (xClip.y - centerClip.y) / centerClip.w);
            const glm::vec2 dz((zClip.x - centerClip.x) / centerClip.w,
                               (zClip.y - centerClip.y) / centerClip.w);
            pxRadius = std::max(glm::length(dx), glm::length(dz)) * halfHeight;
        }
        if (pxRadius < 3.0f)
        {
            const glm::vec3 center(model[3]);
            glm::vec3 localView =
                glm::mat3(glm::inverse(model)) * (camera.eyeWorld - center);
            if (glm::length(glm::vec2(localView.x, localView.z)) < 1.0e-4f)
            {
                localView = glm::vec3(0.0f, 0.0f, -1.0f);
            }
            const float angle =
                std::atan2(localView.z, localView.x) + glm::half_pi<float>();
            for (int side = 0; side < 2; ++side)
            {
                const float a = angle + (side == 0 ? 0.0f : glm::pi<float>());
                std::vector<glm::vec3> points = {
                    {std::cos(a), -1.0f, std::sin(a)},
                    {std::cos(a), 1.0f, std::sin(a)}};
                PushLocalWire(frame, camera, width, height, model, points,
                              silhouetteColor, widthPx, false);
            }
            break;
        }
        // Both rims plus 8 generatrices; the rims carry the outline.
        for (int cap = 0; cap < 2; ++cap)
        {
            const float y = cap == 0 ? -1.0f : 1.0f;
            std::vector<glm::vec3> points;
            points.reserve(kCylinderSegments);
            for (int s = 0; s < kCylinderSegments; ++s)
            {
                const float a = 2.0f * glm::pi<float>()
                    * static_cast<float>(s)
                    / static_cast<float>(kCylinderSegments);
                points.push_back({std::cos(a), y, std::sin(a)});
            }
            PushLocalWire(frame, camera, width, height, model, points,
                          silhouetteColor, silhouettePx, true);
        }
        const int generatrices =
            std::max(4, static_cast<int>(std::lround(8.0f * d)));
        for (int g = 0; g < generatrices; ++g)
        {
            const float a = 2.0f * glm::pi<float>()
                * static_cast<float>(g) / static_cast<float>(generatrices);
            const float x = std::cos(a);
            const float z = std::sin(a);
            std::vector<glm::vec3> points = {{x, -1.0f, z}, {x, 1.0f, z}};
            PushLocalWire(frame, camera, width, height, model, points, color,
                          widthPx, false);
        }
        break;
    }
    case WireShape::Cone:
    case WireShape::Edges:
    case WireShape::None:
        break;
    }
}

} // namespace

void PushWireInstance3D(Frame3D& frame,
                        const Camera3D& camera,
                        int width,
                        int height,
                        const MeshResource3D& mesh,
                        const glm::mat4& model,
                        const glm::vec3& srgb,
                        float mix,
                        float dpr,
                        float density)
{
    if (mix <= 0.001f)
    {
        return;
    }
    // Silhouette/feature lines are pulled toward white so the outline reads
    // brighter than the internal structural rings.
    PushWireShape3D(frame, camera, width, height, mesh, model,
                    glm::vec4(Lrgb(srgb), mix),
                    glm::vec4(Lrgb(glm::mix(srgb, glm::vec3(255.0f), 0.55f)),
                              mix),
                    dpr, density);
}

void BuildWireframePass3D(Frame3D& frame,
                          int width,
                          int height,
                          float dpr,
                          float density)
{
    if (!frame.wireframe)
    {
        return;
    }
    // Every submitted mesh stays in the list as a depth-only occluder; this
    // pass gives it its structural edges. Iterating by index keeps the append
    // deterministic and avoids holding references into a growing vector.
    const std::size_t meshCount = frame.meshes.size();
    const std::size_t linesBefore = frame.lines.vertices.size();
    for (std::size_t i = 0; i < meshCount; ++i)
    {
        const MeshInstance3D& instance = frame.meshes[i];
        if (!instance.drawEdges || !instance.mesh
            || instance.mesh->wireShape == WireShape::None)
        {
            continue;
        }
        const glm::vec3 stroke = instance.hasEdgeColor
                                    ? instance.edgeColor
                                    : instance.material.color;
        const glm::vec4 line(stroke, instance.material.opacity);
        const glm::vec4 silhouette(
            glm::mix(stroke, glm::vec3(1.0f), 0.35f),
            std::min(1.0f, instance.material.opacity * 1.15f));
        PushWireShape3D(frame, instance.camera, width, height, *instance.mesh,
                        instance.model, line, silhouette, dpr,
                        density * std::clamp(instance.wireDensity, 0.4f, 1.6f),
                        instance.wireWidth > 0.0f ? instance.wireWidth / 1.25f
                                                  : 1.0f);
    }
    if (std::getenv("KLINA_WIRE_DEBUG") != nullptr)
    {
        std::fprintf(stderr,
                     "wire: meshes=%zu lines %zu -> %zu (%zu instances)\n",
                     meshCount, linesBefore, frame.lines.vertices.size(),
                     frame.lines.vertices.size() - linesBefore);
    }
}

void PushLitBox3D(Frame3D& frame,
                  const Camera3D& camera,
                  const glm::vec3& center,
                  const glm::vec3& halfExtents,
                  float yawRadians,
                  const HologramMaterial3D& material)
{
    const glm::vec3 extents(std::max(halfExtents.x, 1.0e-4f),
                            std::max(halfExtents.y, 1.0e-4f),
                            std::max(halfExtents.z, 1.0e-4f));
    MeshInstance3D instance;
    instance.camera = camera;
    instance.mesh = UnitBoxResource3D();
    instance.model = glm::translate(glm::mat4(1.0f), center);
    if (yawRadians != 0.0f)
    {
        instance.model =
            glm::rotate(instance.model, yawRadians, glm::vec3(0.0f, 1.0f,
                                                             0.0f));
    }
    instance.model = glm::scale(instance.model, extents);
    instance.normalMatrix = glm::mat3(camera.view)
        * glm::mat3(glm::transpose(glm::inverse(instance.model)));
    instance.material = material;
    frame.meshes.push_back(std::move(instance));
}

float BodySpinRadians(float time, float spin)
{
    if (!(spin > 0.0f) || !std::isfinite(spin) || !std::isfinite(time))
    {
        return 0.0f;
    }
    constexpr float kTau = 6.28318530717958647692f;
    const float revolutions = std::fmod(time / spin, 1.0f);
    return std::fmod(revolutions * kTau + kTau, kTau);
}

float BodyTiltRadians(float tiltDegrees)
{
    if (!std::isfinite(tiltDegrees))
    {
        return 0.0f;
    }
    constexpr float kDegToRad = 0.01745329251994329577f;
    return tiltDegrees * kDegToRad;
}

glm::mat4 BodyModelMatrix(const glm::vec3& world,
                          float radius,
                          float spinRadians,
                          float tiltRadians)
{
    glm::mat4 model = glm::translate(glm::mat4(1.0f), world);
    if (tiltRadians != 0.0f)
    {
        model = glm::rotate(model, tiltRadians, glm::vec3(0.0f, 0.0f, 1.0f));
    }
    if (spinRadians != 0.0f)
    {
        model = glm::rotate(model, spinRadians, glm::vec3(0.0f, 1.0f, 0.0f));
    }
    return glm::scale(model, glm::vec3(radius));
}

glm::vec3 TintedAlbedo(const glm::vec3& texel,
                       const glm::vec3& color,
                       float tint)
{
    const float t = std::clamp(tint, 0.0f, 1.0f);
    return texel * glm::mix(glm::vec3(1.0f), color, t);
}

glm::vec3 ProceduralPlanetAlbedo(float u, float v)
{
    const auto hash = [](const glm::vec2& p)
    {
        const float value = std::sin(p.x * 127.1f + p.y * 311.7f)
            * 43758.5453123f;
        return value - std::floor(value);
    };
    const auto noise = [&hash](const glm::vec2& p)
    {
        const glm::vec2 i(std::floor(p.x), std::floor(p.y));
        const glm::vec2 f(p.x - i.x, p.y - i.y);
        const glm::vec2 t = f * f * (glm::vec2(3.0f) - 2.0f * f);
        const float a = hash(i);
        const float b = hash(i + glm::vec2(1.0f, 0.0f));
        const float c = hash(i + glm::vec2(0.0f, 1.0f));
        const float d = hash(i + glm::vec2(1.0f, 1.0f));
        return glm::mix(glm::mix(a, b, t.x), glm::mix(c, d, t.x), t.y);
    };
    const float bands = 0.82f + 0.18f * std::sin(v * 34.0f + 1.7f);
    const float blotch = noise(glm::vec2(u, v) * glm::vec2(9.0f, 5.0f));
    const float fine = noise(glm::vec2(u, v) * glm::vec2(37.0f, 19.0f));
    const float shade = 0.58f + 0.34f * blotch + 0.08f * fine;
    const glm::vec3 dark(0.30f, 0.10f, 0.045f);
    const glm::vec3 light(0.86f, 0.38f, 0.17f);
    return glm::mix(dark, light, glm::clamp(shade * bands, 0.0f, 1.0f));
}

OrbitPoint OrbitTravelerPoint(double radius,
                              double eccentricity,
                              double inclinationDegrees,
                              double period,
                              double time)
{
    constexpr double kPi = 3.14159265358979323846;
    const double safePeriod = std::max(1.0, period);
    const double angle = 2.0 * kPi * std::fmod(time / safePeriod, 1.0);
    const double e = std::clamp(eccentricity, 0.0, 0.9);
    const double minor = radius * std::sqrt(std::max(0.0, 1.0 - e * e));
    const double inclination = std::clamp(inclinationDegrees, -90.0, 90.0)
        * kPi / 180.0;
    OrbitPoint out;
    out.x = radius * std::cos(angle);
    const double y0 = minor * std::sin(angle);
    out.y = y0 * std::cos(inclination);
    out.z = y0 * std::sin(inclination);
    return out;
}

glm::vec3 DeviceConstellationNodeWorld(std::size_t index)
{
    // Golden-angle spiral on a tilted XZ ellipse. The angle advances by the
    // golden angle so adjacent audit entries never line up radially; the
    // vertical term uses a second, incommensurate frequency so badges sit at
    // different depths. Pure arithmetic: the same answer index always lands on
    // the same world point, independent of screen size or clock.
    constexpr float kGoldenAngle = 2.39996322972865f;
    constexpr float kPi = 3.14159265358979f;
    const float ordinal = static_cast<float>(index);
    const float angle = kPi * 0.5f + ordinal * kGoldenAngle;
    const float radius = 1.55f + 0.06f * std::sin(angle * 3.1f + 1.2f);
    const float x = std::cos(angle) * radius;
    const float z = std::sin(angle) * radius * 0.78f;
    const float y = 0.16f + 0.20f
        * (0.5f + 0.5f * std::sin(angle * 1.7f + 0.35f));
    return {x, y, z};
}

float DeviceIgnitionStart(std::size_t index)
{
    return static_cast<float>(index) * kCinematicDeviceStagger;
}

float DeviceRevealComplete(std::size_t index)
{
    return DeviceIgnitionStart(index) + kCinematicRevealDuration;
}

float DeviceCadenceEnd()
{
    const std::size_t last =
        kMaxCinematicBadges > 1u ? kMaxCinematicBadges - 2u : 0u;
    return DeviceRevealComplete(last);
}

float DeviceVoiceCadenceTime(float speechProgress)
{
    return std::clamp(speechProgress, 0.0f, 1.0f) * DeviceCadenceEnd();
}

glm::vec3 DeviceConduitPoint(const glm::vec3& start,
                             const glm::vec3& control,
                             const glm::vec3& end,
                             float t)
{
    const float u = std::clamp(t, 0.0f, 1.0f);
    const float inverse = 1.0f - u;
    return start * (inverse * inverse)
        + control * (2.0f * inverse * u)
        + end * (u * u);
}

float DeviceConduitPulseParameter(float sceneTime,
                                  float beatTime,
                                  float period)
{
    if (!(period > 1.0e-4f))
    {
        return 0.0f;
    }
    float phase = std::fmod(sceneTime - beatTime, period) / period;
    if (phase < 0.0f)
    {
        phase += 1.0f;
    }
    return phase;
}

const char* HologramMeshVertexSource()
{
    return R"glsl(
#version 330 core

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aTexCoord;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uViewProjection;
uniform mat3 uNormalMatrix;

out vec3 vNormalView;
out vec3 vViewPosition;
out vec3 vLocalPosition;
out vec2 vTexCoord;

void main()
{
    vec4 world = uModel * vec4(aPosition, 1.0);
    vec4 viewPosition = uView * world;

    vNormalView = uNormalMatrix * aNormal;
    vViewPosition = viewPosition.xyz;
    // The planet meshes are unit spheres, so this is also the direction on
    // the sphere that the procedural surfaces need for seamless noise.
    vLocalPosition = aPosition;
    vTexCoord = aTexCoord;

    gl_Position = uViewProjection * world;
}
)glsl";
}

const char* HologramMeshFragmentSource()
{
    return R"glsl(
#version 330 core

in vec3 vNormalView;
in vec3 vViewPosition;
in vec3 vLocalPosition;
in vec2 vTexCoord;

uniform vec3 uColor;
uniform vec3 uRimColor;
uniform vec3 uLightDirView;
// Authored key-light colour and multiplier. White at 1 leaves the historical
// shading untouched; a warm or cool key and a dim fill give surfaces a
// readable hierarchy without a second light.
uniform vec3 uLightColor;
uniform float uLightIntensity;
// A scene that contains a star is lit by it: the star's centre in view space,
// and 1 when the channel found one. A solar system lit from a fixed
// upper-left key is a diagram; lit from the sun it is a photograph, and every
// planet's terminator points away from the centre of the system. Zero when
// there is no star, which keeps the old key light for every other scene.
uniform vec3 uStarLightPos;
uniform float uStarLightOn;
// Shared with the vertex stage: procedural relief takes a slope computed in
// the mesh's own space and needs the same rotation to view space as the normals.
uniform mat3 uNormalMatrix;
uniform float uOpacity;
uniform float uRimStrength;
uniform float uRimPower;
uniform float uDiffuse;
uniform float uAmbient;
uniform float uScanline;
uniform float uTime;
// Self-luminous surfaces (a star, a beacon core). Added after shading so a
// high-glow body reads as light rather than a lit ball; 0 keeps every
// existing material unchanged.
uniform float uEmissive;
// Blinn-Phong highlight strength and exponent. 0 by default so every existing
// wire/diagram material is unchanged; a solid or enamel body raises these to
// read as a real surface rather than flat paint.
uniform float uSpecular;
uniform float uShininess;
// Cool counter-light from the side opposite the key. 0 by default; a solid
// surface raises it so the unlit half keeps its form.
uniform float uFillStrength;
// Optional albedo from an asset texture pack. `uUseTexture` is 0 for every
// untextured instance, which keeps its shading bit-identical to the
// pre-texture shader. When set, the sample multiplies the palette colour; the
// fresnel rim and scanlines are applied afterwards and stay untouched.
uniform sampler2D uTexture;
uniform int uUseTexture;
uniform float uTextureScale;
// 1 keeps the historical texture*palette-colour result; 0 leaves the sampled
// map in its source colours (planets). Ignored when there is no texture.
uniform float uTextureTint;
// 0 = off. 1 = procedural rocky albedo for a body without a texture pack.
uniform int uProceduralPlanet;
// Cinematic stage atmosphere: a gentle near/far tint applied to every 3D
// surface. Uniforms default to zero, so a caller that does not set them gets
// the pre-fog image byte for byte.
uniform vec3 uFogColor;
uniform float uFogNear;
uniform float uFogFar;
uniform float uFogStrength;

out vec4 outColor;

vec3 ApplyStageFog(vec3 color, float viewDistance)
{
    float span = max(uFogFar - uFogNear, 1.0e-4);
    float t = clamp((viewDistance - uFogNear) / span, 0.0, 1.0);
    t = t * t * (3.0 - 2.0 * t);
    return mix(color, uFogColor, t * uFogStrength);
}

float ProcHash(vec2 p)
{
    return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453123);
}

float ProcNoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(ProcHash(i), ProcHash(i + vec2(1.0, 0.0)), u.x),
               mix(ProcHash(i + vec2(0.0, 1.0)),
                   ProcHash(i + vec2(1.0, 1.0)), u.x), u.y);
}


// Noise sampled around the sphere's equator, so it is periodic in u: the UV
// seam at u = 0/1 cannot show up as a vertical stripe on a planet.
float CircNoise(vec2 uv, float freqU, float freqV)
{
    float a = uv.x * 6.2831853;
    vec2 around = vec2(cos(a), sin(a)) * freqU;
    return ProcNoise(around + vec2(0.0, uv.y * freqV));
}

// Four octaves of the periodic noise. One octave gives the smooth blobs that
// made every procedural planet look like wet clay; the octaves supply the
// small-scale texture that a photographed surface has.
float CircFbm(vec2 uv, float freqU, float freqV)
{
    float sum = 0.0;
    float amplitude = 0.5;
    for (int i = 0; i < 4; ++i)
    {
        sum += amplitude * CircNoise(uv, freqU, freqV);
        freqU *= 2.03;
        freqV *= 2.03;
        amplitude *= 0.5;
    }
    return sum;
}

// Value noise in three dimensions, sampled on the unit sphere's own direction.
//
// Why not the UV noise above: a UV sphere packs every longitude into a shorter
// arc near the poles, so any UV texture compresses there and its features
// converge into a pinwheel at the pole — the first rocky planet showed rays
// running into the north pole. Three-dimensional noise has no pole and no
// seam: neighbouring texels in any direction on the sphere see neighbouring
// noise cells, which is what a real surface does.
float ProcHash3(vec3 p)
{
    return fract(sin(dot(p, vec3(127.1, 311.7, 74.7))) * 43758.5453123);
}

float ProcNoise3(vec3 p)
{
    vec3 i = floor(p);
    vec3 f = fract(p);
    vec3 u = f * f * (3.0 - 2.0 * f);
    float n000 = ProcHash3(i);
    float n100 = ProcHash3(i + vec3(1.0, 0.0, 0.0));
    float n010 = ProcHash3(i + vec3(0.0, 1.0, 0.0));
    float n110 = ProcHash3(i + vec3(1.0, 1.0, 0.0));
    float n001 = ProcHash3(i + vec3(0.0, 0.0, 1.0));
    float n101 = ProcHash3(i + vec3(1.0, 0.0, 1.0));
    float n011 = ProcHash3(i + vec3(0.0, 1.0, 1.0));
    float n111 = ProcHash3(i + vec3(1.0, 1.0, 1.0));
    return mix(mix(mix(n000, n100, u.x), mix(n010, n110, u.x), u.y),
               mix(mix(n001, n101, u.x), mix(n011, n111, u.x), u.y), u.z);
}

// Four octaves on the sphere direction, frequencies doubling per octave. The
// cell count is per unit radius: 2.0 is roughly three cells across the visible
// half of the disc.
float SpheroidFbm(vec3 sp, float freq)
{
    float sum = 0.0;
    float amplitude = 0.5;
    for (int i = 0; i < 4; ++i)
    {
        sum += amplitude * ProcNoise3(sp * freq);
        freq *= 2.03;
        amplitude *= 0.5;
    }
    return sum;
}

// Height of the rocky surface: continents at five cells and crumpled rock at
// thirteen. Shared by the albedo and by the relief slope so the shading
// highlights the same ridges the colour field darkens.
float RockHeight(vec3 sp)
{
    return ProcNoise3(sp * 9.0) + 0.5 * ProcNoise3(sp * 22.0);
}

// Four independent octaves added together average out toward their own mean:
// the sum sits around 0.47 with a spread of only about 0.17, so a raw fBm fed
// into a mix spans roughly 0.3..0.65 instead of 0..1. That compression is why
// the layered terrain read as smooth clay no matter how many octaves went in.
// Pulling the spread back out is what makes an fBm usable as structure.
float Stretch(float x)
{
    return clamp((x - 0.47) * 3.4 + 0.5, 0.0, 1.0);
}

// How much of a noise octave survives at this pixel's footprint.
//
// A unit sphere drawn forty pixels across asks the shader for detail far finer
// than the raster can carry: a 48-cell octave lands under one cell per pixel,
// so its samples scatter between neighbouring cells and the surface reads as
// television static — and because the cells also crawl as the planet turns,
// the static shimmers in motion. Fading an octave out once its cells shrink
// toward a pixel is the band-limit a texture would get from mipmapping.
float OctaveFade(vec3 sp, float freq)
{
    float footprint = length(fwidth(sp)) * freq;
    return 1.0 - smoothstep(0.35, 0.90, footprint);
}

// kind: 1 rock, 2 gas giant, 3 ice giant, 4 cloud deck, 5 star. Every branch
// is tinted by the body's own colour, so Mars stays red, Jupiter ochre and
// Uranus pale cyan. Time is deliberately absent so a fixed scene time is
// byte-reproducible.
//
// The albedo deliberately peaks well below 1 in linear light. Shading adds
// ambient plus diffuse (up to 1.1), and the old bright albedo pushed the lit
// side through the tone map into white; every procedural planet came out as a
// pastel ball no matter how saturated its declared colour was. Keeping the
// base dark lets the hue and the surface contrast survive the tone map.
vec3 ProceduralAlbedo(vec3 sp, vec3 tone, int kind)
{
    // A little extra chroma: the declared hex colours are often a pastel
    // ochre or grey, and the lighting multiplies them down, so an unboosted
    // planet reads greyer than the colour the director wrote.
    float luma = dot(tone, vec3(0.2126, 0.7152, 0.0722));
    tone = clamp(mix(vec3(luma), tone, 1.35), 0.0, 1.0);

    // Every non-zonal field samples the sphere direction, never the UV: see
    // ProcNoise3 for the pole pinwheel a UV texture grows.
    float blotch = SpheroidFbm(sp, 1.6);
    float fine = SpheroidFbm(sp, 6.0);
    // How far toward the poles this texel sits, 0 at the equator. A polar
    // brightening that starts high and stays weak: strong darkening inside a
    // tight radius drew a hard ring across the top of Jupiter and Saturn, so
    // their discs read as a tiered wedding cake rather than a planet.
    float polar = smoothstep(0.90, 1.0, abs(sp.y));
    // Latitude in radians, from the sphere's own direction. The UV's v is not
    // a uniform angle: on a UV sphere the whole polar cap is squeezed into the
    // last few rows, so latitude bands drawn from uv.y pinch together at the
    // pole and spiral into a pinwheel. Seen from the camera's elevation the
    // polars of Jupiter and Saturn turned into vinyl-record spirals.
    float lat = asin(clamp(sp.y, -1.0, 1.0));
    float lon = atan(sp.z, sp.x);

    if (kind == 2)
    {
        // Gas giant: zonal bands warped by a slow flow, stretched streaks
        // along the flow, and one long-lived storm oval. Jupiter without its
        // belts reads as a grey ball, which is exactly what the flat rocky
        // branch produced.
        //
        // The warp must stay low-frequency: the first version drove the band
        // phase from a four-octave fBm, whose fine octaves alone shifted the
        // sine by several radians over a few pixels, so the belts dissolved
        // into mottling that read as a rocky ball. A second pass overshot the
        // other way: one huge octave over seven radians bent the belts into
        // long smooth waves that read as draped cloth. Real zonal flow keeps
        // the belt axes level and breaks their edges with eddies a belt wide,
        // so the phase now takes a gentle warp plus one mid-scale eddy field.
        float warp = ProcNoise3(sp * 2.6) - 0.5;
        float eddy = ProcNoise3(sp * vec3(6.0, 11.0, 6.0)) - 0.5;
        // About ten belts from pole to pole, the count Jupiter shows.
        float belts = lat * 21.0 + warp * 2.4 + eddy * 0.55 + sin(lon) * 0.25;
        float band = 0.5 + 0.5 * sin(belts);
        // A second, slower family gives belts of unequal width.
        band = mix(band, 0.5 + 0.5 * sin(belts * 0.5 + 1.7), 0.35);
        // The sine fades through its zero crossings, which reads as soft
        // cloud; pushing the transition steepens the belt edges into the
        // flat-topped bands a gas giant actually shows.
        band = smoothstep(0.06, 0.94, band);
        // Streaks stretched east-west: sampling the sphere direction with a
        // much finer scale along y than along x/z makes each cell long in
        // longitude and short in latitude, the shape of a zonal flow. Three
        // scales give each belt a fibre, its own eddies, and the fine
        // turbulence a photograph shows; the two fine ones fade out when the
        // planet is too small on screen to resolve them (see OctaveFade).
        float streakA = ProcNoise3(sp * vec3(8.0, 26.0, 8.0)) - 0.5;
        float streakB = (ProcNoise3(sp * vec3(18.0, 64.0, 18.0)) - 0.5)
            * OctaveFade(sp, 64.0);
        float streakC = (ProcNoise3(sp * vec3(34.0, 130.0, 34.0)) - 0.5)
            * OctaveFade(sp, 130.0);
        float shade = 0.14 + 0.66 * band
            + 0.16 * streakA + 0.11 * streakB + 0.08 * streakC;
        shade = clamp(shade, 0.0, 1.0);
        // Zone and belt are two different colours, not one colour at two
        // exposures: Jupiter's belts are brown and rust where its zones are
        // cream, and a single beige ramp is what made the disc read as a
        // sand dune. The belt hue is derived from the body's own colour so
        // Saturn's belts stay paler than Jupiter's.
        vec3 beltColor = tone * vec3(0.42, 0.27, 0.17);
        vec3 zoneColor = mix(tone, vec3(1.0, 0.95, 0.84), 0.35) * 0.82;
        vec3 color = mix(beltColor, zoneColor, shade);
        // The storm: a spot at a fixed direction in the body's own frame,
        // warmer than the belts. Placing it in UV put it on the seam for one
        // spin phase out of every turn; a direction on the sphere has no seam.
        float stormAngle = acos(clamp(
            dot(sp, normalize(vec3(0.46, -0.34, 0.82))), -1.0, 1.0));
        float storm = 1.0 - smoothstep(0.07, 0.13, stormAngle);
        vec3 stormColor = mix(beltColor, vec3(0.78, 0.34, 0.18), 0.65);
        color = mix(color, stormColor, storm * 0.85);
        // Polar hood: real gas giants haze over near the pole, and without it
        // the belts keep their contrast all the way in. Under a camera that
        // looks down on the ecliptic — which is how a solar system is shot —
        // every planet shows its pole, and unbroken belts there stack into
        // concentric rings that read as a target or a tiered cake. The hood
        // keeps some of the banding now: flattening the pole to one tone
        // painted a smooth cream cap over the top of the planet.
        float hood = smoothstep(0.62, 0.98, abs(sp.y));
        return mix(color, mix(beltColor, zoneColor, 0.55), hood * 0.55);
    }
    if (kind == 3)
    {
        // Ice giant: pale, almost cloudless, with faint bands and a few
        // brighter methane wisps.
        float warp = ProcNoise3(sp * 1.2) - 0.5;
        // About five belts over the pi of latitude. The first version used 11
        // radians across the UV, under two cycles: one soft gradient from pole
        // to pole, no banding at all.
        float band = 0.5 + 0.5 * sin(lat * 10.8 + warp * 3.0);
        float mottle = Stretch(blotch);
        float shade = 0.22 + 0.44 * band + 0.22 * mottle
            + 0.12 * Stretch(fine);
        // Pale is not the same as flat. Uranus and Neptune are low-contrast
        // in absolute terms, but the earlier endpoints (a tenth of the way
        // from tone*0.14 to a dim mix) spent the whole disc inside a tenth of
        // the display range, so the belts never showed at all.
        shade = smoothstep(0.10, 0.95, shade);
        vec3 dark = tone * 0.30;
        vec3 light = mix(tone, vec3(1.0), 0.45) * 0.88;
        vec3 color = mix(dark, light, shade);
        return mix(color, mix(tone, vec3(1.0), 0.50) * 0.80, polar * 0.22);
    }
    if (kind == 4)
    {
        // Cloud deck (Venus): chevron bands bent by a slow swirl, no hard
        // edges. The bands give the deck a direction; a pure fBm swirl is
        // featureless at planet scale for the same averaging reason as rock.
        float swirl = Stretch(SpheroidFbm(sp, 1.4));
        float band = 0.5 + 0.5 * sin(lat * 7.0 + swirl * 5.0);
        float streak = ProcNoise3(sp * 9.0);
        float shade = 0.18 + 0.44 * band + 0.26 * swirl + 0.12 * streak;
        shade = smoothstep(0.08, 0.98, shade);
        vec3 dark = tone * 0.34;
        vec3 light = mix(tone, vec3(1.0), 0.38) * 0.92;
        vec3 color = mix(dark, light, shade);
        return mix(color, mix(tone, vec3(1.0), 0.50) * 0.85, polar * 0.20);
    }
    if (kind == 5)
    {
        // Star: granulation cells. The limb and emission live in main().
        float g1 = ProcNoise3(sp * 9.0);
        float granule = 0.62 + 0.26 * g1 + 0.12 * fine;
        return mix(tone, vec3(1.0), 0.55) * granule;
    }

    // Rock (Mars, Mercury, moons): ridged mountain spines at two scales, grain,
    // and bright polar caps.
    //
    // The structure comes from single-octave noise on purpose. fBm is right
    // for grain, but as a structural field it is the wrong tool: four averaged
    // octaves concentrate inside a narrow band around their mean, so the
    // terrain peaks (1 - |2n-1| against a mean-centred n) only ever covered
    // the top third of its range and the surface stayed a soft gradient. One
    // octave spans the whole range; two scales of it give craters and ridges.
    // Frequencies are cell counts per unit radius, so a cell subtends about
    // 1/f radians: on a planet drawn 400 px across the disc, 7 gives
    // continent-sized patches and 48 gives few-pixel grain. The earlier
    // ladder topped out at 26, whose cells were still 16 px wide — that is
    // why the surface read as cloud rather than rock.
    // Provinces first: a slow field decides highland from lowland over a
    // third of the disc. Without it every ridged octave sits at one scale and
    // the surface reads as one even mottle — camouflage, not terrain.
    float province = Stretch(SpheroidFbm(sp, 2.2));
    float cells = ProcNoise3(sp * 7.0);
    float ridge = 1.0 - abs(2.0 * cells - 1.0);
    float coarse = 1.0 - abs(2.0 * ProcNoise3(sp * 15.0) - 1.0);
    // A third ridged scale makes chains rather than blobs: continents are
    // large and soft, but a planet's surface reads as rock from its ranges.
    // The finest scales fade once the body is small on screen (see
    // OctaveFade); a moon forty pixels across was otherwise television static.
    float chains = (1.0 - abs(2.0 * ProcNoise3(sp * 26.0) - 1.0))
        * OctaveFade(sp, 26.0);
    float grain = ProcNoise3(sp * 48.0) * OctaveFade(sp, 48.0);
    float shade = 0.34 * province + 0.24 * ridge + 0.22 * coarse
        + 0.16 * chains + 0.16 * grain + 0.08 * Stretch(fine) - 0.10;
    // The final pass clamps and applies gamma 1/2.2, which lifts every dark
    // value toward mid grey and collapses a linear 5:1 albedo spread to about
    // 1.6:1 on screen. Pushing the ramp through a smoothstep first restores the
    // hard light/dark separation that the terrain needs to read as terrain.
    shade = smoothstep(0.14, 0.90, shade);
    vec3 dark = tone * 0.06;
    vec3 light = mix(tone, vec3(1.0), 0.34) * 0.78;
    vec3 color = mix(dark, light, shade);
    return mix(color, mix(tone, vec3(1.0), 0.55) * 0.68, polar * 0.30);
}

vec3 HologramShade(vec3 normal, vec3 viewDir, vec3 albedo, vec3 baseColor,
                   vec3 lightDir)
{
    float ndl = max(dot(normal, lightDir), 0.0);
    float fresnel = pow(1.0 - clamp(dot(normal, viewDir), 0.0, 1.0),
                        uRimPower);

    // Scanlines are anchored to screen space, so they stay a property of the
    // projector instead of swimming with the object.
    float scan = 0.5 + 0.5 * sin(gl_FragCoord.y * 1.9 + uTime * 6.0);
    float scanMask = 1.0 - uScanline * (0.55 + 0.45 * scan);

    // A slow vertical band makes the surface read as a volumetric slice. A
    // procedural planet already carries its own latitude structure, so the
    // projector band is switched off there instead of fighting the belts.
    float band = uProceduralPlanet != 0
        ? 1.0 : 0.82 + 0.18 * sin(vViewPosition.y * 26.0 - uTime * 1.6);

    // Counter-light from the far side of the key, cooler than the key. It is
    // a directional fill, not a second environment probe: one extra dot
    // product that gives a solid body a readable shadow side.
    vec3 fillDir = normalize(vec3(-lightDir.x, abs(lightDir.y) * 0.6,
                                  -lightDir.z));
    float fill = uFillStrength * max(dot(normal, fillDir), 0.0);
    vec3 base = baseColor * albedo
            * (uAmbient + uDiffuse * ndl * uLightColor * uLightIntensity)
            * band
        + baseColor * albedo * fill * vec3(0.55, 0.72, 1.0);
    vec3 rim = uRimColor * fresnel * uRimStrength;
    // Blinn-Phong highlight in the same key-light direction. Only solid
    // materials enable it; the exponent is clamped so a zero uniform cannot
    // produce a NaN in pow().
    vec3 halfDir = normalize(lightDir + viewDir);
    float spec = pow(max(dot(normal, halfDir), 0.0), max(uShininess, 1.0));
    vec3 highlight =
        uLightColor * (spec * uSpecular * uLightIntensity);
    return (base + rim + highlight) * scanMask;
}

void main()
{
    vec3 normal = normalize(vNormalView);
    vec3 viewDir = normalize(-vViewPosition);
    if (uProceduralPlanet == 5)
    {
        // A star is a source, not a lit surface: a photosphere with limb
        // darkening, granulation and a deeper, redder rim. The first version
        // kept the limb at 0.55 and the granulation at a few percent, which
        // is physically right but invisible: the disc went through the tone
        // map as one flat pale egg. A visible photosphere needs the
        // granulation to sit at a scale the camera resolves and to stay
        // strong enough to survive the output gamma, and it needs the limb
        // dark enough that the falling-off region is below the clip.
        float mu = clamp(dot(normal, viewDir), 0.0, 1.0);
        float limb = 0.42 + 0.58 * pow(mu, 0.45);
        // Three scales: supergranulation at four cells across the disc,
        // granules at nine, and the fines. The fine octaves fade once the
        // star is small on screen (see OctaveFade), so a distant Sun stays a
        // clean disc instead of shimmering.
        vec3 sp = normalize(vLocalPosition);
        float granule = 1.0
            + 0.20 * (ProcNoise3(sp * 4.0) - 0.5)
            + 0.14 * (ProcNoise3(sp * 9.0) - 0.5)
            + 0.07 * (ProcNoise3(sp * 20.0) - 0.5) * OctaveFade(sp, 20.0)
            + 0.04 * (ProcNoise3(sp * 44.0) - 0.5) * OctaveFade(sp, 44.0);
        // The photosphere is warm gold with a whiter core. Mixing toward
        // pure white turned the Sun salmon, because white lifts the blue
        // channel the palette's warm colour deliberately lacks; the warm gold
        // below keeps the hue while the centre still blooms.
        vec3 core = mix(uColor, vec3(1.0, 0.90, 0.70), 0.55);
        // 1.18 lets the centre run past white — a star's core really is above
        // the display range — while the limb at 0.42 stays amber. With the
        // bloom knee soft the core blows out as heat and the limb keeps its
        // granulation; there is no hard cut anywhere for the noise to tear
        // into a jagged coastline.
        vec3 color = core * limb * granule * 1.18;
        // Limb darkening cools and reddens with it: looking through the
        // photosphere at a glancing angle samples its cooler upper layers.
        color *= mix(vec3(1.0), vec3(1.0, 0.88, 0.72),
                     pow(1.0 - mu, 2.0));
        // The centre burns hotter, over a wide area: at scene scale a star is
        // only fifty pixels across, and a hot core confined to the middle
        // third left the whole disc reading as a peach ball. Brightness, not
        // whiteness — multiplying keeps the star's own hue and lets the bloom
        // lift it toward white.
        float hot = smoothstep(0.35, 0.95, mu);
        color *= 1.0 + 0.12 * hot;
        outColor = vec4(ApplyStageFog(color, length(vViewPosition)), uOpacity);
        return;
    }
    vec3 albedo = vec3(1.0);
    vec3 baseColor = uColor;
    if (uUseTexture != 0)
    {
        // Textures are authored sRGB and uploaded as sRGB, so this sample is
        // already linear. REPEAT wrapping is what makes atlas-space UVs from
        // the pack usable at a per-model scale.
        albedo = texture(uTexture, vTexCoord * uTextureScale).rgb;
        // tint=0 keeps the map's own albedo; tint=1 multiplies by the palette
        // colour exactly as the pre-tint shader did.
        baseColor = mix(vec3(1.0), uColor, uTextureTint);
    }
    else if (uProceduralPlanet != 0)
    {
        // Source colour only: the generated albedo already carries the
        // planet's hue, and the palette tint would flatten it.
        vec3 sp = normalize(vLocalPosition);
        albedo = ProceduralAlbedo(sp, uColor, uProceduralPlanet);
        baseColor = vec3(1.0);
        // Relief shading. A height field differentiated on the sphere tilts
        // the shading normal by its own slope, so ridges catch the key light
        // and the far wall of a basin falls dark. Colour alone always reads as
        // a painted ball, however strong the albedo contrast — every rocky
        // planet so far looked like clay for exactly this reason. Gas and ice
        // giants are smooth in reality, so only the rocky branch has relief.
        if (uProceduralPlanet == 1)
        {
            const float e = 0.015;
            // Two scales of height: continents at 5 cells and crumpled rock
            // at 13. The slope of a noise field scales with its frequency, so
            // the weight below already accounts for the finer octave being
            // the steeper one.
            float h0 = RockHeight(sp);
            vec3 slope = vec3(
                RockHeight(sp + vec3(e, 0.0, 0.0)) - h0,
                RockHeight(sp + vec3(0.0, e, 0.0)) - h0,
                RockHeight(sp + vec3(0.0, 0.0, e)) - h0) / e;
            // Only the part across the surface casts a shadow; the part along
            // the sphere normal is just a height change.
            slope -= sp * dot(slope, sp);
            normal = normalize(normal - uNormalMatrix * slope * 0.032);
        }
    }
    // A scene with a star lights its bodies from that star, so every planet's
    // terminator points away from the centre of the system — one rule that
    // works for any arrangement the director draws. Without a star the
    // procedural surfaces keep the raking key light: the shared upper-left
    // light sits almost on the view axis and lit a lone planet like a flat
    // disc with no terminator.
    vec3 lightDir = uLightDirView;
    if (uProceduralPlanet != 0)
    {
        lightDir = uStarLightOn > 0.5
            ? normalize(uStarLightPos - vViewPosition)
            : normalize(mix(uLightDirView, vec3(-0.90, 0.55, 0.30), 0.75));
    }
    vec3 shaded = HologramShade(normal, viewDir, albedo, baseColor, lightDir);
    // A star is a source, not a surface: add its own colour on top so the
    // HDR bloom picks it up as light.
    shaded += uColor * uEmissive;
    // A planet's atmosphere glows at the limb in its own hue, brighter on the
    // lit side. Without it the silhouette ends in a hard dark edge and the
    // body reads as a cut-out pasted on the stage instead of a sphere in air.
    if (uProceduralPlanet != 0)
    {
        float limbMu = clamp(dot(normal, viewDir), 0.0, 1.0);
        float atmo = pow(1.0 - limbMu, 3.0);
        float litSide = 0.18 + 0.82 * max(dot(normal, lightDir), 0.0);
        shaded += albedo * atmo * 0.40 * litSide;
    }
    outColor = vec4(ApplyStageFog(shaded, length(vViewPosition)), uOpacity);
}
)glsl";
}

const char* HologramSdfVertexSource()
{
    return R"glsl(
#version 330 core

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aTexCoord;

uniform mat4 uModel;
uniform mat4 uView;
uniform mat4 uViewProjection;
uniform float uBounds;

out vec3 vLocalPosition;
out vec3 vBoxPosition;

void main()
{
    vec3 local = aPosition * uBounds;
    vec4 world = uModel * vec4(local, 1.0);

    vLocalPosition = local;
    vBoxPosition = aPosition;

    gl_Position = uViewProjection * world;
}
)glsl";
}

std::string HologramSdfFragmentSource(const std::string& mapBody)
{
    std::ostringstream source;
    source << R"glsl(
#version 330 core

in vec3 vLocalPosition;
in vec3 vBoxPosition;

uniform mat4 uModel;
uniform mat4 uModelInverse;
uniform mat4 uView;
uniform mat4 uViewProjection;
uniform mat3 uNormalMatrix;
uniform vec3 uEyeWorld;
uniform float uBounds;
uniform vec3 uColor;
uniform vec3 uRimColor;
uniform vec3 uLightDirView;
uniform float uOpacity;
uniform float uRimStrength;
uniform float uRimPower;
uniform float uDiffuse;
uniform float uAmbient;
uniform float uScanline;
uniform float uTime;
// Mirrors the mesh shader's Blinn-Phong term so the renderer can set the same
// uniform set on every 3D program. Defaults keep the orb unchanged.
uniform float uSpecular;
uniform float uShininess;
uniform vec3 uFogColor;
uniform float uFogNear;
uniform float uFogFar;
uniform float uFogStrength;

out vec4 outColor;

vec3 ApplyStageFog(vec3 color, float viewDistance)
{
    float span = max(uFogFar - uFogNear, 1.0e-4);
    float t = clamp((viewDistance - uFogNear) / span, 0.0, 1.0);
    t = t * t * (3.0 - 2.0 * t);
    return mix(color, uFogColor, t * uFogStrength);
}

float map(vec3 p)
{
    return )glsl"
           << mapBody << R"glsl(;
}

vec3 mapNormal(vec3 p, float h)
{
    return normalize(vec3(
        map(p + vec3(h, 0.0, 0.0)) - map(p - vec3(h, 0.0, 0.0)),
        map(p + vec3(0.0, h, 0.0)) - map(p - vec3(0.0, h, 0.0)),
        map(p + vec3(0.0, 0.0, h)) - map(p - vec3(0.0, 0.0, h))));
}

void main()
{
    // The rasterised cube supplies the ray's entry point. Marching starts
    // there instead of at the eye so the 96-step budget is spent inside the
    // bounding volume.
    vec3 rayOrigin = (uModelInverse * vec4(uEyeWorld, 1.0)).xyz;
    vec3 rayDir = normalize(vLocalPosition - rayOrigin);
    vec3 p = vLocalPosition;

    float eps = max(0.0015 * uBounds, 0.0002);
    float tMax = 2.2 * uBounds;
    float t = 0.0;
    bool hit = false;

    for (int i = 0; i < 96; ++i)
    {
        p = vLocalPosition + rayDir * t;
        float d = map(p);
        if (d < eps)
        {
            hit = true;
            break;
        }
        t += max(d, 0.35 * eps);
        if (t > tMax)
        {
            break;
        }
    }

    if (!hit)
    {
        discard;
    }

    float h = max(0.0015 * uBounds, 0.0002);
    vec3 localNormal = mapNormal(p, h);

    vec4 world = uModel * vec4(p, 1.0);
    vec4 clip = uViewProjection * world;
    gl_FragDepth = clamp((clip.z / clip.w) * 0.5 + 0.5, 0.0, 1.0);

    vec3 normal = normalize(uNormalMatrix * localNormal);
    vec3 viewPosition = (uView * world).xyz;
    vec3 viewDir = normalize(-viewPosition);

    float ndl = max(dot(normal, uLightDirView), 0.0);
    float fresnel = pow(1.0 - clamp(dot(normal, viewDir), 0.0, 1.0),
                        uRimPower);
    float scan = 0.5 + 0.5 * sin(gl_FragCoord.y * 1.9 + uTime * 6.0);
    float scanMask = 1.0 - uScanline * (0.55 + 0.45 * scan);
    float band = 0.82 + 0.18 * sin(viewPosition.y * 26.0 - uTime * 1.6);

    vec3 base = uColor * (uAmbient + uDiffuse * ndl) * band;
    vec3 rim = uRimColor * fresnel * uRimStrength;
    vec3 halfDir = normalize(uLightDirView + viewDir);
    float spec = pow(max(dot(normal, halfDir), 0.0), max(uShininess, 1.0));

    vec3 shaded = (base + rim + vec3(spec * uSpecular)) * scanMask;
    outColor = vec4(ApplyStageFog(shaded, length(viewPosition)), uOpacity);
}
)glsl";
    return source.str();
}

const char* HologramLineVertexSource()
{
    return R"glsl(
#version 330 core

layout(location = 0) in vec3 aPosition;
layout(location = 1) in vec4 aColor;

uniform mat4 uView;
uniform mat4 uViewProjection;
// Clip-space depth nudge toward the eye. Structural edges lie exactly on the
// surface they trace, so their fragments sit within a depth-buffer ULP of the
// face and lose a LEQUAL comparison by rounding noise. Polygon offset is not
// reliable for a screen-facing ribbon; a fixed NDC bias in `w` units is.
uniform float uDepthNudge;

out vec4 vColor;
out vec3 vViewPosition;

void main()
{
    vec4 viewPosition = uView * vec4(aPosition, 1.0);
    vColor = aColor;
    vViewPosition = viewPosition.xyz;
    gl_Position = uViewProjection * vec4(aPosition, 1.0);
    gl_Position.z -= uDepthNudge * gl_Position.w;
}
)glsl";
}

const char* HologramLineFragmentSource()
{
    return R"glsl(
#version 330 core

in vec4 vColor;
in vec3 vViewPosition;

uniform float uTime;
uniform float uScanline;
uniform vec3 uFogColor;
uniform float uFogNear;
uniform float uFogFar;
uniform float uFogStrength;
// Additive weight for the whole batch. 1 is the authored stroke weight; the
// depth-ignoring underlay pass uses a fraction so the far side of a body
// reads as a faint continuation instead of a second bright cage.
uniform float uWeight;
// Extra alpha attenuation with distance (0 disables). Fog alone only shifts
// hue; under additive blending a fully fogged far line still adds radiance,
// so a body's far cage piles onto its near one. Fading alpha makes depth
// legible and caps the total added energy.
uniform float uDepthFade;

out vec4 outColor;

void main()
{
    // The same projector scanline the hologram material uses, at a lower
    // strength: lines are read, so the band must not break the stroke.
    float scan = 0.5 + 0.5 * sin(gl_FragCoord.y * 1.9 + uTime * 6.0);
    float mask = 1.0 - uScanline * (0.55 + 0.45 * scan);

    float span = max(uFogFar - uFogNear, 1.0e-4);
    float t = clamp((length(vViewPosition) - uFogNear) / span, 0.0, 1.0);
    t = t * t * (3.0 - 2.0 * t);
    vec3 color = mix(vColor.rgb, uFogColor, t * uFogStrength);
    float fade = 1.0 - uDepthFade * t;

    outColor = vec4(color * mask, vColor.a * uWeight * fade);
}
)glsl";
}

const char* KhseBackdropVertexSource()
{
    return R"glsl(
#version 330 core

layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aTexCoord;

out vec2 v_TexCoords;

void main()
{
    v_TexCoords = aTexCoord;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)glsl";
}

const char* KhseBackdropFragmentSource()
{
    return R"glsl(
#version 330 core

// Document-driven backdrop. The vertical gradient, radial glow, star field
// and nebula are all pure functions of the normalized stage coordinate, the
// viewport and scene time — no random source, so a fixed time renders the
// same field on every machine.

in vec2 v_TexCoords;

uniform vec2 uResolution;
uniform float uTime;
uniform int uMode; // 0 solid, 1 gradient, 2 starfield, 3 nebula,
                   // 4 atmosphere, 5 grid, 6 noise, 7 minimal
uniform vec3 uTopColor;
uniform vec3 uBottomColor;
uniform vec3 uGlowColor;
uniform vec2 uGlowCenter;  // pixels, top-left origin
uniform float uGlowRadius; // pixels
uniform float uGlowStrength;
uniform float uStars;
uniform float uNebula;
uniform float uVignette;
uniform float uParallax;
uniform float uGrid;
uniform float uHaze;

out vec4 FragColor;

float Hash21(vec2 p)
{
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float ValueNoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 t = f * f * (3.0 - 2.0 * f);
    float a = Hash21(i);
    float b = Hash21(i + vec2(1.0, 0.0));
    float c = Hash21(i + vec2(0.0, 1.0));
    float d = Hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, t.x), mix(c, d, t.x), t.y);
}

float Fbm(vec2 p)
{
    float value = 0.0;
    float amplitude = 0.5;
    for (int i = 0; i < 5; ++i)
    {
        value += amplitude * ValueNoise(p);
        p = p * 2.03 + 17.1;
        amplitude *= 0.5;
    }
    return value;
}

void main()
{
    // UI textures arrive flipped; work in a top-left origin like the rest of
    // the stage, so glow_y = 0 is the top edge.
    vec2 uv = vec2(v_TexCoords.x, 1.0 - v_TexCoords.y);

    vec3 color = uMode == 0
        ? uTopColor
        : mix(uTopColor, uBottomColor, smoothstep(0.0, 1.0, uv.y));

    vec2 pixels = uv * uResolution;
    float glowDistance = length(pixels - uGlowCenter) / max(uGlowRadius, 1.0);
    float glow = exp(-glowDistance * glowDistance * 2.2);
    color += uGlowColor * glow * uGlowStrength;

    // Parallax drifts the distant layers without re-seeding them: the offset
    // is a pure function of scene time, so a fixed time is reproducible.
    vec2 starUv = uv + vec2(uTime * uParallax * 0.0018,
                            uTime * uParallax * 0.0007);

    if (uNebula > 0.001)
    {
        vec2 q = starUv * 4.0;
        q.x *= uResolution.x / max(uResolution.y, 1.0);
        float n1 = Fbm(q + vec2(uTime * 0.008, -uTime * 0.005));
        float n2 = Fbm(q * 2.1 + vec2(-uTime * 0.011, uTime * 0.007));
        float wash = smoothstep(0.34, 0.96, n1 * 0.72 + n2 * 0.28);
        vec3 tint = mix(uGlowColor, uTopColor + uGlowColor * 0.5, 0.35);
        color += tint * wash * uNebula * 0.22;
    }

    if (uStars > 0.001)
    {
        // A fixed normalized grid: star positions do not move when the
        // framebuffer resolution changes.
        vec2 grid = starUv * vec2(180.0, 101.0);
        vec2 cell = floor(grid);
        vec2 local = fract(grid) - 0.5;
        float seed = Hash21(cell);
        if (seed > 0.989)
        {
            vec2 offset = vec2(Hash21(cell + 3.7), Hash21(cell + 9.1)) - 0.5;
            float d = length(local - offset * 0.55);
            float spark = smoothstep(0.22, 0.0, d);
            float twinkle =
                0.55 + 0.45 * sin(uTime * (1.0 + seed * 5.0) + seed * 40.0);
            vec3 starColor = mix(vec3(0.78, 0.84, 1.0), uGlowColor, 0.22);
            color += starColor * spark * twinkle * uStars
                * (0.20 + seed * 0.45);
        }
    }

    if (uHaze > 0.001)
    {
        // A soft horizon band for atmosphere scenes. Centred below the frame
        // middle so the subject still sits against the darker upper field.
        float band = exp(-pow((uv.y - 0.68) / 0.20, 2.0));
        color += uGlowColor * band * uHaze * 0.30;
    }

    if (uGrid > 0.001)
    {
        // Technical reference grid, compressed toward the horizon so it
        // reads as a ground plane rather than wallpaper.
        vec2 gp = vec2(uv.x * 16.0, pow(max(uv.y, 0.02), 1.7) * 14.0);
        vec2 edge = abs(fract(gp) - 0.5);
        float line = smoothstep(0.035, 0.0, 0.5 - max(edge.x, edge.y));
        // Ground plane, not wallpaper: the grid fades in below the horizon
        // line and never reaches the upper field.
        float fade = smoothstep(0.30, 0.80, uv.y);
        vec3 gridColor = mix(uGlowColor, vec3(0.55, 0.68, 0.82), 0.55);
        color += gridColor * line * uGrid * fade * 0.10;
    }

    float radius = length(uv - 0.5) * 1.35;
    color *= mix(1.0, smoothstep(0.95, 0.25, radius), uVignette);

    FragColor = vec4(color, 1.0);
}
)glsl";
}

} // namespace klina::hologram::detail
