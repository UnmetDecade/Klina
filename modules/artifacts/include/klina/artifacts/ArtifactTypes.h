#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace klina::artifacts
{

// A published artifact manifest: the authoritative record of a complete
// agent-authored project. The desktop DisplayHost and the daemon's read-only
// project service parse and resolve it through this shared module, so there is
// exactly one validation implementation.
struct ArtifactFile
{
    std::string path;             // relative, '/'-separated, no ".."
    std::uint64_t bytes = 0;
    std::string sha256;           // lowercase hex
};

struct Artifact
{
    std::string kind;             // web_bundle | svg_document | glb_asset
    std::string backend;          // requested backend id
    std::string version;
    std::string artifact_id;      // safe token; resolves under the store root
    std::string entry;            // relative path inside the artifact
    std::vector<ArtifactFile> files;
    std::string interaction_json; // opaque, bounded; page/backend metadata
    std::string source_agent;
    double created_at = 0.0;
    std::string manifest_json;    // original bounded manifest, for status/audit

    // Versioned-delivery identity. Older manifests predate these fields, so
    // they stay optional: empty/zero means "not declared", never a fabricated
    // value.
    std::string turn_id;
    std::string session_id;
    std::string role;             // publisher role, e.g. "artifact"
    bool final = false;           // the publisher considers this version whole
    std::string content_hash;     // sha256 over the sorted file digests
};

struct ParseResult
{
    bool ok = false;
    std::string error;
    Artifact artifact;
};

// Structural checks only: sizes, path shape and required fields. File
// existence and hashes belong to ArtifactStore because it owns the root.
ParseResult ParseArtifactManifest(const std::string& manifest,
                                  std::size_t max_manifest_bytes,
                                  std::size_t max_files,
                                  std::uint64_t max_total_bytes);

bool IsSafeRelativePath(const std::string& path);
bool IsSafeArtifactId(const std::string& id);

// One visible version, one hidden candidate and a replaced version may all
// exist at once. The values here are the byte budgets the artifact validator
// needs; display lifecycle limits stay in the display layer.
struct Limits
{
    std::uint64_t max_file_bytes = 4u * 1024u * 1024u;
    std::uint64_t max_artifact_bytes = 8u * 1024u * 1024u;
};

// Where published display artifacts live. Resolution order is
// KLINA_DISPLAY_ROOT, $KLINA_RUNTIME_DIR/display, then
// ~/Library/Application Support/Klina/display. The bridge uses the same order,
// so the publisher and every reader agree without a second config file.
std::string DefaultDisplayRoot();

} // namespace klina::artifacts
