#include "klina/tools/ToolExecutor.h"

#include <exception>
#include <utility>

#include "klina/common/Time.h"
#include "klina/common/Uuid.h"

namespace klina::tools
{

namespace
{

domain::ToolStatus ToToolStatus(security::CommandState state)
{
    switch (state)
    {
    case security::CommandState::Prepared:
        return domain::ToolStatus::Prepared;
    case security::CommandState::Dispatched:
        return domain::ToolStatus::Dispatched;
    case security::CommandState::Confirmed:
        return domain::ToolStatus::Confirmed;
    case security::CommandState::Failed:
        return domain::ToolStatus::Failed;
    case security::CommandState::UnknownOutcome:
        return domain::ToolStatus::UnknownOutcome;
    case security::CommandState::RecoveryRequired:
        return domain::ToolStatus::RecoveryRequired;
    }
    return domain::ToolStatus::Failed;
}

security::PermitState ToPermitState(domain::ToolStatus status)
{
    switch (status)
    {
    case domain::ToolStatus::Confirmed:
        return security::PermitState::Completed;
    case domain::ToolStatus::Failed:
        return security::PermitState::Failed;
    case domain::ToolStatus::UnknownOutcome:
    case domain::ToolStatus::RecoveryRequired:
        return security::PermitState::UnknownOutcome;
    case domain::ToolStatus::Prepared:
    case domain::ToolStatus::Dispatched:
        return security::PermitState::UnknownOutcome;
    }
    return security::PermitState::UnknownOutcome;
}

domain::ToolCallReceipt ReceiptFrom(const security::CommandRecord& record)
{
    domain::ToolCallReceipt receipt;
    receipt.submission_id = record.submission_id;
    receipt.tool_call_id = record.tool_call_id;
    receipt.idempotency_key = record.idempotency_key;
    receipt.command_record_id = record.id;
    receipt.status = ToToolStatus(record.state);
    receipt.accepted = true;
    receipt.message = record.last_message;
    if (receipt.message.empty())
    {
        receipt.message = record.state == security::CommandState::Prepared
            ? "命令正在处理中。"
            : "命令状态已记录。";
    }
    return receipt;
}

domain::ToolCall ReconstructedCall(const security::CommandRecord& record)
{
    domain::ToolCall call;
    call.tool_call_id = record.tool_call_id;
    call.idempotency_key = record.idempotency_key;
    call.submission_id = record.submission_id;
    call.task_id = record.task_id;
    call.turn_id = record.turn_id;
    call.session_id = record.session_id;
    call.correlation_id = record.correlation_id;
    call.tool_id = record.tool_id;
    call.arguments = record.arguments;
    return call;
}

} // namespace

ToolExecutor::ToolExecutor(Dependencies dependencies, std::size_t max_attempts)
    : m_Deps(dependencies)
    , m_MaxAttempts(max_attempts == 0 ? 1 : max_attempts)
{
}

common::Result<void> ToolExecutor::CheckAdmission(
    const domain::Principal& principal, const domain::TaskContext& context)
{
    if (context.task_id.IsNil())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "task context is required"));
    }
    if (m_Deps.stop.IsStopped())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::EmergencyStop, "emergency stop is active"));
    }
    if (!m_Deps.dispatch.IsAccepting())
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::EmergencyStop,
            "dispatch barrier is closed"));
    }
    if (m_Deps.revocation.IsRevoked(principal.id))
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::PermissionRevoked,
            "principal permission is revoked"));
    }
    if (m_Deps.revocation.Version(principal.id)
        != principal.permission_version)
    {
        return common::Result<void>::Err(common::MakeError(
            common::ErrorCode::PermissionRevoked,
            "stale principal permission version"));
    }
    if (m_Deps.write_gate != nullptr)
    {
        const common::Result<void> gate = m_Deps.write_gate->Check();
        if (!gate.ok())
        {
            return gate;
        }
    }
    return common::Result<void>::Ok();
}

security::AuditRecord ToolExecutor::MakeAuditRow(
    const security::CommandRecord& record,
    const security::CommandAttempt& attempt,
    security::AuditPhase phase,
    const std::string& summary,
    const std::string& detail) const
{
    security::AuditRecord row;
    row.phase = phase;
    row.command_record_id = record.id;
    row.attempt_id = attempt.id;
    row.tool_call_id = record.tool_call_id;
    row.idempotency_key = record.idempotency_key;
    row.submission_id = record.submission_id;
    row.principal_id = record.principal_id;
    row.task_id = record.task_id;
    row.correlation_id = record.correlation_id;
    row.tool_id = record.tool_id;
    row.summary = summary;
    row.detail = detail;
    row.created_at = common::Now();
    return row;
}

common::Result<void> ToolExecutor::WriteAudit(
    const security::CommandRecord& record,
    const security::CommandAttempt& attempt,
    security::AuditPhase phase,
    const std::string& summary,
    const std::string& detail)
{
    const common::Result<domain::AuditId> result = m_Deps.audit.Write(
        MakeAuditRow(record, attempt, phase, summary, detail));
    if (!result.ok())
    {
        return common::Result<void>::Err(result.GetError());
    }
    return common::Result<void>::Ok();
}

common::Result<void> ToolExecutor::FailBeforeDispatch(
    security::CommandRecord& record,
    security::CommandAttempt& attempt,
    const std::string& evidence_kind,
    const std::string& message)
{
    const common::Timestamp now = common::Now();
    attempt.state = security::AttemptState::Revoked;
    attempt.failure = domain::FailureClass::Canceled;
    attempt.entered_sending = false;
    attempt.bytes_written = false;
    attempt.provably_unsent = true;
    attempt.evidence_kind = evidence_kind;
    attempt.message = message;
    attempt.detail = evidence_kind;
    attempt.verified = false;
    attempt.updated_at = now;

    // CommandRecord carries a snapshot of its attempts, so the local attempt
    // value must be copied back before every journal update.
    for (security::CommandAttempt& row : record.attempts)
    {
        if (row.id == attempt.id)
        {
            row = attempt;
        }
    }

    record.state = security::CommandState::Failed;
    record.last_message = message;
    record.last_detail = evidence_kind;
    record.updated_at = now;

    static_cast<void>(WriteAudit(record, attempt, security::AuditPhase::Result,
                                 "command_blocked", evidence_kind));
    return m_Deps.journal.Update(record);
}

common::Result<domain::ToolCallReceipt> ToolExecutor::RunAttempt(
    security::CommandRecord& record,
    security::CommandAttempt& attempt,
    const domain::Principal& principal,
    const domain::TaskContext& context)
{
    const auto persist = [this, &record, &attempt]()
    {
        for (security::CommandAttempt& row : record.attempts)
        {
            if (row.id == attempt.id)
            {
                row = attempt;
            }
        }
        return m_Deps.journal.Update(record);
    };

    // Cancellation before the send barrier is provably unsent: no permit was
    // requested and no handler ran. Record a definitive Failed attempt so the
    // journal never leaves a Prepared row for work the user did not want.
    // Once the barrier opens the request is no longer cancellable; the
    // handler observes the token and reports UnknownOutcome if it wrote.
    if (context.cancellation != nullptr)
    {
        const bool cancelled =
            context.cancellation->IsCancellationRequested();
        const bool deadline =
            !cancelled && context.cancellation->IsDeadlineExceeded();
        if (cancelled || deadline)
        {
            const char* evidence =
                cancelled ? "cancelled_before_dispatch"
                          : "deadline_before_dispatch";
            const char* message =
                cancelled ? "命令已取消，未发送。" : "命令已超时，未发送。";
            const common::Result<void> failed = FailBeforeDispatch(
                record, attempt, evidence, message);
            if (!failed.ok())
            {
                return common::Result<domain::ToolCallReceipt>::Err(
                    failed.GetError());
            }
            return common::Result<domain::ToolCallReceipt>::Err(
                common::MakeError(
                    cancelled ? common::ErrorCode::Cancelled
                              : common::ErrorCode::Timeout,
                    cancelled ? "command cancelled before dispatch"
                              : "command deadline exceeded before dispatch"));
        }
    }

    const common::Result<security::DispatchPermit> permit =
        m_Deps.dispatch.Acquire(attempt.id, principal.id,
                                principal.permission_version);
    if (!permit.ok())
    {
        const common::Error error = permit.GetError();
        const common::Result<void> failed = FailBeforeDispatch(
            record, attempt, "dispatch_acquire_denied", "命令未发送。");
        if (!failed.ok())
        {
            return common::Result<domain::ToolCallReceipt>::Err(
                failed.GetError());
        }
        return common::Result<domain::ToolCallReceipt>::Err(error);
    }

    attempt.state = security::AttemptState::Authorized;
    attempt.updated_at = common::Now();
    record.updated_at = attempt.updated_at;
    if (!persist().ok())
    {
        static_cast<void>(m_Deps.dispatch.Complete(
            permit.Value().id, security::PermitState::Revoked));
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::Internal,
            "could not persist authorized attempt"));
    }

    const common::Result<security::SendToken> token =
        m_Deps.dispatch.TryBeginSend(permit.Value().id,
                                     permit.Value().generation);
    if (!token.ok())
    {
        const common::Error error = token.GetError();
        static_cast<void>(m_Deps.dispatch.Complete(
            permit.Value().id, security::PermitState::Revoked));
        const common::Result<void> failed = FailBeforeDispatch(
            record, attempt, "dispatch_barrier_closed", "命令未发送。");
        if (!failed.ok())
        {
            return common::Result<domain::ToolCallReceipt>::Err(
                failed.GetError());
        }
        return common::Result<domain::ToolCallReceipt>::Err(error);
    }

    // Linearization point passed. From here the handler may write.
    attempt.state = security::AttemptState::Sent;
    attempt.entered_sending = true;
    attempt.evidence_kind = "send_token_acquired";
    attempt.updated_at = common::Now();
    record.state = security::CommandState::Dispatched;
    record.updated_at = attempt.updated_at;
    if (!persist().ok())
    {
        static_cast<void>(m_Deps.dispatch.Complete(
            permit.Value().id, security::PermitState::UnknownOutcome));
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::Internal,
            "could not persist dispatched attempt"));
    }

    // Permit-level gate check: readiness may have been withdrawn while the
    // command was queued. No handler runs if the gate closed.
    if (m_Deps.write_gate != nullptr)
    {
        const common::Result<void> gate = m_Deps.write_gate->Check();
        if (!gate.ok())
        {
            const common::Error error = gate.GetError();
            static_cast<void>(m_Deps.dispatch.Complete(
                permit.Value().id, security::PermitState::Revoked));
            const common::Result<void> failed = FailBeforeDispatch(
                record, attempt, "write_gate_closed_recheck",
                "命令未发送。");
            if (!failed.ok())
            {
                return common::Result<domain::ToolCallReceipt>::Err(
                    failed.GetError());
            }
            return common::Result<domain::ToolCallReceipt>::Err(error);
        }
    }

    const std::shared_ptr<domain::IToolHandler> handler =
        m_Deps.registry.FindHandler(record.tool_id);
    const domain::ToolCall call = ReconstructedCall(record);

    domain::ToolExecution outcome;
    if (!handler)
    {
        outcome.result.status = domain::ToolStatus::UnknownOutcome;
        outcome.result.message = "工具执行器不可用。";
        outcome.failure = domain::FailureClass::TransportUnknown;
        outcome.bytes_written = true;
        outcome.provably_unsent = false;
        outcome.evidence_kind = "handler_missing_after_dispatch";
    }
    else
    {
        try
        {
            outcome = handler->Execute(call, principal, context);
        }
        catch (const std::exception& error)
        {
            outcome = domain::ToolExecution{};
            outcome.result.status = domain::ToolStatus::UnknownOutcome;
            outcome.result.message = "工具执行异常。";
            outcome.result.detail = error.what();
            outcome.failure = domain::FailureClass::TransportUnknown;
            // The handler may have written before throwing; never claim the
            // attempt was unsent without evidence.
            outcome.bytes_written = true;
            outcome.provably_unsent = false;
            outcome.evidence_kind = "handler_exception";
        }
        catch (...)
        {
            outcome = domain::ToolExecution{};
            outcome.result.status = domain::ToolStatus::UnknownOutcome;
            outcome.result.message = "工具执行异常。";
            outcome.failure = domain::FailureClass::TransportUnknown;
            outcome.bytes_written = true;
            outcome.provably_unsent = false;
            outcome.evidence_kind = "handler_unknown_exception";
        }
    }

    domain::ToolStatus status = outcome.result.status;
    if (status == domain::ToolStatus::Failed && outcome.bytes_written)
    {
        // A failure after bytes were written cannot be treated as a clean
        // failure or retried automatically.
        status = domain::ToolStatus::UnknownOutcome;
    }
    else if (status == domain::ToolStatus::Prepared
             || status == domain::ToolStatus::Dispatched)
    {
        status = domain::ToolStatus::UnknownOutcome;
    }

    domain::FailureClass failure = outcome.failure;
    if (status == domain::ToolStatus::Failed
        && failure == domain::FailureClass::None)
    {
        failure = domain::FailureClass::DeviceRejected;
    }
    if (status == domain::ToolStatus::UnknownOutcome
        || status == domain::ToolStatus::RecoveryRequired)
    {
        if (failure == domain::FailureClass::None)
        {
            failure = domain::FailureClass::TransportUnknown;
        }
    }

    const common::Timestamp now = common::Now();
    attempt.failure = failure;
    attempt.bytes_written = outcome.bytes_written;
    attempt.provably_unsent =
        outcome.provably_unsent && !outcome.bytes_written;
    attempt.evidence_kind = outcome.evidence_kind;
    attempt.message = outcome.result.message;
    attempt.detail = outcome.result.detail;
    attempt.verified = outcome.result.verified;
    attempt.updated_at = now;

    switch (status)
    {
    case domain::ToolStatus::Confirmed:
        attempt.state = security::AttemptState::Confirmed;
        record.state = security::CommandState::Confirmed;
        break;
    case domain::ToolStatus::Failed:
        attempt.state = security::AttemptState::Failed;
        record.state = security::CommandState::Failed;
        break;
    case domain::ToolStatus::RecoveryRequired:
        attempt.state = security::AttemptState::UnknownOutcome;
        record.state = security::CommandState::RecoveryRequired;
        break;
    case domain::ToolStatus::UnknownOutcome:
    case domain::ToolStatus::Prepared:
    case domain::ToolStatus::Dispatched:
        attempt.state = security::AttemptState::UnknownOutcome;
        record.state = security::CommandState::UnknownOutcome;
        break;
    }

    record.last_message = outcome.result.message;
    record.last_detail = outcome.result.detail;
    record.updated_at = now;

    // The handler already ran; a RESULT audit failure must not change the
    // command outcome or trigger a replay. Record it on the receipt and in
    // the journal detail so the gap is visible to the caller and after a
    // restart.
    const common::Result<void> result_audit = WriteAudit(
        record, attempt, security::AuditPhase::Result,
        std::string("command_") + domain::ToolStatusName(status),
        std::string("failure=") + domain::FailureClassName(failure)
            + " evidence=" + outcome.evidence_kind);

    const common::Result<void> dispatch_done = m_Deps.dispatch.Complete(
        permit.Value().id, ToPermitState(status));

    if (!result_audit.ok())
    {
        record.last_detail = record.last_detail.empty()
            ? "result_audit_failed"
            : record.last_detail + "; result_audit_failed";
    }
    const common::Result<void> updated = persist();

    domain::ToolCallReceipt receipt = ReceiptFrom(record);
    receipt.result_audit_persisted = result_audit.ok();
    if (!result_audit.ok())
    {
        receipt.result_audit_error = result_audit.GetError().message;
        receipt.message += "（结果审计未能持久化）";
    }
    receipt.dispatch_completed = dispatch_done.ok();
    if (!dispatch_done.ok())
    {
        receipt.dispatch_error = dispatch_done.GetError().message;
    }
    receipt.journal_persisted = updated.ok();
    if (!updated.ok())
    {
        receipt.journal_error = updated.GetError().message;
        return common::Result<domain::ToolCallReceipt>::Err(
            updated.GetError());
    }

    return common::Result<domain::ToolCallReceipt>::Ok(receipt);
}

common::Result<domain::ToolCallReceipt> ToolExecutor::Submit(
    const domain::ToolSubmitRequest& request)
{
    if (!request.principal.IsValid())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::PermissionDenied,
            "unauthenticated principal"));
    }
    if (request.context.task_id.IsNil())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "task context is required"));
    }
    if (request.call.tool_id.empty())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument, "tool id is required"));
    }
    if (request.call.submission_id.IsNil())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "submission id is required"));
    }

    const std::optional<domain::ToolDefinition> definition =
        m_Deps.catalog.Find(request.call.tool_id);
    if (!definition.has_value())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::UnknownTool,
            "unknown tool: " + request.call.tool_id));
    }
    const std::shared_ptr<domain::IToolHandler> handler =
        m_Deps.registry.FindHandler(request.call.tool_id);
    if (!handler)
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::Internal, "tool handler is not registered"));
    }

    domain::ToolCall call = request.call;
    call.task_id = request.context.task_id;
    call.turn_id = request.context.turn_id;
    call.session_id = request.context.session_id;
    call.correlation_id = request.context.correlation_id;
    if (call.tool_call_id.IsNil())
    {
        call.tool_call_id = domain::ToolCallId(common::Uuid::Generate());
    }
    if (call.idempotency_key.IsNil())
    {
        call.idempotency_key =
            domain::IdempotencyKey(common::Uuid::Generate());
    }

    const std::optional<std::string> invalid =
        handler->Validate(call);
    if (invalid.has_value())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::SchemaViolation, *invalid));
    }

    const std::string fingerprint = domain::ComputeRequestFingerprint(
        request.principal, call, definition->schema_version);

    // The global lock only guards the idempotency claim and the durable
    // preparation record. It is released before the synchronous handler runs
    // so a slow device/bridge tool cannot serialize unrelated commands.
    std::unique_lock<std::mutex> lock(m_Mutex);

    const std::optional<security::CommandRecord> by_key =
        m_Deps.journal.FindByKey(call.idempotency_key);
    if (by_key.has_value())
    {
        if (by_key->request_fingerprint != fingerprint)
        {
            return common::Result<domain::ToolCallReceipt>::Err(
                common::MakeError(common::ErrorCode::IdempotencyConflict,
                                  "idempotency key reused for a different request"));
        }
        return common::Result<domain::ToolCallReceipt>::Ok(
            ReceiptFrom(*by_key));
    }

    if (m_Deps.journal.FindBySubmission(call.submission_id).has_value())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::SubmissionConflict,
            "submission id already used by another command"));
    }

    const common::Result<void> admitted =
        CheckAdmission(request.principal, request.context);
    if (!admitted.ok())
    {
        return common::Result<domain::ToolCallReceipt>::Err(
            admitted.GetError());
    }

    const PolicyDecision decision = m_Deps.policy.Decide(
        request.principal, *definition, call);
    if (!decision.allowed)
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::PolicyDenied, decision.reason));
    }

    const common::Timestamp now = common::Now();
    security::CommandAttempt attempt;
    attempt.id = domain::AttemptId(common::Uuid::Generate());
    attempt.attempt_no = 1;
    attempt.state = security::AttemptState::Created;
    attempt.created_at = now;
    attempt.updated_at = now;

    security::CommandRecord record;
    record.id = domain::CommandRecordId(common::Uuid::Generate());
    record.idempotency_key = call.idempotency_key;
    record.submission_id = call.submission_id;
    record.request_fingerprint = fingerprint;
    record.principal_id = request.principal.id;
    record.tool_call_id = call.tool_call_id;
    record.task_id = call.task_id;
    record.turn_id = call.turn_id;
    record.session_id = call.session_id;
    record.correlation_id = call.correlation_id;
    record.tool_id = call.tool_id;
    record.schema_version = definition->schema_version;
    record.arguments = call.arguments;
    record.state = security::CommandState::Prepared;
    record.attempt_count = 1;
    record.attempts.push_back(attempt);
    record.created_at = now;
    record.updated_at = now;

    const std::string prepare_detail =
        std::string("risk=") + domain::RiskLevelName(definition->risk)
        + " profile=" + PolicyProfileName(m_Deps.policy.Profile());

    if (m_Deps.preparation != nullptr)
    {
        // Durable path: command, attempt, PREPARED audit and saga entry are
        // written in one storage transaction.
        const common::Result<void> prepared =
            m_Deps.preparation->CommitPreparation(
                record,
                MakeAuditRow(record, attempt,
                             security::AuditPhase::Prepared,
                             "command_prepared", prepare_detail),
                true);
        if (!prepared.ok())
        {
            return common::Result<domain::ToolCallReceipt>::Err(
                prepared.GetError());
        }
        lock.unlock();
        return RunAttempt(record, attempt, request.principal,
                          request.context);
    }

    const common::Result<security::CommandRecord> created =
        m_Deps.journal.Create(record);
    if (!created.ok())
    {
        return common::Result<domain::ToolCallReceipt>::Err(
            created.GetError());
    }

    const common::Result<void> audit = WriteAudit(
        record, attempt, security::AuditPhase::Prepared, "command_prepared",
        prepare_detail);
    if (!audit.ok())
    {
        attempt.state = security::AttemptState::Failed;
        attempt.failure = domain::FailureClass::None;
        attempt.provably_unsent = true;
        attempt.evidence_kind = "audit_prepare_failed";
        attempt.updated_at = common::Now();
        record.attempts[0] = attempt;
        record.state = security::CommandState::Failed;
        record.last_message = "命令未执行。";
        record.last_detail = "audit_prepare_failed";
        record.updated_at = attempt.updated_at;
        static_cast<void>(m_Deps.journal.Update(record));
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::Internal, "could not write prepared audit"));
    }

    lock.unlock();
    return RunAttempt(record, attempt, request.principal, request.context);
}

common::Result<domain::ToolCallReceipt> ToolExecutor::RetryCommand(
    const domain::RetryCommandRequest& request)
{
    if (request.retry_request_id.IsNil())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "retry request id is required"));
    }
    if (!request.principal.IsValid())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::PermissionDenied,
            "unauthenticated principal"));
    }
    if (request.command_record_id.IsNil())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::InvalidArgument,
            "command record id is required"));
    }

    std::unique_lock<std::mutex> lock(m_Mutex);

    const std::optional<security::CommandRecord> replay =
        m_Deps.journal.FindByRetryRequest(request.retry_request_id);
    if (replay.has_value())
    {
        if (replay->id != request.command_record_id)
        {
            return common::Result<domain::ToolCallReceipt>::Err(
                common::MakeError(common::ErrorCode::Conflict,
                                  "retry request id belongs to another command"));
        }
        return common::Result<domain::ToolCallReceipt>::Ok(
            ReceiptFrom(*replay));
    }

    std::optional<security::CommandRecord> found =
        m_Deps.journal.Find(request.command_record_id);
    if (!found.has_value())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::NotFound, "unknown command record"));
    }
    security::CommandRecord record = *found;

    if (record.principal_id != request.principal.id)
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::PermissionDenied,
            "retry principal does not own the command"));
    }
    if (request.claimed_policy_version != m_Deps.policy.Version())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::RetryPolicyStale,
            "retry policy version is stale"));
    }
    if (record.state != security::CommandState::Failed)
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::RetryStateConflict,
            "only a failed command can be retried"));
    }
    if (request.expected_attempt_no != record.attempt_count
        || record.attempts.empty()
        || record.attempts.back().attempt_no
            != request.expected_attempt_no)
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::RetryStateConflict,
            "retry attempt number does not match the journal"));
    }

    const security::CommandAttempt& last = record.attempts.back();
    if (last.state != security::AttemptState::Failed)
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::RetryStateConflict,
            "last attempt is not a clean failure"));
    }
    // The send barrier being crossed is normal for any attempt that reached a
    // handler. What matters is whether bytes could have been written.
    if (last.bytes_written)
    {
        const common::Timestamp now = common::Now();
        record.state = security::CommandState::UnknownOutcome;
        record.last_message = "无法确认上一条命令是否已执行。";
        record.last_detail = "retry_evidence_contradictory";
        record.updated_at = now;
        static_cast<void>(WriteAudit(
            record, last, security::AuditPhase::Result,
            "command_unknown_outcome", "retry_evidence_contradictory"));
        static_cast<void>(m_Deps.journal.Update(record));
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::RetryEvidenceContradictory,
            "attempt may have reached the device"));
    }
    if (!last.provably_unsent || last.evidence_kind.empty())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::RetryEvidenceMissing,
            "attempt is not proven unsent"));
    }

    const std::optional<domain::ToolDefinition> definition =
        m_Deps.catalog.Find(record.tool_id);
    if (!definition.has_value())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::UnknownTool,
            "tool definition is no longer available"));
    }
    if (!domain::IsRetryableFailure(*definition, last.failure))
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::RetryNotAllowed,
            "failure class is not retryable for this tool"));
    }
    if (record.attempt_count >= m_MaxAttempts)
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::RetryNotAllowed,
            "retry attempt limit reached"));
    }

    const common::Result<void> admitted =
        CheckAdmission(request.principal, request.context);
    if (!admitted.ok())
    {
        return common::Result<domain::ToolCallReceipt>::Err(
            admitted.GetError());
    }

    const domain::ToolCall call = ReconstructedCall(record);
    const PolicyDecision decision =
        m_Deps.policy.Decide(request.principal, *definition, call);
    if (!decision.allowed)
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::PolicyDenied, decision.reason));
    }
    const std::shared_ptr<domain::IToolHandler> handler =
        m_Deps.registry.FindHandler(record.tool_id);
    if (!handler)
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::Internal, "tool handler is not registered"));
    }
    const std::optional<std::string> invalid =
        handler->Validate(call);
    if (invalid.has_value())
    {
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::SchemaViolation, *invalid));
    }

    const common::Timestamp now = common::Now();
    security::CommandAttempt attempt;
    attempt.id = domain::AttemptId(common::Uuid::Generate());
    attempt.attempt_no = record.attempt_count + 1;
    attempt.state = security::AttemptState::Created;
    attempt.created_at = now;
    attempt.updated_at = now;

    record.attempts.push_back(attempt);
    record.attempt_count = attempt.attempt_no;
    record.retry_request_id = request.retry_request_id;
    record.state = security::CommandState::Prepared;
    record.last_message.clear();
    record.last_detail.clear();
    record.updated_at = now;

    const std::string retry_detail =
        std::string("reason=") + domain::RetryReasonName(request.requested_by)
        + " claimed="
        + domain::FailureClassName(request.claimed_failure_class)
        + " attempt=" + std::to_string(attempt.attempt_no);

    if (m_Deps.preparation != nullptr)
    {
        const common::Result<void> prepared =
            m_Deps.preparation->CommitPreparation(
                record,
                MakeAuditRow(record, attempt,
                             security::AuditPhase::Prepared, "retry_prepared",
                             retry_detail),
                false);
        if (!prepared.ok())
        {
            return common::Result<domain::ToolCallReceipt>::Err(
                prepared.GetError());
        }
        lock.unlock();
        return RunAttempt(record, attempt, request.principal,
                          request.context);
    }

    const common::Result<void> updated = m_Deps.journal.Update(record);
    if (!updated.ok())
    {
        return common::Result<domain::ToolCallReceipt>::Err(
            updated.GetError());
    }

    const common::Result<void> audit = WriteAudit(
        record, attempt, security::AuditPhase::Prepared, "retry_prepared",
        retry_detail);
    if (!audit.ok())
    {
        attempt.state = security::AttemptState::Failed;
        attempt.provably_unsent = true;
        attempt.evidence_kind = "audit_prepare_failed";
        attempt.updated_at = common::Now();
        record.attempts.back() = attempt;
        record.state = security::CommandState::Failed;
        record.last_message = "命令未执行。";
        record.last_detail = "audit_prepare_failed";
        record.updated_at = attempt.updated_at;
        static_cast<void>(m_Deps.journal.Update(record));
        return common::Result<domain::ToolCallReceipt>::Err(common::MakeError(
            common::ErrorCode::Internal, "could not write prepared audit"));
    }

    lock.unlock();
    return RunAttempt(record, attempt, request.principal, request.context);
}

} // namespace klina::tools
