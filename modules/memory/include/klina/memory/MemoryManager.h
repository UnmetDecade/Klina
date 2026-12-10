#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "klina/common/Result.h"
#include "klina/domain/AgentTask.h"
#include "klina/domain/Memory.h"
#include "klina/domain/Principal.h"

namespace klina::memory
{

struct MemoryWrite
{
    domain::MemoryKind kind = domain::MemoryKind::Preference;
    // Empty applies to every project/workspace.
    std::string project_id;
    std::string key;
    std::string value;
    std::vector<std::string> tags;
    domain::MemorySource source_type = domain::MemorySource::UserExplicit;
    // task_id, turn_id, document id or another evidence reference.
    std::string source_id;
    domain::MemoryValidation validation_status =
        domain::MemoryValidation::Verified;
    std::optional<common::Timestamp> expires_at;
    // When set, the new record explicitly supersedes this record. Used by
    // Revise and by callers that already resolved the previous version.
    domain::MemoryId supersedes;
    // True when a task result proved the claim. Required before a successful
    // task can be promoted to a verified Experience.
    bool has_execution_evidence = false;
};

struct MemoryRecallOptions
{
    std::size_t limit = 5;
    std::size_t max_bytes = 2048;
    // Empty recalls global and project-scoped memories; otherwise records for
    // another project are skipped (global records still apply).
    std::string project_id;
    bool include_unverified = true;
    // Fills MemoryRecallResult::trace with a bounded, per-record explanation
    // (score, source and why a record was kept or dropped). Off by default.
    bool trace = false;
};

struct MemoryRecallStats
{
    // Candidates returned by the narrowed store query, examined by recall.
    std::size_t scanned = 0;
    // Store pages read; records beyond the read cap are not examined.
    std::size_t pages = 0;
    std::size_t matched = 0;
    std::size_t returned = 0;
    std::size_t bytes = 0;
    // Why candidates were dropped after the query narrowed them.
    std::size_t not_approved = 0;
    std::size_t wrong_project = 0;
    std::size_t no_match = 0;
    std::int64_t elapsed_us = 0;
};

inline constexpr std::size_t kMaxRecallTrace = 16;

struct MemoryRecallTrace
{
    domain::MemoryId memory_id;
    int score = 0;
    domain::MemorySource source = domain::MemorySource::UserExplicit;
    bool returned = false;
    // Empty when returned; otherwise the drop reason: not_approved,
    // project, no_match or budget.
    std::string filter;
};

struct MemoryRecallResult
{
    std::vector<domain::MemoryRecord> records;
    MemoryRecallStats stats;
    // Populated only when MemoryRecallOptions::trace is set, capped at
    // kMaxRecallTrace entries.
    std::vector<MemoryRecallTrace> trace;
};

// Memory policy. The store is dumb; this class enforces:
//   * an authenticated owner;
//   * explicit user consent for personal memories;
//   * evidence rules for task and experience memories;
//   * no credentials, tokens or password-like values;
//   * bounded sizes, bounded recall and de-duplication by identity.
class MemoryManager
{
public:
    explicit MemoryManager(domain::IMemoryStore& store);

    // Writes a memory. Personal kinds always require explicit_user_consent.
    // Task outcomes and expiring environment observations may be recorded
    // without a click, but only with their evidence fields set.
    common::Result<domain::MemoryId> Remember(
        const domain::Principal& principal, const MemoryWrite& write,
        bool explicit_user_consent);

    // Records a bounded, evidence-backed Task memory for a completed turn.
    // It is Observed, not Verified, and never a personal preference.
    common::Result<domain::MemoryId> RememberTaskOutcome(
        const domain::Principal& principal, const domain::AgentTask& task);

    // Creates a new version for an existing record and keeps the old one as
    // history through supersedes. The user is explicitly editing the memory.
    common::Result<domain::MemoryId> Revise(
        const domain::Principal& principal, const domain::MemoryId& memory_id,
        const MemoryWrite& revision, bool explicit_user_consent);

    // Changes the evidence state. Verified experiences need a task source and
    // has_execution_evidence; model inference can never be verified.
    common::Result<void> SetValidation(
        const domain::Principal& principal, const domain::MemoryId& memory_id,
        domain::MemoryValidation validation, bool has_execution_evidence);

    // Basic lexical recall, no embeddings. Returns only the caller's own
    // approved or evidence-backed, unexpired, non-superseded records.
    common::Result<std::vector<domain::MemoryRecord>> Recall(
        const domain::Principal& principal, std::string_view query,
        std::size_t limit = 5) const;

    common::Result<MemoryRecallResult> RecallWithStats(
        const domain::Principal& principal, std::string_view query,
        const MemoryRecallOptions& options) const;

    common::Result<std::vector<domain::MemoryRecord>> List(
        const domain::Principal& principal, std::size_t limit = 200) const;
    common::Result<std::vector<domain::MemoryRecord>> Export(
        const domain::Principal& principal, std::size_t limit = 1000) const;
    // Imports are ordinary writes: consent is required, secrets are filtered,
    // and identical content updates the existing identity instead of creating
    // a duplicate. Returns the number of records accepted.
    common::Result<std::size_t> Import(
        const domain::Principal& principal,
        const std::vector<MemoryWrite>& records, bool explicit_user_consent);

    common::Result<void> Forget(const domain::Principal& principal,
                                const domain::MemoryId& memory_id);

    common::Result<std::size_t> PurgeExpired() const;
    common::Result<std::size_t> PurgeExpired(common::Timestamp now) const;

private:
    domain::IMemoryStore& m_Store;
};

} // namespace klina::memory
