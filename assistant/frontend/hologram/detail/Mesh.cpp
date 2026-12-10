#include "frontend/hologram/detail/HologramInternal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <numeric>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>

#include "frontend/hologram/detail/AssetRegistry.h"
#include "klina/common/Log.h"

namespace klina::hologram::detail
{

namespace
{

// OBJ indices are 1-based; negative indices count back from the latest
// declaration at the point the face is read, so resolution needs the current
// table size instead of a post-pass.
int ResolveObjIndex(const std::string& token, int count)
{
    if (token.empty())
    {
        return -1;
    }
    const int index = std::atoi(token.c_str());
    if (index < 0)
    {
        return count + index;
    }
    if (index > 0)
    {
        return index - 1;
    }
    return -1;
}

struct ObjCorner
{
    int position = -1;
    int texCoord = -1;
    int normal = -1;
};

// Accepts every OBJ corner spelling: `v`, `v/vt`, `v//vn` and `v/vt/vn`.
// Empty fields (`v//vn`) resolve to -1.
ObjCorner ParseCorner(const std::string& token, int positionCount,
                      int texCoordCount, int normalCount)
{
    ObjCorner corner;
    const std::size_t first = token.find('/');
    corner.position = ResolveObjIndex(
        first == std::string::npos ? token : token.substr(0, first),
        positionCount);
    if (first != std::string::npos)
    {
        const std::size_t second = token.find('/', first + 1);
        const std::string_view texCoordToken =
            second == std::string::npos
            ? std::string_view(token).substr(first + 1)
            : std::string_view(token).substr(first + 1,
                                             second - first - 1);
        if (!texCoordToken.empty())
        {
            corner.texCoord = ResolveObjIndex(std::string(texCoordToken),
                                              texCoordCount);
        }
        if (second != std::string::npos)
        {
            corner.normal = ResolveObjIndex(token.substr(second + 1),
                                            normalCount);
        }
    }
    return corner;
}

// `s 1` / `s 2` ... select a smoothing group, `s off` and `s 0` turn smoothing
// off. Unknown spellings are treated as a single group rather than dropped.
int ParseSmoothGroup(const std::string& token)
{
    if (token == "off" || token == "0")
    {
        return 0;
    }
    char* end = nullptr;
    const long value = std::strtol(token.c_str(), &end, 10);
    if (end == token.c_str() || value <= 0)
    {
        return 1;
    }
    return static_cast<int>(value);
}

Mesh ParseObj(const std::string& path, const AssetLimits& limits,
              std::string& error)
{
    Mesh mesh;
    error.clear();

    // Check the file budget before opening: a text parser must never start
    // streaming an oversized asset just to discover the size.
    std::error_code sizeError;
    const std::uintmax_t fileBytes = std::filesystem::file_size(path,
                                                                sizeError);
    if (sizeError)
    {
        error = "cannot size OBJ: " + sizeError.message();
        return mesh;
    }
    if (fileBytes > limits.maxModelBytes)
    {
        error = "OBJ is over the " + std::to_string(limits.maxModelBytes)
            + "-byte budget";
        return mesh;
    }

    std::ifstream stream(path);
    if (!stream)
    {
        error = "cannot open OBJ";
        return mesh;
    }

    const auto fail = [&error](const std::string& message) {
        error = message;
        return Mesh{};
    };

    int currentSmoothGroup = 0;
    std::string line;
    while (std::getline(stream, line))
    {
        // One pathological line (e.g. a face with millions of tokens) is a
        // malformed asset, not something to allocate first and inspect later.
        if (line.size() > limits.maxObjLineBytes)
        {
            return fail("OBJ line exceeds the "
                        + std::to_string(limits.maxObjLineBytes)
                        + "-byte budget");
        }
        if (line.compare(0, 2, "v ") == 0)
        {
            if (mesh.positions.size() >= limits.maxModelVertices)
            {
                return fail("OBJ has more than "
                            + std::to_string(limits.maxModelVertices)
                            + " vertices");
            }
            std::istringstream values(line.substr(2));
            glm::vec3 position(0.0f);
            values >> position.x >> position.y >> position.z;
            mesh.positions.push_back(position);
        }
        else if (line.compare(0, 3, "vn ") == 0)
        {
            if (mesh.normals.size() >= limits.maxModelNormals)
            {
                return fail("OBJ has more than "
                            + std::to_string(limits.maxModelNormals)
                            + " normals");
            }
            std::istringstream values(line.substr(3));
            glm::vec3 normal(0.0f);
            values >> normal.x >> normal.y >> normal.z;
            mesh.normals.push_back(normal);
        }
        else if (line.compare(0, 3, "vt ") == 0)
        {
            if (mesh.texCoords.size() >= limits.maxModelTexCoords)
            {
                return fail("OBJ has more than "
                            + std::to_string(limits.maxModelTexCoords)
                            + " texture coordinates");
            }
            std::istringstream values(line.substr(3));
            glm::vec2 texCoord(0.0f);
            // The optional third component is the OBJ `w`; the hologram
            // material is 2D, so it is read past and ignored.
            values >> texCoord.x >> texCoord.y;
            mesh.texCoords.push_back(texCoord);
        }
        else if (line.compare(0, 2, "s ") == 0)
        {
            std::istringstream values(line.substr(2));
            std::string token;
            values >> token;
            mesh.hasSmoothingGroups = true;
            currentSmoothGroup = ParseSmoothGroup(token);
        }
        else if (line.compare(0, 2, "f ") == 0)
        {
            std::istringstream values(line.substr(2));
            std::vector<ObjCorner> corners;
            std::string token;
            while (values >> token)
            {
                if (corners.size() >= limits.maxFaceCorners)
                {
                    return fail("OBJ face has more than "
                                + std::to_string(limits.maxFaceCorners)
                                + " corners");
                }
                const ObjCorner corner = ParseCorner(
                    token, static_cast<int>(mesh.positions.size()),
                    static_cast<int>(mesh.texCoords.size()),
                    static_cast<int>(mesh.normals.size()));
                if (corner.position >= static_cast<int>(mesh.positions.size()))
                {
                    return fail("OBJ face references vertex index "
                                + std::to_string(corner.position + 1)
                                + " but the file has "
                                + std::to_string(mesh.positions.size()));
                }
                if (corner.position >= 0)
                {
                    corners.push_back(corner);
                }
            }
            // Fan triangulation handles the triangles Kenney exports and any
            // quad an .obj from elsewhere may carry. Each triangle keeps the
            // authored normal indices and the active smoothing group.
            for (std::size_t i = 2; i < corners.size(); ++i)
            {
                if (mesh.triangles.size() >= limits.maxModelTriangles)
                {
                    return fail("OBJ has more than "
                                + std::to_string(limits.maxModelTriangles)
                                + " triangles");
                }
                MeshTriangle triangle;
                triangle.a = corners[0].position;
                triangle.b = corners[i - 1].position;
                triangle.c = corners[i].position;
                triangle.normalIndex[0] = corners[0].normal;
                triangle.normalIndex[1] = corners[i - 1].normal;
                triangle.normalIndex[2] = corners[i].normal;
                triangle.texCoordIndex[0] = corners[0].texCoord;
                triangle.texCoordIndex[1] = corners[i - 1].texCoord;
                triangle.texCoordIndex[2] = corners[i].texCoord;
                triangle.smoothGroup = currentSmoothGroup;
                mesh.triangles.push_back(triangle);
            }
        }
    }
    if (stream.bad())
    {
        return fail("cannot read OBJ");
    }

    if (mesh.positions.empty() || mesh.triangles.empty())
    {
        error = "OBJ has no geometry";
        LOG_WARN("Mesh: no geometry in " << path);
        // A failed load must not expose half-built geometry: callers treat an
        // unloaded Mesh as "draw the manifest placeholder", and stale vertex
        // buffers here would otherwise be inspected as if they were valid.
        return fail("OBJ has no geometry");
    }

    // Authored normals are only usable when every corner references a valid
    // `vn`; a partially annotated file falls back to group/angle smoothing.
    mesh.hasAuthoredNormals = !mesh.normals.empty();
    mesh.hasTexCoords = !mesh.texCoords.empty();
    for (const MeshTriangle& triangle : mesh.triangles)
    {
        for (int corner = 0; corner < 3; ++corner)
        {
            if (mesh.hasAuthoredNormals
                && (triangle.normalIndex[corner] < 0
                    || triangle.normalIndex[corner]
                        >= static_cast<int>(mesh.normals.size())))
            {
                mesh.hasAuthoredNormals = false;
            }
            if (mesh.hasTexCoords
                && (triangle.texCoordIndex[corner] < 0
                    || triangle.texCoordIndex[corner]
                        >= static_cast<int>(mesh.texCoords.size())))
            {
                mesh.hasTexCoords = false;
            }
        }
    }

    // Face normals, plus unique edges with their two adjacent faces. Edges let
    // the renderer draw the silhouette brighter than interior facets without
    // stamping every triangle border twice.
    std::unordered_map<std::uint64_t, int> edgeLookup;
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
    {
        MeshTriangle& triangle = mesh.triangles[t];
        const glm::vec3 a = mesh.positions[triangle.a];
        const glm::vec3 b = mesh.positions[triangle.b];
        const glm::vec3 c = mesh.positions[triangle.c];
        const glm::vec3 normal = glm::cross(b - a, c - a);
        const float length = glm::length(normal);
        triangle.normal = length > 0.000001f ? normal / length : glm::vec3(0.0f);

        const int corner[3] = {triangle.a, triangle.b, triangle.c};
        for (int e = 0; e < 3; ++e)
        {
            const int from = corner[e];
            const int to = corner[(e + 1) % 3];
            const int low = std::min(from, to);
            const int high = std::max(from, to);
            const std::uint64_t key =
                (static_cast<std::uint64_t>(low) << 32)
                | static_cast<std::uint32_t>(high);
            const auto found = edgeLookup.find(key);
            if (found == edgeLookup.end())
            {
                edgeLookup.emplace(key, static_cast<int>(mesh.edges.size()));
                mesh.edges.push_back(
                    {low, high, static_cast<int>(t), -1});
            }
            else
            {
                mesh.edges[static_cast<std::size_t>(found->second)].faceB =
                    static_cast<int>(t);
            }
        }
    }

    mesh.loaded = true;
    LOG_INFO("Mesh: " << path << " (" << mesh.positions.size() << " vertices, "
                      << mesh.triangles.size() << " triangles)");
    return mesh;
}

} // namespace

std::string ContentRoot()
{
    if (const char* env = std::getenv("KLINA_ASSETS_DIR"))
    {
        if (env[0] != '\0')
        {
            return env;
        }
    }
#ifdef KLINA_CONTENT_DIR
    return KLINA_CONTENT_DIR;
#else
    return "assistant/assets";
#endif
}

Mesh LoadObjMesh(const std::string& path, const AssetLimits& limits,
                 std::string* error)
{
    std::string localError;
    Mesh mesh = ParseObj(path, limits, localError);
    if (error != nullptr)
    {
        *error = localError;
    }
    return mesh;
}

std::shared_ptr<const MeshResource3D> BuildRenderMesh3D(const Mesh& mesh,
                                                        bool flatShading,
                                                        bool withTexCoords)
{
    const std::size_t positionCount = mesh.positions.size();
    if (positionCount == 0 || mesh.triangles.empty())
    {
        return nullptr;
    }

    // Faces within 60 degrees of each other may share a normal when the file
    // carries neither authored normals nor smoothing groups. A cube corner is
    // 90 degrees, so it splits; a tessellated curve stays smooth.
    constexpr float kHardEdgeCosine = 0.5f;

    struct FaceNormal
    {
        glm::vec3 unit{0.0f};
        glm::vec3 weighted{0.0f};
        bool valid = false;
    };
    std::vector<FaceNormal> faces(mesh.triangles.size());
    // Some Asset Forge exports (the Kenney astronaut's head, for example)
    // contain a doubled shell: the same three positions appear twice with
    // opposite winding and opposite authored normals. The renderer is
    // unculled and the colour pass blends additively at equal depth, so both
    // copies shade the same pixel and the doubled region reads twice as
    // bright as its neighbours. Keeping the first occurrence of any exact
    // position-triple restores a single shell without touching the 2D path.
    std::map<std::array<int, 3>, std::size_t> seenTriangles;
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
    {
        const MeshTriangle& triangle = mesh.triangles[t];
        if (triangle.a < 0 || triangle.b < 0 || triangle.c < 0
            || static_cast<std::size_t>(triangle.a) >= positionCount
            || static_cast<std::size_t>(triangle.b) >= positionCount
            || static_cast<std::size_t>(triangle.c) >= positionCount)
        {
            continue;
        }
        const glm::vec3& a = mesh.positions[static_cast<std::size_t>(triangle.a)];
        const glm::vec3& b = mesh.positions[static_cast<std::size_t>(triangle.b)];
        const glm::vec3& c = mesh.positions[static_cast<std::size_t>(triangle.c)];
        const glm::vec3 weighted = glm::cross(b - a, c - a);
        const float length = glm::length(weighted);
        if (length <= 1.0e-8f)
        {
            continue;
        }
        std::array<int, 3> key{{triangle.a, triangle.b, triangle.c}};
        std::sort(key.begin(), key.end());
        if (!seenTriangles.emplace(key, t).second)
        {
            continue;
        }
        faces[t].weighted = weighted;
        faces[t].unit = weighted / length;
        faces[t].valid = true;
    }

    enum class Mode
    {
        Authored,
        Groups,
        Angle,
        Flat,
    };
    const Mode mode = flatShading
        ? Mode::Flat
        : (mesh.hasAuthoredNormals ? Mode::Authored
                                   : (mesh.hasSmoothingGroups ? Mode::Groups
                                                              : Mode::Angle));

    // Angle mode: cluster the faces incident to each position. Deterministic
    // because positions and triangles are visited in file order and components
    // are numbered by first encounter.
    std::vector<int> cornerCluster(mesh.triangles.size() * 3u, -1);
    if (mode == Mode::Angle)
    {
        std::vector<std::vector<int>> incident(positionCount);
        for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
        {
            if (!faces[t].valid)
            {
                continue;
            }
            const MeshTriangle& triangle = mesh.triangles[t];
            const int corners[3] = {triangle.a, triangle.b, triangle.c};
            for (int corner = 0; corner < 3; ++corner)
            {
                const int position = corners[corner];
                if (position >= 0
                    && static_cast<std::size_t>(position) < positionCount)
                {
                    incident[static_cast<std::size_t>(position)].push_back(
                        static_cast<int>(t));
                }
            }
        }

        for (std::size_t position = 0; position < positionCount; ++position)
        {
            std::vector<int>& list = incident[position];
            if (list.empty())
            {
                continue;
            }
            std::sort(list.begin(), list.end());
            list.erase(std::unique(list.begin(), list.end()), list.end());

            const std::size_t count = list.size();
            std::vector<int> parent(count);
            std::iota(parent.begin(), parent.end(), 0);
            const auto find = [&parent](int node) {
                while (parent[static_cast<std::size_t>(node)] != node)
                {
                    parent[static_cast<std::size_t>(node)] =
                        parent[static_cast<std::size_t>(
                            parent[static_cast<std::size_t>(node)])];
                    node = parent[static_cast<std::size_t>(node)];
                }
                return node;
            };
            const auto unite = [&parent, &find](int first, int second) {
                const int a = find(first);
                const int b = find(second);
                if (a != b)
                {
                    parent[static_cast<std::size_t>(a)] = b;
                }
            };
            for (std::size_t i = 0; i < count; ++i)
            {
                for (std::size_t j = i + 1; j < count; ++j)
                {
                    if (glm::dot(faces[static_cast<std::size_t>(list[i])].unit,
                                 faces[static_cast<std::size_t>(list[j])].unit)
                        >= kHardEdgeCosine)
                    {
                        unite(static_cast<int>(i), static_cast<int>(j));
                    }
                }
            }

            std::map<int, int> componentOfRoot;
            for (std::size_t i = 0; i < count; ++i)
            {
                const int root = find(static_cast<int>(i));
                if (componentOfRoot.find(root) == componentOfRoot.end())
                {
                    componentOfRoot.emplace(root,
                                            static_cast<int>(
                                                componentOfRoot.size()));
                }
            }
            for (std::size_t i = 0; i < count; ++i)
            {
                const int triangle = list[i];
                const int component =
                    componentOfRoot[find(static_cast<int>(i))];
                const MeshTriangle& face =
                    mesh.triangles[static_cast<std::size_t>(triangle)];
                const int corners[3] = {face.a, face.b, face.c};
                for (int corner = 0; corner < 3; ++corner)
                {
                    if (corners[corner] == static_cast<int>(position))
                    {
                        cornerCluster[static_cast<std::size_t>(triangle) * 3u
                                      + static_cast<std::size_t>(corner)] =
                            component;
                    }
                }
            }
        }
    }

    auto resource = std::make_shared<MeshResource3D>();
    resource->indices.reserve(mesh.triangles.size() * 3u);

    // A key isolates every corner that needs its own normal. The second field
    // is the authored normal index, the OBJ smoothing group, the angle
    // cluster, or a per-triangle code for flat shading. The third field is the
    // authored `vt` index, and stays 0 unless textures were requested, so an
    // untextured build welds exactly as before.
    const bool useAuthoredUv = withTexCoords && mesh.hasTexCoords;
    using VertexKey = std::tuple<int, int, int>;
    std::map<VertexKey, std::uint32_t> vertexOf;
    std::map<VertexKey, glm::vec3> weightedSum;

    for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
    {
        const MeshTriangle& triangle = mesh.triangles[t];
        if (!faces[t].valid)
        {
            continue;
        }
        const int corners[3] = {triangle.a, triangle.b, triangle.c};
        for (int corner = 0; corner < 3; ++corner)
        {
            const int position = corners[corner];
            if (position < 0
                || static_cast<std::size_t>(position) >= positionCount)
            {
                continue;
            }
            int selector = 0;
            switch (mode)
            {
            case Mode::Authored:
                selector = triangle.normalIndex[corner];
                break;
            case Mode::Groups:
                // Group 0 is "smoothing off": each face owns its corners.
                selector = triangle.smoothGroup > 0
                    ? triangle.smoothGroup
                    : -1 - static_cast<int>(t);
                break;
            case Mode::Angle:
                selector = cornerCluster[t * 3u
                                         + static_cast<std::size_t>(corner)];
                break;
            case Mode::Flat:
                selector = -1 - static_cast<int>(t);
                break;
            }
            const int texCoordSelector =
                useAuthoredUv ? triangle.texCoordIndex[corner] : 0;
            const VertexKey key(position, selector, texCoordSelector);

            auto found = vertexOf.find(key);
            std::uint32_t index = 0;
            if (found == vertexOf.end())
            {
                index = static_cast<std::uint32_t>(resource->vertices.size());
                Vertex vertex;
                vertex.position =
                    mesh.positions[static_cast<std::size_t>(position)];
                // Filled in after every contribution has been accumulated.
                vertex.normal = glm::vec3(0.0f, 1.0f, 0.0f);
                vertex.texCoord = useAuthoredUv
                    ? mesh.texCoords[static_cast<std::size_t>(
                          texCoordSelector)]
                    : glm::vec2(0.0f);
                resource->vertices.push_back(vertex);
                vertexOf.emplace(key, index);
                if (mode != Mode::Authored)
                {
                    weightedSum.emplace(key, glm::vec3(0.0f));
                }
            }
            else
            {
                index = found->second;
            }
            if (mode != Mode::Authored)
            {
                weightedSum[key] += faces[t].weighted;
            }
            resource->indices.push_back(index);
        }
    }

    if (resource->indices.empty())
    {
        return nullptr;
    }

    for (const auto& entry : vertexOf)
    {
        Vertex& vertex = resource->vertices[entry.second];
        glm::vec3 normal(0.0f, 1.0f, 0.0f);
        if (mode == Mode::Authored)
        {
            const int normalIndex = std::get<1>(entry.first);
            if (normalIndex >= 0
                && static_cast<std::size_t>(normalIndex) < mesh.normals.size())
            {
                const glm::vec3& authored =
                    mesh.normals[static_cast<std::size_t>(normalIndex)];
                const float length = glm::length(authored);
                if (length > 1.0e-8f)
                {
                    normal = authored / length;
                }
            }
        }
        else
        {
            const glm::vec3& sum = weightedSum[entry.first];
            const float length = glm::length(sum);
            if (length > 1.0e-8f)
            {
                normal = sum / length;
            }
        }
        vertex.normal = normal;
    }

    // Textured draws on an OBJ without usable `vt` still need a stable UV.
    // Project each vertex along its dominant normal axis onto the model's
    // bounding box. This is deterministic (positions and normals are), keeps
    // texel density roughly uniform across boxes and cylinders, and never
    // touches the untextured build above.
    if (withTexCoords && !useAuthoredUv && !mesh.positions.empty())
    {
        glm::vec3 low = mesh.positions.front();
        glm::vec3 high = low;
        for (const glm::vec3& position : mesh.positions)
        {
            low = glm::min(low, position);
            high = glm::max(high, position);
        }
        const glm::vec3 extent = high - low;
        const float safeX = extent.x > 1.0e-5f ? extent.x : 1.0f;
        const float safeY = extent.y > 1.0e-5f ? extent.y : 1.0f;
        const float safeZ = extent.z > 1.0e-5f ? extent.z : 1.0f;
        for (Vertex& vertex : resource->vertices)
        {
            const glm::vec3 local = vertex.position - low;
            const glm::vec3 largest = glm::abs(vertex.normal);
            if (largest.y >= largest.x && largest.y >= largest.z)
            {
                vertex.texCoord = {local.x / safeX, local.z / safeZ};
            }
            else if (largest.x >= largest.z)
            {
                vertex.texCoord = {local.z / safeZ, local.y / safeY};
            }
            else
            {
                vertex.texCoord = {local.x / safeX, local.y / safeY};
            }
        }
    }

    return resource;
}

const Mesh& LoadMesh(const std::string& name)
{
    scene::AssetRef ref;
    ref.pack = "kenney";
    ref.name = name;
    std::string error;
    return AssetRegistry::Instance().LoadMesh(ref, error);
}

// Draws one mesh as a hologram: front faces get a faint filled tint, visible
// edges become lines, and the silhouette is brighter than interior facets.
// Back faces are culled by projected winding, so the object reads as a solid
// volume instead of a ball of wire.
void PushHologramMesh(FrameGeometry& out,
                      const StageProjector& stage,
                      const Mesh& mesh,
                      const MeshPlacement& placement,
                      const MeshStyle& style)
{
    if (!mesh.loaded || mesh.triangles.empty())
    {
        return;
    }

    const float cosYaw = std::cos(placement.yaw);
    const float sinYaw = std::sin(placement.yaw);
    const auto toWorld = [&](const glm::vec3& local)
    {
        const glm::vec3 scaled = local * placement.scale;
        const float x = scaled.x * cosYaw + scaled.z * sinYaw;
        const float z = -scaled.x * sinYaw + scaled.z * cosYaw;
        return glm::vec3(x, scaled.y, z) + placement.offset;
    };

    std::vector<StageProjector::Point> projected(mesh.positions.size());
    for (std::size_t i = 0; i < mesh.positions.size(); ++i)
    {
        const glm::vec3 world = toWorld(mesh.positions[i]);
        projected[i] = stage(world.x, world.y, world.z);
    }

    const std::size_t triangleCount = mesh.triangles.size();
    std::vector<unsigned char> visible(triangleCount, 0);
    std::size_t visibleCount = 0;
    for (std::size_t t = 0; t < triangleCount; ++t)
    {
        const MeshTriangle& triangle = mesh.triangles[t];
        const glm::vec2& a = projected[triangle.a].screen;
        const glm::vec2& b = projected[triangle.b].screen;
        const glm::vec2& c = projected[triangle.c].screen;
        const float area = (b.x - a.x) * (c.y - a.y)
                         - (b.y - a.y) * (c.x - a.x);
        // Screen y points down, so a front-facing triangle winds clockwise
        // after projection. If an asset arrives with the other convention, the
        // fallback below flips the winding check instead of drawing the inside
        // out.
        if (area < 0.0f)
        {
            visible[t] = 1;
            ++visibleCount;
        }
    }
    const bool flipped = visibleCount * 5 < triangleCount;
    if (flipped)
    {
        visibleCount = 0;
        for (std::size_t t = 0; t < triangleCount; ++t)
        {
            const MeshTriangle& triangle = mesh.triangles[t];
            const glm::vec2& a = projected[triangle.a].screen;
            const glm::vec2& b = projected[triangle.b].screen;
            const glm::vec2& c = projected[triangle.c].screen;
            const float area = (b.x - a.x) * (c.y - a.y)
                             - (b.y - a.y) * (c.x - a.x);
            visible[t] = area > 0.0f ? 1 : 0;
            visibleCount += visible[t];
        }
    }

    const glm::vec3 light = glm::normalize(glm::vec3(-0.42f, 0.82f, -0.38f));
    const glm::vec3 faceColor =
        glm::mix(style.accent, glm::vec3(235.0f, 245.0f, 255.0f), 0.22f);
    const glm::vec3 silhouetteColor =
        glm::mix(style.accent, glm::vec3(255.0f, 255.0f, 255.0f), 0.36f);
    const float highlight = 1.0f + 0.65f * style.highlight;

    for (std::size_t t = 0; t < triangleCount; ++t)
    {
        if (!visible[t])
        {
            continue;
        }
        const MeshTriangle& triangle = mesh.triangles[t];
        const StageProjector::Point& a = projected[triangle.a];
        const StageProjector::Point& b = projected[triangle.b];
        const StageProjector::Point& c = projected[triangle.c];

        const float shade =
            0.35f + 0.65f * std::fabs(glm::dot(triangle.normal, light));
        const float depth = (a.depth + b.depth + c.depth) / 3.0f;
        const float fade = std::clamp(1.0f - depth * 0.16f, 0.45f, 1.0f);
        const float alpha =
            style.fill * (0.40f + 0.60f * shade) * fade * highlight;
        PushTriangle(out.lines, a.screen, b.screen, c.screen,
                     C(faceColor, style.mix * alpha));
    }

    for (const MeshEdge& edge : mesh.edges)
    {
        const bool frontA =
            edge.faceA >= 0 && visible[static_cast<std::size_t>(edge.faceA)] != 0;
        const bool frontB =
            edge.faceB >= 0 && visible[static_cast<std::size_t>(edge.faceB)] != 0;
        if (!frontA && !frontB)
        {
            continue;
        }

        const StageProjector::Point& a = projected[static_cast<std::size_t>(edge.a)];
        const StageProjector::Point& b = projected[static_cast<std::size_t>(edge.b)];
        const bool silhouette = frontA != frontB;
        // Skip edges whose two adjacent faces are parallel: the diagonal a
        // triangulated flat face leaves between its halves, and the seam of a
        // zero-thickness double-sided pane (the window glass). Neither is a
        // feature of the object, and keeping them turns walls and counter tops
        // into a scribble. A real box corner has perpendicular faces, so its
        // silhouette survives; curved surfaces keep their facet edges because
        // their normals differ.
        if (edge.faceA >= 0 && edge.faceB >= 0)
        {
            const glm::vec3& first =
                mesh.triangles[static_cast<std::size_t>(edge.faceA)].normal;
            const glm::vec3& second =
                mesh.triangles[static_cast<std::size_t>(edge.faceB)].normal;
            if (std::fabs(glm::dot(first, second)) > 0.985f)
            {
                continue;
            }
        }

        const float depth = (a.depth + b.depth) * 0.5f;
        const float fade = std::clamp(1.0f - depth * 0.16f, 0.45f, 1.0f);

        float shade = 0.55f;
        const int face = frontA ? edge.faceA : edge.faceB;
        if (face >= 0)
        {
            const MeshTriangle& triangle =
                mesh.triangles[static_cast<std::size_t>(face)];
            shade = 0.42f
                  + 0.58f * std::fabs(glm::dot(triangle.normal, light));
        }

        const float alpha = style.edge * fade * shade * highlight
                          * (silhouette ? 1.0f : 0.55f);
        const float width =
            style.edgeWidth * style.dpr * (silhouette ? 1.25f : 0.85f);
        PushLine(out.lines, a.screen, b.screen,
                 C(silhouette ? silhouetteColor : faceColor,
                   style.mix * alpha),
                 width);
    }
}

} // namespace klina::hologram::detail
