#pragma once

#include <string>

#include "klina/common/Result.h"
#include "klina/console/ConsoleQueries.h"
#include "klina/console/ListQuery.h"

namespace klina::console
{

// Read-only access to the console's non-database sources: the derived Visual
// Project index, display lifecycle JSONL, turn metrics, repository assets and
// knowledge cards. Nothing here writes to any source. File byte reads for
// visual projects still go through the daemon IPC; these helpers only read
// manifests and metadata the console already owns on this host.
class ConsoleAssets
{
public:
    static common::Result<std::string> VisualProjects(
        const ConsoleEnvironment& environment, const ListOptions& options);
    static common::Result<std::string> VisualProjectDetail(
        const ConsoleEnvironment& environment, const std::string& artifact_id);
    static common::Result<std::string> VisualProjectFiles(
        const ConsoleEnvironment& environment, const std::string& artifact_id);
    static common::Result<std::string> VisualProjectRelations(
        const ConsoleEnvironment& environment, const std::string& artifact_id);

    static common::Result<std::string> DisplayRuntime(
        const ConsoleEnvironment& environment);
    static common::Result<std::string> DisplayEvents(
        const ConsoleEnvironment& environment, const ListOptions& options);
    static common::Result<std::string> DisplayCycles(
        const ConsoleEnvironment& environment);

    static common::Result<std::string> PromptsVisual(
        const ConsoleEnvironment& environment);

    static common::Result<std::string> MetricsTurns(
        const ConsoleEnvironment& environment, const ListOptions& options);
    static common::Result<std::string> MetricsSummary(
        const ConsoleEnvironment& environment);
    static common::Result<std::string> MetricsBenchmarks(
        const ConsoleEnvironment& environment);

    static common::Result<std::string> StaticAssets(
        const ConsoleEnvironment& environment);
    // Read-only package detail: manifest facts plus the file list beneath the
    // package directory. The package is located by scanning manifests, so a
    // caller-supplied package id never becomes a filesystem path.
    static common::Result<std::string> StaticAssetPackage(
        const ConsoleEnvironment& environment, const std::string& package_id);
    // Single-file read inside a package directory. The path is resolved
    // against the manifest directory, must stay beneath it after
    // canonicalisation (no traversal, symlink escape or absolute path) and
    // is bounded by max_bytes.
    struct StaticAssetFile
    {
        std::string body;
        std::string content_type;
        std::string filename;
    };
    static common::Result<StaticAssetFile> ReadStaticAsset(
        const ConsoleEnvironment& environment, const std::string& package_id,
        const std::string& relative_path, std::size_t max_bytes);
    static common::Result<std::string> ThirdPartyAssets(
        const ConsoleEnvironment& environment);
    static common::Result<std::string> LicensesSummary(
        const ConsoleEnvironment& environment);
    static common::Result<std::string> LicensesReport(
        const ConsoleEnvironment& environment);

    static common::Result<std::string> KnowledgeVisual(
        const ConsoleEnvironment& environment);
    static common::Result<std::string> KnowledgeCard(
        const ConsoleEnvironment& environment, const std::string& card_id);
    // User-card writes. Built-in cards under the source tree stay read-only;
    // these operate only beneath <runtime_dir>/knowledge. Updates snapshot the
    // previous revision and reject a stale expected_version with Conflict.
    static common::Result<std::string> KnowledgeCreate(
        const ConsoleEnvironment& environment, const std::string& card_id,
        const std::string& body);
    static common::Result<std::string> KnowledgeUpdate(
        const ConsoleEnvironment& environment, const std::string& card_id,
        const std::string& body);
    static common::Result<std::string> KnowledgeArchive(
        const ConsoleEnvironment& environment, const std::string& card_id);
    static common::Result<std::string> KnowledgeRestore(
        const ConsoleEnvironment& environment, const std::string& card_id);
    static common::Result<std::string> KnowledgeRestoreVersion(
        const ConsoleEnvironment& environment, const std::string& card_id,
        int revision);

    static common::Result<std::string> StorageOverview(
        const ConsoleEnvironment& environment);
    // `check_integrity` is false on ordinary page loads: the response then
    // reports quick_check as not_run. A true value runs the explicit,
    // user-triggered read-only check and never persists the result.
    static common::Result<std::string> StorageHealth(
        const ConsoleEnvironment& environment, bool check_integrity);
};

} // namespace klina::console
