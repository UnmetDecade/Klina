#include "doctest.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include "klina/common/Time.h"
#include "klina/common/Uuid.h"
#include "klina/domain/AgentTask.h"
#include "klina/domain/Memory.h"
#include "klina/memory/MemoryManager.h"
#include "klina/storage/SqliteStores.h"

using klina::common::ErrorCode;
using klina::common::Now;
using klina::common::Uuid;
using klina::domain::MemoryId;
using klina::domain::MemoryKind;
using klina::domain::MemoryRecord;
using klina::domain::MemorySource;
using klina::domain::MemoryValidation;
using klina::domain::Principal;
using klina::domain::PrincipalId;
using klina::memory::MemoryManager;
using klina::memory::MemoryRecallOptions;
using klina::memory::MemoryWrite;
using klina::storage::SqliteStores;

namespace
{

MemoryRecord MakeMemory(bool approved=true)
{
    MemoryRecord record;
    record.memory_id = MemoryId(Uuid::Generate());
    record.owner_id = PrincipalId(Uuid::Generate());
    record.kind = MemoryKind::Preference;
    record.key = "light.brightness";
    record.value = "40";
    record.user_approved = approved;
    record.created_at = Now();
    return record;
}

} // namespace

TEST_CASE("Memory writes require explicit user approval")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());

    const MemoryRecord unapproved = MakeMemory(false);
    const auto rejected = stores.Value()->Save(unapproved);
    CHECK_FALSE(rejected.ok());
    CHECK(rejected.GetError().code == ErrorCode::PermissionDenied);

    const MemoryRecord approved = MakeMemory(true);
    REQUIRE(stores.Value()->Save(approved).ok());

    const auto loaded = stores.Value()->Find(approved.memory_id);
    REQUIRE(loaded.has_value());
    CHECK(loaded->kind == MemoryKind::Preference);
    CHECK(loaded->key == approved.key);
    CHECK(loaded->value == approved.value);
    CHECK(loaded->user_approved);

    const auto listed = stores.Value()->ListByOwner(approved.owner_id, 10);
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].memory_id == approved.memory_id);
}

TEST_CASE("Memory expiry only removes records with a nonzero expires_at")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());

    MemoryRecord permanent = MakeMemory(true);
    permanent.expires_at = {};
    REQUIRE(stores.Value()->Save(permanent).ok());

    MemoryRecord expired = MakeMemory(true);
    expired.expires_at = Now() - std::chrono::seconds(5);
    REQUIRE(stores.Value()->Save(expired).ok());

    const auto purged = stores.Value()->PurgeExpired(Now());
    REQUIRE(purged.ok());
    CHECK(purged.Value() == 1);
    CHECK(stores.Value()->Find(expired.memory_id) == std::nullopt);
    CHECK(stores.Value()->Find(permanent.memory_id).has_value());
}

TEST_CASE("Memory records can be erased by id")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());

    const MemoryRecord record = MakeMemory(true);
    REQUIRE(stores.Value()->Save(record).ok());
    REQUIRE(stores.Value()->Erase(record.memory_id).ok());
    CHECK(stores.Value()->Find(record.memory_id) == std::nullopt);
}

namespace
{

Principal MakePrincipal()
{
    Principal principal;
    principal.id = PrincipalId(Uuid::Generate());
    principal.display_name = "test owner";
    return principal;
}

MemoryWrite MakeWrite(MemoryKind kind, std::string key, std::string value)
{
    MemoryWrite write;
    write.kind = kind;
    write.key = std::move(key);
    write.value = std::move(value);
    return write;
}

} // namespace

TEST_CASE("Personal memory needs consent and still filters credentials")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal principal = MakePrincipal();

    const MemoryWrite preference =
        MakeWrite(MemoryKind::Preference, "答复风格", "简洁");
    const auto no_consent = manager.Remember(principal, preference, false);
    CHECK_FALSE(no_consent.ok());
    CHECK(no_consent.GetError().code == ErrorCode::PermissionDenied);

    MemoryWrite secret =
        MakeWrite(MemoryKind::Fact, "api_key", "sk-should-never-be-stored");
    const auto rejected = manager.Remember(principal, secret, true);
    CHECK_FALSE(rejected.ok());
    CHECK(rejected.GetError().code == ErrorCode::PermissionDenied);

    const auto accepted = manager.Remember(principal, preference, true);
    REQUIRE(accepted.ok());
    const auto loaded = stores.Value()->Find(accepted.Value());
    REQUIRE(loaded.has_value());
    CHECK(loaded->validation_status == MemoryValidation::Verified);
    CHECK(loaded->source_type == MemorySource::UserExplicit);
    CHECK(loaded->user_approved);
}

TEST_CASE("Identical memories de-duplicate and conflicts keep history")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal principal = MakePrincipal();
    MemoryWrite write =
        MakeWrite(MemoryKind::Project, "rendering", "Metal 负责全息图");

    const auto first = manager.Remember(principal, write, true);
    REQUIRE(first.ok());
    const auto duplicate = manager.Remember(principal, write, true);
    REQUIRE(duplicate.ok());
    CHECK(duplicate.Value() == first.Value());
    CHECK(stores.Value()->ListByOwner(principal.id, 10).size() == 1);

    write.value = "Metal 负责全息图，预览使用 WebKit";
    const auto replacement = manager.Remember(principal, write, true);
    REQUIRE(replacement.ok());
    CHECK(replacement.Value() != first.Value());

    const auto rows = stores.Value()->ListByOwner(principal.id, 10);
    REQUIRE(rows.size() == 2);
    std::optional<MemoryRecord> newest;
    std::optional<MemoryRecord> oldest;
    for (const MemoryRecord& row : rows)
    {
        if (row.memory_id == replacement.Value())
        {
            newest = row;
        }
        if (row.memory_id == first.Value())
        {
            oldest = row;
        }
    }
    REQUIRE(newest.has_value());
    REQUIRE(oldest.has_value());
    CHECK(newest->version == 2);
    CHECK(newest->supersedes == first.Value());
    CHECK(oldest->value == "Metal 负责全息图");

    const auto recalled = manager.Recall(principal, "Metal", 10);
    REQUIRE(recalled.ok());
    REQUIRE(recalled.Value().size() == 1);
    CHECK(recalled.Value().front().memory_id == replacement.Value());
}

TEST_CASE("Model inference can never become verified")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal principal = MakePrincipal();

    // Personal kinds reject model inference outright; project knowledge may be
    // stored but never becomes verified.
    MemoryWrite inferred =
        MakeWrite(MemoryKind::Project, "用户偏好深色", "模型推测");
    inferred.source_type = MemorySource::ModelInference;
    inferred.validation_status = MemoryValidation::Verified;
    const auto stored = manager.Remember(principal, inferred, true);
    REQUIRE(stored.ok());
    const auto loaded = stores.Value()->Find(stored.Value());
    REQUIRE(loaded.has_value());
    CHECK(loaded->validation_status == MemoryValidation::Unverified);

    const auto verified = manager.SetValidation(
        principal, stored.Value(), MemoryValidation::Verified, false);
    CHECK_FALSE(verified.ok());
    CHECK(verified.GetError().code == ErrorCode::InvalidArgument);
}

TEST_CASE("A verified experience needs task evidence")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal principal = MakePrincipal();

    MemoryWrite experience =
        MakeWrite(MemoryKind::Experience, "发布全息图", "先跑编译再重启");
    experience.source_type = MemorySource::TaskResult;
    experience.source_id = Uuid::Generate().ToString();
    experience.validation_status = MemoryValidation::Verified;
    const auto no_evidence = manager.Remember(principal, experience, false);
    CHECK_FALSE(no_evidence.ok());
    CHECK(no_evidence.GetError().code == ErrorCode::InvalidArgument);

    experience.has_execution_evidence = true;
    const auto accepted = manager.Remember(principal, experience, false);
    REQUIRE(accepted.ok());
    const auto loaded = stores.Value()->Find(accepted.Value());
    REQUIRE(loaded.has_value());
    CHECK(loaded->validation_status == MemoryValidation::Verified);
    CHECK_FALSE(loaded->user_approved);
    CHECK(loaded->HasExecutionEvidence());
}

TEST_CASE("A completed tool task becomes an observed task memory")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal principal = MakePrincipal();

    klina::domain::AgentTask task;
    task.task_id = klina::domain::TaskId(Uuid::Generate());
    task.session_id = klina::domain::SessionId(Uuid::Generate());
    task.turn_id = klina::domain::TurnId(Uuid::Generate());
    task.correlation_id = klina::domain::CorrelationId(Uuid::Generate());
    task.request_text = "把客厅灯调到 40%";
    task.agent_id = "assistant";
    task.reply = "已调好";
    task.status = klina::domain::TaskStatus::Completed;

    const auto remembered = manager.RememberTaskOutcome(principal, task);
    REQUIRE(remembered.ok());
    const auto loaded = stores.Value()->Find(remembered.Value());
    REQUIRE(loaded.has_value());
    CHECK(loaded->kind == MemoryKind::Task);
    CHECK(loaded->validation_status == MemoryValidation::Observed);
    CHECK(loaded->source_id == task.task_id.Value().ToString());
    CHECK_FALSE(loaded->user_approved);
    CHECK(loaded->Expired(klina::common::Now()) == false);

    // It is evidence, not yet a verified reusable procedure.
    const auto promoted =
        manager.SetValidation(principal, remembered.Value(),
                              MemoryValidation::Verified, true);
    CHECK(promoted.ok());
}

TEST_CASE("Recall respects the byte budget and import stays idempotent")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal principal = MakePrincipal();

    for (int index = 0; index < 6; ++index)
    {
        MemoryWrite write = MakeWrite(
            MemoryKind::Project, "项目约束 " + std::to_string(index),
            std::string(400, 'x'));
        REQUIRE(manager.Remember(principal, write, true).ok());
    }
    MemoryRecallOptions options;
    options.limit = 6;
    options.max_bytes = 900;
    const auto recalled =
        manager.RecallWithStats(principal, "", options);
    REQUIRE(recalled.ok());
    CHECK(recalled.Value().records.size() >= 1);
    CHECK(recalled.Value().records.size() < 6);
    CHECK(recalled.Value().stats.bytes <= 900);

    const auto exported = manager.Export(principal, 100);
    REQUIRE(exported.ok());
    std::vector<MemoryWrite> imported;
    for (const MemoryRecord& record : exported.Value())
    {
        MemoryWrite write =
            MakeWrite(record.kind, record.key, record.value);
        imported.push_back(write);
    }
    const auto first_import =
        manager.Import(principal, imported, true);
    REQUIRE(first_import.ok());
    CHECK(first_import.Value() == imported.size());
    const auto before = stores.Value()->ListByOwner(principal.id, 100).size();
    const auto second_import =
        manager.Import(principal, imported, true);
    REQUIRE(second_import.ok());
    CHECK(stores.Value()->ListByOwner(principal.id, 100).size() == before);

    const auto erased = manager.Forget(principal, exported.Value().front().memory_id);
    CHECK(erased.ok());
}

TEST_CASE("Recall reaches early high-value memories past a thousand newer rows")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal principal = MakePrincipal();

    // Written first, so it is the oldest row. The old implementation only
    // scanned the newest 1000 rows and could never reach it.
    const auto target = manager.Remember(
        principal, MakeWrite(MemoryKind::Project, "needle-target 项目", "金色轨道"),
        true);
    REQUIRE(target.ok());

    for (int index = 0; index < 1200; ++index)
    {
        const auto noise = manager.Remember(
            principal,
            MakeWrite(MemoryKind::Project, "noise " + std::to_string(index),
                      "filler"),
            true);
        REQUIRE(noise.ok());
    }

    MemoryRecallOptions options;
    options.limit = 5;
    const auto recalled =
        manager.RecallWithStats(principal, "needle-target", options);
    REQUIRE(recalled.ok());
    REQUIRE(recalled.Value().records.size() == 1);
    CHECK(recalled.Value().records.front().memory_id == target.Value());
    // Candidates are read in pages wider than the old single scan.
    CHECK(recalled.Value().stats.pages >= 2);
    CHECK(recalled.Value().stats.scanned > 1000);
}

TEST_CASE("Chinese queries without spaces match character bigrams")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal principal = MakePrincipal();

    REQUIRE(manager
                .Remember(principal,
                          MakeWrite(MemoryKind::Project, "客厅灯光", "暖白"),
                          true)
                .ok());
    REQUIRE(manager
                .Remember(principal,
                          MakeWrite(MemoryKind::Project, "卧室温度", "22 度"),
                          true)
                .ok());

    const auto recalled = manager.Recall(principal, "客厅的灯", 10);
    REQUIRE(recalled.ok());
    REQUIRE(recalled.Value().size() == 1);
    CHECK(recalled.Value().front().key == "客厅灯光");
}

TEST_CASE("Mixed model numbers and tags are recallable")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal principal = MakePrincipal();

    REQUIRE(manager
                .Remember(principal,
                          MakeWrite(MemoryKind::Project, "门口摄像头", "V853"),
                          true)
                .ok());
    const auto by_model = manager.Recall(principal, "v853摄像头", 10);
    REQUIRE(by_model.ok());
    REQUIRE(by_model.Value().size() == 1);
    CHECK(by_model.Value().front().key == "门口摄像头");

    MemoryWrite tagged = MakeWrite(MemoryKind::Project, "视觉主题", "橙色");
    tagged.tags = {"日落"};
    REQUIRE(manager.Remember(principal, tagged, true).ok());
    const auto by_tag = manager.Recall(principal, "日落", 10);
    REQUIRE(by_tag.ok());
    REQUIRE(by_tag.Value().size() == 1);
    CHECK(by_tag.Value().front().key == "视觉主题");
}

TEST_CASE("Recall excludes expired and superseded rows and reports filters")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal principal = MakePrincipal();

    MemoryRecord expired = MakeMemory(true);
    expired.owner_id = principal.id;
    expired.key = "日落提醒";
    expired.value = "已过期";
    expired.expires_at = Now() - std::chrono::seconds(5);
    REQUIRE(stores.Value()->Save(expired).ok());

    const auto first = manager.Remember(
        principal, MakeWrite(MemoryKind::Project, "日落模式", "旧值"), true);
    REQUIRE(first.ok());
    const auto second = manager.Remember(
        principal, MakeWrite(MemoryKind::Project, "日落模式", "新值"), true);
    REQUIRE(second.ok());
    CHECK(first.Value() != second.Value());
    REQUIRE(manager
                .Remember(principal,
                          MakeWrite(MemoryKind::Project, "其他设置", "无关"),
                          true)
                .ok());

    MemoryRecallOptions options;
    options.limit = 10;
    options.trace = true;
    const auto recalled =
        manager.RecallWithStats(principal, "日落", options);
    REQUIRE(recalled.ok());
    REQUIRE(recalled.Value().records.size() == 1);
    CHECK(recalled.Value().records.front().memory_id == second.Value());
    CHECK(recalled.Value().stats.no_match >= 1);

    bool saw_no_match = false;
    for (const auto& trace : recalled.Value().trace)
    {
        if (trace.filter == "no_match")
        {
            saw_no_match = true;
        }
    }
    CHECK(saw_no_match);
}

TEST_CASE("Recall keeps owners and projects isolated")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal owner = MakePrincipal();
    const Principal other = MakePrincipal();

    const auto mine = manager.Remember(
        owner, MakeWrite(MemoryKind::Project, "共享主题", "太阳轨道"), true);
    REQUIRE(mine.ok());
    const auto theirs = manager.Remember(
        other, MakeWrite(MemoryKind::Project, "共享主题", "太阳轨道"), true);
    REQUIRE(theirs.ok());

    const auto recalled = manager.Recall(owner, "太阳轨道", 10);
    REQUIRE(recalled.ok());
    REQUIRE(recalled.Value().size() == 1);
    CHECK(recalled.Value().front().memory_id == mine.Value());

    MemoryWrite alpha = MakeWrite(MemoryKind::Project, "布局", "alpha");
    alpha.project_id = "alpha";
    REQUIRE(manager.Remember(owner, alpha, true).ok());
    MemoryWrite beta = MakeWrite(MemoryKind::Project, "布局", "beta");
    beta.project_id = "beta";
    REQUIRE(manager.Remember(owner, beta, true).ok());
    MemoryWrite global = MakeWrite(MemoryKind::Project, "布局", "全局");
    REQUIRE(manager.Remember(owner, global, true).ok());

    MemoryRecallOptions options;
    options.limit = 10;
    options.project_id = "alpha";
    const auto scoped =
        manager.RecallWithStats(owner, "布局", options);
    REQUIRE(scoped.ok());
    std::vector<std::string> values;
    for (const MemoryRecord& record : scoped.Value().records)
    {
        values.push_back(record.value);
    }
    CHECK(std::find(values.begin(), values.end(), "alpha") != values.end());
    CHECK(std::find(values.begin(), values.end(), "全局") != values.end());
    CHECK(std::find(values.begin(), values.end(), "beta") == values.end());
}

TEST_CASE("Recall marks budget-dropped candidates in the trace")
{
    auto stores = SqliteStores::Open(":memory:");
    REQUIRE(stores.ok());
    MemoryManager manager(*stores.Value());
    const Principal principal = MakePrincipal();

    for (int index = 0; index < 3; ++index)
    {
        REQUIRE(manager
                    .Remember(principal,
                              MakeWrite(MemoryKind::Project,
                                        "预算主题 " + std::to_string(index),
                                        std::string(200, 'x')),
                              true)
                    .ok());
    }

    MemoryRecallOptions options;
    options.limit = 10;
    options.max_bytes = 256;
    options.trace = true;
    const auto recalled =
        manager.RecallWithStats(principal, "预算主题", options);
    REQUIRE(recalled.ok());
    CHECK(recalled.Value().stats.matched == 3);
    CHECK(recalled.Value().records.size() < 3);

    bool saw_budget = false;
    for (const auto& trace : recalled.Value().trace)
    {
        if (trace.filter == "budget")
        {
            saw_budget = true;
        }
    }
    CHECK(saw_budget);
}
