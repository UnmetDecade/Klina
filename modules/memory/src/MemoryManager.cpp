#include "klina/memory/MemoryManager.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <set>
#include <utility>

#include "klina/common/Time.h"
#include "klina/common/Utf8.h"
#include "klina/common/Uuid.h"

namespace klina::memory
{

namespace
{

constexpr std::size_t kMaxKey = 128;
constexpr std::size_t kMaxValue = 4096;
constexpr std::size_t kMaxProject = 128;
constexpr std::size_t kMaxSourceId = 256;
constexpr std::size_t kMaxTags = 16;
constexpr std::size_t kMaxTag = 64;
constexpr std::size_t kMaxRecall = 50;
constexpr std::size_t kMaxRecallBytes = 32768;
constexpr std::size_t kOwnerScan = 1000;
constexpr std::size_t kMaxList = 1000;

std::string Lower(std::string text)
{
    for (char& c : text)
    {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

std::string Trim(const std::string& text)
{
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
    {
        return {};
    }
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

bool LooksLikeSecret(const std::string& lower_text)
{
    static const char* kNeedles[] = {
        "password", "passwd", "token", "api key", "apikey",
        "secret", "bearer", "private key", "credential", "access key",
    };
    // Normalize common separators so "api_key", "private-key" and
    // "access.key" are caught by the same needles.
    std::string normalized = lower_text;
    for (char& c : normalized)
    {
        if (c == '_' || c == '-' || c == '.' || c == '/' || c == ':')
        {
            c = ' ';
        }
    }
    for (const char* needle : kNeedles)
    {
        if (lower_text.find(needle) != std::string::npos
            || normalized.find(needle) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

bool ContainsSecret(const MemoryWrite& write)
{
    if (LooksLikeSecret(Lower(write.key))
        || LooksLikeSecret(Lower(write.value)))
    {
        return true;
    }
    for (const std::string& tag : write.tags)
    {
        if (LooksLikeSecret(Lower(tag)))
        {
            return true;
        }
    }
    return false;
}

std::vector<std::string> NormalizeTags(std::vector<std::string> tags)
{
    std::vector<std::string> normalized;
    for (std::string& tag : tags)
    {
        const std::string trimmed = Trim(tag);
        if (trimmed.empty())
        {
            continue;
        }
        if (normalized.size() >= kMaxTags)
        {
            break;
        }
        normalized.push_back(
            common::Utf8Prefix(trimmed, kMaxTag));
    }
    return normalized;
}

std::vector<std::string> Tokens(const std::string& lower_query)
{
    std::vector<std::string> tokens;
    std::size_t start = 0;
    while (start < lower_query.size())
    {
        const std::size_t end = lower_query.find(' ', start);
        const std::string token = lower_query.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        if (!token.empty())
        {
            tokens.push_back(token);
        }
        if (end == std::string::npos)
        {
            break;
        }
        start = end + 1;
    }
    return tokens;
}

int ScoreOf(const domain::MemoryRecord& record, const std::string& query,
            const std::vector<std::string>& tokens)
{
    std::string haystack = Lower(record.key + " " + record.value);
    for (const std::string& tag : record.tags)
    {
        haystack += " " + Lower(tag);
    }
    if (query.empty())
    {
        return 1;
    }
    if (haystack.find(query) != std::string::npos)
    {
        return 100;
    }
    int score = 0;
    for (const std::string& token : tokens)
    {
        if (haystack.find(token) != std::string::npos)
        {
            score += 10;
        }
    }
    return score;
}

int ValidationWeight(domain::MemoryValidation validation)
{
    switch (validation)
    {
    case domain::MemoryValidation::Verified:
        return 30;
    case domain::MemoryValidation::Observed:
        return 15;
    case domain::MemoryValidation::Unverified:
        return 0;
    case domain::MemoryValidation::Rejected:
        return -1000;
    }
    return 0;
}

std::size_t RecordBytes(const domain::MemoryRecord& record)
{
    std::size_t bytes = record.key.size() + record.value.size();
    for (const std::string& tag : record.tags)
    {
        bytes += tag.size() + 1;
    }
    return bytes;
}

common::Error MemoryError(common::ErrorCode code, std::string message)
{
    return common::MakeError(code, std::move(message));
}

bool Stronger(domain::MemoryValidation candidate,
              domain::MemoryValidation current)
{
    return static_cast<int>(candidate) > static_cast<int>(current);
}

} // namespace

MemoryManager::MemoryManager(domain::IMemoryStore& store)
    : m_Store(store)
{
}

common::Result<domain::MemoryId> MemoryManager::Remember(
    const domain::Principal& principal, const MemoryWrite& write,
    bool explicit_user_consent)
{
    if (!principal.IsValid())
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory requires an authenticated principal"));
    }
    const std::string key = Trim(write.key);
    const std::string value = Trim(write.value);
    const std::string project_id = Trim(write.project_id);
    if (key.empty() || value.empty())
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::InvalidArgument,
            "memory key and value must not be empty"));
    }
    if (key.size() > kMaxKey || value.size() > kMaxValue
        || project_id.size() > kMaxProject
        || write.source_id.size() > kMaxSourceId)
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::InvalidArgument,
            "memory field exceeds the size limit"));
    }
    if (ContainsSecret(write))
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "credentials must never be stored in memory"));
    }
    if (domain::IsPersonalMemory(write.kind))
    {
        if (!explicit_user_consent)
        {
            return common::Result<domain::MemoryId>::Err(MemoryError(
                common::ErrorCode::PermissionDenied,
                "personal memory writes require explicit user consent"));
        }
        if (write.source_type == domain::MemorySource::ModelInference)
        {
            return common::Result<domain::MemoryId>::Err(MemoryError(
                common::ErrorCode::PermissionDenied,
                "a model inference cannot become a user preference or fact"));
        }
    }
    if (write.validation_status == domain::MemoryValidation::Rejected)
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::InvalidArgument,
            "rejected records are created through SetValidation"));
    }

    domain::MemoryValidation validation = write.validation_status;
    // A model summary is never evidence. Persisting it is allowed, but it is
    // always Unverified regardless of what the caller claimed.
    if (write.source_type == domain::MemorySource::ModelInference)
    {
        validation = domain::MemoryValidation::Unverified;
    }
    if (write.kind == domain::MemoryKind::Experience
        && validation == domain::MemoryValidation::Verified
        && !(write.source_type == domain::MemorySource::TaskResult
             && !write.source_id.empty() && write.has_execution_evidence))
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::InvalidArgument,
            "a verified experience needs a task source and execution evidence"));
    }

    const common::Timestamp now = common::Now();
    domain::MemoryRecord record;
    record.memory_id = domain::MemoryId(common::Uuid::Generate());
    record.owner_id = principal.id;
    record.project_id = project_id;
    record.kind = write.kind;
    record.key = key;
    record.value = value;
    record.tags = NormalizeTags(write.tags);
    record.source_type = write.source_type;
    record.source_id = write.source_id;
    record.validation_status = validation;
    record.user_approved = explicit_user_consent;
    record.created_at = now;
    record.updated_at = now;
    record.last_used_at = {};
    if (write.expires_at.has_value())
    {
        if (common::UnixMillis(*write.expires_at)
            <= common::UnixMillis(now))
        {
            return common::Result<domain::MemoryId>::Err(MemoryError(
                common::ErrorCode::InvalidArgument,
                "memory expiry must be in the future"));
        }
        record.expires_at = *write.expires_at;
    }
    if (!record.AllowedWithoutUserApproval())
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory writes require explicit user approval or valid evidence"));
    }

    const bool explicit_supersedes = !write.supersedes.IsNil();
    std::optional<domain::MemoryRecord> previous;
    if (explicit_supersedes)
    {
        previous = m_Store.Find(write.supersedes);
    }
    else
    {
        previous = m_Store.FindLatest(principal.id, project_id, write.kind,
                                      key);
    }
    if (previous.has_value() && previous->owner_id != principal.id)
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory belongs to a different principal"));
    }

    if (previous.has_value() && !explicit_supersedes
        && previous->value == value)
    {
        // Same identity and same content: never create a duplicate. Absorb a
        // stronger validation status, tags or expiry into the existing row.
        domain::MemoryRecord merged = *previous;
        bool changed = false;
        if (Stronger(validation, merged.validation_status))
        {
            merged.validation_status = validation;
            if (record.user_approved)
            {
                merged.user_approved = true;
            }
            changed = true;
        }
        if (!record.tags.empty() && record.tags != merged.tags)
        {
            merged.tags = record.tags;
            changed = true;
        }
        if (common::UnixMillis(record.expires_at) != 0
            && common::UnixMillis(record.expires_at)
                != common::UnixMillis(merged.expires_at))
        {
            merged.expires_at = record.expires_at;
            changed = true;
        }
        if (!changed)
        {
            return common::Result<domain::MemoryId>::Ok(merged.memory_id);
        }
        merged.updated_at = now;
        merged.version += 1;
        const common::Result<void> updated = m_Store.Update(merged);
        if (!updated.ok())
        {
            return common::Result<domain::MemoryId>::Err(
                updated.GetError());
        }
        return common::Result<domain::MemoryId>::Ok(merged.memory_id);
    }

    if (previous.has_value())
    {
        // Conflicting content or an explicit revision: keep the old row as
        // history and point the new version at it.
        record.version = previous->version + 1;
        record.supersedes = previous->memory_id;
    }

    const common::Result<void> saved = m_Store.Save(record);
    if (!saved.ok())
    {
        return common::Result<domain::MemoryId>::Err(saved.GetError());
    }
    return common::Result<domain::MemoryId>::Ok(record.memory_id);
}

common::Result<domain::MemoryId> MemoryManager::RememberTaskOutcome(
    const domain::Principal& principal, const domain::AgentTask& task)
{
    if (task.task_id.IsNil())
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::InvalidArgument, "task id is required"));
    }
    if (task.status != domain::TaskStatus::Completed
        && task.status != domain::TaskStatus::Failed)
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::InvalidArgument,
            "only completed or failed tasks produce a task memory"));
    }

    std::string outcome;
    std::vector<std::string> tags{"task"};
    if (task.status == domain::TaskStatus::Completed)
    {
        outcome = common::Utf8Prefix(Trim(task.reply), 512);
        tags.push_back("completed");
    }
    else
    {
        outcome = "失败：" + common::Utf8Prefix(Trim(task.error.message), 256);
        tags.push_back("failed");
    }
    if (outcome.empty())
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::InvalidArgument,
            "task outcome has no summary to remember"));
    }
    if (!task.agent_id.empty())
    {
        tags.push_back(common::Utf8Prefix(task.agent_id, kMaxTag));
    }

    MemoryWrite write;
    write.kind = domain::MemoryKind::Task;
    write.key = "task:" + task.task_id.Value().ToString();
    write.value = common::Utf8Prefix(Trim(task.request_text), 256)
        + " ⇒ " + outcome;
    write.tags = std::move(tags);
    write.source_type = domain::MemorySource::TaskResult;
    write.source_id = task.task_id.Value().ToString();
    write.validation_status = domain::MemoryValidation::Observed;
    write.expires_at =
        common::Now() + std::chrono::hours(24 * 90);
    return Remember(principal, write, false);
}

common::Result<domain::MemoryId> MemoryManager::Revise(
    const domain::Principal& principal, const domain::MemoryId& memory_id,
    const MemoryWrite& revision, bool explicit_user_consent)
{
    if (!principal.IsValid())
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory requires an authenticated principal"));
    }
    if (!explicit_user_consent)
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory edits require explicit user consent"));
    }
    const std::optional<domain::MemoryRecord> current =
        m_Store.Find(memory_id);
    if (!current.has_value())
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::NotFound, "memory not found"));
    }
    if (current->owner_id != principal.id)
    {
        return common::Result<domain::MemoryId>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory belongs to a different principal"));
    }

    MemoryWrite write = revision;
    write.kind = current->kind;
    write.project_id = current->project_id;
    if (Trim(write.key).empty())
    {
        write.key = current->key;
    }
    if (current->kind == domain::MemoryKind::Experience)
    {
        // Editing the text does not re-prove the old execution evidence, so
        // the new version keeps its task provenance but drops back to
        // Observed until it is verified again.
        write.source_type = domain::MemorySource::TaskResult;
        write.source_id = current->source_id;
        write.validation_status = domain::MemoryValidation::Observed;
        write.has_execution_evidence = current->HasExecutionEvidence();
    }
    else
    {
        write.source_type = domain::MemorySource::UserExplicit;
        write.source_id.clear();
        write.validation_status = domain::MemoryValidation::Verified;
    }
    write.supersedes = current->memory_id;
    if (!write.expires_at.has_value()
        && common::UnixMillis(current->expires_at) != 0)
    {
        write.expires_at = current->expires_at;
    }
    return Remember(principal, write, true);
}

common::Result<void> MemoryManager::SetValidation(
    const domain::Principal& principal, const domain::MemoryId& memory_id,
    domain::MemoryValidation validation, bool has_execution_evidence)
{
    if (!principal.IsValid())
    {
        return common::Result<void>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory requires an authenticated principal"));
    }
    std::optional<domain::MemoryRecord> record = m_Store.Find(memory_id);
    if (!record.has_value())
    {
        return common::Result<void>::Err(
            MemoryError(common::ErrorCode::NotFound, "memory not found"));
    }
    if (record->owner_id != principal.id)
    {
        return common::Result<void>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory belongs to a different principal"));
    }
    if (record->source_type == domain::MemorySource::ModelInference
        && validation != domain::MemoryValidation::Unverified
        && validation != domain::MemoryValidation::Rejected)
    {
        return common::Result<void>::Err(MemoryError(
            common::ErrorCode::InvalidArgument,
            "a model inference cannot be verified"));
    }
    if (validation == domain::MemoryValidation::Verified)
    {
        if (record->kind == domain::MemoryKind::Experience
            && !(record->HasExecutionEvidence() && has_execution_evidence))
        {
            return common::Result<void>::Err(MemoryError(
                common::ErrorCode::InvalidArgument,
                "a verified experience needs a task source and execution evidence"));
        }
        if (!record->user_approved && !record->HasExecutionEvidence()
            && !(record->kind == domain::MemoryKind::Environment
                 && record->source_type
                     == domain::MemorySource::SystemObservation))
        {
            return common::Result<void>::Err(MemoryError(
                common::ErrorCode::PermissionDenied,
                "verification needs user approval or execution evidence"));
        }
    }
    record->validation_status = validation;
    record->updated_at = common::Now();
    record->version += 1;
    return m_Store.Update(*record);
}

common::Result<std::vector<domain::MemoryRecord>> MemoryManager::Recall(
    const domain::Principal& principal, std::string_view query,
    std::size_t limit) const
{
    MemoryRecallOptions options;
    options.limit = limit;
    options.max_bytes = 4096;
    const common::Result<MemoryRecallResult> recalled =
        RecallWithStats(principal, query, options);
    if (!recalled.ok())
    {
        return common::Result<std::vector<domain::MemoryRecord>>::Err(
            recalled.GetError());
    }
    return common::Result<std::vector<domain::MemoryRecord>>::Ok(
        recalled.Value().records);
}

common::Result<MemoryRecallResult> MemoryManager::RecallWithStats(
    const domain::Principal& principal, std::string_view query,
    const MemoryRecallOptions& options) const
{
    if (!principal.IsValid())
    {
        return common::Result<MemoryRecallResult>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory requires an authenticated principal"));
    }
    const auto started = std::chrono::steady_clock::now();
    const std::size_t bounded =
        std::max<std::size_t>(1, std::min(options.limit, kMaxRecall));
    const std::size_t max_bytes =
        std::max<std::size_t>(256, std::min(options.max_bytes,
                                            kMaxRecallBytes));
    const std::string lower_query = Lower(std::string(query));
    const std::vector<std::string> tokens = Tokens(lower_query);
    const common::Timestamp now = common::Now();

    std::vector<domain::MemoryRecord> records =
        m_Store.ListByOwner(principal.id, kOwnerScan);
    std::set<domain::MemoryId> superseded;
    for (const domain::MemoryRecord& record : records)
    {
        if (!record.supersedes.IsNil())
        {
            superseded.insert(record.supersedes);
        }
    }

    MemoryRecallResult result;
    result.stats.scanned = records.size();
    std::vector<std::pair<int, domain::MemoryRecord>> scored;
    scored.reserve(records.size());
    for (domain::MemoryRecord& record : records)
    {
        if (record.Expired(now)
            || record.validation_status == domain::MemoryValidation::Rejected
            || superseded.count(record.memory_id) != 0)
        {
            continue;
        }
        if (!record.AllowedWithoutUserApproval())
        {
            continue;
        }
        if (!options.project_id.empty() && !record.project_id.empty()
            && record.project_id != options.project_id)
        {
            continue;
        }
        int score = ScoreOf(record, lower_query, tokens);
        if (!lower_query.empty() && score <= 0)
        {
            continue;
        }
        score += ValidationWeight(record.validation_status);
        if (!options.project_id.empty()
            && record.project_id == options.project_id)
        {
            score += 20;
        }
        if (!options.include_unverified
            && record.validation_status == domain::MemoryValidation::Unverified)
        {
            continue;
        }
        scored.emplace_back(score, std::move(record));
    }
    std::sort(scored.begin(), scored.end(),
              [](const auto& lhs, const auto& rhs) {
                  if (lhs.first != rhs.first)
                  {
                      return lhs.first > rhs.first;
                  }
                  return lhs.second.updated_at > rhs.second.updated_at;
              });
    result.stats.matched = scored.size();

    std::size_t used = 0;
    std::vector<domain::MemoryId> touched;
    for (auto& entry : scored)
    {
        if (result.records.size() >= bounded)
        {
            break;
        }
        const std::size_t bytes = RecordBytes(entry.second);
        if (!result.records.empty() && used + bytes > max_bytes)
        {
            break;
        }
        used += bytes;
        touched.push_back(entry.second.memory_id);
        result.records.push_back(std::move(entry.second));
    }
    result.stats.returned = result.records.size();
    result.stats.bytes = used;
    static_cast<void>(m_Store.Touch(touched, now));
    result.stats.elapsed_us =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started)
            .count();
    return common::Result<MemoryRecallResult>::Ok(std::move(result));
}

common::Result<std::vector<domain::MemoryRecord>> MemoryManager::List(
    const domain::Principal& principal, std::size_t limit) const
{
    if (!principal.IsValid())
    {
        return common::Result<std::vector<domain::MemoryRecord>>::Err(
            MemoryError(common::ErrorCode::PermissionDenied,
                        "memory requires an authenticated principal"));
    }
    const std::size_t bounded =
        std::max<std::size_t>(1, std::min(limit, kMaxList));
    return common::Result<std::vector<domain::MemoryRecord>>::Ok(
        m_Store.ListByOwner(principal.id, bounded));
}

common::Result<std::vector<domain::MemoryRecord>> MemoryManager::Export(
    const domain::Principal& principal, std::size_t limit) const
{
    return List(principal, limit);
}

common::Result<std::size_t> MemoryManager::Import(
    const domain::Principal& principal,
    const std::vector<MemoryWrite>& records, bool explicit_user_consent)
{
    if (!explicit_user_consent)
    {
        return common::Result<std::size_t>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory import requires explicit user consent"));
    }
    std::size_t accepted = 0;
    for (const MemoryWrite& write : records)
    {
        const common::Result<domain::MemoryId> written =
            Remember(principal, write, true);
        if (!written.ok())
        {
            return common::Result<std::size_t>::Err(written.GetError());
        }
        ++accepted;
    }
    return common::Result<std::size_t>::Ok(accepted);
}

common::Result<void> MemoryManager::Forget(
    const domain::Principal& principal, const domain::MemoryId& memory_id)
{
    if (!principal.IsValid())
    {
        return common::Result<void>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory requires an authenticated principal"));
    }
    const std::optional<domain::MemoryRecord> record =
        m_Store.Find(memory_id);
    if (!record.has_value())
    {
        return common::Result<void>::Err(
            MemoryError(common::ErrorCode::NotFound, "memory not found"));
    }
    if (record->owner_id != principal.id)
    {
        return common::Result<void>::Err(MemoryError(
            common::ErrorCode::PermissionDenied,
            "memory belongs to a different principal"));
    }
    return m_Store.Erase(memory_id);
}

common::Result<std::size_t> MemoryManager::PurgeExpired() const
{
    return PurgeExpired(common::Now());
}

common::Result<std::size_t> MemoryManager::PurgeExpired(
    common::Timestamp now) const
{
    return m_Store.PurgeExpired(now);
}

} // namespace klina::memory
