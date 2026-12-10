#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "klina/common/Result.h"
#include "klina/common/Time.h"
#include "klina/domain/ids.h"

namespace klina::domain
{

// Memory is structured external knowledge, not conversation history, audit
// logs or model weights. The numeric values are persisted in
// memory_records.kind, so they must not be reordered. Preference and Fact are
// the original user-memory kinds and keep their old values.
enum class MemoryKind
{
    Preference = 0,
    Fact = 1,
    Project = 2,
    Task = 3,
    Experience = 4,
    Environment = 5,
};

inline const char* MemoryKindName(MemoryKind kind)
{
    switch (kind)
    {
    case MemoryKind::Preference:
        return "preference";
    case MemoryKind::Fact:
        return "fact";
    case MemoryKind::Project:
        return "project";
    case MemoryKind::Task:
        return "task";
    case MemoryKind::Experience:
        return "experience";
    case MemoryKind::Environment:
        return "environment";
    }
    return "unknown";
}

inline bool TryParseMemoryKind(std::string_view text, MemoryKind& kind)
{
    if (text == "preference")
    {
        kind = MemoryKind::Preference;
    }
    else if (text == "fact")
    {
        kind = MemoryKind::Fact;
    }
    else if (text == "project")
    {
        kind = MemoryKind::Project;
    }
    else if (text == "task")
    {
        kind = MemoryKind::Task;
    }
    else if (text == "experience")
    {
        kind = MemoryKind::Experience;
    }
    else if (text == "environment")
    {
        kind = MemoryKind::Environment;
    }
    else
    {
        return false;
    }
    return true;
}

// A personal memory is a statement about the user. It always needs explicit
// user consent and can never be produced by model inference alone.
inline bool IsPersonalMemory(MemoryKind kind)
{
    return kind == MemoryKind::Preference || kind == MemoryKind::Fact;
}

// Where a memory came from. The numeric values are persisted.
enum class MemorySource
{
    UserExplicit = 0,
    TaskResult = 1,
    ExternalDocument = 2,
    SystemObservation = 3,
    ModelInference = 4,
};

inline const char* MemorySourceName(MemorySource source)
{
    switch (source)
    {
    case MemorySource::UserExplicit:
        return "user_explicit";
    case MemorySource::TaskResult:
        return "task_result";
    case MemorySource::ExternalDocument:
        return "external_document";
    case MemorySource::SystemObservation:
        return "system_observation";
    case MemorySource::ModelInference:
        return "model_inference";
    }
    return "unknown";
}

inline bool TryParseMemorySource(std::string_view text, MemorySource& source)
{
    if (text == "user_explicit")
    {
        source = MemorySource::UserExplicit;
    }
    else if (text == "task_result")
    {
        source = MemorySource::TaskResult;
    }
    else if (text == "external_document")
    {
        source = MemorySource::ExternalDocument;
    }
    else if (text == "system_observation")
    {
        source = MemorySource::SystemObservation;
    }
    else if (text == "model_inference")
    {
        source = MemorySource::ModelInference;
    }
    else
    {
        return false;
    }
    return true;
}

// Evidence state. Model inference may only be Unverified; Verified requires
// either explicit user confirmation or task execution evidence.
enum class MemoryValidation
{
    Unverified = 0,
    Observed = 1,
    Verified = 2,
    Rejected = 3,
};

inline const char* MemoryValidationName(MemoryValidation validation)
{
    switch (validation)
    {
    case MemoryValidation::Unverified:
        return "unverified";
    case MemoryValidation::Observed:
        return "observed";
    case MemoryValidation::Verified:
        return "verified";
    case MemoryValidation::Rejected:
        return "rejected";
    }
    return "unknown";
}

inline bool TryParseMemoryValidation(std::string_view text,
                                    MemoryValidation& validation)
{
    if (text == "unverified")
    {
        validation = MemoryValidation::Unverified;
    }
    else if (text == "observed")
    {
        validation = MemoryValidation::Observed;
    }
    else if (text == "verified")
    {
        validation = MemoryValidation::Verified;
    }
    else if (text == "rejected")
    {
        validation = MemoryValidation::Rejected;
    }
    else
    {
        return false;
    }
    return true;
}

struct MemoryRecord
{
    MemoryId memory_id;
    PrincipalId owner_id;
    // Empty means the memory applies to every workspace/project.
    std::string project_id;
    MemoryKind kind = MemoryKind::Preference;
    std::string key;
    std::string value;
    std::vector<std::string> tags;
    MemorySource source_type = MemorySource::UserExplicit;
    // task_id, turn_id, document id or another evidence reference.
    std::string source_id;
    MemoryValidation validation_status = MemoryValidation::Verified;
    bool user_approved = false;
    common::Timestamp created_at{};
    common::Timestamp updated_at{};
    common::Timestamp last_used_at{};
    // Zero means "does not expire".
    common::Timestamp expires_at{};
    std::uint32_t version = 1;
    // Empty unless this record replaced an older record for the same identity.
    MemoryId supersedes;
    // True only for rows carried over from the pre-v6 schema.
    bool legacy = false;

    bool Expired(common::Timestamp now) const
    {
        return common::UnixMillis(expires_at) != 0 && now >= expires_at;
    }

    bool HasExecutionEvidence() const
    {
        return source_type == MemorySource::TaskResult && !source_id.empty();
    }

    // System observations may be stored without the user clicking "remember":
    // task outcomes with their task id, and environment snapshots that always
    // carry an expiry. Everything else needs user approval.
    bool AllowedWithoutUserApproval() const
    {
        if (user_approved)
        {
            return true;
        }
        if (kind == MemoryKind::Task && HasExecutionEvidence())
        {
            return true;
        }
        // A verified experience still needs execution evidence, but it may be
        // written without a click because the task run itself is the proof.
        if (kind == MemoryKind::Experience && HasExecutionEvidence())
        {
            return true;
        }
        if (kind == MemoryKind::Environment
            && source_type == MemorySource::SystemObservation
            && common::UnixMillis(expires_at) != 0)
        {
            return true;
        }
        return false;
    }
};

// Candidate narrowing for recall, pushed into the store so the manager never
// has to load an owner's entire history. Expired, rejected and superseded
// rows are excluded by the query itself; approval and scoring stay in the
// manager, where the policy lives.
struct MemoryQuery
{
    PrincipalId owner_id;
    // Empty recalls global and project-scoped memories.
    std::string project_id;
    common::Timestamp now{};
    bool include_unverified = true;
    std::size_t limit = 256;
    std::size_t offset = 0;
};

class IMemoryStore
{
public:
    virtual ~IMemoryStore() = default;

    virtual common::Result<void> Save(const MemoryRecord& record) = 0;
    virtual common::Result<void> Update(const MemoryRecord& record) = 0;
    virtual std::optional<MemoryRecord> Find(
        const MemoryId& memory_id) const = 0;
    // Newest non-rejected version for an identity. Used for de-duplication.
    virtual std::optional<MemoryRecord> FindLatest(
        const PrincipalId& owner_id, const std::string& project_id,
        MemoryKind kind, const std::string& key) const = 0;
    virtual std::vector<MemoryRecord> ListByOwner(
        const PrincipalId& owner_id, std::size_t limit) const = 0;
    // Narrowed, paginated recall candidates: the caller's own unexpired,
    // non-rejected, non-superseded records (optionally project-scoped and
    // verified-only), newest first. Pagination is offset-based on that stable
    // order.
    virtual std::vector<MemoryRecord> ListCandidates(
        const MemoryQuery& query) const = 0;
    virtual common::Result<void> Erase(const MemoryId& memory_id) = 0;
    // Best-effort recall usage marker. Unknown ids are ignored.
    virtual common::Result<void> Touch(const std::vector<MemoryId>& ids,
                                       common::Timestamp now) = 0;
    // Deletes every expired record. Returns the number removed.
    virtual common::Result<std::size_t> PurgeExpired(
        common::Timestamp now) = 0;
};

} // namespace klina::domain
