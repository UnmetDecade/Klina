#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include "klina/common/Result.h"

struct sqlite3;

namespace klina::storage
{

// One SQLite connection. The connection is opened in serialized mode by the
// system library; every caller still holds Mutex() for a transaction so
// statements from different repositories cannot interleave.
class SqliteDatabase
{
public:
    // Use ":memory:" for ephemeral stores. A file path is created when missing; parent
    // directories must already exist.
    static common::Result<std::shared_ptr<SqliteDatabase>> Open(
        const std::string& path);

    ~SqliteDatabase();
    SqliteDatabase(const SqliteDatabase&) = delete;
    SqliteDatabase& operator=(const SqliteDatabase&) = delete;

    sqlite3* Handle() const { return m_Db; }

    common::Result<void> Exec(std::string_view sql);

    // PRAGMA user_version, used by the migration runner.
    int UserVersion() const;
    common::Result<void> SetUserVersion(int version);

    std::mutex& Mutex() const { return m_Mutex; }

    // True when this database was opened on a file (durable) rather than
    // ":memory:". Durable stores may satisfy the write gate.
    bool IsDurable() const { return m_Durable; }

    // Takes ownership of an already opened handle. Prefer Open().
    SqliteDatabase(sqlite3* db, bool durable);

private:
    sqlite3* m_Db = nullptr;
    bool m_Durable = false;
    mutable std::mutex m_Mutex;
};

} // namespace klina::storage
