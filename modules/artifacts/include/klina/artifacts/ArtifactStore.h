#pragma once

#include "klina/artifacts/ArtifactTypes.h"

#include <map>
#include <string>

namespace klina::artifacts
{

// A manifest that has been matched against real files on disk. Backends and
// read services only receive this object; they never resolve paths themselves.
struct ResolvedArtifact
{
    Artifact artifact;
    std::string root;                       // canonical artifact directory
    std::map<std::string, std::string> files;  // relative path -> canonical path

    bool Has(const std::string& relative) const;
    std::string PathOf(const std::string& relative) const;
};

// The only component allowed to turn an artifact id into a filesystem path.
// Rules:
//   * the root is fixed at construction (the runtime display directory);
//   * the artifact directory is `root/<artifact_id>` and must not be a symlink;
//   * every listed file must be a regular file, exactly the declared size and
//     hash, and no path component may be a symlink;
//   * reads are restricted to the listed files of a resolved artifact.
class ArtifactStore
{
public:
    ArtifactStore(std::string root, Limits limits);

    bool Resolve(const Artifact& artifact,
                 ResolvedArtifact& out, std::string& error) const;

    // Reads one listed file. `relative` must be present in `resolved.files`.
    bool ReadFile(const ResolvedArtifact& resolved,
                  const std::string& relative, std::string& bytes,
                  std::string& mime, std::string& error) const;

    // Maps a path to a response MIME type; unknown extensions are rejected by
    // IsSafeRelativePath before they reach here, so this is monotone.
    static std::string MimeFor(const std::string& path);

    const std::string& Root() const { return m_Root; }
    const Limits& Budgets() const { return m_Limits; }

private:
    bool CheckRoot(std::string& canonical_root, std::string& error) const;

    std::string m_Root;
    Limits m_Limits;
};

} // namespace klina::artifacts
