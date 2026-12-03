#pragma once

#include "klina/common/Result.h"
#include "klina/security/Audit.h"
#include "klina/security/CommandJournal.h"

namespace klina::security
{

// Durable storage writes the command record, its attempts, the PREPARED audit
// row and the saga ledger entry in one transaction. Without this interface the
// executor falls back to the journal-then-audit sequence, which is only safe
// with in-memory stores.
class IAtomicCommandPreparer
{
public:
    virtual ~IAtomicCommandPreparer() = default;

    // `new_command` is true for the first attempt of a logical command and
    // false when appending a retry attempt. The same record snapshot is used
    // by both paths, so implementations must accept an update as well as an
    // insert. On failure nothing is persisted.
    virtual common::Result<void> CommitPreparation(
        const CommandRecord& record,
        const AuditRecord& prepared_audit,
        bool new_command) = 0;
};

} // namespace klina::security
