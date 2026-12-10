// Read-only projections of the console's file-backed sources. None of these
// helpers writes, creates or migrates a source; the derived Visual index is
// never repaired or migrated here. It is opened READONLY when possible and,
// only when the system SQLite cannot attach the WAL from a read-only handle,
// reopened with a write-capable handle kept read-only via PRAGMA query_only
// (see OpenIndexDatabase).

#include "klina/console/ConsoleAssets.h"

#include <fcntl.h>
#include <sqlite3.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "klina/common/Json.h"
#include "klina/common/Time.h"
#include "klina/common/Uuid.h"

namespace klina::console
{
namespace
{

namespace fs = std::filesystem;
using common::JsonValue;
using Array = common::JsonValue::Array;
using Object = common::JsonValue::Object;

constexpr std::size_t kMaxTailBytes = 8u * 1024u * 1024u;
constexpr std::size_t kMaxDisplayTailBytes = 4u * 1024u * 1024u;
constexpr std::size_t kMaxTailLines = 5000;
constexpr std::size_t kMaxLineBytes = 64u * 1024u;
constexpr std::size_t kMaxResponseBytes = 1024u * 1024u;

std::string EnvOr(const char* name, const std::string& fallback)
{
    const char* value = std::getenv(name);
    return value != nullptr && *value != '\0' ? std::string(value) : fallback;
}

std::string JoinPath(const std::string& base, const std::string& leaf)
{
    if (base.empty())
    {
        return leaf;
    }
    return (fs::path(base) / leaf).string();
}

std::string DisplayRoot(const ConsoleEnvironment& environment)
{
    const std::string explicit_root = EnvOr("KLINA_DISPLAY_ROOT", "");
    if (!explicit_root.empty())
    {
        return explicit_root;
    }
    if (!environment.runtime_dir.empty())
    {
        return JoinPath(environment.runtime_dir, "display");
    }
    return "/tmp/klina-display";
}

std::string VisualIndexPath(const ConsoleEnvironment& environment)
{
    const std::string explicit_path = EnvOr("KLINA_VISUAL_INDEX", "");
    if (!explicit_path.empty())
    {
        return explicit_path;
    }
    return JoinPath(environment.runtime_dir, "visual_project_index.sqlite3");
}

std::string TurnMetricsPath(const ConsoleEnvironment& environment)
{
    if (!environment.runtime_dir.empty())
    {
        return JoinPath(JoinPath(environment.runtime_dir, "context"),
                        "turn-metrics.jsonl");
    }
    return "/tmp/klina-context/turn-metrics.jsonl";
}

std::string DisplayStatusPath(const ConsoleEnvironment& environment)
{
    const std::string explicit_path = EnvOr("KLINA_DISPLAY_STATUS", "");
    if (!explicit_path.empty())
    {
        return explicit_path;
    }
    return JoinPath(environment.runtime_dir, "display-status.jsonl");
}

std::string SourceRoot()
{
    const std::string explicit_root = EnvOr("KLINA_SOURCE_ROOT", "");
    if (!explicit_root.empty())
    {
        return explicit_root;
    }
    std::error_code error;
    fs::path current = fs::current_path(error);
    if (error)
    {
        return std::string();
    }
    for (int depth = 0; depth < 6; ++depth)
    {
        if (fs::exists(current / "assistant" / "assets", error)
            || fs::exists(current / "tools" / "claude_agent_bridge", error))
        {
            return current.string();
        }
        if (!current.has_parent_path())
        {
            break;
        }
        current = current.parent_path();
    }
    return std::string();
}

bool ReadFileBounded(const std::string& path, std::size_t limit,
                     std::string& out)
{
    std::error_code error;
    const auto size = fs::file_size(path, error);
    if (error || size > limit)
    {
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(input),
               std::istreambuf_iterator<char>());
    return true;
}

struct TailRead
{
    bool available = false;
    std::string reason;
    std::vector<std::string> lines;
    std::size_t scanned_bytes = 0;
    std::size_t scanned_lines = 0;
    std::size_t invalid_lines = 0;
};

TailRead ReadTail(const std::string& path,
                  std::size_t max_bytes = kMaxTailBytes)
{
    TailRead result;
    std::error_code error;
    const auto size = fs::file_size(path, error);
    if (error)
    {
        result.reason = "file_missing";
        return result;
    }
    const std::size_t window = static_cast<std::size_t>(
        std::min<std::uintmax_t>(size, max_bytes));
    const std::uintmax_t start = size - window;
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        result.reason = "file_unreadable";
        return result;
    }
    input.seekg(static_cast<std::streamoff>(start));
    std::string buffer(window, '\0');
    input.read(buffer.data(), static_cast<std::streamsize>(window));
    buffer.resize(static_cast<std::size_t>(input.gcount()));
    result.scanned_bytes = buffer.size();
    result.available = true;
    result.reason = "ok";

    std::size_t begin = 0;
    if (start > 0)
    {
        const std::size_t newline = buffer.find('\n');
        begin = newline == std::string::npos ? buffer.size() : newline + 1;
    }
    std::size_t line_start = begin;
    while (line_start < buffer.size())
    {
        const std::size_t newline = buffer.find('\n', line_start);
        const std::size_t end =
            newline == std::string::npos ? buffer.size() : newline;
        const std::size_t length = end - line_start;
        if (length > kMaxLineBytes)
        {
            ++result.invalid_lines;
        }
        else if (length != 0)
        {
            result.lines.emplace_back(buffer.substr(line_start, length));
        }
        if (newline == std::string::npos)
        {
            break;
        }
        line_start = newline + 1;
    }
    if (result.lines.size() > kMaxTailLines)
    {
        result.lines.erase(
            result.lines.begin(),
            result.lines.end()
                     - static_cast<std::ptrdiff_t>(kMaxTailLines));
    }
    result.scanned_lines = result.lines.size() + result.invalid_lines;
    return result;
}

class Statement
{
public:
    Statement(sqlite3* database, const char* sql)
    {
        if (sqlite3_prepare_v2(database, sql, -1, &m_Statement, nullptr)
            != SQLITE_OK)
        {
            m_Statement = nullptr;
        }
    }
    ~Statement()
    {
        if (m_Statement != nullptr)
        {
            sqlite3_finalize(m_Statement);
        }
    }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    bool ok() const { return m_Statement != nullptr; }
    void BindText(int index, const std::string& value)
    {
        sqlite3_bind_text(m_Statement, index, value.c_str(),
                          static_cast<int>(value.size()), SQLITE_TRANSIENT);
    }
    void BindInt64(int index, std::int64_t value)
    {
        sqlite3_bind_int64(m_Statement, index, value);
    }
    bool Step() { return sqlite3_step(m_Statement) == SQLITE_ROW; }
    sqlite3_stmt* get() const { return m_Statement; }

private:
    sqlite3_stmt* m_Statement = nullptr;
};

std::string Text(sqlite3_stmt* row, int column)
{
    const unsigned char* text = sqlite3_column_text(row, column);
    return text == nullptr ? std::string()
                           : std::string(reinterpret_cast<const char*>(text));
}

std::int64_t Integer(sqlite3_stmt* row, int column)
{
    return sqlite3_column_int64(row, column);
}

double Real(sqlite3_stmt* row, int column)
{
    return sqlite3_column_double(row, column);
}

struct IndexHandle
{
    sqlite3* database = nullptr;
    std::string reason;
    // The lifecycle column was added without a schema bump; older indexes
    // still open and are treated as all-active.
    bool has_lifecycle = false;

    ~IndexHandle()
    {
        if (database != nullptr)
        {
            sqlite3_close(database);
        }
    }
    bool ok() const { return database != nullptr; }
};

// Opens the index for reading. `write_capable` reopens the file with
// SQLITE_OPEN_READWRITE; PRAGMA query_only keeps the handle read-only at the
// SQL level, but a write-capable handle lets SQLite create the WAL shared
// memory file that a pure SQLITE_OPEN_READONLY handle cannot (the system
// libsqlite3 refuses, surfacing SQLITE_CANTOPEN after the last writer closes
// and removes -shm). It never writes project rows.
sqlite3* OpenIndexDatabase(const std::string& path, bool write_capable)
{
    sqlite3* database = nullptr;
    const int flags = write_capable ? SQLITE_OPEN_READWRITE
                                    : SQLITE_OPEN_READONLY;
    if (sqlite3_open_v2(path.c_str(), &database, flags, nullptr) != SQLITE_OK)
    {
        if (database != nullptr)
        {
            sqlite3_close(database);
        }
        return nullptr;
    }
    sqlite3_busy_timeout(database, 2000);
    sqlite3_exec(database, "PRAGMA query_only = 1;", nullptr, nullptr,
                 nullptr);
    return database;
}

bool InspectIndex(sqlite3* database, IndexHandle& handle)
{
    Statement meta(database,
                   "SELECT value FROM meta WHERE key = ? LIMIT 1;");
    if (!meta.ok())
    {
        return false;
    }
    meta.BindText(1, "schema");
    std::string schema;
    if (meta.Step())
    {
        schema = Text(meta.get(), 0);
    }
    Statement protocol(database,
                       "SELECT value FROM meta WHERE key = ? LIMIT 1;");
    if (!protocol.ok())
    {
        return false;
    }
    protocol.BindText(1, "protocol");
    std::string protocol_value;
    if (protocol.Step())
    {
        protocol_value = Text(protocol.get(), 0);
    }
    if (schema.empty() || schema != "2"
        || protocol_value != "klina.visual-project.v1")
    {
        return false;
    }
    Statement columns(database, "PRAGMA table_info(projects);");
    while (columns.ok() && columns.Step())
    {
        // column 1 is the name.
        if (Text(columns.get(), 1) == "lifecycle_state")
        {
            handle.has_lifecycle = true;
            break;
        }
    }
    return true;
}

IndexHandle OpenIndex(const ConsoleEnvironment& environment)
{
    IndexHandle handle;
    const std::string path = VisualIndexPath(environment);
    std::error_code error;
    if (!fs::exists(path, error))
    {
        handle.reason = "index_missing";
        return handle;
    }
    sqlite3* database = OpenIndexDatabase(path, false);
    if (database == nullptr)
    {
        handle.reason = "index_unreadable";
        return handle;
    }
    if (!InspectIndex(database, handle))
    {
        // Retry with a write-capable (but query_only) handle so SQLite can
        // recreate the WAL shared-memory file before inspecting again.
        sqlite3_close(database);
        handle.has_lifecycle = false;
        database = OpenIndexDatabase(path, true);
        if (database == nullptr || !InspectIndex(database, handle))
        {
            if (database != nullptr)
            {
                sqlite3_close(database);
            }
            handle.reason = "index_schema_mismatch";
            return handle;
        }
    }
    handle.database = database;
    return handle;
}

JsonValue ParseOrNull(const std::string& text)
{
    JsonValue value;
    if (text.empty() || !JsonValue::TryParse(text, value))
    {
        return JsonValue();
    }
    return value;
}

Object ProjectRow(sqlite3_stmt* row, bool has_lifecycle)
{
    Object item;
    item["artifact_id"] = JsonValue(Text(row, 0));
    item["version"] = JsonValue(Text(row, 1));
    item["title"] = JsonValue(Text(row, 2));
    item["summary"] = JsonValue(Text(row, 3));
    item["description"] = JsonValue(Text(row, 4));
    item["kind"] = JsonValue(Text(row, 5));
    item["backend"] = JsonValue(Text(row, 6));
    item["technology"] = JsonValue(Text(row, 7));
    item["domain_tags"] = ParseOrNull(Text(row, 8));
    item["keywords"] = ParseOrNull(Text(row, 9));
    item["source_model"] = JsonValue(Text(row, 10));
    item["source_executor"] = JsonValue(Text(row, 11));
    item["task_id"] = JsonValue(Text(row, 12));
    item["parent_artifact_id"] = JsonValue(Text(row, 13));
    item["parent_version"] = JsonValue(Text(row, 14));
    item["content_hash"] = JsonValue(Text(row, 15));
    item["entry"] = JsonValue(Text(row, 16));
    item["file_count"] = JsonValue(Integer(row, 17));
    item["total_bytes"] = JsonValue(Integer(row, 18));
    const double created = Real(row, 19);
    item["created_at_ms"] =
        JsonValue(static_cast<std::int64_t>(created * 1000.0));
    item["last_used_at_ms"] =
        JsonValue(static_cast<std::int64_t>(Real(row, 20) * 1000.0));
    item["visual_prompt_version"] = JsonValue(Text(row, 21));
    item["visual_prompt_hash"] = JsonValue(Text(row, 22));
    item["license_status"] = JsonValue(Text(row, 23));
    item["license_summary"] = JsonValue(Text(row, 24));
    item["metadata_schema"] = JsonValue(Text(row, 25));
    item["third_party_assets"] = ParseOrNull(Text(row, 26));
    item["third_party_count"] = JsonValue(Integer(row, 27));
    item["lifecycle_state"] = JsonValue(
        has_lifecycle ? Text(row, 28) : std::string("active"));
    // The index carries no session/turn identity for a project. Do not infer
    // it from a task or timestamp.
    item["session_id"] = JsonValue();
    item["turn_id"] = JsonValue();
    return item;
}

constexpr const char* kProjectColumns =
    "artifact_id, version, title, summary, description, kind, backend, "
    "technology, domain_tags, keywords, source_model, source_executor, "
    "task_id, parent_artifact_id, parent_version, content_hash, entry, "
    "file_count, total_bytes, created_at, last_used_at, "
    "visual_prompt_version, visual_prompt_hash, license_status, "
    "license_summary, metadata_schema, third_party_json, third_party_count";

std::string ProjectColumns(const IndexHandle& index)
{
    std::string columns = kProjectColumns;
    if (index.has_lifecycle)
    {
        columns += ", lifecycle_state";
    }
    return columns;
}

// Older indexes have no lifecycle column; the constant keeps the same
// predicates and bind order while treating every row as active.
std::string LifecycleExpression(const IndexHandle& index)
{
    return index.has_lifecycle ? "lifecycle_state" : "'active'";
}

std::string Unavailable(const std::string& reason,
                        const std::string& note = std::string())
{
    Object root;
    root["available"] = JsonValue(false);
    root["reason"] = JsonValue(reason);
    if (!note.empty())
    {
        root["note"] = JsonValue(note);
    }
    Array items;
    root["items"] = JsonValue(std::move(items));
    root["count"] = JsonValue(0);
    return JsonValue(std::move(root)).Dump();
}

std::string ReadManifest(const std::string& display_root,
                         const std::string& artifact_id, JsonValue& manifest)
{
    if (artifact_id.empty() || artifact_id.find('/') != std::string::npos
        || artifact_id.find("..") != std::string::npos)
    {
        return "invalid_artifact_id";
    }
    std::string text;
    if (!ReadFileBounded(
            JoinPath(JoinPath(display_root, artifact_id),
                     "display.manifest.json"),
            32u * 1024u, text))
    {
        return "manifest_missing";
    }
    if (!JsonValue::TryParse(text, manifest) || !manifest.IsObject())
    {
        return "manifest_invalid";
    }
    return std::string();
}

} // namespace

common::Result<std::string> ConsoleAssets::VisualProjects(
    const ConsoleEnvironment& environment, const ListOptions& options)
{
    IndexHandle index = OpenIndex(environment);
    if (!index.ok())
    {
        return common::Result<std::string>::Ok(Unavailable(index.reason));
    }
    const std::size_t limit = EffectiveListLimit(options.limit);
    std::vector<std::string> clauses;
    if (!options.q.empty())
    {
        clauses.emplace_back(
            "(lower(title) LIKE lower(?) ESCAPE '\\' "
            "OR lower(summary) LIKE lower(?) ESCAPE '\\' "
            "OR lower(description) LIKE lower(?) ESCAPE '\\' "
            "OR lower(domain_tags) LIKE lower(?) ESCAPE '\\' "
            "OR lower(keywords) LIKE lower(?) ESCAPE '\\' "
            "OR lower(artifact_id) LIKE lower(?) ESCAPE '\\')");
    }
    if (!options.kind.empty())
    {
        clauses.emplace_back("kind = ?");
    }
    if (!options.artifact_id.empty())
    {
        clauses.emplace_back("artifact_id = ?");
    }
    if (!options.lifecycle.empty())
    {
        if (options.lifecycle != "active" && options.lifecycle != "archived"
            && options.lifecycle != "trashed")
        {
            return common::Result<std::string>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument,
                "lifecycle must be active, archived or trashed"));
        }
        clauses.emplace_back(LifecycleExpression(index) + " = ?");
    }
    if (options.from > 0)
    {
        clauses.emplace_back("created_at >= ?");
    }
    if (options.until > 0)
    {
        clauses.emplace_back("created_at <= ?");
    }
    // Keep the filter-only clause list so the same predicates can drive an
    // exact COUNT without the cursor predicate.
    const std::size_t filter_clause_count = clauses.size();
    std::int64_t cursor_ms = 0;
    std::string cursor_id;
    if (!options.cursor.empty())
    {
        if (!DecodeListCursor(options.cursor, cursor_ms, cursor_id))
        {
            return common::Result<std::string>::Err(
                common::MakeError(common::ErrorCode::InvalidArgument,
                                  "invalid cursor"));
        }
        clauses.emplace_back(
            "(created_at < ? OR (created_at = ? AND artifact_id < ?))");
    }
    std::string sql = std::string("SELECT ") + ProjectColumns(index)
        + " FROM projects";
    if (!clauses.empty())
    {
        sql += " WHERE ";
        for (std::size_t i = 0; i < clauses.size(); ++i)
        {
            sql += i == 0 ? "" : " AND ";
            sql += clauses[i];
        }
    }
    sql += " ORDER BY created_at DESC, artifact_id DESC LIMIT ?;";
    Statement statement(index.database, sql.c_str());
    if (!statement.ok())
    {
        return common::Result<std::string>::Ok(
            Unavailable("index_query_failed"));
    }
    int parameter = 1;
    if (!options.q.empty())
    {
        const std::string pattern = LikeContains(options.q);
        for (int i = 0; i < 6; ++i)
        {
            statement.BindText(parameter++, pattern);
        }
    }
    if (!options.kind.empty())
    {
        statement.BindText(parameter++, options.kind);
    }
    if (!options.artifact_id.empty())
    {
        statement.BindText(parameter++, options.artifact_id);
    }
    if (!options.lifecycle.empty())
    {
        statement.BindText(parameter++, options.lifecycle);
    }
    if (options.from > 0)
    {
        statement.BindInt64(parameter++, options.from / 1000);
    }
    if (options.until > 0)
    {
        statement.BindInt64(parameter++, options.until / 1000);
    }
    if (!options.cursor.empty())
    {
        statement.BindInt64(parameter++, cursor_ms / 1000);
        statement.BindInt64(parameter++, cursor_ms / 1000);
        statement.BindText(parameter++, cursor_id);
    }
    statement.BindInt64(parameter, static_cast<std::int64_t>(limit + 1));
    Array items;
    bool has_more = false;
    std::string next_cursor;
    while (statement.Step())
    {
        if (items.size() == limit)
        {
            has_more = true;
            break;
        }
        Object item = ProjectRow(statement.get(), index.has_lifecycle);
        const std::int64_t created =
            item["created_at_ms"].AsInt();
        next_cursor = EncodeListCursor(created,
                                       item["artifact_id"].AsString());
        items.emplace_back(std::move(item));
    }
    const std::size_t returned = items.size();
    Object root;
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["items"] = JsonValue(std::move(items));
    root["source"] = JsonValue("visual_project_index.sqlite3");
    AddListPage(root, limit, returned, has_more, next_cursor, true);

    // Exact filtered total: the derived index is small and the COUNT reuses
    // the same predicates, so no full-history scan is hidden from the caller.
    std::string count_sql = "SELECT COUNT(*) FROM projects";
    if (filter_clause_count > 0)
    {
        count_sql += " WHERE ";
        for (std::size_t i = 0; i < filter_clause_count; ++i)
        {
            count_sql += i == 0 ? "" : " AND ";
            count_sql += clauses[i];
        }
    }
    count_sql += ";";
    Statement total_statement(index.database, count_sql.c_str());
    int total_parameter = 1;
    if (!options.q.empty())
    {
        const std::string pattern = LikeContains(options.q);
        for (int i = 0; i < 6; ++i)
        {
            total_statement.BindText(total_parameter++, pattern);
        }
    }
    if (!options.kind.empty())
    {
        total_statement.BindText(total_parameter++, options.kind);
    }
    if (!options.artifact_id.empty())
    {
        total_statement.BindText(total_parameter++, options.artifact_id);
    }
    if (!options.lifecycle.empty())
    {
        total_statement.BindText(total_parameter++, options.lifecycle);
    }
    if (options.from > 0)
    {
        total_statement.BindInt64(total_parameter++, options.from / 1000);
    }
    if (options.until > 0)
    {
        total_statement.BindInt64(total_parameter++, options.until / 1000);
    }
    if (total_statement.ok() && total_statement.Step())
    {
        Object page = root["page"].Members();
        page["total"] =
            JsonValue(Integer(total_statement.get(), 0));
        page["total_is_exact"] = JsonValue(true);
        root["page"] = JsonValue(std::move(page));
    }

    // Overall library statistics. These are derived read-only aggregates of
    // the index, independent of the current filter and page.
    Object stats;
    Statement stat_total(index.database, "SELECT COUNT(*) FROM projects;");
    if (stat_total.ok() && stat_total.Step())
    {
        stats["projects"] = JsonValue(Integer(stat_total.get(), 0));
    }
    const std::string lifecycle_expr = LifecycleExpression(index);
    const auto lifecycle_count = [&index, &lifecycle_expr,
                                  &stats](const std::string& state,
                                          const char* key) {
        const std::string sql = "SELECT COUNT(*) FROM projects WHERE "
            + lifecycle_expr + " = ?;";
        Statement statement(index.database, sql.c_str());
        if (statement.ok())
        {
            statement.BindText(1, state);
            if (statement.Step())
            {
                stats[key] = JsonValue(Integer(statement.get(), 0));
            }
        }
    };
    lifecycle_count("active", "active_projects");
    lifecycle_count("archived", "archived_projects");
    lifecycle_count("trashed", "trashed_projects");
    const std::int64_t week_ago =
        common::UnixMillis(common::Now()) / 1000 - 7 * 24 * 60 * 60;
    Statement stat_week(index.database,
                        "SELECT COUNT(*) FROM projects WHERE created_at >= ?;");
    if (stat_week.ok())
    {
        stat_week.BindInt64(1, week_ago);
        if (stat_week.Step())
        {
            stats["created_this_week"] =
                JsonValue(Integer(stat_week.get(), 0));
        }
    }
    Statement stat_parent(
        index.database,
        "SELECT COUNT(*) FROM projects WHERE parent_artifact_id != '';");
    if (stat_parent.ok() && stat_parent.Step())
    {
        stats["with_parent"] = JsonValue(Integer(stat_parent.get(), 0));
    }
    Statement stat_third(
        index.database,
        "SELECT COUNT(*) FROM projects WHERE third_party_count > 0;");
    if (stat_third.ok() && stat_third.Step())
    {
        stats["third_party_projects"] =
            JsonValue(Integer(stat_third.get(), 0));
    }
    Statement stat_unverified(
        index.database,
        "SELECT COUNT(*) FROM projects WHERE third_party_count > 0 "
        "AND (license_status = '' OR license_status = 'unknown' "
        "OR license_status = 'unverified');");
    if (stat_unverified.ok() && stat_unverified.Step())
    {
        stats["unverified_third_party"] =
            JsonValue(Integer(stat_unverified.get(), 0));
    }
    const auto distribution = [&index](const char* column) {
        Object values;
        const std::string sql = std::string("SELECT ") + column
            + ", COUNT(*) FROM projects GROUP BY " + column
            + " ORDER BY COUNT(*) DESC;";
        Statement statement(index.database, sql.c_str());
        while (statement.ok() && statement.Step())
        {
            values[Text(statement.get(), 0)] =
                JsonValue(Integer(statement.get(), 1));
        }
        return JsonValue(std::move(values));
    };
    stats["by_backend"] = distribution("backend");
    stats["by_kind"] = distribution("kind");
    root["stats"] = JsonValue(std::move(stats));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::VisualProjectDetail(
    const ConsoleEnvironment& environment, const std::string& artifact_id)
{
    IndexHandle index = OpenIndex(environment);
    if (!index.ok())
    {
        return common::Result<std::string>::Ok(Unavailable(index.reason));
    }
    const std::string sql = std::string("SELECT ") + ProjectColumns(index)
        + " FROM projects WHERE artifact_id = ? LIMIT 1;";
    Statement statement(index.database, sql.c_str());
    if (!statement.ok())
    {
        return common::Result<std::string>::Ok(
            Unavailable("index_query_failed"));
    }
    statement.BindText(1, artifact_id);
    if (!statement.Step())
    {
        return common::Result<std::string>::Err(
            common::MakeError(common::ErrorCode::NotFound,
                              "visual project not found"));
    }
    Object root;
    root["available"] = JsonValue(true);
    root["project"] =
        JsonValue(ProjectRow(statement.get(), index.has_lifecycle));
    root["source"] = JsonValue("visual_project_index.sqlite3");
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::VisualProjectFiles(
    const ConsoleEnvironment& environment, const std::string& artifact_id)
{
    JsonValue manifest;
    const std::string error =
        ReadManifest(DisplayRoot(environment), artifact_id, manifest);
    if (!error.empty())
    {
        return common::Result<std::string>::Ok(Unavailable(error));
    }
    Object root;
    root["available"] = JsonValue(true);
    root["artifact_id"] = JsonValue(artifact_id);
    root["entry"] = JsonValue(manifest.StringOr("entry", std::string()));
    Array files;
    const JsonValue* listed = manifest.Find("files");
    if (listed != nullptr && listed->IsArray())
    {
        for (const JsonValue& file : listed->Items())
        {
            if (!file.IsObject())
            {
                continue;
            }
            Object item;
            item["path"] = JsonValue(file.StringOr("path", std::string()));
            item["bytes"] = JsonValue(file.IntOr("bytes", 0));
            item["sha256"] = JsonValue(file.StringOr("sha256", std::string()));
            files.emplace_back(std::move(item));
        }
    }
    root["files"] = JsonValue(std::move(files));
    root["count"] = JsonValue(
        static_cast<std::int64_t>(root["files"].Items().size()));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::VisualProjectRelations(
    const ConsoleEnvironment& environment, const std::string& artifact_id)
{
    IndexHandle index = OpenIndex(environment);
    if (!index.ok())
    {
        return common::Result<std::string>::Ok(Unavailable(index.reason));
    }
    Statement parent(
        index.database,
        "SELECT artifact_id, version, title, parent_artifact_id, "
        "parent_version FROM projects WHERE artifact_id = ? LIMIT 1;");
    if (!parent.ok())
    {
        return common::Result<std::string>::Ok(
            Unavailable("index_query_failed"));
    }
    parent.BindText(1, artifact_id);
    Object root;
    root["available"] = JsonValue(true);
    root["artifact_id"] = JsonValue(artifact_id);
    root["parent_artifact_id"] = JsonValue();
    root["parent_version"] = JsonValue();
    if (parent.Step())
    {
        root["parent_artifact_id"] = JsonValue(Text(parent.get(), 3));
        root["parent_version"] = JsonValue(Text(parent.get(), 4));
    }
    Statement children(
        index.database,
        "SELECT artifact_id, version, title FROM projects "
        "WHERE parent_artifact_id = ? ORDER BY created_at DESC LIMIT 200;");
    Array derived;
    if (children.ok())
    {
        children.BindText(1, artifact_id);
        while (children.Step())
        {
            Object item;
            item["artifact_id"] = JsonValue(Text(children.get(), 0));
            item["version"] = JsonValue(Text(children.get(), 1));
            item["title"] = JsonValue(Text(children.get(), 2));
            derived.emplace_back(std::move(item));
        }
    }
    root["derived"] = JsonValue(std::move(derived));
    root["relations_available"] = JsonValue(true);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::DisplayRuntime(
    const ConsoleEnvironment& environment)
{
    const std::string status_path = DisplayStatusPath(environment);
    const TailRead status =
        ReadTail(status_path, kMaxDisplayTailBytes);
    Object root;
    root["available"] = JsonValue(status.available);
    root["source"] = JsonValue(status_path);
    root["reason"] = JsonValue(status.reason);
    // Cross-process live instance/resource counts are not exported. Never
    // derive them from event counts.
    root["instances"] = JsonValue();
    root["resources"] = JsonValue();
    root["instances_availability"] = JsonValue("unavailable");
    root["resources_availability"] = JsonValue("unavailable");
    root["current"] = JsonValue();
    root["current_observed_at_ms"] = JsonValue();
    if (status.available && !status.lines.empty())
    {
        JsonValue current = ParseOrNull(status.lines.back());
        if (current.IsObject())
        {
            const JsonValue* ts = current.Find("ts");
            if (ts != nullptr && ts->IsNumber())
            {
                root["current_observed_at_ms"] = JsonValue(
                    static_cast<std::int64_t>(ts->AsDouble() * 1000.0));
            }
            root["current"] = std::move(current);
        }
    }
    JsonValue presentation;
    const std::string report_path =
        JoinPath(environment.runtime_dir, "klina-last-presentation.json");
    std::string report_text;
    if (ReadFileBounded(report_path, 256u * 1024u, report_text)
        && JsonValue::TryParse(report_text, presentation))
    {
        root["last_presentation"] = presentation;
    }
    else
    {
        root["last_presentation"] = JsonValue();
    }
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::DisplayEvents(
    const ConsoleEnvironment& environment, const ListOptions& options)
{
    const std::string path = DisplayStatusPath(environment);
    const TailRead tail = ReadTail(path, kMaxDisplayTailBytes);
    const std::size_t limit = EffectiveListLimit(options.limit);
    Object root;
    root["available"] = JsonValue(tail.available);
    root["reason"] = JsonValue(tail.reason);
    root["source"] = JsonValue(path);
    Array items;
    for (auto it = tail.lines.rbegin(); it != tail.lines.rend(); ++it)
    {
        if (items.size() == limit)
        {
            break;
        }
        JsonValue event;
        if (!JsonValue::TryParse(*it, event) || !event.IsObject())
        {
            continue;
        }
        const double ts = event.Find("ts") != nullptr
            ? event.Find("ts")->AsDouble()
            : 0.0;
        const std::int64_t ts_ms =
            static_cast<std::int64_t>(ts * 1000.0);
        if (options.from > 0 && ts_ms < options.from)
        {
            continue;
        }
        if (options.until > 0 && ts_ms > options.until)
        {
            continue;
        }
        if (!options.q.empty()
            && event.Dump().find(options.q) == std::string::npos)
        {
            continue;
        }
        items.emplace_back(event);
    }
    const std::size_t returned = items.size();
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["items"] = JsonValue(std::move(items));
    AddListPage(root, limit, returned, false, "", false,
                tail.available ? std::string() : tail.reason);
    root["partial_history"] = JsonValue(true);
    root["scanned_bytes"] = JsonValue(
        static_cast<std::int64_t>(tail.scanned_bytes));
    root["scanned_lines"] = JsonValue(
        static_cast<std::int64_t>(tail.scanned_lines));
    root["invalid_or_truncated_lines"] = JsonValue(
        static_cast<std::int64_t>(tail.invalid_lines));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::DisplayCycles(
    const ConsoleEnvironment& environment)
{
    const TailRead tail =
        ReadTail(DisplayStatusPath(environment), kMaxDisplayTailBytes);
    Object root;
    root["available"] = JsonValue(tail.available);
    root["reason"] = JsonValue(tail.reason);
    root["derived_from"] = JsonValue("display-status.jsonl");
    struct Cycle
    {
        std::string instance_id;
        std::string artifact_id;
        std::string backend;
        std::string state;
        double first_ts = 0;
        double last_ts = 0;
        std::int64_t events = 0;
    };
    std::map<std::string, Cycle> cycles;
    for (const std::string& line : tail.lines)
    {
        JsonValue event;
        if (!JsonValue::TryParse(line, event) || !event.IsObject())
        {
            continue;
        }
        const std::string id =
            event.StringOr("instance_id", std::string());
        if (id.empty())
        {
            continue;
        }
        const double ts = event.Find("ts") != nullptr
            ? event.Find("ts")->AsDouble()
            : 0.0;
        Cycle& cycle = cycles[id];
        cycle.instance_id = id;
        cycle.artifact_id = event.StringOr("artifact_id", cycle.artifact_id);
        cycle.backend = event.StringOr("backend", cycle.backend);
        cycle.state = event.StringOr("state", cycle.state);
        if (cycle.first_ts == 0 || ts < cycle.first_ts)
        {
            cycle.first_ts = ts;
        }
        if (ts > cycle.last_ts)
        {
            cycle.last_ts = ts;
        }
        ++cycle.events;
    }
    Array items;
    for (auto it = cycles.rbegin(); it != cycles.rend(); ++it)
    {
        Object item;
        item["instance_id"] = JsonValue(it->second.instance_id);
        item["artifact_id"] = JsonValue(it->second.artifact_id);
        item["backend"] = JsonValue(it->second.backend);
        item["last_state"] = JsonValue(it->second.state);
        item["first_seen_ms"] = JsonValue(
            static_cast<std::int64_t>(it->second.first_ts * 1000.0));
        item["last_seen_ms"] = JsonValue(
            static_cast<std::int64_t>(it->second.last_ts * 1000.0));
        item["events"] = JsonValue(it->second.events);
        items.emplace_back(std::move(item));
    }
    root["items"] = JsonValue(std::move(items));
    root["count"] = JsonValue(
        static_cast<std::int64_t>(root["items"].Items().size()));
    root["partial_history"] = JsonValue(true);
    root["scanned_bytes"] = JsonValue(
        static_cast<std::int64_t>(tail.scanned_bytes));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::PromptsVisual(
    const ConsoleEnvironment& environment)
{
    const TailRead tail = ReadTail(TurnMetricsPath(environment));
    Object root;
    root["available"] = JsonValue(true);
    root["source"] = JsonValue("turn-metrics.jsonl");
    root["documentation"] = JsonValue("docs/prompts.md");
    root["editable"] = JsonValue(false);
    Object usage;
    for (const std::string& line : tail.lines)
    {
        JsonValue record;
        if (!JsonValue::TryParse(line, record) || !record.IsObject())
        {
            continue;
        }
        const JsonValue* prompt = record.Find("visual_prompt");
        if (prompt == nullptr || !prompt->IsObject())
        {
            continue;
        }
        const std::string version =
            prompt->StringOr("version", std::string());
        if (version.empty())
        {
            continue;
        }
        const auto entry = usage.find(version);
        Object value = entry != usage.end() && entry->second.IsObject()
            ? entry->second.Members()
            : Object{};
        value["version"] = JsonValue(version);
        value["sha256"] = JsonValue(
            prompt->StringOr("sha256", std::string()));
        value["turns"] =
            JsonValue(value.count("turns") == 0
                          ? 1
                          : value["turns"].AsInt() + 1);
        usage[version] = JsonValue(std::move(value));
    }
    Array versions;
    for (const auto& entry : usage)
    {
        versions.emplace_back(entry.second);
    }
    root["versions"] = JsonValue(std::move(versions));
    root["usage"] = JsonValue(usage.empty() ? "unavailable" : "reported");
    root["partial_history"] = JsonValue(true);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::MetricsTurns(
    const ConsoleEnvironment& environment, const ListOptions& options)
{
    const std::string path = TurnMetricsPath(environment);
    const TailRead tail = ReadTail(path);
    const std::size_t limit = EffectiveListLimit(options.limit);
    Object root;
    root["available"] = JsonValue(tail.available);
    root["reason"] = JsonValue(tail.reason);
    root["source"] = JsonValue(path);
    Array items;
    for (auto it = tail.lines.rbegin(); it != tail.lines.rend(); ++it)
    {
        if (items.size() == limit)
        {
            break;
        }
        JsonValue record;
        if (!JsonValue::TryParse(*it, record) || !record.IsObject())
        {
            continue;
        }
        if (!options.q.empty()
            && record.Dump().find(options.q) == std::string::npos)
        {
            continue;
        }
        items.emplace_back(record);
    }
    const std::size_t returned = items.size();
    root["count"] = JsonValue(static_cast<std::int64_t>(returned));
    root["items"] = JsonValue(std::move(items));
    AddListPage(root, limit, returned, false, "", tail.available,
                tail.available ? std::string() : tail.reason);
    root["partial_history"] = JsonValue(true);
    root["scanned_bytes"] = JsonValue(
        static_cast<std::int64_t>(tail.scanned_bytes));
    root["scanned_lines"] = JsonValue(
        static_cast<std::int64_t>(tail.scanned_lines));
    root["invalid_or_truncated_lines"] = JsonValue(
        static_cast<std::int64_t>(tail.invalid_lines));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::MetricsSummary(
    const ConsoleEnvironment& environment)
{
    const TailRead tail = ReadTail(TurnMetricsPath(environment));
    Object root;
    root["available"] = JsonValue(tail.available);
    root["reason"] = JsonValue(tail.reason);
    root["partial_history"] = JsonValue(true);
    root["scanned_lines"] = JsonValue(
        static_cast<std::int64_t>(tail.scanned_lines));
    Object status;
    std::int64_t turns = 0;
    std::int64_t reported_tokens = 0;
    std::int64_t input_tokens = 0;
    std::int64_t output_tokens = 0;
    std::int64_t cache_read_tokens = 0;
    std::int64_t cost_reported = 0;
    double cli_cost = 0.0;
    for (const std::string& line : tail.lines)
    {
        JsonValue record;
        if (!JsonValue::TryParse(line, record) || !record.IsObject())
        {
            continue;
        }
        ++turns;
        const std::string state = record.StringOr("status", "unknown");
        status[state] = JsonValue(status.count(state) == 0
                                      ? 1
                                      : status[state].AsInt() + 1);
        const JsonValue* tokens = record.Find("tokens");
        if (tokens != nullptr && tokens->IsObject())
        {
            const JsonValue* input = tokens->Find("input");
            const JsonValue* output = tokens->Find("output");
            const JsonValue* cache = tokens->Find("cache_read");
            if (input != nullptr && input->IsNumber()
                && output != nullptr && output->IsNumber())
            {
                ++reported_tokens;
                input_tokens += input->AsInt();
                output_tokens += output->AsInt();
                if (cache != nullptr && cache->IsNumber())
                {
                    cache_read_tokens += cache->AsInt();
                }
            }
        }
        const JsonValue* cost = record.Find("cost");
        if (cost != nullptr && cost->IsObject())
        {
            const JsonValue* reported = cost->Find("cli_reported_usd");
            if (reported != nullptr && reported->IsNumber())
            {
                cost_reported += 1;
                cli_cost += reported->AsDouble();
            }
        }
    }
    root["turns"] = JsonValue(turns);
    root["status"] = JsonValue(std::move(status));
    Object token_sum;
    token_sum["reported_turns"] = JsonValue(reported_tokens);
    token_sum["input"] = JsonValue(input_tokens);
    token_sum["output"] = JsonValue(output_tokens);
    token_sum["cache_read"] = JsonValue(cache_read_tokens);
    token_sum["availability"] =
        JsonValue(reported_tokens == 0 ? "unavailable" : "reported");
    root["tokens"] = JsonValue(std::move(token_sum));
    Object cost;
    cost["cli_reported_usd"] = JsonValue(cli_cost);
    cost["reported_turns"] = JsonValue(cost_reported);
    cost["provider_billed_usd"] = JsonValue();
    cost["provider_billed_source"] = JsonValue("not_queried");
    root["cost"] = JsonValue(std::move(cost));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::MetricsBenchmarks(
    const ConsoleEnvironment& environment)
{
    (void)environment;
    const std::string root_path = SourceRoot();
    Object root;
    root["results_available"] = JsonValue(false);
    root["runs"] = JsonValue(Array{});
    if (root_path.empty())
    {
        root["available"] = JsonValue(false);
        root["reason"] = JsonValue("source_root_not_found");
        root["tasks"] = JsonValue(Array{});
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    const std::string path = JoinPath(
        JoinPath(root_path, "tools/claude_agent_bridge"),
        "visual_benchmarks.json");
    std::string text;
    JsonValue document;
    if (!ReadFileBounded(path, kMaxResponseBytes, text)
        || !JsonValue::TryParse(text, document) || !document.IsObject())
    {
        root["available"] = JsonValue(false);
        root["reason"] = JsonValue("benchmarks_missing");
        root["tasks"] = JsonValue(Array{});
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    root["available"] = JsonValue(true);
    root["source"] = JsonValue(path);
    root["schema"] = JsonValue(
        document.StringOr("schema", std::string()));
    const JsonValue* tasks = document.Find("tasks");
    root["tasks"] = tasks != nullptr ? *tasks : JsonValue(Array{});
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

namespace
{

// Manifests describe their files in pack-specific arrays ("textures",
// "icons", "fonts", ...). Walk the whole document so a new pack shape keeps
// working without a schema change here; only entries that carry a file name
// participate.
void CollectDeclaredHashes(const JsonValue& node,
                           std::map<std::string, std::string>& hashes)
{
    if (node.IsObject())
    {
        const JsonValue* file = node.Find("file");
        if (file != nullptr && file->IsString())
        {
            const JsonValue* sha = node.Find("sha256");
            if (sha != nullptr && sha->IsString() && !sha->AsString().empty())
            {
                hashes[file->AsString()] = sha->AsString();
            }
        }
        for (const auto& member : node.Members())
        {
            CollectDeclaredHashes(member.second, hashes);
        }
    }
    else if (node.IsArray())
    {
        for (const JsonValue& item : node.Items())
        {
            CollectDeclaredHashes(item, hashes);
        }
    }
}

// Locate a package by scanning manifests. The id is only ever compared to
// manifest/directory names, never joined to a filesystem path.
bool ResolveStaticPackage(const std::string& source_root,
                          const std::string& package_id,
                          fs::path& directory, JsonValue& manifest)
{
    if (source_root.empty() || package_id.empty())
    {
        return false;
    }
    const fs::path assets = fs::path(source_root) / "assistant" / "assets";
    std::error_code error;
    if (!fs::exists(assets, error))
    {
        return false;
    }
    constexpr std::size_t kMaxManifestBytes = 256u * 1024u;
    for (const auto& entry : fs::recursive_directory_iterator(assets, error))
    {
        if (error || !entry.is_regular_file()
            || entry.path().filename() != "manifest.json")
        {
            continue;
        }
        std::string text;
        JsonValue candidate;
        if (!ReadFileBounded(entry.path().string(), kMaxManifestBytes, text)
            || !JsonValue::TryParse(text, candidate) || !candidate.IsObject())
        {
            continue;
        }
        const fs::path parent = entry.path().parent_path();
        const std::string pack = candidate.StringOr(
            "pack", parent.filename().string());
        const std::string relative = fs::relative(parent, fs::path(source_root),
                                                  error).string();
        if (pack == package_id || parent.filename() == package_id
            || (!error && relative == package_id))
        {
            directory = parent;
            manifest = std::move(candidate);
            return true;
        }
    }
    return false;
}

std::string MimeForAssetPath(const fs::path& path)
{
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    if (extension == ".png") return "image/png";
    if (extension == ".jpg" || extension == ".jpeg") return "image/jpeg";
    if (extension == ".webp") return "image/webp";
    if (extension == ".gif") return "image/gif";
    if (extension == ".svg") return "image/svg+xml";
    if (extension == ".json") return "application/json; charset=utf-8";
    if (extension == ".txt" || extension == ".md")
        return "text/plain; charset=utf-8";
    if (extension == ".ttf") return "font/ttf";
    if (extension == ".otf") return "font/otf";
    if (extension == ".woff") return "font/woff";
    if (extension == ".woff2") return "font/woff2";
    return "application/octet-stream";
}

} // namespace

common::Result<std::string> ConsoleAssets::StaticAssets(
    const ConsoleEnvironment& environment)
{
    (void)environment;
    const std::string source_root = SourceRoot();
    Object root;
    root["available"] = JsonValue(!source_root.empty());
    root["reason"] = JsonValue(source_root.empty() ? "source_root_not_found"
                                                   : "ok");
    Array items;
    if (!source_root.empty())
    {
        const fs::path assets = fs::path(source_root) / "assistant" / "assets";
        std::error_code error;
        if (fs::exists(assets, error))
        {
            for (const auto& entry :
                 fs::recursive_directory_iterator(assets, error))
            {
                if (error || !entry.is_regular_file()
                    || entry.path().filename() != "manifest.json")
                {
                    continue;
                }
                std::string text;
                JsonValue manifest;
                if (!ReadFileBounded(entry.path().string(), 256u * 1024u,
                                     text)
                    || !JsonValue::TryParse(text, manifest)
                    || !manifest.IsObject())
                {
                    continue;
                }
                const fs::path directory = entry.path().parent_path();
                Object item;
                item["package_id"] = JsonValue(
                    manifest.StringOr("pack", directory.filename().string()));
                item["title"] = JsonValue(
                    manifest.StringOr("title", directory.filename().string()));
                item["relative_path"] = JsonValue(
                    fs::relative(directory, fs::path(source_root)).string());
                item["source"] = JsonValue(
                    manifest.StringOr("source", std::string()));
                item["author"] = JsonValue(
                    manifest.StringOr("author", std::string()));
                item["version"] = JsonValue(
                    manifest.StringOr("version", std::string()));
                item["license"] = JsonValue(
                    manifest.StringOr("license", std::string()));
                const std::string license_file =
                    manifest.StringOr("license_file", std::string());
                item["license_file"] = JsonValue(license_file);
                item["has_license_file"] = JsonValue(
                    !license_file.empty()
                    && fs::exists(directory / license_file, error));
                std::uintmax_t bytes = 0;
                std::size_t files = 0;
                for (const auto& file :
                     fs::recursive_directory_iterator(directory, error))
                {
                    if (!error && file.is_regular_file())
                    {
                        ++files;
                        bytes += file.file_size(error);
                    }
                }
                item["file_count"] = JsonValue(
                    static_cast<std::int64_t>(files));
                item["total_bytes"] = JsonValue(
                    static_cast<std::int64_t>(bytes));
                item["sha256_status"] = JsonValue("unavailable");
                items.emplace_back(std::move(item));
            }
        }
    }
    root["items"] = JsonValue(std::move(items));
    root["count"] = JsonValue(
        static_cast<std::int64_t>(root["items"].Items().size()));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::StaticAssetPackage(
    const ConsoleEnvironment& environment, const std::string& package_id)
{
    (void)environment;
    const std::string source_root = SourceRoot();
    fs::path directory;
    JsonValue manifest;
    std::error_code error;
    if (!ResolveStaticPackage(source_root, package_id, directory, manifest))
    {
        return common::Result<std::string>::Err(
            common::MakeError(common::ErrorCode::NotFound,
                              "static asset package not found"));
    }

    std::map<std::string, std::string> declared;
    CollectDeclaredHashes(manifest, declared);

    Object root;
    root["available"] = JsonValue(true);
    root["package_id"] = JsonValue(
        manifest.StringOr("pack", directory.filename().string()));
    root["title"] = JsonValue(
        manifest.StringOr("title", directory.filename().string()));
    root["relative_path"] = JsonValue(
        fs::relative(directory, fs::path(source_root), error).string());
    root["source"] = JsonValue(manifest.StringOr("source", std::string()));
    root["original_page"] = JsonValue(
        manifest.StringOr("original_page", std::string()));
    root["author"] = JsonValue(manifest.StringOr("author", std::string()));
    root["version"] = JsonValue(manifest.StringOr("version", std::string()));
    root["retrieved"] = JsonValue(
        manifest.StringOr("retrieved", std::string()));
    root["notes"] = JsonValue(manifest.StringOr("notes", std::string()));
    root["license"] = JsonValue(manifest.StringOr("license", std::string()));
    const std::string license_file =
        manifest.StringOr("license_file", std::string());
    root["license_file"] = JsonValue(license_file);
    root["has_license_file"] = JsonValue(
        !license_file.empty() && fs::exists(directory / license_file, error));
    root["has_manifest"] = JsonValue(true);
    root["manifest_file"] = JsonValue("manifest.json");
    root["manifest_bytes"] = JsonValue(static_cast<std::int64_t>(
        fs::file_size(directory / "manifest.json", error)));

    constexpr std::size_t kMaxFiles = 2000;
    Array files;
    std::uintmax_t total_bytes = 0;
    std::size_t file_count = 0;
    std::size_t declared_matches = 0;
    bool truncated = false;
    for (const auto& entry : fs::recursive_directory_iterator(
             directory, fs::directory_options::skip_permission_denied, error))
    {
        if (error || !entry.is_regular_file())
        {
            continue;
        }
        ++file_count;
        const std::uintmax_t bytes = entry.file_size(error);
        if (!error)
        {
            total_bytes += bytes;
        }
        if (files.size() >= kMaxFiles)
        {
            truncated = true;
            continue;
        }
        const std::string relative = fs::relative(entry.path(), directory,
                                                  error).string();
        if (error)
        {
            continue;
        }
        std::string hash;
        const auto declared_at = declared.find(relative);
        if (declared_at != declared.end())
        {
            hash = declared_at->second;
        }
        else
        {
            const auto by_name = declared.find(
                entry.path().filename().string());
            if (by_name != declared.end())
            {
                hash = by_name->second;
            }
        }
        if (!hash.empty())
        {
            ++declared_matches;
        }
        Object file;
        file["path"] = JsonValue(relative);
        file["bytes"] = JsonValue(
            static_cast<std::int64_t>(error ? 0 : bytes));
        file["extension"] = JsonValue(entry.path().extension().string());
        file["sha256"] = JsonValue(hash);
        file["sha256_status"] = JsonValue(
            hash.empty() ? "unavailable" : "manifest_declared");
        files.emplace_back(std::move(file));
    }
    root["file_count"] = JsonValue(
        static_cast<std::int64_t>(file_count));
    root["returned_files"] = JsonValue(
        static_cast<std::int64_t>(files.size()));
    root["truncated"] = JsonValue(truncated);
    root["total_bytes"] = JsonValue(
        static_cast<std::int64_t>(total_bytes));
    root["declared_hashes"] = JsonValue(
        static_cast<std::int64_t>(declared.size()));
    root["matched_hashes"] = JsonValue(
        static_cast<std::int64_t>(declared_matches));
    root["sha256_status"] = JsonValue(
        declared_matches == 0 ? "unavailable" : "manifest_declared");
    root["sha256_note"] = JsonValue(
        "hashes are copied from the manifest; the console does not re-hash "
        "or mark them verified");
    root["files"] = JsonValue(std::move(files));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<ConsoleAssets::StaticAssetFile> ConsoleAssets::ReadStaticAsset(
    const ConsoleEnvironment& environment, const std::string& package_id,
    const std::string& relative_path, std::size_t max_bytes)
{
    (void)environment;
    const std::string source_root = SourceRoot();
    fs::path directory;
    JsonValue manifest;
    if (!ResolveStaticPackage(source_root, package_id, directory, manifest))
    {
        return common::Result<StaticAssetFile>::Err(
            common::MakeError(common::ErrorCode::NotFound,
                              "static asset package not found"));
    }
    const fs::path requested(relative_path);
    if (relative_path.empty() || requested.is_absolute()
        || relative_path.find('\0') != std::string::npos)
    {
        return common::Result<StaticAssetFile>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "invalid asset path"));
    }
    const fs::path normalized = requested.lexically_normal();
    for (const auto& part : normalized)
    {
        if (part == "..")
        {
            return common::Result<StaticAssetFile>::Err(
                common::MakeError(common::ErrorCode::PermissionDenied,
                                  "asset path escapes the package"));
        }
    }
    std::error_code error;
    const fs::path canonical_root = fs::canonical(directory, error);
    if (error)
    {
        return common::Result<StaticAssetFile>::Err(
            common::MakeError(common::ErrorCode::Unavailable,
                              "package directory unavailable"));
    }
    const fs::path canonical_file = fs::canonical(directory / normalized,
                                                  error);
    if (error)
    {
        return common::Result<StaticAssetFile>::Err(
            common::MakeError(common::ErrorCode::NotFound,
                              "asset file not found"));
    }
    const std::string root_text = canonical_root.string();
    const std::string file_text = canonical_file.string();
    const bool inside = file_text.size() > root_text.size()
        && file_text.compare(0, root_text.size(), root_text) == 0
        && file_text[root_text.size()] == '/';
    if (!inside || !fs::is_regular_file(canonical_file, error))
    {
        return common::Result<StaticAssetFile>::Err(
            common::MakeError(common::ErrorCode::PermissionDenied,
                              "asset path escapes the package"));
    }
    StaticAssetFile result;
    if (!ReadFileBounded(canonical_file.string(), max_bytes, result.body))
    {
        return common::Result<StaticAssetFile>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "asset file is missing or exceeds the read limit"));
    }
    result.content_type = MimeForAssetPath(canonical_file);
    result.filename = canonical_file.filename().string();
    return common::Result<StaticAssetFile>::Ok(std::move(result));
}

common::Result<std::string> ConsoleAssets::ThirdPartyAssets(
    const ConsoleEnvironment& environment)
{
    IndexHandle index = OpenIndex(environment);
    if (!index.ok())
    {
        return common::Result<std::string>::Ok(Unavailable(index.reason));
    }
    Statement statement(index.database,
                        "SELECT artifact_id, version, title, third_party_json "
                        "FROM projects WHERE third_party_count > 0 "
                        "ORDER BY created_at DESC LIMIT 200;");
    if (!statement.ok())
    {
        return common::Result<std::string>::Ok(
            Unavailable("index_query_failed"));
    }
    Object root;
    root["available"] = JsonValue(true);
    Array items;
    while (statement.Step())
    {
        const std::string artifact_id = Text(statement.get(), 0);
        const std::string artifact_version = Text(statement.get(), 1);
        const std::string title = Text(statement.get(), 2);
        JsonValue assets = ParseOrNull(Text(statement.get(), 3));
        if (!assets.IsArray())
        {
            continue;
        }
        for (const JsonValue& asset : assets.Items())
        {
            if (!asset.IsObject())
            {
                continue;
            }
            Object item;
            item["artifact_id"] = JsonValue(artifact_id);
            item["artifact_version"] = JsonValue(artifact_version);
            item["title"] = JsonValue(title);
            item["name"] = JsonValue(asset.StringOr("name", std::string()));
            item["kind"] = JsonValue(asset.StringOr("kind", std::string()));
            item["source"] = JsonValue(
                asset.StringOr("source", std::string()));
            item["source_url"] = JsonValue(
                asset.StringOr("source_url", std::string()));
            item["author"] = JsonValue(
                asset.StringOr("author", std::string()));
            item["license"] = JsonValue(
                asset.StringOr("license", std::string()));
            item["version"] = JsonValue(
                asset.StringOr("version", std::string()));
            item["usage"] = JsonValue(
                asset.StringOr("usage", std::string()));
            item["generated"] = JsonValue(
                asset.BoolOr("generated", false));
            item["sha256"] = JsonValue(
                asset.StringOr("sha256", std::string()));
            item["modified"] = JsonValue(
                asset.StringOr("modified", std::string()));
            item["verification"] = JsonValue("unverified");
            item["verification_note"] = JsonValue(
                "manifest declaration only; the console cannot verify it");
            items.emplace_back(std::move(item));
        }
    }
    root["items"] = JsonValue(std::move(items));
    root["count"] = JsonValue(
        static_cast<std::int64_t>(root["items"].Items().size()));
    root["verification_note"] = JsonValue(
        "manifest declarations are unverified; the console never flips them");
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::LicensesSummary(
    const ConsoleEnvironment& environment)
{
    const auto static_assets = StaticAssets(environment);
    const auto third_party = ThirdPartyAssets(environment);
    Object root;
    root["available"] = JsonValue(true);
    Object licenses;
    std::int64_t static_count = 0;
    std::int64_t third_party_count = 0;
    if (static_assets.ok())
    {
        const JsonValue document = JsonValue::Parse(static_assets.Value());
        const JsonValue* items = document.Find("items");
        if (items != nullptr && items->IsArray())
        {
            for (const JsonValue& item : items->Items())
            {
                ++static_count;
                const std::string license = item.StringOr(
                    "license", "unavailable");
                licenses[license] = JsonValue(
                    licenses.count(license) == 0
                        ? 1
                        : licenses[license].AsInt() + 1);
            }
        }
    }
    if (third_party.ok())
    {
        const JsonValue document = JsonValue::Parse(third_party.Value());
        const JsonValue* items = document.Find("items");
        if (items != nullptr && items->IsArray())
        {
            for (const JsonValue& item : items->Items())
            {
                ++third_party_count;
                const std::string license = item.StringOr(
                    "license", "unavailable");
                licenses[license] = JsonValue(
                    licenses.count(license) == 0
                        ? 1
                        : licenses[license].AsInt() + 1);
            }
        }
    }
    root["licenses"] = JsonValue(std::move(licenses));
    root["static_packages"] = JsonValue(static_count);
    root["third_party_assets"] = JsonValue(third_party_count);
    root["verification"] = JsonValue(
        "third-party declarations are unverified");
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::LicensesReport(
    const ConsoleEnvironment& environment)
{
    const auto static_assets = StaticAssets(environment);
    const auto third_party = ThirdPartyAssets(environment);
    Object root;
    root["schema"] = JsonValue("klina.license-report.v1");
    root["generated_at_ms"] = JsonValue(
        common::UnixMillis(common::Now()));
    root["static_assets"] =
        static_assets.ok() ? JsonValue::Parse(static_assets.Value())
                           : JsonValue();
    root["third_party_assets"] =
        third_party.ok() ? JsonValue::Parse(third_party.Value())
                         : JsonValue();
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

// ---------------------------------------------------------------------------
// Knowledge cards. The scanner mirrors the subset craft_index uses
// (tools/claude_agent_bridge/klina_mcp.py): cards live under
// knowledge/visual/cards, recursively, and a card is only valid when its
// frontmatter has an id. The parser is intentionally the same small YAML
// subset: scalars, quoted scalars, inline lists, a list of maps and a
// one-level map. Malformed files are reported as invalid_metadata instead of
// being dropped.
// ---------------------------------------------------------------------------

std::string TrimText(std::string_view text)
{
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end
           && std::isspace(static_cast<unsigned char>(text[begin])))
    {
        ++begin;
    }
    while (end > begin
           && std::isspace(static_cast<unsigned char>(text[end - 1])))
    {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

std::string LowerText(std::string text)
{
    for (char& ch : text)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

bool StartsWithText(const std::string& text, const std::string& prefix)
{
    return text.rfind(prefix, 0) == 0;
}

bool EndsWithText(const std::string& text, const std::string& suffix)
{
    return text.size() >= suffix.size()
        && text.compare(text.size() - suffix.size(), suffix.size(), suffix)
            == 0;
}

struct YamlScalar
{
    std::string text;
    bool inline_list = false;
    std::vector<std::string> items;
};

std::string UnquoteYaml(std::string value)
{
    if (value.size() >= 2
        && (value.front() == '"' || value.front() == '\'')
        && value.back() == value.front())
    {
        return value.substr(1, value.size() - 2);
    }
    return value;
}

YamlScalar ParseYamlScalar(const std::string& raw)
{
    YamlScalar result;
    const std::string value = TrimText(raw);
    if (value.size() >= 2 && value.front() == '[' && value.back() == ']')
    {
        result.inline_list = true;
        const std::string inner = TrimText(
            std::string_view(value).substr(1, value.size() - 2));
        std::size_t start = 0;
        while (start <= inner.size())
        {
            const std::size_t comma = inner.find(',', start);
            const std::string part = TrimText(
                std::string_view(inner).substr(
                    start, comma == std::string::npos ? std::string::npos
                                                      : comma - start));
            if (!part.empty())
            {
                result.items.push_back(UnquoteYaml(part));
            }
            if (comma == std::string::npos)
            {
                break;
            }
            start = comma + 1;
        }
        return result;
    }
    result.text = UnquoteYaml(value);
    return result;
}

struct YamlField
{
    enum class Kind
    {
        Scalar,
        Pending,
        List,
        ListMap,
        Map,
    };
    Kind kind = Kind::Scalar;
    YamlScalar scalar;
    std::vector<std::string> list;
    std::vector<std::map<std::string, std::string>> list_maps;
    std::map<std::string, std::string> map;
};

bool ParseCraftFrontMatter(const std::string& text,
                           std::map<std::string, YamlField>& fields,
                           std::string& body)
{
    fields.clear();
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= text.size())
    {
        const std::size_t newline = text.find('\n', start);
        lines.push_back(text.substr(
            start, newline == std::string::npos ? std::string::npos
                                                : newline - start));
        if (newline == std::string::npos)
        {
            break;
        }
        start = newline + 1;
    }
    if (lines.empty() || TrimText(lines.front()) != "---")
    {
        return false;
    }
    std::string current_key;
    for (std::size_t index = 1; index < lines.size(); ++index)
    {
        const std::string& raw = lines[index];
        const std::string stripped = TrimText(raw);
        if (stripped == "---")
        {
            body.clear();
            for (std::size_t rest = index + 1; rest < lines.size(); ++rest)
            {
                body += lines[rest];
                if (rest + 1 < lines.size())
                {
                    body += '\n';
                }
            }
            return true;
        }
        if (stripped.empty() || stripped.front() == '#')
        {
            continue;
        }
        std::size_t indent = 0;
        while (indent < raw.size()
               && (raw[indent] == ' ' || raw[indent] == '\t'))
        {
            ++indent;
        }
        if (indent == 0)
        {
            const std::size_t colon = stripped.find(':');
            if (colon == std::string::npos)
            {
                return false;
            }
            const std::string key = TrimText(
                std::string_view(stripped).substr(0, colon));
            if (key.empty())
            {
                return false;
            }
            const std::string value =
                TrimText(std::string_view(stripped).substr(colon + 1));
            current_key = key;
            YamlField field;
            if (value.empty())
            {
                field.kind = YamlField::Kind::Pending;
            }
            else
            {
                field.kind = YamlField::Kind::Scalar;
                field.scalar = ParseYamlScalar(value);
            }
            fields[key] = std::move(field);
            continue;
        }
        if (current_key.empty())
        {
            return false;
        }
        auto found = fields.find(current_key);
        if (found == fields.end())
        {
            return false;
        }
        YamlField& field = found->second;
        if (StartsWithText(stripped, "- "))
        {
            const std::string item_text = TrimText(
                std::string_view(stripped).substr(2));
            const std::size_t colon = item_text.find(':');
            if (colon != std::string::npos)
            {
                if (field.kind == YamlField::Kind::Pending)
                {
                    field.kind = YamlField::Kind::ListMap;
                }
                if (field.kind != YamlField::Kind::ListMap)
                {
                    return false;
                }
                std::map<std::string, std::string> item;
                item[TrimText(std::string_view(item_text).substr(0, colon))] =
                    UnquoteYaml(TrimText(
                        std::string_view(item_text).substr(colon + 1)));
                field.list_maps.push_back(std::move(item));
            }
            else
            {
                if (field.kind == YamlField::Kind::Pending)
                {
                    field.kind = YamlField::Kind::List;
                }
                if (field.kind != YamlField::Kind::List)
                {
                    return false;
                }
                field.list.push_back(UnquoteYaml(item_text));
            }
            continue;
        }
        const std::size_t colon = stripped.find(':');
        if (colon == std::string::npos)
        {
            return false;
        }
        const std::string key = TrimText(
            std::string_view(stripped).substr(0, colon));
        const std::string value =
            UnquoteYaml(TrimText(std::string_view(stripped).substr(colon + 1)));
        if (field.kind == YamlField::Kind::Pending)
        {
            field.kind = YamlField::Kind::Map;
        }
        if (field.kind == YamlField::Kind::ListMap && !field.list_maps.empty())
        {
            field.list_maps.back()[key] = value;
        }
        else if (field.kind == YamlField::Kind::Map)
        {
            field.map[key] = value;
        }
        else
        {
            return false;
        }
    }
    // No closing delimiter: malformed.
    return false;
}

std::string FieldString(const std::map<std::string, YamlField>& fields,
                        const std::string& key)
{
    const auto found = fields.find(key);
    if (found == fields.end() || found->second.kind != YamlField::Kind::Scalar
        || found->second.scalar.inline_list)
    {
        return std::string();
    }
    return found->second.scalar.text;
}

std::vector<std::string> FieldList(
    const std::map<std::string, YamlField>& fields, const std::string& key)
{
    std::vector<std::string> values;
    const auto found = fields.find(key);
    if (found == fields.end())
    {
        return values;
    }
    const YamlField& field = found->second;
    if (field.kind == YamlField::Kind::Scalar && field.scalar.inline_list)
    {
        return field.scalar.items;
    }
    if (field.kind == YamlField::Kind::Scalar && !field.scalar.text.empty())
    {
        values.push_back(field.scalar.text);
    }
    else if (field.kind == YamlField::Kind::List)
    {
        values = field.list;
    }
    return values;
}

JsonValue FieldSources(const std::map<std::string, YamlField>& fields)
{
    Array sources;
    const auto found = fields.find("sources");
    if (found == fields.end())
    {
        return JsonValue(std::move(sources));
    }
    if (found->second.kind == YamlField::Kind::ListMap)
    {
        for (const auto& item : found->second.list_maps)
        {
            Object source;
            for (const auto& entry : item)
            {
                source[entry.first] = JsonValue(entry.second);
            }
            sources.emplace_back(JsonValue(std::move(source)));
        }
    }
    else if (found->second.kind == YamlField::Kind::List)
    {
        for (const std::string& item : found->second.list)
        {
            sources.emplace_back(JsonValue(item));
        }
    }
    return JsonValue(std::move(sources));
}

JsonValue FieldMap(const std::map<std::string, YamlField>& fields,
                   const std::string& key)
{
    Object map;
    const auto found = fields.find(key);
    if (found != fields.end() && found->second.kind == YamlField::Kind::Map)
    {
        for (const auto& entry : found->second.map)
        {
            map[entry.first] = JsonValue(entry.second);
        }
    }
    return JsonValue(std::move(map));
}

std::string CraftType(const std::map<std::string, YamlField>& fields)
{
    const std::string type = FieldString(fields, "type");
    if (type == "principle" || type == "case" || type == "technique"
        || type == "domain")
    {
        return type;
    }
    return "domain";
}

// craft_index slugs with Python's `re.sub(r"[^\w]+", "-")`, where `\w`
// includes Unicode word characters (so Chinese headings keep their text).
// Non-ASCII bytes are treated as word characters; runs of ASCII
// non-word characters collapse into a single dash.
std::string SectionSlug(const std::string& title, std::size_t ordinal)
{
    const std::string lowered = LowerText(title);
    std::string slug;
    bool in_run = false;
    for (unsigned char ch : lowered)
    {
        const bool word = ch >= 0x80 || std::isalnum(ch) || ch == '_';
        if (word)
        {
            slug += static_cast<char>(ch);
            in_run = false;
        }
        else if (!in_run)
        {
            slug += '-';
            in_run = true;
        }
    }
    while (!slug.empty() && slug.front() == '-')
    {
        slug.erase(slug.begin());
    }
    while (!slug.empty() && slug.back() == '-')
    {
        slug.pop_back();
    }
    if (slug.empty())
    {
        return "section-" + std::to_string(ordinal + 1);
    }
    return slug;
}

std::vector<std::string> CraftSections(const std::string& body)
{
    std::vector<std::string> sections;
    std::size_t start = 0;
    while (start <= body.size())
    {
        const std::size_t newline = body.find('\n', start);
        std::string line = body.substr(
            start, newline == std::string::npos ? std::string::npos
                                                : newline - start);
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        if (line.rfind("##", 0) == 0 && line.size() > 2
            && std::isspace(static_cast<unsigned char>(line[2])))
        {
            const std::string title =
                TrimText(std::string_view(line).substr(2));
            if (!title.empty())
            {
                sections.push_back(SectionSlug(title, sections.size()));
            }
        }
        if (newline == std::string::npos)
        {
            break;
        }
        start = newline + 1;
    }
    return sections;
}

std::string CraftSummary(const std::string& body)
{
    std::size_t start = 0;
    while (start <= body.size())
    {
        const std::size_t newline = body.find('\n', start);
        const std::string line = TrimText(body.substr(
            start, newline == std::string::npos ? std::string::npos
                                                : newline - start));
        if (!line.empty() && line.front() != '#' && line.front() != '-'
            && line.front() != '[')
        {
            return line.substr(0, 160);
        }
        if (newline == std::string::npos)
        {
            break;
        }
        start = newline + 1;
    }
    return std::string();
}

// True when `path` resolves inside `root` (both canonicalised with
// weakly_canonical, so symlinks are followed before the containment check).
bool ContainedIn(const fs::path& path, const fs::path& root,
                 std::string& resolved)
{
    std::error_code error;
    const fs::path canonical_root = fs::weakly_canonical(root, error);
    if (error)
    {
        return false;
    }
    const fs::path canonical_path = fs::weakly_canonical(path, error);
    if (error)
    {
        return false;
    }
    resolved = canonical_path.string();
    const std::string root_text = canonical_root.string();
    return canonical_path == canonical_root
        || StartsWithText(canonical_path.string(), root_text + "/");
}

// Python slices strings by code point, not byte. Keep summaries valid UTF-8
// and identical to craft_index for the same fixture.
std::string Utf8Prefix(const std::string& text, std::size_t max_chars)
{
    std::size_t count = 0;
    std::size_t index = 0;
    while (index < text.size() && count < max_chars)
    {
        const unsigned char lead = static_cast<unsigned char>(text[index]);
        std::size_t width = 1;
        if ((lead & 0xE0) == 0xC0)
        {
            width = 2;
        }
        else if ((lead & 0xF0) == 0xE0)
        {
            width = 3;
        }
        else if ((lead & 0xF8) == 0xF0)
        {
            width = 4;
        }
        if (index + width > text.size())
        {
            break;
        }
        index += width;
        ++count;
    }
    return text.substr(0, index);
}

struct CraftCard
{
    std::string id;
    fs::path path;
    std::map<std::string, YamlField> fields;
    std::string body;
    std::vector<std::string> sections;
};

struct InvalidCraftCard
{
    fs::path path;
    std::string reason;
};

// Body extraction matches craft_index's `text.split("---", 2)` exactly.
std::string CraftBody(const std::string& text)
{
    const std::size_t first = text.find("---");
    if (first == std::string::npos)
    {
        return std::string();
    }
    const std::size_t second = text.find("---", first + 3);
    if (second == std::string::npos)
    {
        return std::string();
    }
    return TrimText(std::string_view(text).substr(second + 3));
}

void ScanCraftCardsAt(const fs::path& cards_root,
                      std::vector<CraftCard>& cards,
                      std::vector<InvalidCraftCard>& invalid)
{
    cards.clear();
    invalid.clear();
    std::error_code error;
    if (!fs::is_directory(cards_root, error))
    {
        return;
    }
    std::vector<fs::path> paths;
    for (fs::recursive_directory_iterator it(cards_root, error), end;
         it != end && !error; it.increment(error))
    {
        if (it->is_regular_file() && it->path().extension() == ".md")
        {
            paths.push_back(it->path());
        }
    }
    std::sort(paths.begin(), paths.end());
    for (const fs::path& path : paths)
    {
        std::string text;
        if (!ReadFileBounded(path.string(), 512u * 1024u, text))
        {
            invalid.push_back({path, "file_unreadable"});
            continue;
        }
        std::map<std::string, YamlField> fields;
        std::string body;
        if (!ParseCraftFrontMatter(text, fields, body))
        {
            const std::size_t first_newline = text.find('\n');
            const std::string first_line = TrimText(std::string_view(text).substr(
                0, first_newline == std::string::npos ? text.size()
                                                      : first_newline));
            invalid.push_back(
                {path, first_line == "---" ? "malformed_frontmatter"
                                           : "missing_frontmatter"});
            continue;
        }
        const std::string id = FieldString(fields, "id");
        if (id.empty())
        {
            invalid.push_back({path, "missing_id"});
            continue;
        }
        CraftCard card;
        card.id = id;
        card.path = path;
        card.fields = std::move(fields);
        card.body = CraftBody(text);
        card.sections = CraftSections(card.body);
        cards.push_back(std::move(card));
    }
    std::sort(cards.begin(), cards.end(),
              [](const CraftCard& left, const CraftCard& right) {
                  return left.id < right.id;
              });
}

void ScanCraftCards(const fs::path& source_root,
                    std::vector<CraftCard>& cards,
                    std::vector<InvalidCraftCard>& invalid)
{
    ScanCraftCardsAt(source_root / "knowledge" / "visual" / "cards", cards,
                     invalid);
}

std::string CraftTitle(const CraftCard& card)
{
    return FieldString(card.fields, "title");
}

std::string CraftSummaryOf(const CraftCard& card)
{
    const std::string summary = FieldString(card.fields, "summary");
    return summary.empty() ? CraftSummary(card.body) : summary;
}

JsonValue CraftScope(const CraftCard& card)
{
    Array scope;
    const auto found = card.fields.find("scope");
    if (found != card.fields.end())
    {
        for (const std::string& value : FieldList(card.fields, "scope"))
        {
            scope.emplace_back(JsonValue(value));
        }
    }
    else
    {
        for (const std::string& value : FieldList(card.fields, "dimension"))
        {
            scope.emplace_back(JsonValue(value));
        }
    }
    return JsonValue(std::move(scope));
}

JsonValue CraftSectionsJson(const CraftCard& card)
{
    Array sections;
    for (const std::string& slug : card.sections)
    {
        sections.emplace_back(JsonValue(slug));
    }
    return JsonValue(std::move(sections));
}

std::int64_t FileBytes(const fs::path& path)
{
    std::error_code error;
    const auto size = fs::file_size(path, error);
    return error ? -1 : static_cast<std::int64_t>(size);
}

std::int64_t FileModifiedMs(const fs::path& path)
{
    std::error_code error;
    const auto stamp = fs::last_write_time(path, error);
    if (error)
    {
        return -1;
    }
    // std::filesystem::file_time_type reports nanoseconds on libc++; the API
    // contract is Unix epoch milliseconds.
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            stamp.time_since_epoch())
            .count());
}

std::string DisplayPath(const fs::path& path, const fs::path& root)
{
    std::error_code error;
    const fs::path relative = fs::relative(path, root, error);
    return error ? path.string() : relative.generic_string();
}

// ------------------------------------------------------------- knowledge store
// User cards live beneath <runtime_dir>/knowledge and are the only knowledge
// files the console may write. Built-in cards under the source tree stay
// read-only. Every write is atomic (temp file + fsync + rename) and every
// publish keeps the previous revision under knowledge/versions/<id>/.

constexpr std::size_t kMaxKnowledgeCardBytes = 256u * 1024u;

fs::path KnowledgeRoot(const ConsoleEnvironment& environment)
{
    if (environment.runtime_dir.empty())
    {
        return {};
    }
    return fs::path(environment.runtime_dir) / "knowledge";
}

fs::path KnowledgeCardsRoot(const ConsoleEnvironment& environment)
{
    const fs::path root = KnowledgeRoot(environment);
    return root.empty() ? fs::path() : root / "cards";
}

fs::path KnowledgeVersionsRoot(const ConsoleEnvironment& environment)
{
    const fs::path root = KnowledgeRoot(environment);
    return root.empty() ? fs::path() : root / "versions";
}

fs::path KnowledgeArchiveRoot(const ConsoleEnvironment& environment)
{
    const fs::path root = KnowledgeRoot(environment);
    return root.empty() ? fs::path() : root / "archive";
}

bool ValidKnowledgeCardId(const std::string& id)
{
    if (id.empty() || id.size() > 64)
    {
        return false;
    }
    for (const char character : id)
    {
        const bool ok = (character >= 'a' && character <= 'z')
            || (character >= '0' && character <= '9')
            || character == '-' || character == '_' || character == '.';
        if (!ok)
        {
            return false;
        }
    }
    return id.front() != '.' && id.find("..") == std::string::npos;
}

bool ValidKnowledgeType(const std::string& type)
{
    return type == "principle" || type == "case" || type == "technique"
        || type == "domain";
}

// 64-bit FNV-1a. Not a security boundary: it lets the editor detect that the
// file changed underneath it before overwriting.
std::string KnowledgeContentHash(const std::string& content)
{
    std::uint64_t hash = 1469598103934665603ull;
    for (const unsigned char byte : content)
    {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (int index = 15; index >= 0; --index)
    {
        out[static_cast<std::size_t>(index)] = kHex[hash & 0xf];
        hash >>= 4;
    }
    return out;
}

std::string KnowledgeDate()
{
    const std::time_t now = std::time(nullptr);
    std::tm parts{};
#if defined(_WIN32)
    gmtime_s(&parts, &now);
#else
    gmtime_r(&now, &parts);
#endif
    char buffer[16] = {0};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d", &parts);
    return buffer;
}

std::string KnowledgeYamlValue(const std::string& value)
{
    const bool needs_quotes = value.empty() || value.front() == ' '
        || value.back() == ' ' || value.find_first_of(":#[]{},\"'")
            != std::string::npos;
    if (!needs_quotes)
    {
        return value;
    }
    std::string quoted = "\"";
    for (const char character : value)
    {
        if (character == '"' || character == '\\')
        {
            quoted += '\\';
        }
        quoted += character;
    }
    quoted += '"';
    return quoted;
}

struct KnowledgeCardPayload
{
    std::string title;
    std::string type = "domain";
    std::vector<std::string> scope;
    std::string summary;
    std::string body;
    std::string expected_version;
};

common::Result<KnowledgeCardPayload> ParseKnowledgePayload(
    const std::string& body)
{
    common::Error parse_error;
    const JsonValue document = JsonValue::Parse(body, &parse_error);
    if (!document.IsObject())
    {
        return common::Result<KnowledgeCardPayload>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "request body must be a JSON object"));
    }
    KnowledgeCardPayload payload;
    payload.title = document.StringOr("title", "");
    payload.type = document.StringOr("type", "domain");
    payload.summary = document.StringOr("summary", "");
    payload.body = document.StringOr("body", "");
    payload.expected_version = document.StringOr("expected_version", "");
    const JsonValue* scope = document.Find("scope");
    if (scope != nullptr && scope->IsArray())
    {
        for (const JsonValue& item : scope->Items())
        {
            const std::string value = item.AsString("");
            if (!value.empty())
            {
                payload.scope.push_back(value);
            }
        }
    }
    else if (scope != nullptr && scope->IsString())
    {
        payload.scope.push_back(scope->AsString(""));
    }
    if (!document.Find("body"))
    {
        return common::Result<KnowledgeCardPayload>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "missing body"));
    }
    if (payload.title.empty() || payload.title.size() > 200)
    {
        return common::Result<KnowledgeCardPayload>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "title must be 1..200 bytes"));
    }
    if (!ValidKnowledgeType(payload.type))
    {
        return common::Result<KnowledgeCardPayload>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "type must be principle, case, technique or domain"));
    }
    if (payload.summary.size() > 500)
    {
        return common::Result<KnowledgeCardPayload>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "summary exceeds 500 bytes"));
    }
    if (payload.scope.size() > 12)
    {
        return common::Result<KnowledgeCardPayload>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "scope exceeds 12 entries"));
    }
    for (const std::string& entry : payload.scope)
    {
        if (entry.size() > 40)
        {
            return common::Result<KnowledgeCardPayload>::Err(common::MakeError(
                common::ErrorCode::InvalidArgument, "scope entry exceeds 40 bytes"));
        }
    }
    if (payload.body.size() > kMaxKnowledgeCardBytes)
    {
        return common::Result<KnowledgeCardPayload>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "body exceeds 256 KiB"));
    }
    return common::Result<KnowledgeCardPayload>::Ok(std::move(payload));
}

std::string RenderKnowledgeCard(const std::string& id,
                                const KnowledgeCardPayload& payload,
                                int revision)
{
    std::string out = "---\n";
    out += "id: " + id + "\n";
    out += "type: " + payload.type + "\n";
    out += "title: " + KnowledgeYamlValue(payload.title) + "\n";
    if (!payload.scope.empty())
    {
        out += "scope: [";
        for (std::size_t index = 0; index < payload.scope.size(); ++index)
        {
            if (index > 0)
            {
                out += ", ";
            }
            out += KnowledgeYamlValue(payload.scope[index]);
        }
        out += "]\n";
    }
    if (!payload.summary.empty())
    {
        out += "summary: " + KnowledgeYamlValue(payload.summary) + "\n";
    }
    out += "status: active\n";
    out += "version: " + std::to_string(revision) + "\n";
    out += "updated: " + KnowledgeDate() + "\n";
    out += "origin: user\n";
    out += "---\n";
    if (!payload.body.empty())
    {
        out += "\n" + payload.body;
        if (out.back() != '\n')
        {
            out += '\n';
        }
    }
    return out;
}

bool WriteKnowledgeFile(const fs::path& path, const std::string& content,
                        std::string& error)
{
    std::error_code code;
    fs::create_directories(path.parent_path(), code);
    if (code)
    {
        error = "cannot create " + path.parent_path().string();
        return false;
    }
    const fs::path temporary =
        path.parent_path()
        / (".tmp-" + common::Uuid::Generate().ToString());
    const int fd = ::open(temporary.c_str(),
                          O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
    {
        error = std::string("open failed: ") + std::strerror(errno);
        return false;
    }
    std::size_t written = 0;
    while (written < content.size())
    {
        const ssize_t count =
            ::write(fd, content.data() + written, content.size() - written);
        if (count < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            error = std::string("write failed: ") + std::strerror(errno);
            ::close(fd);
            fs::remove(temporary, code);
            return false;
        }
        written += static_cast<std::size_t>(count);
    }
    if (::fsync(fd) != 0 || ::close(fd) != 0)
    {
        error = std::string("fsync failed: ") + std::strerror(errno);
        fs::remove(temporary, code);
        return false;
    }
    fs::rename(temporary, path, code);
    if (code)
    {
        error = "rename failed: " + code.message();
        fs::remove(temporary, code);
        return false;
    }
    return true;
}

bool ReadKnowledgeCardFile(const fs::path& path, CraftCard& card,
                           std::string& content)
{
    if (!ReadFileBounded(path.string(), kMaxKnowledgeCardBytes, content))
    {
        return false;
    }
    std::map<std::string, YamlField> fields;
    std::string body;
    if (!ParseCraftFrontMatter(content, fields, body))
    {
        return false;
    }
    card.id = FieldString(fields, "id");
    card.path = path;
    card.fields = std::move(fields);
    card.body = CraftBody(content);
    card.sections = CraftSections(card.body);
    return true;
}

int CraftRevision(const CraftCard& card)
{
    const std::string value = FieldString(card.fields, "version");
    if (value.empty())
    {
        return 1;
    }
    char* end = nullptr;
    const long parsed = std::strtol(value.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || parsed < 1)
    {
        return 1;
    }
    return static_cast<int>(parsed);
}

bool FindUserCard(const ConsoleEnvironment& environment,
                  const std::string& card_id, CraftCard& card,
                  std::string& content)
{
    const fs::path root = KnowledgeCardsRoot(environment);
    if (root.empty())
    {
        return false;
    }
    const fs::path path = root / (card_id + ".md");
    if (!fs::is_regular_file(path))
    {
        return false;
    }
    return ReadKnowledgeCardFile(path, card, content);
}

JsonValue KnowledgeVersionsJson(const ConsoleEnvironment& environment,
                                const std::string& card_id,
                                int current_revision)
{
    Object root;
    Array versions;
    const fs::path directory = KnowledgeVersionsRoot(environment) / card_id;
    std::error_code error;
    if (fs::is_directory(directory, error))
    {
        for (fs::directory_iterator it(directory, error), end;
             it != end && !error; it.increment(error))
        {
            if (!it->is_regular_file() || it->path().extension() != ".md")
            {
                continue;
            }
            const std::string stem = it->path().stem().string();
            if (stem.empty() || stem.front() != 'r')
            {
                continue;
            }
            const int revision = std::atoi(stem.c_str() + 1);
            if (revision <= 0)
            {
                continue;
            }
            Object entry;
            entry["revision"] = JsonValue(revision);
            entry["bytes"] = JsonValue(FileBytes(it->path()));
            entry["modified_ms"] = JsonValue(FileModifiedMs(it->path()));
            versions.emplace_back(JsonValue(std::move(entry)));
        }
    }
    std::sort(versions.begin(), versions.end(),
              [](const JsonValue& left, const JsonValue& right) {
                  return left.IntOr("revision", 0) > right.IntOr("revision", 0);
              });
    root["current_revision"] = JsonValue(current_revision);
    root["items"] = JsonValue(std::move(versions));
    return JsonValue(std::move(root));
}

Object KnowledgeCardItem(const CraftCard& card, bool user, const fs::path& root)
{
    Object item;
    item["card_id"] = JsonValue(card.id);
    item["title"] = JsonValue(CraftTitle(card));
    item["type"] = JsonValue(CraftType(card.fields));
    item["scope"] = CraftScope(card);
    item["tags"] = JsonValue([&card]() {
        Array tags;
        for (const std::string& tag : FieldList(card.fields, "tags"))
        {
            tags.emplace_back(JsonValue(tag));
        }
        return JsonValue(std::move(tags));
    }());
    item["when"] = JsonValue(FieldString(card.fields, "when"));
    item["status"] = JsonValue(FieldString(card.fields, "status"));
    item["updated"] = JsonValue(FieldString(card.fields, "updated"));
    item["summary"] = JsonValue(CraftSummaryOf(card));
    item["sections"] = CraftSectionsJson(card);
    item["path"] = JsonValue(DisplayPath(card.path, root));
    item["bytes"] = JsonValue(FileBytes(card.path));
    item["modified_ms"] = JsonValue(FileModifiedMs(card.path));
    item["metadata_status"] = JsonValue("ok");
    item["origin"] = JsonValue(user ? "user" : "builtin");
    item["editable"] = JsonValue(user);
    item["revision"] = JsonValue(CraftRevision(card));
    return item;
}

common::Result<std::string> ConsoleAssets::KnowledgeVisual(
    const ConsoleEnvironment& environment)
{
    const std::string source_root = SourceRoot();
    const fs::path user_root = KnowledgeCardsRoot(environment);
    Object root;
    root["available"] = JsonValue(!source_root.empty() || !user_root.empty());
    root["reason"] = JsonValue(
        (!source_root.empty() || !user_root.empty()) ? "ok"
                                                     : "source_root_not_found");
    root["root"] = JsonValue("knowledge/visual/cards");
    root["builtin_root"] = JsonValue("knowledge/visual/cards");
    root["user_root"] = JsonValue(
        user_root.empty() ? "" : user_root.string());
    root["writable"] = JsonValue(!user_root.empty());
    Array items;
    Array invalid_items;
    if (!source_root.empty())
    {
        const fs::path root_path(source_root);
        std::vector<CraftCard> cards;
        std::vector<InvalidCraftCard> invalid;
        ScanCraftCards(root_path, cards, invalid);
        for (const CraftCard& card : cards)
        {
            items.emplace_back(JsonValue(KnowledgeCardItem(card, false, root_path)));
        }
        for (const InvalidCraftCard& entry : invalid)
        {
            Object item;
            item["path"] = JsonValue(DisplayPath(entry.path, root_path));
            item["reason"] = JsonValue(entry.reason);
            item["metadata_status"] = JsonValue("invalid_metadata");
            item["bytes"] = JsonValue(FileBytes(entry.path));
            item["modified_ms"] = JsonValue(FileModifiedMs(entry.path));
            invalid_items.emplace_back(std::move(item));
        }
    }
    if (!user_root.empty())
    {
        std::vector<CraftCard> cards;
        std::vector<InvalidCraftCard> invalid;
        ScanCraftCardsAt(user_root, cards, invalid);
        for (const CraftCard& card : cards)
        {
            items.emplace_back(JsonValue(KnowledgeCardItem(card, true, user_root)));
        }
        for (const InvalidCraftCard& entry : invalid)
        {
            Object item;
            item["path"] = JsonValue(DisplayPath(entry.path, user_root));
            item["reason"] = JsonValue(entry.reason);
            item["metadata_status"] = JsonValue("invalid_metadata");
            item["origin"] = JsonValue("user");
            item["bytes"] = JsonValue(FileBytes(entry.path));
            item["modified_ms"] = JsonValue(FileModifiedMs(entry.path));
            invalid_items.emplace_back(std::move(item));
        }
    }
    Array archived_items;
    const fs::path archive_root = KnowledgeArchiveRoot(environment);
    if (!archive_root.empty())
    {
        std::vector<CraftCard> cards;
        std::vector<InvalidCraftCard> invalid;
        ScanCraftCardsAt(archive_root, cards, invalid);
        for (const CraftCard& card : cards)
        {
            Object item = KnowledgeCardItem(card, true, archive_root);
            item["archived"] = JsonValue(true);
            item["editable"] = JsonValue(false);
            archived_items.emplace_back(JsonValue(std::move(item)));
        }
    }
    root["archived_items"] = JsonValue(std::move(archived_items));
    root["items"] = JsonValue(std::move(items));
    root["invalid_items"] = JsonValue(std::move(invalid_items));
    root["count"] = JsonValue(
        static_cast<std::int64_t>(root["items"].Items().size()));
    root["invalid_count"] = JsonValue(static_cast<std::int64_t>(
        root["invalid_items"].Items().size()));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::KnowledgeCard(
    const ConsoleEnvironment& environment, const std::string& card_id)
{
    if (!ValidKnowledgeCardId(card_id))
    {
        return common::Result<std::string>::Err(
            common::MakeError(common::ErrorCode::InvalidArgument,
                              "invalid card id"));
    }
    CraftCard card;
    std::string content;
    bool user = false;
    fs::path root_path;
    if (FindUserCard(environment, card_id, card, content))
    {
        user = true;
        root_path = KnowledgeCardsRoot(environment);
    }
    else
    {
        const std::string source_root = SourceRoot();
        if (source_root.empty())
        {
            return common::Result<std::string>::Ok(
                Unavailable("source_root_not_found"));
        }
        root_path = fs::path(source_root);
        std::vector<CraftCard> cards;
        std::vector<InvalidCraftCard> invalid;
        ScanCraftCards(root_path, cards, invalid);
        const CraftCard* match = nullptr;
        for (const CraftCard& candidate : cards)
        {
            if (candidate.id == card_id)
            {
                match = &candidate;
                break;
            }
        }
        if (match == nullptr)
        {
            return common::Result<std::string>::Err(
                common::MakeError(common::ErrorCode::NotFound,
                                  "knowledge card not found"));
        }
        card = *match;
        if (!ReadFileBounded(card.path.string(), kMaxKnowledgeCardBytes,
                             content))
        {
            return common::Result<std::string>::Err(
                common::MakeError(common::ErrorCode::Unavailable,
                                  "knowledge card unreadable"));
        }
    }
    constexpr std::size_t kMaxContentBytes = 256u * 1024u;
    const bool truncated = content.size() > kMaxContentBytes;
    if (truncated)
    {
        content.resize(kMaxContentBytes);
    }
    Object root;
    root["available"] = JsonValue(true);
    root["card_id"] = JsonValue(card.id);
    root["title"] = JsonValue(CraftTitle(card));
    root["type"] = JsonValue(CraftType(card.fields));
    root["scope"] = CraftScope(card);
    root["version"] = JsonValue(FieldString(card.fields, "version"));
    root["updated"] = JsonValue(FieldString(card.fields, "updated"));
    root["status"] = JsonValue(FieldString(card.fields, "status"));
    root["summary"] = JsonValue(FieldString(card.fields, "summary"));
    root["when"] = JsonValue(FieldString(card.fields, "when"));
    root["reviewed_by"] =
        JsonValue(FieldString(card.fields, "reviewed_by"));
    root["sources"] = FieldSources(card.fields);
    root["license"] = FieldMap(card.fields, "license");
    root["related"] = JsonValue([&card]() {
        Array related;
        for (const std::string& item : FieldList(card.fields, "related"))
        {
            related.emplace_back(JsonValue(item));
        }
        return JsonValue(std::move(related));
    }());
    root["sections"] = CraftSectionsJson(card);
    root["path"] = JsonValue(DisplayPath(card.path, root_path));
    root["bytes"] = JsonValue(FileBytes(card.path));
    root["modified_ms"] = JsonValue(FileModifiedMs(card.path));
    root["content"] = JsonValue(content);
    root["body"] = JsonValue(card.body);
    root["content_truncated"] = JsonValue(truncated);
    root["metadata_status"] = JsonValue("ok");
    root["origin"] = JsonValue(user ? "user" : "builtin");
    root["editable"] = JsonValue(user);
    root["revision"] = JsonValue(CraftRevision(card));
    root["content_sha"] = JsonValue(KnowledgeContentHash(content));
    root["versions"] = user
        ? KnowledgeVersionsJson(environment, card_id, CraftRevision(card))
        : JsonValue(KnowledgeVersionsJson(environment, card_id, 0));
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::KnowledgeCreate(
    const ConsoleEnvironment& environment, const std::string& card_id,
    const std::string& body)
{
    if (!ValidKnowledgeCardId(card_id))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "card id must match [a-z0-9][a-z0-9._-]{0,63}"));
    }
    const fs::path cards_root = KnowledgeCardsRoot(environment);
    if (cards_root.empty())
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable, "runtime directory is not set"));
    }
    const auto parsed = ParseKnowledgePayload(body);
    if (!parsed.ok())
    {
        return common::Result<std::string>::Err(parsed.GetError());
    }
    CraftCard existing;
    std::string existing_content;
    if (FindUserCard(environment, card_id, existing, existing_content))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Conflict, "card already exists"));
    }
    const std::string source_root = SourceRoot();
    if (!source_root.empty())
    {
        std::vector<CraftCard> built_in;
        std::vector<InvalidCraftCard> invalid;
        ScanCraftCards(fs::path(source_root), built_in, invalid);
        for (const CraftCard& card : built_in)
        {
            if (card.id == card_id)
            {
                return common::Result<std::string>::Err(common::MakeError(
                    common::ErrorCode::Conflict,
                    "built-in card ids are read-only"));
            }
        }
    }
    const std::string content =
        RenderKnowledgeCard(card_id, parsed.Value(), 1);
    std::string write_error;
    if (!WriteKnowledgeFile(cards_root / (card_id + ".md"), content,
                            write_error))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable, write_error));
    }
    return KnowledgeCard(environment, card_id);
}

common::Result<std::string> ConsoleAssets::KnowledgeUpdate(
    const ConsoleEnvironment& environment, const std::string& card_id,
    const std::string& body)
{
    if (!ValidKnowledgeCardId(card_id))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "invalid card id"));
    }
    const fs::path cards_root = KnowledgeCardsRoot(environment);
    CraftCard existing;
    std::string existing_content;
    if (cards_root.empty()
        || !FindUserCard(environment, card_id, existing, existing_content))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::NotFound,
            "user card not found (built-in cards are read-only)"));
    }
    const auto parsed = ParseKnowledgePayload(body);
    if (!parsed.ok())
    {
        return common::Result<std::string>::Err(parsed.GetError());
    }
    const int current = CraftRevision(existing);
    if (!parsed.Value().expected_version.empty()
        && parsed.Value().expected_version != std::to_string(current))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Conflict,
            "card changed since it was loaded (expected "
                + parsed.Value().expected_version + ", current "
                + std::to_string(current) + ")"));
    }
    // Keep the previous revision before replacing the live file.
    const fs::path snapshot =
        KnowledgeVersionsRoot(environment) / card_id
        / ("r" + std::to_string(current) + ".md");
    std::string write_error;
    if (!WriteKnowledgeFile(snapshot, existing_content, write_error))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable, write_error));
    }
    const std::string content =
        RenderKnowledgeCard(card_id, parsed.Value(), current + 1);
    if (!WriteKnowledgeFile(cards_root / (card_id + ".md"), content,
                            write_error))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable, write_error));
    }
    return KnowledgeCard(environment, card_id);
}

common::Result<std::string> ConsoleAssets::KnowledgeArchive(
    const ConsoleEnvironment& environment, const std::string& card_id)
{
    if (!ValidKnowledgeCardId(card_id))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "invalid card id"));
    }
    const fs::path cards_root = KnowledgeCardsRoot(environment);
    if (cards_root.empty())
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable, "runtime directory is not set"));
    }
    const fs::path source = cards_root / (card_id + ".md");
    std::error_code error;
    if (!fs::is_regular_file(source, error))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::NotFound, "user card not found"));
    }
    const fs::path archive = KnowledgeArchiveRoot(environment) / (card_id + ".md");
    fs::create_directories(archive.parent_path(), error);
    fs::rename(source, archive, error);
    if (error)
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable, error.message()));
    }
    Object root;
    root["card_id"] = JsonValue(card_id);
    root["archived"] = JsonValue(true);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::KnowledgeRestore(
    const ConsoleEnvironment& environment, const std::string& card_id)
{
    if (!ValidKnowledgeCardId(card_id))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "invalid card id"));
    }
    const fs::path cards_root = KnowledgeCardsRoot(environment);
    if (cards_root.empty())
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable, "runtime directory is not set"));
    }
    const fs::path archived = KnowledgeArchiveRoot(environment)
        / (card_id + ".md");
    std::error_code error;
    if (!fs::is_regular_file(archived, error))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::NotFound, "archived card not found"));
    }
    fs::create_directories(cards_root, error);
    fs::rename(archived, cards_root / (card_id + ".md"), error);
    if (error)
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable, error.message()));
    }
    return KnowledgeCard(environment, card_id);
}

common::Result<std::string> ConsoleAssets::KnowledgeRestoreVersion(
    const ConsoleEnvironment& environment, const std::string& card_id,
    int revision)
{
    if (!ValidKnowledgeCardId(card_id) || revision <= 0)
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "invalid card id or revision"));
    }
    CraftCard existing;
    std::string existing_content;
    if (!FindUserCard(environment, card_id, existing, existing_content))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::NotFound, "user card not found"));
    }
    const fs::path snapshot = KnowledgeVersionsRoot(environment) / card_id
        / ("r" + std::to_string(revision) + ".md");
    std::string restored;
    if (!ReadFileBounded(snapshot.string(), kMaxKnowledgeCardBytes, restored))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::NotFound, "revision not found"));
    }
    const int current = CraftRevision(existing);
    std::string write_error;
    if (!WriteKnowledgeFile(
            KnowledgeVersionsRoot(environment) / card_id
                / ("r" + std::to_string(current) + ".md"),
            existing_content, write_error))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable, write_error));
    }
    if (!WriteKnowledgeFile(
            KnowledgeCardsRoot(environment) / (card_id + ".md"), restored,
            write_error))
    {
        return common::Result<std::string>::Err(common::MakeError(
            common::ErrorCode::Unavailable, write_error));
    }
    return KnowledgeCard(environment, card_id);
}

struct PathStats
{
    bool exists = false;
    bool readable = false;
    bool truncated = false;
    std::int64_t bytes = -1;
    std::int64_t files = 0;
    std::int64_t modified_ms = -1;
};

// Bounded, read-only walk of one registered data root. Stops after
// kMaxStorageFiles so a large asset tree cannot stall the page; `truncated`
// reports when that happened.
PathStats StatStoragePath(const fs::path& path)
{
    PathStats stats;
    std::error_code error;
    if (!fs::exists(path, error))
    {
        return stats;
    }
    stats.exists = true;
    stats.modified_ms = FileModifiedMs(path);
    if (fs::is_regular_file(path, error))
    {
        stats.bytes = FileBytes(path);
        stats.files = 1;
        std::ifstream probe(path, std::ios::binary);
        stats.readable = probe.good();
        return stats;
    }
    if (!fs::is_directory(path, error))
    {
        return stats;
    }
    constexpr std::int64_t kMaxStorageFiles = 20000;
    std::int64_t total = 0;
    stats.files = 0;
    stats.bytes = 0;
    for (fs::recursive_directory_iterator it(path, error), end;
         it != end && !error; it.increment(error))
    {
        if (error)
        {
            break;
        }
        if (it->is_regular_file(error) && !error)
        {
            ++stats.files;
            total += static_cast<std::int64_t>(it->file_size(error));
            if (stats.files >= kMaxStorageFiles)
            {
                stats.truncated = true;
                break;
            }
        }
    }
    stats.bytes = error ? -1 : total;
    stats.readable = !error;
    return stats;
}

JsonValue StorageRootJson(const std::string& key, const std::string& kind,
                          const std::string& path, const PathStats& stats,
                          const std::string& source,
                          const std::string& validation)
{
    Object root;
    root["key"] = JsonValue(key);
    root["kind"] = JsonValue(kind);
    root["path"] = JsonValue(path);
    root["source"] = JsonValue(source);
    root["exists"] = JsonValue(stats.exists);
    root["readable"] = JsonValue(stats.readable);
    root["bytes"] = JsonValue(stats.bytes);
    root["files"] = JsonValue(stats.files);
    root["truncated"] = JsonValue(stats.truncated);
    root["modified_ms"] = JsonValue(stats.modified_ms);
    root["validation"] = JsonValue(validation);
    return JsonValue(std::move(root));
}

JsonValue DiskFreeJson(const std::string& path)
{
    Object disk;
    disk["path"] = JsonValue(path);
    struct statvfs info
    {
    };
    if (path.empty() || statvfs(path.c_str(), &info) != 0)
    {
        disk["available"] = JsonValue(false);
        disk["reason"] = JsonValue("statvfs_failed");
        return JsonValue(std::move(disk));
    }
    const std::uint64_t fragment = info.f_frsize != 0 ? info.f_frsize
                                                      : info.f_bsize;
    disk["available"] = JsonValue(true);
    disk["free_bytes"] = JsonValue(static_cast<std::int64_t>(
        static_cast<std::uint64_t>(info.f_bavail) * fragment));
    disk["capacity_bytes"] = JsonValue(static_cast<std::int64_t>(
        static_cast<std::uint64_t>(info.f_blocks) * fragment));
    return JsonValue(std::move(disk));
}

common::Result<std::string> ConsoleAssets::StorageOverview(
    const ConsoleEnvironment& environment)
{
    Object root;
    root["available"] = JsonValue(true);
    Object database;
    const auto size_of = [](const std::string& path, std::int64_t& out) {
        std::error_code error;
        const auto size = fs::file_size(path, error);
        if (error)
        {
            out = -1;
            return false;
        }
        out = static_cast<std::int64_t>(size);
        return true;
    };
    std::int64_t main_bytes = 0;
    std::int64_t wal_bytes = 0;
    std::int64_t shm_bytes = 0;
    database["path"] = JsonValue(environment.database_path);
    database["bytes"] = JsonValue(
        size_of(environment.database_path, main_bytes) ? main_bytes : -1);
    database["wal_bytes"] = JsonValue(
        size_of(environment.database_path + "-wal", wal_bytes) ? wal_bytes
                                                               : 0);
    database["shm_bytes"] = JsonValue(
        size_of(environment.database_path + "-shm", shm_bytes) ? shm_bytes
                                                               : 0);
    root["database"] = JsonValue(std::move(database));

    std::int64_t index_bytes = 0;
    Object index;
    const std::string index_path = VisualIndexPath(environment);
    index["path"] = JsonValue(index_path);
    index["bytes"] = JsonValue(
        size_of(index_path, index_bytes) ? index_bytes : -1);
    root["visual_index"] = JsonValue(std::move(index));

    Object display;
    display["root"] = JsonValue(DisplayRoot(environment));
    std::int64_t project_count = 0;
    std::int64_t display_bytes = 0;
    std::error_code error;
    const fs::path display_root = DisplayRoot(environment);
    if (fs::exists(display_root, error))
    {
        for (const auto& entry : fs::directory_iterator(display_root, error))
        {
            if (error)
            {
                break;
            }
            if (entry.is_directory())
            {
                ++project_count;
                for (const auto& file :
                     fs::recursive_directory_iterator(entry.path(), error))
                {
                    if (error)
                    {
                        break;
                    }
                    if (file.is_regular_file())
                    {
                        display_bytes += static_cast<std::int64_t>(
                            file.file_size(error));
                    }
                }
            }
        }
    }
    display["projects"] = JsonValue(project_count);
    display["bytes"] = JsonValue(display_bytes);
    root["display"] = JsonValue(std::move(display));

    // Registered roots only. Paths come from server configuration; the
    // browser never supplies a path. The two repository roots are checked
    // against the canonical repository root before they are exposed.
    Array roots;
    const std::string runtime = environment.runtime_dir;
    const std::string source_root = SourceRoot();
    const fs::path repo_root(source_root);
    const auto add_runtime = [&roots, &runtime](const std::string& key,
                                                const std::string& kind,
                                                const fs::path& path) {
        if (runtime.empty())
        {
            Object missing;
            missing["key"] = JsonValue(key);
            missing["kind"] = JsonValue(kind);
            missing["path"] = JsonValue(path.string());
            missing["source"] = JsonValue("runtime");
            missing["exists"] = JsonValue(false);
            missing["readable"] = JsonValue(false);
            missing["bytes"] = JsonValue(-1);
            missing["files"] = JsonValue(0);
            missing["truncated"] = JsonValue(false);
            missing["modified_ms"] = JsonValue(-1);
            missing["validation"] = JsonValue("runtime_dir_missing");
            roots.emplace_back(JsonValue(std::move(missing)));
            return;
        }
        roots.emplace_back(StorageRootJson(
            key, kind, path.string(), StatStoragePath(path), "runtime",
            "ok"));
    };
    const auto add_repo = [&roots, &repo_root, &source_root](
                              const std::string& key,
                              const std::string& kind, const fs::path& path) {
        if (source_root.empty())
        {
            Object missing;
            missing["key"] = JsonValue(key);
            missing["kind"] = JsonValue(kind);
            missing["path"] = JsonValue(path.string());
            missing["source"] = JsonValue("repo_readonly");
            missing["exists"] = JsonValue(false);
            missing["readable"] = JsonValue(false);
            missing["bytes"] = JsonValue(-1);
            missing["files"] = JsonValue(0);
            missing["truncated"] = JsonValue(false);
            missing["modified_ms"] = JsonValue(-1);
            missing["validation"] = JsonValue("source_root_not_found");
            roots.emplace_back(JsonValue(std::move(missing)));
            return;
        }
        std::string resolved;
        const bool inside = ContainedIn(path, repo_root, resolved);
        PathStats stats = StatStoragePath(path);
        if (!inside)
        {
            stats.readable = false;
            stats.bytes = -1;
        }
        roots.emplace_back(StorageRootJson(
            key, kind, path.string(), stats, "repo_readonly",
            inside ? "inside_repo_root" : "outside_repo_root"));
    };
    if (!runtime.empty())
    {
        add_runtime("runtime", "directory", fs::path(runtime));
        add_runtime("test_reports", "directory",
                    fs::path(runtime) / "test-reports");
        add_runtime("health", "directory", fs::path(runtime) / "health");
        add_runtime("turn_metrics", "file",
                    fs::path(runtime) / "context" / "turn-metrics.jsonl");
        add_runtime("display_lifecycle", "file",
                    fs::path(runtime) / "display-status.jsonl");
        add_runtime("logs", "directory", fs::path(runtime) / "logs");
    }
    add_runtime("display", "directory", fs::path(DisplayRoot(environment)));
    add_runtime("database", "file", fs::path(environment.database_path));
    add_runtime("visual_index", "file", fs::path(index_path));
    if (!source_root.empty())
    {
        add_repo("assistant_assets", "directory",
                 fs::path(source_root) / "assistant" / "assets");
        add_repo("knowledge_visual", "directory",
                 fs::path(source_root) / "knowledge" / "visual");
    }
    else
    {
        // Report the repository roots as unavailable without inventing paths.
        Object missing;
        missing["key"] = JsonValue("assistant_assets");
        missing["kind"] = JsonValue("directory");
        missing["path"] = JsonValue();
        missing["source"] = JsonValue("repo_readonly");
        missing["exists"] = JsonValue(false);
        missing["readable"] = JsonValue(false);
        missing["bytes"] = JsonValue(-1);
        missing["files"] = JsonValue(0);
        missing["truncated"] = JsonValue(false);
        missing["modified_ms"] = JsonValue(-1);
        missing["validation"] = JsonValue("source_root_not_found");
        roots.emplace_back(JsonValue(missing));
        missing["key"] = JsonValue("knowledge_visual");
        roots.emplace_back(JsonValue(std::move(missing)));
    }
    root["roots"] = JsonValue(std::move(roots));
    root["disk"] = DiskFreeJson(
        runtime.empty() ? fs::path(".").string() : runtime);

    Object backups;
    backups["status"] = JsonValue("not_configured");
    backups["note"] = JsonValue(
        "no product backup service exists; the console does not offer one");
    root["backups"] = JsonValue(std::move(backups));
    root["backup_status"] = JsonValue("not_configured");
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

common::Result<std::string> ConsoleAssets::StorageHealth(
    const ConsoleEnvironment& environment, bool check_integrity)
{
    Object root;
    if (environment.database_path.empty())
    {
        root["available"] = JsonValue(false);
        root["reason"] = JsonValue("database_path_missing");
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    sqlite3* database = nullptr;
    if (sqlite3_open_v2(environment.database_path.c_str(), &database,
                        SQLITE_OPEN_READONLY, nullptr)
        != SQLITE_OK)
    {
        if (database != nullptr)
        {
            sqlite3_close(database);
        }
        root["available"] = JsonValue(false);
        root["reason"] = JsonValue("database_unreadable");
        return common::Result<std::string>::Ok(
            JsonValue(std::move(root)).Dump());
    }
    sqlite3_busy_timeout(database, 2000);
    sqlite3_exec(database, "PRAGMA query_only = 1;", nullptr, nullptr,
                 nullptr);
    root["available"] = JsonValue(true);
    Statement version(database, "PRAGMA user_version;");
    root["schema_version"] =
        JsonValue(version.ok() && version.Step() ? Integer(version.get(), 0)
                                                 : -1);
    root["checked_at_ms"] =
        JsonValue(common::UnixMillis(common::Now()));

    Array database_files;
    const auto add_size = [&database_files](const std::string& label,
                                            const std::string& path) {
        Object file;
        file["label"] = JsonValue(label);
        file["path"] = JsonValue(path);
        file["bytes"] = JsonValue(FileBytes(path));
        database_files.emplace_back(JsonValue(std::move(file)));
    };
    root["database_path"] = JsonValue(environment.database_path);
    add_size("main", environment.database_path);
    add_size("wal", environment.database_path + "-wal");
    add_size("shm", environment.database_path + "-shm");
    root["database_files"] = JsonValue(std::move(database_files));

    // Integrity checks only run on explicit request. Ordinary page loads
    // report `not_run`; the console never caches a previous in-process result
    // and never claims health it has not measured.
    if (!check_integrity)
    {
        root["quick_check"] = JsonValue("not_run");
        root["quick_check_ok"] = JsonValue();
        root["foreign_key_check"] = JsonValue("not_run");
        root["foreign_key_violations"] = JsonValue();
    }
    else
    {
        Statement check(database, "PRAGMA quick_check;");
        Array findings;
        if (check.ok())
        {
            while (check.Step())
            {
                findings.emplace_back(JsonValue(Text(check.get(), 0)));
            }
        }
        root["quick_check"] = JsonValue(findings);
        root["quick_check_ok"] = JsonValue(
            check.ok() && findings.size() == 1
            && findings[0].IsString() && findings[0].AsString() == "ok");
        Statement fk(database, "PRAGMA foreign_key_check;");
        std::int64_t fk_violations = 0;
        if (fk.ok())
        {
            while (fk.Step())
            {
                ++fk_violations;
            }
        }
        root["foreign_key_check"] =
            JsonValue(fk_violations == 0 ? "ok" : "violations");
        root["foreign_key_violations"] = JsonValue(fk_violations);
    }

    // Visual index: a separate read-only connection. The derived index does
    // not record a rebuild timestamp in `meta`, so that stays unavailable.
    Object visual;
    const std::string index_path = VisualIndexPath(environment);
    std::int64_t index_bytes = 0;
    std::error_code size_error;
    const auto index_size = fs::file_size(index_path, size_error);
    const bool index_present = !size_error;
    if (index_present)
    {
        index_bytes = static_cast<std::int64_t>(index_size);
    }
    visual["path"] = JsonValue(index_path);
    visual["present"] = JsonValue(index_present);
    visual["bytes"] = JsonValue(index_present ? index_bytes : -1);
    visual["schema_version"] = JsonValue();
    visual["projects"] = JsonValue();
    visual["last_rebuild"] = JsonValue("unavailable");
    visual["last_rebuild_reason"] = JsonValue("meta_not_recorded");
    if (index_present)
    {
        sqlite3* index_db = nullptr;
        if (sqlite3_open_v2(index_path.c_str(), &index_db,
                            SQLITE_OPEN_READONLY, nullptr)
            == SQLITE_OK)
        {
            sqlite3_busy_timeout(index_db, 2000);
            sqlite3_exec(index_db, "PRAGMA query_only = 1;", nullptr, nullptr,
                         nullptr);
            Statement index_version(
                index_db, "SELECT value FROM meta WHERE key = 'schema';");
            if (index_version.ok() && index_version.Step())
            {
                visual["schema_version"] =
                    JsonValue(Integer(index_version.get(), 0));
            }
            else
            {
                Statement pragma(index_db, "PRAGMA user_version;");
                if (pragma.ok() && pragma.Step())
                {
                    visual["schema_version"] =
                        JsonValue(Integer(pragma.get(), 0));
                }
            }
            Statement projects(index_db, "SELECT COUNT(*) FROM projects;");
            if (projects.ok() && projects.Step())
            {
                visual["projects"] =
                    JsonValue(Integer(projects.get(), 0));
            }
            sqlite3_close(index_db);
        }
        else
        {
            if (index_db != nullptr)
            {
                sqlite3_close(index_db);
            }
            visual["error"] = JsonValue("index_unreadable");
        }
    }
    root["visual_index"] = JsonValue(std::move(visual));

    // Manifest/hash state comes from an existing verification report only;
    // the console never starts a full scan while rendering the page.
    Object manifests;
    manifests["status"] = JsonValue("not_run");
    manifests["note"] = JsonValue(
        "run an explicit scan from Static Assets to verify manifests");
    root["manifests"] = JsonValue(std::move(manifests));

    Object test_reports;
    const fs::path reports_root =
        fs::path(environment.runtime_dir) / "test-reports";
    PathStats report_stats = StatStoragePath(reports_root);
    test_reports["path"] = JsonValue(reports_root.string());
    test_reports["exists"] = JsonValue(report_stats.exists);
    test_reports["readable"] = JsonValue(report_stats.readable);
    test_reports["files"] = JsonValue(report_stats.files);
    test_reports["bytes"] = JsonValue(report_stats.bytes);
    root["test_reports"] = JsonValue(std::move(test_reports));

    root["disk"] = DiskFreeJson(environment.runtime_dir.empty()
                                    ? fs::path(".").string()
                                    : environment.runtime_dir);

    Object backups;
    backups["status"] = JsonValue("not_configured");
    backups["note"] = JsonValue(
        "no product backup service exists; the console does not offer one");
    root["backups"] = JsonValue(std::move(backups));
    root["backup_status"] = JsonValue("not_configured");
    sqlite3_close(database);
    return common::Result<std::string>::Ok(JsonValue(std::move(root)).Dump());
}

} // namespace klina::console
