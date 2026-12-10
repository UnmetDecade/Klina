// K-033: one asset budget definition is enforced on the real Resolve/Load
// path, not only by the offline --asset-check. These tests build a temporary
// pack so every rejection is exercised end to end through AssetRegistry.

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "doctest.h"

#include "frontend/hologram/detail/AssetRegistry.h"
#include "frontend/hologram/detail/HologramInternal.h"
#include "frontend/scene/AssetRef.h"

namespace
{

namespace fs = std::filesystem;

class TempPack
{
public:
    TempPack()
    {
        static unsigned int counter = 0;
        m_Root = fs::temp_directory_path()
            / ("klina-asset-limits-" + std::to_string(++counter) + "-"
               + std::to_string(
                   static_cast<unsigned long long>(
                       std::chrono::steady_clock::now()
                           .time_since_epoch()
                           .count())));
        m_Directory = m_Root / "models" / "testpack";
        fs::create_directories(m_Directory);
    }

    ~TempPack()
    {
        std::error_code ignored;
        fs::remove_all(m_Root, ignored);
    }

    std::string Root() const { return m_Root.string(); }
    std::string Directory() const { return m_Directory.string(); }

    void Write(const std::string& name, const std::string& text) const
    {
        std::ofstream stream(m_Directory / name,
                             std::ios::binary | std::ios::trunc);
        stream << text;
    }

    void WriteManifest(const std::string& modelsJson) const
    {
        Write("manifest.json",
              std::string("{\n")
                  + "  \"pack\": \"testpack\",\n"
                  + "  \"license\": \"CC0-1.0\",\n"
                  + "  \"models\": [" + modelsJson + "]\n"
                  + "}\n");
    }

private:
    fs::path m_Root;
    fs::path m_Directory;
};

constexpr const char* kTriangleObj =
    "v 0 0 0\n"
    "v 1 0 0\n"
    "v 0 1 0\n"
    "f 1 2 3\n";

std::string CubeObj()
{
    std::string text;
    for (int i = 0; i < 8; ++i)
    {
        text += "v " + std::to_string(i & 1) + " "
            + std::to_string((i >> 1) & 1) + " " + std::to_string((i >> 2) & 1)
            + "\n";
    }
    static const int kFaces[12][3] = {
        {1, 2, 3}, {1, 3, 4}, {5, 8, 7}, {5, 7, 6}, {1, 5, 6}, {1, 6, 2},
        {2, 6, 7}, {2, 7, 3}, {3, 7, 8}, {3, 8, 4}, {5, 1, 4}, {5, 4, 8}};
    for (const auto& face : kFaces)
    {
        text += "f " + std::to_string(face[0]) + " "
            + std::to_string(face[1]) + " " + std::to_string(face[2]) + "\n";
    }
    return text;
}

klina::scene::AssetRef Ref(const std::string& name)
{
    klina::scene::AssetRef ref;
    ref.pack = "testpack";
    ref.name = name;
    return ref;
}

using klina::hologram::detail::AssetLimits;
using klina::hologram::detail::AssetRegistry;
using klina::hologram::detail::LoadObjMesh;
using klina::hologram::detail::Mesh;

} // namespace

TEST_CASE("asset resolve rejects a file over the byte budget")
{
    TempPack pack;
    pack.Write("box.obj", kTriangleObj);
    pack.WriteManifest(R"({"name": "box", "file": "box.obj"})");

    AssetLimits limits;
    limits.maxModelBytes = 16u;
    AssetRegistry registry(pack.Root(), limits);

    klina::hologram::detail::ResolvedAsset resolved;
    std::string error;
    CHECK_FALSE(registry.Resolve(Ref("box"), resolved, error));
    CHECK(error.find("budget") != std::string::npos);

    const Mesh& mesh = registry.LoadMesh(Ref("box"), error);
    CHECK_FALSE(mesh.loaded);
    CHECK(mesh.positions.empty());
    CHECK(error.find("budget") != std::string::npos);
}

TEST_CASE("OBJ parsing enforces vertex, triangle and line budgets")
{
    SUBCASE("vertex budget")
    {
        std::string obj;
        for (int i = 0; i < 60; ++i)
        {
            obj += "v 0 0 0\n";
        }
        obj += "f 1 2 3\n";
        const fs::path path =
            fs::temp_directory_path() / "klina-limits-vertices.obj";
        {
            std::ofstream stream(path);
            stream << obj;
        }
        AssetLimits limits;
        limits.maxModelVertices = 50u;
        std::string error;
        const Mesh mesh = LoadObjMesh(path.string(), limits, &error);
        CHECK_FALSE(mesh.loaded);
        CHECK(mesh.positions.empty());
        CHECK(mesh.triangles.empty());
        CHECK(error.find("vert") != std::string::npos);
        std::error_code ignored;
        fs::remove(path, ignored);
    }

    SUBCASE("triangle budget")
    {
        const fs::path path =
            fs::temp_directory_path() / "klina-limits-triangles.obj";
        {
            std::ofstream stream(path);
            stream << CubeObj();
        }
        AssetLimits limits;
        limits.maxModelTriangles = 2u;
        std::string error;
        const Mesh mesh = LoadObjMesh(path.string(), limits, &error);
        CHECK_FALSE(mesh.loaded);
        CHECK(mesh.positions.empty());
        CHECK(error.find("triangle") != std::string::npos);
        std::error_code ignored;
        fs::remove(path, ignored);
    }

    SUBCASE("overlong line")
    {
        const fs::path path =
            fs::temp_directory_path() / "klina-limits-line.obj";
        {
            std::ofstream stream(path);
            stream << kTriangleObj << "# " << std::string(200, 'x') << "\n";
        }
        AssetLimits limits;
        limits.maxObjLineBytes = 32u;
        std::string error;
        const Mesh mesh = LoadObjMesh(path.string(), limits, &error);
        CHECK_FALSE(mesh.loaded);
        CHECK(mesh.positions.empty());
        CHECK(error.find("line") != std::string::npos);
        std::error_code ignored;
        fs::remove(path, ignored);
    }
}

TEST_CASE("malformed OBJ fails without exposing partial geometry")
{
    const fs::path path =
        fs::temp_directory_path() / "klina-limits-malformed.obj";
    {
        std::ofstream stream(path);
        stream << "v 0 0 0\nf 1 2 99\n";
    }
    std::string error;
    const Mesh mesh = LoadObjMesh(path.string(), AssetLimits{}, &error);
    CHECK_FALSE(mesh.loaded);
    CHECK(mesh.positions.empty());
    CHECK(mesh.triangles.empty());
    CHECK_FALSE(error.empty());
    std::error_code ignored;
    fs::remove(path, ignored);
}

TEST_CASE("a face with an out-of-range index fails even after valid faces")
{
    const fs::path path =
        fs::temp_directory_path() / "klina-limits-index.obj";
    {
        std::ofstream stream(path);
        stream << kTriangleObj << "f 1 2 99\n";
    }
    std::string error;
    const Mesh mesh = LoadObjMesh(path.string(), AssetLimits{}, &error);
    CHECK_FALSE(mesh.loaded);
    CHECK(mesh.positions.empty());
    CHECK(mesh.triangles.empty());
    CHECK(error.find("index") != std::string::npos);
    std::error_code ignored;
    fs::remove(path, ignored);
}

TEST_CASE("a manifest sha256 mismatch fails before parsing")
{
    TempPack pack;
    pack.Write("box.obj", kTriangleObj);
    pack.WriteManifest(
        R"({"name": "box", "file": "box.obj",
            "sha256": "0000000000000000000000000000000000000000000000000000000000000000"})");
    AssetRegistry registry(pack.Root());

    klina::hologram::detail::ResolvedAsset resolved;
    std::string error;
    CHECK_FALSE(registry.Resolve(Ref("box"), resolved, error));
    CHECK(error.find("sha256") != std::string::npos);
}

TEST_CASE("a failed load is cached once and never registers geometry")
{
    TempPack pack;
    pack.Write("broken.obj", "not an obj at all\n");
    pack.Write("good.obj", kTriangleObj);
    pack.WriteManifest(
        R"({"name": "broken", "file": "broken.obj"},
           {"name": "good", "file": "good.obj"})");
    AssetRegistry registry(pack.Root());

    std::string firstError;
    const Mesh& first = registry.LoadMesh(Ref("broken"), firstError);
    CHECK_FALSE(first.loaded);
    CHECK(first.positions.empty());
    CHECK_FALSE(firstError.empty());
    CHECK(registry.FailureCount() == 1u);

    std::string secondError;
    const Mesh& second = registry.LoadMesh(Ref("broken"), secondError);
    CHECK_FALSE(second.loaded);
    CHECK(second.positions.empty());
    CHECK(secondError == firstError);
    CHECK(registry.FailureCount() == 1u);

    std::string goodError;
    const Mesh& good = registry.LoadMesh(Ref("good"), goodError);
    CHECK(good.loaded);
    CHECK(good.positions.size() == 3u);
    CHECK(good.triangles.size() == 1u);
    CHECK(goodError.empty());
}

TEST_CASE("a valid OBJ under the default budget still loads")
{
    AssetLimits limits;
    std::string error;
    const fs::path path =
        fs::temp_directory_path() / "klina-limits-valid.obj";
    {
        std::ofstream stream(path);
        stream << CubeObj();
    }
    const Mesh mesh = LoadObjMesh(path.string(), limits, &error);
    CHECK(mesh.loaded);
    CHECK(mesh.positions.size() == 8u);
    CHECK(mesh.triangles.size() == 12u);
    CHECK(error.empty());
    std::error_code ignored;
    fs::remove(path, ignored);
}
