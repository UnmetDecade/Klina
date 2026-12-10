// K-001/K-002/K-003/K-005: the executor is the only write path. These tests
// drive it through a real ProcessDispatchCoordinator and journal so the
// ordering, audit-failure and idempotency behaviour is exercised end to end.

#include "doctest.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "klina/common/Uuid.h"
#include "klina/domain/Cancellation.h"
#include "klina/domain/ToolInvoker.h"
#include "klina/security/Audit.h"
#include "klina/security/CommandJournal.h"
#include "klina/security/EmergencyStop.h"
#include "klina/security/PermissionRevocation.h"
#include "klina/tools/PolicyEngine.h"
#include "klina/tools/ProcessDispatchCoordinator.h"
#include "klina/tools/ToolExecutor.h"
#include "klina/tools/ToolRegistry.h"

namespace
{

using klina::common::MakeError;
using klina::common::Uuid;
using klina::domain::CancellationToken;
using klina::domain::CorrelationId;
using klina::domain::Principal;
using klina::domain::PrincipalId;
using klina::domain::SessionId;
using klina::domain::TaskContext;
using klina::domain::TaskId;
using klina::domain::ToolCall;
using klina::domain::ToolDefinition;
using klina::domain::ToolExecution;
using klina::domain::ToolStatus;
using klina::domain::ToolSubmitRequest;
using klina::domain::TurnId;
using klina::security::AuditPhase;
using klina::security::AuditRecord;
using klina::security::InMemoryCommandJournal;
using klina::security::InMemoryAuditRepository;

// Audit repository whose RESULT (or PREPARED) writes can be made to fail.
class FailingAudit final : public klina::security::IAuditRepository
{
public:
    klina::common::Result<klina::domain::AuditId> Write(
        AuditRecord record) override
    {
        if (record.phase == AuditPhase::Prepared && fail_prepared)
        {
            return klina::common::Result<klina::domain::AuditId>::Err(
                MakeError(klina::common::ErrorCode::Unavailable,
                          "prepared audit unavailable"));
        }
        if (record.phase == AuditPhase::Result && fail_result)
        {
            return klina::common::Result<klina::domain::AuditId>::Err(
                MakeError(klina::common::ErrorCode::Unavailable,
                          "result audit unavailable"));
        }
        return m_Inner.Write(std::move(record));
    }

    std::vector<AuditRecord> FindByCommand(
        klina::domain::CommandRecordId id) const override
    {
        return m_Inner.FindByCommand(id);
    }

    std::size_t Size() const { return m_Inner.Size(); }

    std::atomic<bool> fail_prepared{false};
    std::atomic<bool> fail_result{false};

private:
    InMemoryAuditRepository m_Inner;
};

// Handler that records calls. When `block` is set the first execution waits
// until Release() is called, which lets a test hold one command inside the
// handler while another command is submitted.
class RecordingHandler final : public klina::domain::IToolHandler
{
public:
    explicit RecordingHandler(std::string evidence = "test")
        : m_Evidence(std::move(evidence))
    {
    }

    std::optional<std::string> Validate(
        const ToolCall&) const override
    {
        return std::nullopt;
    }

    ToolExecution Execute(const ToolCall& call, const Principal&,
                          const TaskContext&) override
    {
        ++calls;
        if (block)
        {
            std::unique_lock<std::mutex> lock(m_Mutex);
            m_Entered = true;
            m_Condition.notify_all();
            m_Condition.wait(lock, [this] { return m_Released; });
        }
        ToolExecution execution;
        execution.result.tool_call_id = call.tool_call_id;
        execution.result.status = result_status;
        execution.result.message = "ok";
        execution.failure = failure;
        execution.bytes_written = bytes_written;
        execution.provably_unsent = false;
        execution.evidence_kind = m_Evidence;
        return execution;
    }

    bool WaitUntilEntered(std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(m_Mutex);
        return m_Condition.wait_for(
            lock, timeout, [this] { return m_Entered; });
    }

    void Release()
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Released = true;
        m_Condition.notify_all();
    }

    std::atomic<int> calls{0};
    std::atomic<bool> block{false};
    ToolStatus result_status = ToolStatus::Confirmed;
    klina::domain::FailureClass failure =
        klina::domain::FailureClass::None;
    bool bytes_written = true;

private:
    std::string m_Evidence;
    std::mutex m_Mutex;
    std::condition_variable m_Condition;
    bool m_Entered = false;
    bool m_Released = false;
};

struct Fixture
{
    Fixture()
        : dispatch(stop, revocation)
    {
        stop.Attach(&dispatch);
        AddTool("echo", handler);
        AddTool("slow", slow);
        AddTool("fast", fast);
        slow->block = true;
    }

    ~Fixture() { stop.Detach(&dispatch); }

    void AddTool(const std::string& id,
                 const std::shared_ptr<RecordingHandler>& tool)
    {
        ToolDefinition definition;
        definition.tool_id = id;
        definition.schema_version = "v1";
        definition.risk = klina::domain::RiskLevel::L1;
        klina::domain::RegisteredTool registered;
        registered.definition = definition;
        registered.handler = tool;
        REQUIRE(registry.Register(std::move(registered)).ok());
    }

    ToolSubmitRequest Request(const std::string& tool_id = "echo",
                              std::string argument = "x")
    {
        ToolSubmitRequest request;
        request.principal.id = PrincipalId(Uuid::Generate());
        request.principal.display_name = "tester";
        request.principal.permission_version = 1;
        request.context.session_id = SessionId(Uuid::Generate());
        request.context.task_id = TaskId(Uuid::Generate());
        request.context.turn_id = TurnId(Uuid::Generate());
        request.context.correlation_id = CorrelationId(Uuid::Generate());
        request.call.tool_id = tool_id;
        request.call.arguments["value"] = std::move(argument);
        return request;
    }

    klina::tools::ToolRegistry registry;
    klina::tools::PolicyEngine policy;
    InMemoryCommandJournal journal;
    FailingAudit audit;
    klina::security::EmergencyStopController stop;
    klina::security::PermissionRevocationRegistry revocation;
    klina::tools::ProcessDispatchCoordinator dispatch;
    std::shared_ptr<RecordingHandler> handler =
        std::make_shared<RecordingHandler>();
    std::shared_ptr<RecordingHandler> slow =
        std::make_shared<RecordingHandler>("slow");
    std::shared_ptr<RecordingHandler> fast =
        std::make_shared<RecordingHandler>("fast");

    klina::tools::ToolExecutor::Dependencies Dependencies()
    {
        klina::tools::ToolExecutor::Dependencies dependencies{
            registry, registry, policy, journal, audit, stop, revocation,
            dispatch};
        return dependencies;
    }
};

} // namespace

TEST_CASE("a confirmed command writes PREPARED and RESULT around one handler call")
{
    Fixture fixture;
    klina::tools::ToolExecutor executor(fixture.Dependencies());
    ToolSubmitRequest request = fixture.Request();
    request.call.idempotency_key =
        klina::domain::IdempotencyKey(Uuid::Generate());
    request.call.submission_id =
        klina::domain::SubmissionId(Uuid::Generate());

    const auto receipt = executor.Submit(request);
    REQUIRE(receipt.ok());
    CHECK(receipt.Value().status == ToolStatus::Confirmed);
    CHECK(receipt.Value().result_audit_persisted);
    CHECK(fixture.handler->calls.load() == 1);
    CHECK(fixture.audit.Size() == 2u);
    const auto rows = fixture.audit.FindByCommand(
        receipt.Value().command_record_id);
    REQUIRE(rows.size() == 2u);
    CHECK(rows[0].phase == AuditPhase::Prepared);
    CHECK(rows[1].phase == AuditPhase::Result);
}

TEST_CASE("a RESULT audit failure keeps the handler result and never replays it")
{
    Fixture fixture;
    klina::tools::ToolExecutor executor(fixture.Dependencies());
    fixture.audit.fail_result = true;
    ToolSubmitRequest request = fixture.Request();
    request.call.idempotency_key =
        klina::domain::IdempotencyKey(Uuid::Generate());
    request.call.submission_id =
        klina::domain::SubmissionId(Uuid::Generate());

    const auto receipt = executor.Submit(request);
    REQUIRE(receipt.ok());
    CHECK(receipt.Value().status == ToolStatus::Confirmed);
    CHECK_FALSE(receipt.Value().result_audit_persisted);
    CHECK_FALSE(receipt.Value().result_audit_error.empty());
    CHECK(fixture.handler->calls.load() == 1);
    // The tool outcome is not rewritten to failed, and the gap is visible.
    CHECK(fixture.journal.Find(receipt.Value().command_record_id)
              .has_value());
    CHECK(fixture.journal.Find(receipt.Value().command_record_id)
              ->state
          == klina::security::CommandState::Confirmed);

    // Re-submitting the same logical command is an idempotent replay: the
    // handler must not run a second time because the audit failed.
    const auto replay = executor.Submit(request);
    REQUIRE(replay.ok());
    CHECK(fixture.handler->calls.load() == 1);
}

TEST_CASE("a PREPARED audit failure never reaches the handler")
{
    Fixture fixture;
    klina::tools::ToolExecutor executor(fixture.Dependencies());
    fixture.audit.fail_prepared = true;
    ToolSubmitRequest request = fixture.Request();
    request.call.idempotency_key =
        klina::domain::IdempotencyKey(Uuid::Generate());
    request.call.submission_id =
        klina::domain::SubmissionId(Uuid::Generate());

    const auto receipt = executor.Submit(request);
    CHECK_FALSE(receipt.ok());
    CHECK(fixture.handler->calls.load() == 0);
    CHECK(fixture.audit.Size() == 0u);
}

TEST_CASE("cancellation before the send barrier prevents the handler")
{
    Fixture fixture;
    klina::tools::ToolExecutor executor(fixture.Dependencies());
    auto token = std::make_shared<CancellationToken>();
    token->Request();
    ToolSubmitRequest request = fixture.Request();
    request.context.cancellation = token;
    request.call.idempotency_key =
        klina::domain::IdempotencyKey(Uuid::Generate());
    request.call.submission_id =
        klina::domain::SubmissionId(Uuid::Generate());

    const auto receipt = executor.Submit(request);
    REQUIRE_FALSE(receipt.ok());
    CHECK(receipt.GetError().code == klina::common::ErrorCode::Cancelled);
    CHECK(fixture.handler->calls.load() == 0);
}

TEST_CASE("a failure after bytes were written is UnknownOutcome, not retryable failure")
{
    Fixture fixture;
    klina::tools::ToolExecutor executor(fixture.Dependencies());
    fixture.handler->result_status = ToolStatus::Failed;
    fixture.handler->failure =
        klina::domain::FailureClass::TransportUnknown;
    fixture.handler->bytes_written = true;
    ToolSubmitRequest request = fixture.Request();
    request.call.idempotency_key =
        klina::domain::IdempotencyKey(Uuid::Generate());
    request.call.submission_id =
        klina::domain::SubmissionId(Uuid::Generate());

    const auto receipt = executor.Submit(request);
    REQUIRE(receipt.ok());
    CHECK(receipt.Value().status == ToolStatus::UnknownOutcome);
    CHECK(fixture.handler->calls.load() == 1);
    const auto record = fixture.journal.Find(receipt.Value().command_record_id);
    REQUIRE(record.has_value());
    CHECK(record->state == klina::security::CommandState::UnknownOutcome);
}

TEST_CASE("concurrent submissions with one idempotency key execute once")
{
    Fixture fixture;
    klina::tools::ToolExecutor executor(fixture.Dependencies());
    fixture.handler->block = true;
    ToolSubmitRequest request = fixture.Request();
    request.call.idempotency_key =
        klina::domain::IdempotencyKey(Uuid::Generate());
    request.call.submission_id =
        klina::domain::SubmissionId(Uuid::Generate());

    std::atomic<bool> first_done{false};
    std::thread first([&] {
        const auto receipt = executor.Submit(request);
        CHECK(receipt.ok());
        first_done.store(true);
    });
    REQUIRE(fixture.handler->WaitUntilEntered(std::chrono::seconds(2)));

    // The second request shares the key, so it must observe the in-flight
    // record and return without invoking the handler again.
    const auto second = executor.Submit(request);
    CHECK(second.ok());
    CHECK(fixture.handler->calls.load() == 1);

    fixture.handler->Release();
    first.join();
    CHECK(first_done.load());
    CHECK(fixture.handler->calls.load() == 1);
}

TEST_CASE("a slow handler does not serialize an unrelated command")
{
    Fixture fixture;
    klina::tools::ToolExecutor executor(fixture.Dependencies());
    ToolSubmitRequest slow_request =
        fixture.Request("slow", "held");
    slow_request.call.idempotency_key =
        klina::domain::IdempotencyKey(Uuid::Generate());
    slow_request.call.submission_id =
        klina::domain::SubmissionId(Uuid::Generate());

    std::thread held([&] { CHECK(executor.Submit(slow_request).ok()); });
    REQUIRE(fixture.slow->WaitUntilEntered(std::chrono::seconds(2)));

    ToolSubmitRequest fast_request =
        fixture.Request("fast", "quick");
    fast_request.call.idempotency_key =
        klina::domain::IdempotencyKey(Uuid::Generate());
    fast_request.call.submission_id =
        klina::domain::SubmissionId(Uuid::Generate());

    const auto started = std::chrono::steady_clock::now();
    const auto fast_receipt = executor.Submit(fast_request);
    const auto elapsed = std::chrono::steady_clock::now() - started;
    CHECK(fast_receipt.ok());
    CHECK(fixture.fast->calls.load() == 1);
    // The slow handler is still blocked; the fast command must not wait for
    // the executor's former global lock.
    CHECK(elapsed < std::chrono::seconds(1));

    fixture.slow->Release();
    held.join();
    CHECK(fixture.slow->calls.load() == 1);
}

TEST_CASE("the same idempotency key with different arguments is a conflict")
{
    Fixture fixture;
    klina::tools::ToolExecutor executor(fixture.Dependencies());
    ToolSubmitRequest first = fixture.Request("echo", "a");
    first.call.idempotency_key =
        klina::domain::IdempotencyKey(Uuid::Generate());
    first.call.submission_id =
        klina::domain::SubmissionId(Uuid::Generate());
    REQUIRE(executor.Submit(first).ok());

    ToolSubmitRequest second = fixture.Request("echo", "b");
    second.call.idempotency_key = first.call.idempotency_key;
    second.call.submission_id =
        klina::domain::SubmissionId(Uuid::Generate());
    const auto conflict = executor.Submit(second);
    REQUIRE_FALSE(conflict.ok());
    CHECK(conflict.GetError().code
          == klina::common::ErrorCode::IdempotencyConflict);
    CHECK(fixture.handler->calls.load() == 1);
}
