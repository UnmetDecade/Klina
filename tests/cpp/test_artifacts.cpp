#include "doctest.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "klina/artifacts/ArtifactRead.h"
#include "klina/artifacts/ArtifactStore.h"
#include "klina/artifacts/ArtifactTypes.h"
#include "klina/artifacts/Sha256.h"
#include "klina/common/Uuid.h"
#include "klina/protocol/IpcProtocol.h"

namespace fs = std::filesystem;

using klina::artifacts::ArtifactReadResult;
using klina::artifacts::ArtifactStore;
using klina::artifacts::Limits;
using klina::artifacts::ParseArtifactManifest;
using klina::artifacts::ReadArtifactFile;
using klina::artifacts::ResolvedArtifact;
using klina::artifacts::Sha256Hex;

namespace
{

fs::path MakeRoot()
{
    return fs::temp_directory_path()
        / ("klina-artifacts-" + klina::common::Uuid::Generate().ToString());
}

void WriteFile(const fs::path& path, const std::string& bytes)
{
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    REQUIRE(output.good());
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string ManifestFor(
    const std::string& artifact_id,
    const std::vector<std::pair<std::string, std::string>>& files,
    const std::string& entry = "index.html",
    const std::string& kind = "web_bundle",
    const std::string& backend = "web")
{
    std::string manifest = R"({"artifact_id":")" + artifact_id
        + R"(","backend":")" + backend
        + R"(","created_at":1000,"entry":")" + entry
        + R"(","files":[)";
    bool first = true;
    for (const auto& file : files)
    {
        if (!first)
        {
            manifest += ",";
        }
        first = false;
        manifest += R"({"bytes":)"
            + std::to_string(file.second.size())
            + R"(,"path":")" + file.first
            + R"(","sha256":")" + Sha256Hex(file.second) + R"("})";
    }
    manifest += R"(],"kind":")" + kind
        + R"(","role":"artifact","version":"1.0"})";
    return manifest;
}

// Creates root/<id>/ with the listed files and a matching manifest. Returns
// the manifest string that was written.
std::string WriteArtifact(
    const fs::path& root, const std::string& artifact_id,
    const std::vector<std::pair<std::string, std::string>>& files,
    const std::string& entry = "index.html")
{
    const fs::path directory = root / artifact_id;
    fs::create_directories(directory);
    for (const auto& file : files)
    {
        WriteFile(directory / file.first, file.second);
    }
    const std::string manifest = ManifestFor(artifact_id, files, entry);
    WriteFile(directory / "display.manifest.json", manifest);
    return manifest;
}

std::string ValidManifest(const std::string& artifact_id = "dalpha")
{
    return ManifestFor(artifact_id,
                       {{"index.html", "<html>demo</html>"}});
}

} // namespace

TEST_CASE("SHA-256 matches published test vectors")
{
    CHECK(Sha256Hex("") ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(Sha256Hex("abc") ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_CASE("Manifest parsing rejects unsafe paths and ids")
{
    const auto valid = ParseArtifactManifest(
        ValidManifest(), 32u * 1024u, 64u, 8u * 1024u * 1024u);
    REQUIRE(valid.ok);
    CHECK(valid.artifact.artifact_id == "dalpha");
    CHECK(valid.artifact.files.size() == 1);

    const auto traversing = ParseArtifactManifest(
        ManifestFor("dalpha", {{"../secret.html", "x"}}),
        32u * 1024u, 64u, 8u * 1024u * 1024u);
    CHECK_FALSE(traversing.ok);

    const auto absolute = ParseArtifactManifest(
        ManifestFor("dalpha", {{"/etc/passwd.html", "x"}}),
        32u * 1024u, 64u, 8u * 1024u * 1024u);
    CHECK_FALSE(absolute.ok);

    const auto unsafe_id = ParseArtifactManifest(
        ManifestFor("../dalpha", {{"index.html", "x"}}),
        32u * 1024u, 64u, 8u * 1024u * 1024u);
    CHECK_FALSE(unsafe_id.ok);

    const auto entry_not_listed = ParseArtifactManifest(
        ManifestFor("dalpha", {{"other.html", "x"}}),
        32u * 1024u, 64u, 8u * 1024u * 1024u);
    CHECK_FALSE(entry_not_listed.ok);
}

TEST_CASE("ArtifactStore resolves and verifies listed files")
{
    const fs::path root = MakeRoot();
    fs::create_directories(root);
    WriteArtifact(root, "dalpha", {{"index.html", "<html>demo</html>"}});

    const auto parsed = ParseArtifactManifest(
        ValidManifest(), 32u * 1024u, 64u, 8u * 1024u * 1024u);
    REQUIRE(parsed.ok);

    ArtifactStore store(root.string(), Limits{});
    ResolvedArtifact resolved;
    std::string error;
    REQUIRE(store.Resolve(parsed.artifact, resolved, error));
    CHECK(resolved.Has("index.html"));

    std::string bytes;
    std::string mime;
    REQUIRE(store.ReadFile(resolved, "index.html", bytes, mime, error));
    CHECK(bytes == "<html>demo</html>");
    CHECK(mime == "text/html");
    CHECK_FALSE(store.ReadFile(resolved, "other.html", bytes, mime, error));

    fs::remove_all(root);
}

TEST_CASE("ArtifactStore re-verifies the bytes it returns from one open")
{
    const fs::path root = MakeRoot();
    fs::create_directories(root);
    WriteArtifact(root, "dtamper", {{"index.html", "<html>demo</html>"}});

    const auto parsed = ParseArtifactManifest(
        ManifestFor("dtamper", {{"index.html", "<html>demo</html>"}}),
        32u * 1024u, 64u, 8u * 1024u * 1024u);
    REQUIRE(parsed.ok);
    ArtifactStore store(root.string(), Limits{});
    ResolvedArtifact resolved;
    std::string error;
    REQUIRE(store.Resolve(parsed.artifact, resolved, error));

    // Same length, different bytes, swapped in after Resolve verified the
    // file. The read must hash the bytes it returns, not trust the earlier
    // check.
    WriteFile(root / "dtamper" / "index.html", "<html>dEmo</html>");
    std::string bytes;
    std::string mime;
    CHECK_FALSE(store.ReadFile(resolved, "index.html", bytes, mime, error));
    CHECK(bytes.empty());

    WriteFile(root / "dtamper" / "index.html", "<html>demo</html>");
    REQUIRE(store.ReadFile(resolved, "index.html", bytes, mime, error));
    CHECK(bytes == "<html>demo</html>");

    fs::remove_all(root);
}

TEST_CASE("ArtifactStore rejects size, hash and symlink mismatches")
{
    const fs::path root = MakeRoot();
    fs::create_directories(root);
    WriteArtifact(root, "dhash", {{"index.html", "<html>demo</html>"}});
    WriteArtifact(root, "dsize", {{"index.html", "<html>demo</html>"}});
    WriteArtifact(root, "dlink", {{"index.html", "<html>demo</html>"}});
    const fs::path outside = root / "outside.html";
    WriteFile(outside, "<html>demo</html>");

    // Same length, different bytes: only the hash catches this.
    WriteFile(root / "dhash" / "index.html", "<html>dEmo</html>");
    WriteFile(root / "dsize" / "index.html", "<html>demo</html> longer");
    fs::remove(root / "dlink" / "index.html");
    fs::create_symlink(outside, root / "dlink" / "index.html");

    ArtifactStore store(root.string(), Limits{});
    for (const std::string id : {"dhash", "dsize", "dlink"})
    {
        const auto parsed = ParseArtifactManifest(
            ManifestFor(id, {{"index.html", "<html>demo</html>"}}),
            32u * 1024u, 64u, 8u * 1024u * 1024u);
        REQUIRE(parsed.ok);
        ResolvedArtifact resolved;
        std::string error;
        CHECK_FALSE(store.Resolve(parsed.artifact, resolved, error));
        CHECK_FALSE(error.empty());
    }

    fs::remove_all(root);
}

TEST_CASE("ArtifactStore rejects a symlinked artifact directory")
{
    const fs::path root = MakeRoot();
    const fs::path outside = root / "outside";
    fs::create_directories(outside);
    WriteArtifact(outside, "dalpha", {{"index.html", "<html>demo</html>"}});
    fs::create_directory_symlink(outside / "dalpha", root / "dalpha");

    const auto parsed = ParseArtifactManifest(
        ValidManifest(), 32u * 1024u, 64u, 8u * 1024u * 1024u);
    REQUIRE(parsed.ok);
    ArtifactStore store(root.string(), Limits{});
    ResolvedArtifact resolved;
    std::string error;
    CHECK_FALSE(store.Resolve(parsed.artifact, resolved, error));

    fs::remove_all(root);
}

TEST_CASE("ReadArtifactFile returns only manifest-listed verified content")
{
    const fs::path root = MakeRoot();
    fs::create_directories(root);
    WriteArtifact(root, "dalpha",
                  {{"index.html", "<html>demo</html>"},
                   {"app.js", "console.log(1);"}});
    // On disk but never listed in the manifest: the manifest is the
    // allow-list, so this file must stay unreadable.
    WriteFile(root / "dalpha" / "secret.html", "<html>secret</html>");

    const Limits limits;
    ArtifactReadResult read;
    std::string code;
    std::string error;
    REQUIRE(ReadArtifactFile(root.string(), "dalpha", "index.html", limits,
                             7u * 1024u * 1024u, read, code, error));
    CHECK(read.text);
    CHECK(read.content == "<html>demo</html>");
    CHECK(read.mime == "text/html");
    CHECK(read.sha256 == Sha256Hex("<html>demo</html>"));

    // A traversal attempt is rejected before the manifest is even opened.
    CHECK_FALSE(ReadArtifactFile(root.string(), "dalpha", "../secret.html",
                                 limits, 7u * 1024u * 1024u, read, code,
                                 error));
    CHECK(code == "unsafe_path");

    // A listed file that does not fit the response budget is refused, not
    // truncated.
    CHECK_FALSE(ReadArtifactFile(root.string(), "dalpha", "index.html", limits,
                                 4u, read, code, error));
    CHECK(code == "too_large");

    // A file on disk that the manifest does not list is not readable.
    CHECK_FALSE(ReadArtifactFile(root.string(), "dalpha", "secret.html",
                                 limits, 7u * 1024u * 1024u, read, code,
                                 error));
    CHECK(code == "unsafe_path");

    CHECK_FALSE(ReadArtifactFile(root.string(), "dmissing", "index.html",
                                 limits, 7u * 1024u * 1024u, read, code,
                                 error));
    CHECK(code == "not_found");

    fs::remove_all(root);
}

TEST_CASE("Visual Project IPC kind and payload round-trip")
{
    CHECK(std::string(klina::protocol::IpcKindName(
              klina::protocol::IpcKind::ReadVisualProjectFile))
          == "read_visual_project_file");

    klina::protocol::IpcKind kind = klina::protocol::IpcKind::Hello;
    CHECK(klina::protocol::TryParseIpcKind(
        "read_visual_project_file", kind));
    CHECK(kind == klina::protocol::IpcKind::ReadVisualProjectFile);

    const auto encoded = klina::protocol::EncodeVisualProjectFilePayload(
        "dalpha", "assets/model.glb");
    const auto decoded = klina::protocol::DecodeVisualProjectFilePayload(
        encoded);
    REQUIRE(decoded.ok());
    CHECK(decoded.Value().first == "dalpha");
    CHECK(decoded.Value().second == "assets/model.glb");

    CHECK_FALSE(klina::protocol::DecodeVisualProjectFilePayload(
        R"({"artifact_id":"dalpha"})").ok());
    CHECK_FALSE(klina::protocol::DecodeVisualProjectFilePayload("{}").ok());
}
