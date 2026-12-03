#include "doctest.h"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "klina/agents/AgentRuntime.h"
#include "klina/agents/Agents.h"
#include "klina/common/Uuid.h"
#include "klina/domain/Agent.h"
#include "klina/domain/AgentStore.h"
#include "klina/domain/AgentTask.h"
#include "klina/storage/SqliteStores.h"

using klina::agents::AgentRegistry;
using klina::agents::AgentRuntime;
using klina::agents::AgentScheduler;
using klina::common::Uuid;
using klina::domain::AgentPlan;
using klina::domain::AgentTask;
using klina::domain::CorrelationId;
using klina::domain::EventId;
using klina::domain::Principal;
using klina::domain::PrincipalId;
using klina::domain::SessionId;
using klina::domain::TaskEventKind;
using klina::domain::TaskEventDraft;
using klina::domain::TaskId;
using klina::domain::ToolCallReceipt;
using klina::domain::ToolSubmitRequest;
using klina::domain::TurnId;

namespace
{

class NullInvoker final : public klina::domain::IToolInvoker
{
public:
    klina::common::Result<ToolCallReceipt> Submit(
        const ToolSubmitRequest&) override
    {
        return klina::common::Result<ToolCallReceipt>::Err(
            klina::common::MakeError(
                klina::common::ErrorCode::Unavailable,
                "no tools in this test"));
    }

    klina::common::Result<ToolCallReceipt> RetryCommand(
        const klina::domain::RetryCommandRequest&) override
    {
        return klina::common::Result<ToolCallReceipt>::Err(
            klina::common::MakeError(
                klina::common::ErrorCode::Unavailable,
                "no tools in this test"));
    }
};

class EventReportingAgent final : public klina::domain::IAgent
{
public:
    klina::domain::AgentDescriptor Describe() const override
    {
        klina::domain::AgentDescriptor descriptor;
        descriptor.agent_id = "event-agent";
        descriptor.name = "Event agent";
        descriptor.description = "reports lifecycle evidence";
        descriptor.priority = 1;
        return descriptor;
    }

    klina::common::Result<AgentPlan> Plan(
        const AgentTask&, const std::vector<klina::domain::ToolDefinition>&)
        override
    {
        AgentPlan plan;
        plan.agent_id = "event-agent";
        plan.reply = "完成。";
        TaskEventDraft started;
        started.kind = TaskEventKind::ToolCallStarted;
        started.payload_json =
            R"({"tool":"light","tool_call_id":"c1","started_at":1})";
        TaskEventDraft finished;
        finished.kind = TaskEventKind::ToolCallFinished;
        finished.payload_json =
            R"({"tool":"light","tool_call_id":"c1","outcome":"succeeded"})";
        plan.events = {started, finished};
        return klina::common::Result<AgentPlan>::Ok(std::move(plan));
    }

    std::string Compose(const AgentTask&, const AgentPlan& plan,
                        const std::vector<klina::domain::ToolResult>&) override
    {
        return plan.reply;
    }
};

class BlockingFailAgent final : public klina::domain::IAgent
{
public:
    klina::domain::AgentDescriptor Describe() const override
    {
        klina::domain::AgentDescriptor descriptor;
        descriptor.agent_id = "blocking-agent";
        descriptor.name = "Blocking agent";
        descriptor.description = "blocks in Plan, then fails";
        descriptor.priority = 1;
        return descriptor;
    }

    klina::common::Result<AgentPlan> Plan(
        const AgentTask&, const std::vector<klina::domain::ToolDefinition>&)
        override
    {
        {
            std::unique_lock<std::mutex> lock(m_Mutex);
            m_Entered = true;
            m_EnteredCondition.notify_all();
            m_ReleaseCondition.wait(lock, [this] { return m_Released; });
        }
        return klina::common::Result<AgentPlan>::Err(
            klina::common::MakeError(klina::common::ErrorCode::Unavailable,
                                     "agent process stopped"));
    }

    std::string Compose(const AgentTask&, const AgentPlan&,
                        const std::vector<klina::domain::ToolResult>&) override
    {
        return "unreachable";
    }

    bool WaitUntilEntered(std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(m_Mutex);
        return m_EnteredCondition.wait_for(
            lock, timeout, [this] { return m_Entered; });
    }

    void Release()
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Released = true;
        m_ReleaseCondition.notify_all();
    }

private:
    std::mutex m_Mutex;
    std::condition_variable m_EnteredCondition;
    std::condition_variable m_ReleaseCondition;
    bool m_Entered = false;
    bool m_Released = false;
};

AgentTask MakeTask()
{
    AgentTask task;
    task.task_id = TaskId(Uuid::Generate());
    task.session_id = SessionId(Uuid::Generate());
    task.turn_id = TurnId(Uuid::Generate());
    task.correlation_id = CorrelationId(Uuid::Generate());
    task.request_text = "test lifecycle evidence";
    return task;
}

} // namespace

TEST_CASE("Task event kind parsing is the inverse of the stable names")
{
    for (const TaskEventKind kind :
         {TaskEventKind::Accepted, TaskEventKind::StatusChanged,
          TaskEventKind::ToolResult, TaskEventKind::Completed,
          TaskEventKind::Failed, TaskEventKind::Cancelled,
          TaskEventKind::ToolCallStarted, TaskEventKind::ToolCallProgress,
          TaskEventKind::ToolCallFinished, TaskEventKind::AgentProcessStarted,
          TaskEventKind::AgentProcessExited,
          TaskEventKind::AgentProcessCrashed})
    {
        TaskEventKind parsed = TaskEventKind::Cancelled;
        REQUIRE(klina::domain::TryParseTaskEventKind(
            klina::domain::TaskEventKindName(kind), parsed));
        CHECK(parsed == kind);
    }
    TaskEventKind ignored = TaskEventKind::Accepted;
    CHECK_FALSE(
        klina::domain::TryParseTaskEventKind("future_kind", ignored));
}

TEST_CASE("Runtime persists executor lifecycle drafts through AppendEvent")
{
    const auto opened = klina::storage::SqliteStores::Open(":memory:");
    REQUIRE(opened.ok());
    const std::shared_ptr<klina::storage::SqliteStores> store =
        opened.Value();

    AgentRegistry registry;
    registry.Register(std::make_shared<EventReportingAgent>());
    AgentScheduler scheduler(registry);
    NullInvoker invoker;
    AgentRuntime runtime(registry, scheduler, invoker, {}, store.get());

    AgentTask task = MakeTask();
    Principal principal;
    principal.id = PrincipalId(Uuid::Generate());
    principal.display_name = "test";
    const AgentTask finished = runtime.Submit(task, principal);
    CHECK(finished.status == klina::domain::TaskStatus::Completed);

    const std::vector<klina::domain::TaskEvent> events =
        store->ListEvents(task.task_id);
    bool saw_started = false;
    bool saw_finished = false;
    bool saw_completed = false;
    std::uint64_t last_sequence = 0;
    for (const klina::domain::TaskEvent& event : events)
    {
        CHECK(event.sequence == last_sequence + 1);
        last_sequence = event.sequence;
        CHECK(event.task_id == task.task_id);
        CHECK(event.turn_id == task.turn_id);
        saw_started = saw_started
            || event.kind == TaskEventKind::ToolCallStarted;
        saw_finished = saw_finished
            || event.kind == TaskEventKind::ToolCallFinished;
        saw_completed = saw_completed
            || event.kind == TaskEventKind::Completed;
    }
    CHECK(saw_started);
    CHECK(saw_finished);
    CHECK(saw_completed);
    // The lifecycle evidence arrived before the terminal event.
    REQUIRE(!events.empty());
    CHECK(events.back().kind == TaskEventKind::Completed);
}

TEST_CASE("Cancelling a queued task prevents execution")
{
    const auto opened = klina::storage::SqliteStores::Open(":memory:");
    REQUIRE(opened.ok());
    const std::shared_ptr<klina::storage::SqliteStores> store =
        opened.Value();

    const std::shared_ptr<BlockingFailAgent> agent =
        std::make_shared<BlockingFailAgent>();
    AgentRegistry registry;
    registry.Register(agent);
    AgentScheduler scheduler(registry);
    NullInvoker invoker;
    AgentRuntime runtime(registry, scheduler, invoker, {}, store.get());

    AgentTask task = MakeTask();
    Principal principal;
    principal.id = PrincipalId(Uuid::Generate());
    principal.display_name = "test";
    const klina::agents::AdmitResult admitted = runtime.Admit(task, principal);
    REQUIRE(admitted.admitted);

    REQUIRE(runtime.Cancel(task.task_id).ok());
    const AgentTask ran = runtime.Run(task.task_id, principal);
    CHECK(ran.status == klina::domain::TaskStatus::Cancelled);
    CHECK_FALSE(agent->WaitUntilEntered(std::chrono::milliseconds(0)));

    const std::vector<klina::domain::TaskEvent> events =
        store->ListEvents(task.task_id);
    REQUIRE(!events.empty());
    CHECK(events.back().kind == TaskEventKind::Cancelled);
}

TEST_CASE("Cancelling a running task maps a planner failure to Cancelled")
{
    const auto opened = klina::storage::SqliteStores::Open(":memory:");
    REQUIRE(opened.ok());
    const std::shared_ptr<klina::storage::SqliteStores> store =
        opened.Value();

    const std::shared_ptr<BlockingFailAgent> agent =
        std::make_shared<BlockingFailAgent>();
    AgentRegistry registry;
    registry.Register(agent);
    AgentScheduler scheduler(registry);
    NullInvoker invoker;
    AgentRuntime runtime(registry, scheduler, invoker, {}, store.get());

    AgentTask task = MakeTask();
    Principal principal;
    principal.id = PrincipalId(Uuid::Generate());
    principal.display_name = "test";
    const klina::agents::AdmitResult admitted = runtime.Admit(task, principal);
    REQUIRE(admitted.admitted);

    AgentTask outcome;
    std::thread worker([&] { outcome = runtime.Run(task.task_id, principal); });

    REQUIRE(agent->WaitUntilEntered(std::chrono::seconds(5)));
    // The task is Running, so Cancel only records the request; the runtime
    // still owns the single terminal write.
    REQUIRE(runtime.Cancel(task.task_id).ok());
    agent->Release();
    worker.join();

    CHECK(outcome.status == klina::domain::TaskStatus::Cancelled);
    const std::vector<klina::domain::TaskEvent> events =
        store->ListEvents(task.task_id);
    REQUIRE(!events.empty());
    CHECK(events.back().kind == TaskEventKind::Cancelled);
}

TEST_CASE("Concurrent appends keep one contiguous sequence")
{
    const auto opened = klina::storage::SqliteStores::Open(":memory:");
    REQUIRE(opened.ok());
    const std::shared_ptr<klina::storage::SqliteStores> store =
        opened.Value();

    AgentRegistry registry;
    registry.Register(std::make_shared<EventReportingAgent>());
    AgentScheduler scheduler(registry);
    NullInvoker invoker;
    AgentRuntime runtime(registry, scheduler, invoker, {}, store.get());

    AgentTask task = MakeTask();
    Principal principal;
    principal.id = PrincipalId(Uuid::Generate());
    principal.display_name = "test";
    REQUIRE(runtime.Admit(task, principal).admitted);

    constexpr int kThreads = 8;
    constexpr int kPerThread = 8;
    std::vector<std::thread> workers;
    for (int thread = 0; thread < kThreads; ++thread)
    {
        workers.emplace_back([&runtime, &task, thread] {
            for (int index = 0; index < kPerThread; ++index)
            {
                const std::string payload =
                    R"({"tool_call_id":"c)"
                    + std::to_string(thread) + "-" + std::to_string(index)
                    + R"(","message":"x"})";
                const auto appended = runtime.AppendEvent(
                    task.task_id, TaskEventKind::ToolCallProgress, payload);
                CHECK(appended.ok());
            }
        });
    }
    for (std::thread& worker : workers)
    {
        worker.join();
    }

    const std::vector<klina::domain::TaskEvent> events =
        store->ListEvents(task.task_id);
    REQUIRE(events.size()
            == static_cast<std::size_t>(1 + kThreads * kPerThread));
    for (std::size_t index = 0; index < events.size(); ++index)
    {
        CHECK(events[index].sequence == index + 1);
    }
}

TEST_CASE("Startup recovery marks unfinished tasks and appends an event")
{
    const auto opened = klina::storage::SqliteStores::Open(":memory:");
    REQUIRE(opened.ok());
    const std::shared_ptr<klina::storage::SqliteStores> store =
        opened.Value();

    AgentRegistry registry;
    registry.Register(std::make_shared<EventReportingAgent>());
    AgentScheduler scheduler(registry);
    NullInvoker invoker;

    AgentTask task = MakeTask();
    Principal principal;
    principal.id = PrincipalId(Uuid::Generate());
    principal.display_name = "test";
    {
        AgentRuntime first(registry, scheduler, invoker, {}, store.get());
        REQUIRE(first.Admit(task, principal).admitted);
    }

    AgentRuntime restarted(registry, scheduler, invoker, {}, store.get());
    const std::vector<AgentTask> recovered = restarted.RecoverUnfinished();
    REQUIRE(recovered.size() == 1);
    CHECK(recovered.front().task_id == task.task_id);
    CHECK(recovered.front().status
          == klina::domain::TaskStatus::RecoveryRequired);

    const std::vector<klina::domain::TaskEvent> events =
        store->ListEvents(task.task_id);
    REQUIRE(events.size() == 2);
    CHECK(events.front().kind == TaskEventKind::Accepted);
    CHECK(events.back().kind == TaskEventKind::Failed);
    CHECK(events.back().sequence == 2);

    // The persisted state is never replayed: Run returns it unchanged.
    const AgentTask ran = restarted.Run(task.task_id, principal);
    CHECK(ran.status == klina::domain::TaskStatus::RecoveryRequired);
    CHECK(store->ListEvents(task.task_id).size() == 2);
}
