#pragma once

#include "frontend/display/DisplayTypes.h"
#include "klina/artifacts/ArtifactStore.h"

#include <map>
#include <string>

namespace klina::display
{

// The verification itself lives in klina_artifacts so the daemon's read-only
// Visual Project service links the identical rules. This wrapper only maps the
// display lifecycle limits onto the shared byte budgets.
using ResolvedDisplayArtifact = ::klina::artifacts::ResolvedArtifact;

class ArtifactStore
{
public:
    ArtifactStore(std::string root, DisplayLimits limits)
        : m_Store(std::move(root), BudgetsOf(limits))
        , m_Limits(limits)
    {
    }

    bool Resolve(const DisplayArtifact& artifact,
                 ResolvedDisplayArtifact& out, std::string& error) const
    {
        return m_Store.Resolve(artifact, out, error);
    }

    bool ReadFile(const ResolvedDisplayArtifact& resolved,
                  const std::string& relative, std::string& bytes,
                  std::string& mime, std::string& error) const
    {
        return m_Store.ReadFile(resolved, relative, bytes, mime, error);
    }

    static std::string MimeFor(const std::string& path)
    {
        return ::klina::artifacts::ArtifactStore::MimeFor(path);
    }

    const std::string& Root() const { return m_Store.Root(); }
    const DisplayLimits& Limits() const { return m_Limits; }

private:
    static ::klina::artifacts::Limits BudgetsOf(const DisplayLimits& limits)
    {
        ::klina::artifacts::Limits budgets;
        budgets.max_file_bytes = limits.max_file_bytes;
        budgets.max_artifact_bytes = limits.max_artifact_bytes;
        return budgets;
    }

    ::klina::artifacts::ArtifactStore m_Store;
    DisplayLimits m_Limits;
};

} // namespace klina::display
