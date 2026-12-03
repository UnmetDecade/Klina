#include "klina/storage/SqliteDatabase.h"

#include <sqlite3.h>

namespace klina::storage
{

namespace
{

common::Result<std::shared_ptr<SqliteDatabase>> OpenImpl(const std::string& path)
{
    sqlite3* raw = nullptr;
    const int flags =
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
    const int status = sqlite3_open_v2(path.c_str(), &raw, flags, nullptr);
    if (status != SQLITE_OK)
    {
        const std::string message =
            raw != nullptr ? sqlite3_errmsg(raw) : "could not open database";
        if (raw != nullptr)
        {
            sqlite3_close(raw);
        }
        return common::Result<std::shared_ptr<SqliteDatabase>>::Err(
            common::MakeError(common::ErrorCode::Unavailable,
                              "sqlite open failed: " + message));
    }
    sqlite3_busy_timeout(raw, 2000);
    const bool durable = path != ":memory:";
    auto database = std::shared_ptr<SqliteDatabase>(
        new SqliteDatabase(raw, durable));
    const common::Result<void> pragma = database->Exec(
        "PRAGMA foreign_keys = ON; PRAGMA journal_mode = WAL;");
    if (!pragma.ok())
    {
        return common::Result<std::shared_ptr<SqliteDatabase>>::Err(
            pragma.GetError());
    }
    return common::Result<std::shared_ptr<SqliteDatabase>>::Ok(
        std::move(database));
}

} // namespace

SqliteDatabase::SqliteDatabase(sqlite3* db, bool durable)
    : m_Db(db), m_Durable(durable)
{
}

SqliteDatabase::~SqliteDatabase()
{
    if (m_Db != nullptr)
    {
        sqlite3_close(m_Db);
        m_Db = nullptr;
    }
}

common::Result<std::shared_ptr<SqliteDatabase>> SqliteDatabase::Open(
    const std::string& path)
{
    return OpenImpl(path);
}

common::Result<void> SqliteDatabase::Exec(std::string_view sql)
{
    char* message = nullptr;
    const int status = sqlite3_exec(
        m_Db, std::string(sql).c_str(), nullptr, nullptr, &message);
    if (status != SQLITE_OK)
    {
        std::string text =
            message != nullptr ? message : sqlite3_errmsg(m_Db);
        if (message != nullptr)
        {
            sqlite3_free(message);
        }
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::Internal, "sqlite exec failed: " + text));
    }
    return common::Result<void>::Ok();
}

int SqliteDatabase::UserVersion() const
{
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(m_Db, "PRAGMA user_version;", -1, &statement,
                           nullptr)
        != SQLITE_OK)
    {
        return -1;
    }
    int version = -1;
    if (sqlite3_step(statement) == SQLITE_ROW)
    {
        version = sqlite3_column_int(statement, 0);
    }
    sqlite3_finalize(statement);
    return version;
}

common::Result<void> SqliteDatabase::SetUserVersion(int version)
{
    return Exec("PRAGMA user_version = " + std::to_string(version) + ";");
}

} // namespace klina::storage
