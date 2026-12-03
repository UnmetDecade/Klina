#pragma once

#include <memory>

#include "klina/common/Result.h"
#include "klina/storage/SqliteDatabase.h"

namespace klina::storage
{

// Schema history:
//   v1  audit_logs, command_records, command_attempts, recovery_ledger
//   v2  agent_tasks, agent_events
//   v3  task turn id and scheduler explanation
//   v4  sessions, messages and explicit-consent memory
//   v5  partial unique index: one terminal event per agent task
//   v6  memory provenance, validation, versioning and scope indexes
//   v7  console history keyset indexes (created_at DESC, id DESC)
constexpr int kSchemaVersion = 7;

// Applies every migration the database is missing. Migrations run inside one
// transaction per version and are idempotent across restarts. A database
// newer than kSchemaVersion is rejected instead of downgraded.
common::Result<void> Migrate(SqliteDatabase& database);

} // namespace klina::storage
