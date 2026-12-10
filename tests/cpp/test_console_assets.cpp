#include "doctest.h"

#include <sqlite3.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "klina/common/Json.h"
#include "klina/common/Uuid.h"
#include "klina/console/ConsoleAssets.h"
#include "klina/console/ConsoleQueries.h"
#include "klina/console/ListQuery.h"
#include "klina/storage/SqliteStores.h"

using klina::common::JsonValue;
using klina::common::Uuid;
using klina::console::ConsoleAssets;
using klina::console::ConsoleEnvironment;
using klina::console::ListOptions;

namespace
{

struct TempRoot
{
    std::filesystem::path root;

    TempRoot()
    {
        root = std::filesystem::temp_directory_path()
            / ("klina-console-assets-" + Uuid::Generate().ToString());
        std::filesystem::create_directories(root);
    }
    ~TempRoot()
    {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }

    void Write(const std::filesystem::path& relative, const std::string& text)
    {
        const std::filesystem::path path = root / relative;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream stream(path, std::ios::binary);
        stream << text;
    }

    void Exec(const std::filesystem::path& database,
              const std::string& sql) const
    {
        sqlite3* handle = nullptr;
        REQUIRE(sqlite3_open(database.string().c_str(), &handle) == SQLITE_OK);
        char* message = nullptr;
        const int rc = sqlite3_exec(handle, sql.c_str(), nullptr, nullptr,
                                    &message);
        const std::string detail = message == nullptr ? "" : message;
        sqlite3_free(message);
        sqlite3_close(handle);
        INFO(detail);
        REQUIRE(rc == SQLITE_OK);
    }
};

constexpr const char* kIndexMeta =
    "INSERT INTO meta (key, value) VALUES ('schema', '2'),"
    "('protocol', 'klina.visual-project.v1');";

constexpr const char* kIndexSchema =
    "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);"
    "CREATE TABLE projects ("
    "artifact_id TEXT PRIMARY KEY, version TEXT NOT NULL DEFAULT '',"
    "title TEXT NOT NULL DEFAULT '', summary TEXT NOT NULL DEFAULT '',"
    "description TEXT NOT NULL DEFAULT '', kind TEXT NOT NULL DEFAULT '',"
    "backend TEXT NOT NULL DEFAULT '', technology TEXT NOT NULL DEFAULT '',"
    "domain_tags TEXT NOT NULL DEFAULT '[]',"
    "keywords TEXT NOT NULL DEFAULT '[]',"
    "source_model TEXT NOT NULL DEFAULT 'unknown',"
    "source_executor TEXT NOT NULL DEFAULT 'unknown',"
    "task_id TEXT NOT NULL DEFAULT '',"
    "original_request_ref TEXT NOT NULL DEFAULT '',"
    "parent_artifact_id TEXT NOT NULL DEFAULT '',"
    "parent_version TEXT NOT NULL DEFAULT '',"
    "content_hash TEXT NOT NULL DEFAULT '', entry TEXT NOT NULL DEFAULT '',"
    "file_count INTEGER NOT NULL DEFAULT 0,"
    "total_bytes INTEGER NOT NULL DEFAULT 0,"
    "created_at REAL NOT NULL DEFAULT 0,"
    "last_used_at REAL NOT NULL DEFAULT 0,"
    "manifest_mtime REAL NOT NULL DEFAULT 0,"
    "visual_prompt_version TEXT NOT NULL DEFAULT '',"
    "visual_prompt_hash TEXT NOT NULL DEFAULT '',"
    "license_status TEXT NOT NULL DEFAULT 'unknown',"
    "license_summary TEXT NOT NULL DEFAULT '',"
    "metadata_schema TEXT NOT NULL DEFAULT 'legacy',"
    "search_text TEXT NOT NULL DEFAULT '',"
    "third_party_json TEXT NOT NULL DEFAULT '[]',"
    "third_party_count INTEGER NOT NULL DEFAULT 0);";

class ScopedSourceRoot
{
public:
    explicit ScopedSourceRoot(const std::string& path)
    {
        const char* previous = std::getenv("KLINA_SOURCE_ROOT");
        if (previous != nullptr)
        {
            m_Previous = previous;
        }
        setenv("KLINA_SOURCE_ROOT", path.c_str(), 1);
    }
    ~ScopedSourceRoot()
    {
        if (m_Previous.empty())
        {
            unsetenv("KLINA_SOURCE_ROOT");
        }
        else
        {
            setenv("KLINA_SOURCE_ROOT", m_Previous.c_str(), 1);
        }
    }

private:
    std::string m_Previous;
};

JsonValue Parse(const std::string& text)
{
    JsonValue value;
    REQUIRE(JsonValue::TryParse(text, value));
    return value;
}

} // namespace

TEST_CASE("Knowledge cards follow the craft_index discovery rules")
{
    TempRoot temp;
    temp.Write("knowledge/visual/cards/domain/valid-card.md",
               "---\n"
               "id: valid-card\n"
               "type: principle\n"
               "title: 测试卡\n"
               "scope: [2d, 3d]\n"
               "updated: 2026-01-02\n"
               "summary: 这是摘要\n"
               "---\n"
               "# 测试卡\n\n"
               "## 先判断\n正文\n\n"
               "## 视觉决策\n- 一条\n");
    temp.Write("knowledge/visual/cards/no-id.md",
               "---\ntitle: 缺少 ID\n---\n# no id\n");
    temp.Write("knowledge/visual/cards/domain/unknown-type.md",
               "---\nid: unknown-type\ntype: not-a-type\n---\n"
               "第一行摘要\n\n## 构图\n内容\n");
    ScopedSourceRoot source(temp.root.string());

    ConsoleEnvironment environment;
    const auto result = ConsoleAssets::KnowledgeVisual(environment);
    REQUIRE(result.ok());
    const JsonValue document = Parse(result.Value());
    CHECK(document.BoolOr("available", false));
    CHECK(document.IntOr("count", 0) == 2);
    CHECK(document.IntOr("invalid_count", 0) == 1);

    const JsonValue* items = document.Find("items");
    REQUIRE(items != nullptr);
    REQUIRE(items->Items().size() == 2);
    const JsonValue& valid = items->Items()[0];
    CHECK(valid.StringOr("card_id", "") == "unknown-type");
    CHECK(valid.StringOr("type", "") == "domain");
    CHECK(valid.StringOr("summary", "") == "第一行摘要");

    const JsonValue& second = items->Items()[1];
    CHECK(second.StringOr("card_id", "") == "valid-card");
    CHECK(second.StringOr("type", "") == "principle");
    REQUIRE(second.Find("scope") != nullptr);
    CHECK(second.Find("scope")->Items().size() == 2);
    REQUIRE(second.Find("sections") != nullptr);
    CHECK(second.Find("sections")->Items()[0].AsString() == "先判断");
    CHECK(second.Find("sections")->Items()[1].AsString() == "视觉决策");

    const JsonValue* invalid = document.Find("invalid_items");
    REQUIRE(invalid != nullptr);
    REQUIRE(invalid->Items().size() == 1);
    CHECK(invalid->Items()[0].StringOr("reason", "") == "missing_id");

    const auto card = ConsoleAssets::KnowledgeCard(environment, "valid-card");
    REQUIRE(card.ok());
    const JsonValue detail = Parse(card.Value());
    CHECK(detail.StringOr("card_id", "") == "valid-card");
    CHECK(detail.BoolOr("content_truncated", true) == false);
    CHECK(detail.StringOr("content", "").find("id: valid-card")
          != std::string::npos);
    CHECK(detail.IntOr("bytes", 0) > 0);
}

TEST_CASE("Storage health runs integrity checks only on explicit request")
{
    TempRoot temp;
    const std::string runtime = (temp.root / "runtime").string();
    std::filesystem::create_directories(runtime);
    const std::string database_path = (temp.root / "klina.db").string();
    auto opened = klina::storage::SqliteStores::Open(database_path);
    REQUIRE(opened.ok());
    opened.Value().reset();

    const std::string index_path =
        (temp.root / "runtime" / "visual_project_index.sqlite3").string();
    temp.Exec(index_path, kIndexSchema);
    temp.Exec(index_path, kIndexMeta);
    temp.Exec(index_path,
              "INSERT INTO projects (artifact_id, title) "
              "VALUES ('one', 'One');");

    ConsoleEnvironment environment;
    environment.database_path = database_path;
    environment.runtime_dir = runtime;

    const auto plain = ConsoleAssets::StorageHealth(environment, false);
    REQUIRE(plain.ok());
    const JsonValue plain_document = Parse(plain.Value());
    CHECK(plain_document.StringOr("quick_check", "") == "not_run");
    CHECK(plain_document.Find("quick_check_ok")->IsNull());
    CHECK(plain_document.StringOr("foreign_key_check", "") == "not_run");
    CHECK(plain_document.Find("foreign_key_violations")->IsNull());
    const JsonValue* index = plain_document.Find("visual_index");
    REQUIRE(index != nullptr);
    CHECK(index->BoolOr("present", false));
    CHECK(index->IntOr("schema_version", -1) == 2);
    CHECK(index->IntOr("projects", -1) == 1);

    const auto checked = ConsoleAssets::StorageHealth(environment, true);
    REQUIRE(checked.ok());
    const JsonValue checked_document = Parse(checked.Value());
    REQUIRE(checked_document.Find("quick_check") != nullptr);
    CHECK(checked_document.Find("quick_check")->Items()[0].AsString() == "ok");
    CHECK(checked_document.BoolOr("quick_check_ok", false));
    CHECK(checked_document.StringOr("foreign_key_check", "") == "ok");
    CHECK(checked_document.IntOr("foreign_key_violations", -1) == 0);
}

TEST_CASE("Visual project lists expose exact totals and library stats")
{
    TempRoot temp;
    const std::string index_path =
        (temp.root / "visual_project_index.sqlite3").string();
    temp.Exec(index_path, kIndexSchema);
    temp.Exec(index_path, kIndexMeta);
    temp.Exec(index_path,
              "INSERT INTO projects (artifact_id, title, kind, backend, "
              "created_at, file_count, total_bytes, parent_artifact_id) VALUES "
              "('one','One','web_bundle','threejs',1000,2,2048,''),"
              "('two','Two','web_bundle','threejs',2000,1,1024,''),"
              "('three','Three','svg_document','canvas',3000,1,512,'one');");

    ConsoleEnvironment environment;
    environment.runtime_dir = temp.root.string();

    ListOptions first;
    first.limit = 2;
    const auto page_one = ConsoleAssets::VisualProjects(environment, first);
    REQUIRE(page_one.ok());
    const JsonValue document = Parse(page_one.Value());
    CHECK(document.BoolOr("available", false));
    REQUIRE(document.Find("items") != nullptr);
    REQUIRE(document.Find("items")->Items().size() == 2);
    const JsonValue* page = document.Find("page");
    REQUIRE(page != nullptr);
    CHECK(page->IntOr("total", -1) == 3);
    CHECK(page->BoolOr("total_is_exact", false));
    const JsonValue* stats = document.Find("stats");
    REQUIRE(stats != nullptr);
    CHECK(stats->IntOr("projects", -1) == 3);
    CHECK(stats->IntOr("with_parent", -1) == 1);
    REQUIRE(stats->Find("by_backend") != nullptr);
    CHECK(stats->Find("by_backend")->IntOr("threejs", -1) == 2);

    ListOptions second;
    second.limit = 2;
    second.cursor = page->StringOr("next_cursor", "");
    REQUIRE_FALSE(second.cursor.empty());
    const auto page_two = ConsoleAssets::VisualProjects(environment, second);
    REQUIRE(page_two.ok());
    const JsonValue second_document = Parse(page_two.Value());
    REQUIRE(second_document.Find("items")->Items().size() == 1);
    CHECK(second_document.Find("items")->Items()[0].StringOr("artifact_id", "")
          == "one");

    ListOptions injection;
    injection.q = "' OR 1=1 --";
    const auto escaped = ConsoleAssets::VisualProjects(environment, injection);
    REQUIRE(escaped.ok());
    const JsonValue escaped_document = Parse(escaped.Value());
    CHECK(escaped_document.Find("items")->Items().empty());
    CHECK(escaped_document.Find("page")->IntOr("total", -1) == 0);
}

TEST_CASE("Visual project list degrades on missing or mismatched indexes")
{
    TempRoot temp;
    ConsoleEnvironment environment;
    environment.runtime_dir = temp.root.string();

    const auto missing = ConsoleAssets::VisualProjects(environment, ListOptions{});
    REQUIRE(missing.ok());
    const JsonValue missing_document = Parse(missing.Value());
    CHECK_FALSE(missing_document.BoolOr("available", true));
    CHECK(missing_document.StringOr("reason", "") == "index_missing");
    CHECK(missing_document.Find("items")->Items().empty());

    const std::string index_path =
        (temp.root / "visual_project_index.sqlite3").string();
    temp.Exec(index_path, kIndexSchema);
    temp.Exec(index_path, kIndexMeta);

    // Unknown schema versions are rejected, never opened with best effort.
    temp.Exec(index_path, "UPDATE meta SET value = '99' WHERE key = 'schema';");
    const auto future = ConsoleAssets::VisualProjects(environment, ListOptions{});
    REQUIRE(future.ok());
    const JsonValue future_document = Parse(future.Value());
    CHECK_FALSE(future_document.BoolOr("available", true));
    CHECK(future_document.StringOr("reason", "") == "index_schema_mismatch");
    CHECK(future_document.Find("items")->Items().empty());
}

TEST_CASE("Static asset package detail is bounded and traversal safe")
{
    TempRoot temp;
    temp.Write("assistant/assets/demo/manifest.json",
               "{\"pack\":\"demo\",\"title\":\"Demo\","
               "\"license\":\"CC0-1.0\",\"license_file\":\"LICENSE.txt\","
               "\"version\":\"1.0\","
               "\"textures\":[{\"name\":\"tile\",\"file\":\"a.png\","
               "\"sha256\":\"0123456789abcdef\"}]}");
    temp.Write("assistant/assets/demo/a.png", "PNG");
    temp.Write("assistant/assets/demo/LICENSE.txt", "CC0");
    temp.Write("assistant/assets/demo/sub/note.txt", "hello");
    temp.Write("outside.txt", "escape");
    ScopedSourceRoot source(temp.root.string());

    ConsoleEnvironment environment;
    const auto detail = ConsoleAssets::StaticAssetPackage(environment, "demo");
    REQUIRE(detail.ok());
    const JsonValue document = Parse(detail.Value());
    CHECK(document.StringOr("package_id", "") == "demo");
    CHECK(document.IntOr("file_count", 0) == 4);
    CHECK(document.IntOr("matched_hashes", 0) == 1);
    CHECK(document.BoolOr("has_license_file", false));
    REQUIRE(document.Find("files") != nullptr);
    CHECK(document.Find("files")->Items().size() == 4);

    const auto nested = ConsoleAssets::ReadStaticAsset(
        environment, "demo", "sub/note.txt", 1024);
    REQUIRE(nested.ok());
    CHECK(nested.Value().body == "hello");
    CHECK(nested.Value().content_type == "text/plain; charset=utf-8");

    const auto traversal = ConsoleAssets::ReadStaticAsset(
        environment, "demo", "../../outside.txt", 1024);
    CHECK_FALSE(traversal.ok());
    CHECK(traversal.GetError().code == klina::common::ErrorCode::PermissionDenied);

    const auto absolute = ConsoleAssets::ReadStaticAsset(
        environment, "demo", "/etc/passwd", 1024);
    CHECK_FALSE(absolute.ok());
    CHECK(absolute.GetError().code == klina::common::ErrorCode::InvalidArgument);

    const auto missing = ConsoleAssets::ReadStaticAsset(
        environment, "demo", "nope.txt", 1024);
    CHECK_FALSE(missing.ok());
    CHECK(missing.GetError().code == klina::common::ErrorCode::NotFound);
}

TEST_CASE("User knowledge cards create, version, archive and restore")
{
    TempRoot temp;
    temp.Write("knowledge/visual/cards/domain/builtin.md",
               "---\nid: builtin\ntype: principle\ntitle: 内置卡\n---\n"
               "# 内置卡\n");
    ScopedSourceRoot source(temp.root.string());

    ConsoleEnvironment environment;
    environment.runtime_dir = (temp.root / "runtime").string();

    const std::string create_body =
        R"({"title":"用户卡","type":"technique","scope":["2d","3d"],)"
        R"("summary":"摘要","body":"## 构图\n第一版正文"})";
    const auto created =
        ConsoleAssets::KnowledgeCreate(environment, "user-note", create_body);
    REQUIRE(created.ok());
    const JsonValue first = Parse(created.Value());
    CHECK(first.StringOr("card_id", "") == "user-note");
    CHECK(first.StringOr("origin", "") == "user");
    CHECK(first.BoolOr("editable", false));
    CHECK(first.IntOr("revision", 0) == 1);
    CHECK(first.StringOr("body", "").find("第一版正文")
          != std::string::npos);
    CHECK(first.StringOr("content_sha", "").size() == 16);

    // Ids are validated before touching the filesystem, and user cards may
    // not shadow built-in ids.
    const auto traversal = ConsoleAssets::KnowledgeCreate(
        environment, "../escape", create_body);
    CHECK_FALSE(traversal.ok());
    CHECK(traversal.GetError().code
          == klina::common::ErrorCode::InvalidArgument);
    const auto shadow =
        ConsoleAssets::KnowledgeCreate(environment, "builtin", create_body);
    CHECK_FALSE(shadow.ok());
    CHECK(shadow.GetError().code == klina::common::ErrorCode::Conflict);
    CHECK_FALSE(
        ConsoleAssets::KnowledgeCreate(environment, "user-note", create_body)
            .ok());

    const auto listed = ConsoleAssets::KnowledgeVisual(environment);
    REQUIRE(listed.ok());
    const JsonValue list_document = Parse(listed.Value());
    CHECK(list_document.BoolOr("writable", false));
    CHECK(list_document.IntOr("count", -1) == 2);
    bool saw_user_card = false;
    for (const JsonValue& item : list_document.Find("items")->Items())
    {
        if (item.StringOr("card_id", "") == "user-note")
        {
            saw_user_card = true;
            CHECK(item.StringOr("origin", "") == "user");
            CHECK(item.BoolOr("editable", false));
        }
        else
        {
            CHECK(item.StringOr("origin", "") == "builtin");
            CHECK_FALSE(item.BoolOr("editable", true));
        }
    }
    CHECK(saw_user_card);

    const std::string update_body =
        R"({"title":"用户卡","type":"technique","scope":["2d"],)"
        R"("summary":"摘要","body":"## 构图\n第二版正文",)"
        R"("expected_version":"1"})";
    const auto updated =
        ConsoleAssets::KnowledgeUpdate(environment, "user-note", update_body);
    REQUIRE(updated.ok());
    const JsonValue second = Parse(updated.Value());
    CHECK(second.IntOr("revision", 0) == 2);
    CHECK(second.StringOr("body", "").find("第二版正文")
          != std::string::npos);
    const JsonValue* versions = second.Find("versions");
    REQUIRE(versions != nullptr);
    CHECK(versions->IntOr("current_revision", 0) == 2);
    REQUIRE(versions->Find("items") != nullptr);
    REQUIRE(versions->Find("items")->Items().size() == 1);
    CHECK(versions->Find("items")->Items()[0].IntOr("revision", 0) == 1);

    // A stale expected_version is a conflict, not a silent overwrite.
    const auto stale =
        ConsoleAssets::KnowledgeUpdate(environment, "user-note", update_body);
    CHECK_FALSE(stale.ok());
    CHECK(stale.GetError().code == klina::common::ErrorCode::Conflict);

    // Built-in cards stay read-only through the update path.
    const auto builtin_update =
        ConsoleAssets::KnowledgeUpdate(environment, "builtin", update_body);
    CHECK_FALSE(builtin_update.ok());
    CHECK(builtin_update.GetError().code
          == klina::common::ErrorCode::NotFound);

    const auto restored =
        ConsoleAssets::KnowledgeRestoreVersion(environment, "user-note", 1);
    REQUIRE(restored.ok());
    const JsonValue restored_document = Parse(restored.Value());
    CHECK(restored_document.StringOr("body", "").find("第一版正文")
          != std::string::npos);
    CHECK(restored_document.IntOr("revision", 0) == 1);

    const auto archived =
        ConsoleAssets::KnowledgeArchive(environment, "user-note");
    REQUIRE(archived.ok());
    CHECK(Parse(archived.Value()).BoolOr("archived", false));
    const auto missing_detail =
        ConsoleAssets::KnowledgeCard(environment, "user-note");
    CHECK_FALSE(missing_detail.ok());

    const auto after_archive = ConsoleAssets::KnowledgeVisual(environment);
    REQUIRE(after_archive.ok());
    const JsonValue archived_document = Parse(after_archive.Value());
    CHECK(archived_document.IntOr("count", -1) == 1);
    REQUIRE(archived_document.Find("archived_items") != nullptr);
    REQUIRE(archived_document.Find("archived_items")->Items().size() == 1);
    CHECK(archived_document.Find("archived_items")
              ->Items()[0]
              .StringOr("card_id", "")
          == "user-note");

    const auto unarchived =
        ConsoleAssets::KnowledgeRestore(environment, "user-note");
    REQUIRE(unarchived.ok());
    CHECK(Parse(unarchived.Value()).StringOr("origin", "") == "user");
    const auto final_list = ConsoleAssets::KnowledgeVisual(environment);
    REQUIRE(final_list.ok());
    CHECK(Parse(final_list.Value()).IntOr("count", -1) == 2);
}
