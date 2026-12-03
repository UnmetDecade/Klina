#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "klina/common/Result.h"
#include "klina/console/ListQuery.h"

struct sqlite3;

namespace klina::console
{

// Static facts the console shows next to the database contents. They come from
// the same runtime paths the daemon uses, so the panel can report whether the
// daemon socket and token exist without joining the daemon process.
struct ConsoleEnvironment
{
    std::string database_path;
    std::string socket_path;
    // Optional: the daemon's device-only socket. Empty falls back to the main
    // socket (older daemons).
    std::string device_socket_path;
    std::string token_path;
    std::string runtime_dir;
    std::string bind_address;
    int port = 0;
};

// Read-only projection of the daemon's SQLite database. Every method returns a
// JSON document string. The class never writes to the database: OpenReadOnly
// uses SQLITE_OPEN_READONLY and sets PRAGMA query_only, and no statement here
// is anything but SELECT/PRAGMA.
//
// The connection is used by a single thread (the console HTTP accept loop), so
// no internal locking is needed. The daemon may write concurrently; SQLite's
// own locking plus a busy timeout covers that.
class ConsoleQueries
{
public:
    // Fails when the file does not exist or cannot be opened read-only.
    static common::Result<std::shared_ptr<ConsoleQueries>> OpenReadOnly(
        const std::string& path);

    // Borrows an already-open handle; the caller keeps ownership. Used by
    // embedders that already hold a connection.
    explicit ConsoleQueries(sqlite3* database);
    ~ConsoleQueries();

    ConsoleQueries(const ConsoleQueries&) = delete;
    ConsoleQueries& operator=(const ConsoleQueries&) = delete;

    // Aggregated dashboard: counts, status distributions, database facts and
    // daemon presence.
    common::Result<std::string> Overview(
        const ConsoleEnvironment& environment) const;

    // Runtime Health Center read model. Aggregates the process snapshots in
    // $runtime_dir/health/*.json with database-backed storage/memory/task
    // facts. A missing, stale, corrupt or dead-PID snapshot is reported as
    // unknown; it never reuses its last healthy value.
    common::Result<std::string> Health(
        const ConsoleEnvironment& environment) const;

    // Read-only list of the newest test reports in
    // $runtime_dir/test-reports/*.json. The console never runs tests; a report
    // is accepted only when it declares klina.test-report.v1. Missing or
    // malformed reports are listed as unavailable, never as passed.
    static common::Result<std::string> TestReports(
        const ConsoleEnvironment& environment, std::size_t limit);

    common::Result<std::string> Tasks(const ListOptions& options) const;
    common::Result<std::string> TaskEvents(const std::string& task_id,
                                           const ListOptions& options) const;

    // phase is "", "prepared" or "result"; search matches tool_id, summary and
    // detail. task_id/command_record_id/tool_call_id/attempt_id are direct
    // audit-log columns. turn_id/session_id are not stored in audit_logs.
    common::Result<std::string> Audit(const ListOptions& options) const;

    common::Result<std::string> Commands(const ListOptions& options) const;
    common::Result<std::string> CommandDetail(const std::string& id) const;

    common::Result<std::string> Sessions(const ListOptions& options) const;
    common::Result<std::string> Messages(const std::string& session_id,
                                         const ListOptions& options) const;
    common::Result<std::string> Memories(const ListOptions& options) const;

    // Cross-task tool calls derived from agent_events payloads. The list is
    // bounded by the event rows, not by a separate invocation table.
    common::Result<std::string> ToolCalls(const ListOptions& options) const;
    common::Result<std::string> TaskToolCalls(
        const std::string& task_id, const ListOptions& options) const;

    // Agents observed in durable task history. This is an aggregation, not a
    // registry: an agent disappears only when no task row references it.
    common::Result<std::string> AgentsObserved(
        const ListOptions& options) const;

private:
    sqlite3* m_Db = nullptr;
    bool m_Owned = false;
};

// Clamps a requested page size into [1, 500], defaulting to 50.
std::size_t ClampLimit(std::size_t requested);

} // namespace klina::console
