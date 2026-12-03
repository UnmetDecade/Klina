import hashlib
import json
import os
import pathlib
import sys
import tempfile
import time
import unittest
from unittest import mock

BRIDGE_DIR = (pathlib.Path(__file__).resolve().parents[2]
              / "tools" / "claude_agent_bridge")
sys.path.insert(0, str(BRIDGE_DIR))

import klina_mcp  # noqa: E402
import visual_library  # noqa: E402


def write_project(root, artifact_id, **fields):
    """Create one immutable artifact directory the way the publisher does."""
    files = fields.pop("files", {"index.html": b"<html>demo</html>"})
    directory = os.path.join(root, artifact_id)
    os.makedirs(directory, exist_ok=False)
    entries = []
    for relative, data in files.items():
        destination = os.path.join(directory, relative)
        os.makedirs(os.path.dirname(destination), exist_ok=True) \
            if os.path.dirname(destination) else None
        with open(destination, "wb") as handle:
            handle.write(data)
        entries.append({"path": relative, "bytes": len(data),
                        "sha256": hashlib.sha256(data).hexdigest()})
    manifest = {
        "artifact_id": artifact_id,
        "version": fields.pop("version", "1.0"),
        "kind": fields.pop("kind", "web_bundle"),
        "backend": fields.pop("backend", "web"),
        "entry": fields.pop("entry", "index.html"),
        "files": entries,
        "created_at": fields.pop("created_at", 1000.0),
        "role": "artifact",
        "final": True,
    }
    manifest.update(fields)
    with open(os.path.join(directory, "display.manifest.json"), "w",
              encoding="utf-8") as handle:
        json.dump(manifest, handle, ensure_ascii=False)
    return manifest


class VisualLibraryTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = os.path.join(self.temporary.name, "display")
        os.makedirs(self.root, mode=0o700)
        self.index = os.path.join(self.temporary.name, "index.sqlite3")
        self.environment = mock.patch.dict(os.environ, {
            "KLINA_DISPLAY_ROOT": self.root,
            "KLINA_VISUAL_INDEX": self.index,
        })
        self.environment.start()
        self.addCleanup(self.environment.stop)
        self.library = visual_library.VisualProjectLibrary()

    def test_sync_indexes_manifests_and_search_explains_matches(self):
        write_project(self.root, "dalpha", title="太阳轨道",
                      summary="地球绕太阳的比例视图",
                      domain_tags=["天文"], keywords=["轨道"],
                      technology="threejs", backend="threejs",
                      kind="web_bundle")
        write_project(self.root, "dbeta", title="蒸汽机剖面",
                      summary="活塞与连杆运动", domain_tags=["机械"])
        changed = self.library.sync()
        self.assertEqual(changed, 2)

        result = self.library.search(query="轨道", limit=5)
        self.assertTrue(result["ok"])
        self.assertEqual(result["count"], 1)
        project = result["projects"][0]
        self.assertEqual(project["artifact_id"], "dalpha")
        self.assertEqual(project["domain_tags"], ["天文"])
        self.assertIn("title:轨道", project["match_reasons"])
        # Summaries are bounded and never contain the file list.
        self.assertNotIn("files", project)

        tagged = self.library.search(tags=["机械"])
        self.assertEqual([item["artifact_id"] for item in tagged["projects"]],
                         ["dbeta"])

    def test_reindex_rebuilds_from_manifests_only(self):
        write_project(self.root, "dalpha", title="A")
        self.library.sync()
        self.assertTrue(self.library.get("dalpha")["ok"])

        os.remove(self.index)
        self.assertEqual(self.library.reindex(), 1)
        result = self.library.get("dalpha")
        self.assertTrue(result["ok"])
        self.assertEqual(result["project"]["metadata_schema"], "legacy")
        self.assertEqual(result["project"]["license"]["status"], "unknown")

    def test_removed_artifact_disappears_from_derived_index(self):
        write_project(self.root, "dalpha", title="A")
        self.library.sync()
        self.assertTrue(self.library.get("dalpha")["ok"])
        self.assertEqual(self.library.search(available=True)["count"], 1)
        self.assertEqual(self.library.search(available=False)["count"], 0)

        directory = os.path.join(self.root, "dalpha")
        for name in os.listdir(directory):
            os.remove(os.path.join(directory, name))
        os.rmdir(directory)
        self.library.sync()
        missing = self.library.get("dalpha")
        self.assertFalse(missing["ok"])
        self.assertEqual(missing["error_code"], "not_found")

    def test_symlinked_artifact_directory_is_not_indexed(self):
        outside = os.path.join(self.temporary.name, "outside")
        os.makedirs(outside)
        write_project(outside, "dlinked", title="outside")
        os.symlink(outside, os.path.join(self.root, "dlinked"))
        self.library.sync()
        self.assertFalse(self.library.get("dlinked")["ok"])

    def test_lifecycle_transitions_persist_across_reindex(self):
        write_project(self.root, "dalpha", title="A")
        self.library.sync()
        archived = self.library.lifecycle(
            "archive", "dalpha", "key-archive-1", operation_id="op-1")
        self.assertTrue(archived["ok"])
        self.assertEqual(archived["previous_state"], "active")
        self.assertEqual(archived["state"], "archived")
        self.assertFalse(archived["replayed"])
        again = self.library.lifecycle(
            "archive", "dalpha", "key-archive-2", operation_id="op-2")
        self.assertFalse(again["ok"])
        self.assertEqual(again["error_code"], "invalid_state")

        self.assertEqual(self.library.reindex(), 1)
        self.assertEqual(
            self.library.get("dalpha")["project"]["lifecycle_state"],
            "archived")

        trashed = visual_library.handle_request({
            "op": "lifecycle", "action": "trash", "artifact_id": "dalpha",
            "idempotency_key": "key-trash-1", "operation_id": "op-3"},
            library=self.library)
        self.assertTrue(trashed["ok"])
        self.assertEqual(trashed["state_before_trash"], "archived")
        self.assertEqual(self.library.reindex(), 1)
        self.assertEqual(
            self.library.get("dalpha")["project"]["lifecycle_state"],
            "trashed")

        restored = self.library.lifecycle(
            "restore_from_trash", "dalpha", "key-restore-trash-1",
            operation_id="op-4")
        self.assertTrue(restored["ok"])
        self.assertEqual(restored["state"], "archived")
        # Metadata only: the published file is still on disk.
        self.assertTrue(os.path.exists(
            os.path.join(self.root, "dalpha", "index.html")))
        with self.library._session() as connection:
            audit = connection.execute(
                "SELECT COUNT(*) FROM lifecycle_operations").fetchone()[0]
        self.assertEqual(audit, 3)

    def test_lifecycle_idempotency_and_expected_state(self):
        write_project(self.root, "dalpha", title="A")
        self.library.sync()
        first = self.library.lifecycle(
            "archive", "dalpha", "key-1", operation_id="op-1",
            expected_state="active")
        self.assertTrue(first["ok"])

        replay = self.library.lifecycle(
            "archive", "dalpha", "key-1", operation_id="op-1",
            expected_state="active")
        self.assertTrue(replay["ok"])
        self.assertTrue(replay["replayed"])
        self.assertEqual(replay["state"], "archived")

        conflict = self.library.lifecycle(
            "restore", "dalpha", "key-1", operation_id="op-2")
        self.assertFalse(conflict["ok"])
        self.assertEqual(conflict["error_code"], "idempotency_conflict")

        stale = self.library.lifecycle(
            "restore", "dalpha", "key-2", operation_id="op-3",
            expected_state="active")
        self.assertFalse(stale["ok"])
        self.assertEqual(stale["error_code"], "state_conflict")

        missing = self.library.lifecycle(
            "archive", "dmissing", "key-3", operation_id="op-4")
        self.assertFalse(missing["ok"])
        self.assertEqual(missing["error_code"], "not_found")

        invalid = self.library.lifecycle(
            "purge", "dalpha", "key-4", operation_id="op-5")
        self.assertFalse(invalid["ok"])
        self.assertEqual(invalid["error_code"], "invalid_argument")

    def test_record_publication_and_use_keep_usage(self):
        manifest = write_project(
            self.root, "dalpha", title="A",
            metadata_schema=visual_library.METADATA_SCHEMA,
            visual_prompt_version="klina.visual-prompt.v1",
            visual_prompt_hash="a" * 64,
            license_summary={"status": "unverified", "summary": "MIT"})
        self.assertTrue(self.library.record_publication(
            manifest, source="display_publish"))
        project = self.library.get("dalpha")["project"]
        self.assertEqual(project["visual_prompt_version"],
                         "klina.visual-prompt.v1")
        self.assertEqual(project["license"]["status"], "unverified")
        self.assertGreater(project["last_used_at"], 0)

        self.assertTrue(self.library.record_use("dalpha", "visual_project_get"))
        self.assertFalse(self.library.record_use("dmissing", "visual_project_get"))
        with self.library._session() as connection:
            count = connection.execute(
                "SELECT COUNT(*) FROM usage WHERE artifact_id = ?",
                ("dalpha",)).fetchone()[0]
        self.assertEqual(count, 2)

    def test_versioned_request_contract_is_independent_of_mcp(self):
        write_project(self.root, "dalpha", title="太阳轨道",
                      summary="比例视图")
        result = visual_library.handle_request(
            {"op": "search", "query": "太阳"},
            self.library)
        self.assertTrue(result["ok"])
        self.assertEqual(result["protocol"],
                         visual_library.PROTOCOL)
        self.assertEqual(result["count"], 1)
        # "available" is manifest readability, not a claim that every file
        # still matches its recorded hash.
        self.assertIn("manifest is readable",
                      result["availability_note"])

        fetched = visual_library.handle_request(
            {"op": "get", "artifact_id": "dalpha"}, self.library)
        self.assertTrue(fetched["ok"])
        self.assertEqual(fetched["protocol"], visual_library.PROTOCOL)

        unsupported = visual_library.handle_request(
            {"op": "asset_search"}, self.library)
        self.assertFalse(unsupported["ok"])
        self.assertEqual(unsupported["error_code"], "unsupported_op")

        invalid = visual_library.handle_request("search", self.library)
        self.assertEqual(invalid["error_code"], "invalid_argument")
        self.assertEqual(invalid["protocol"], visual_library.PROTOCOL)

    def test_index_schema_upgrade_rebuilds_projects_and_keeps_usage(self):
        write_project(self.root, "dalpha", title="A")
        self.library.sync()
        self.assertTrue(self.library.record_use("dalpha", "visual_project_get"))
        import sqlite3
        connection = sqlite3.connect(self.index)
        connection.execute(
            "UPDATE meta SET value = '1' WHERE key = 'schema'")
        connection.commit()
        connection.close()

        # The next connection sees an older derived schema, drops the
        # projection and rebuilds it from the authoritative manifest.
        fetched = self.library.get("dalpha")
        self.assertTrue(fetched["ok"], fetched)
        self.assertEqual(fetched["project"]["title"], "A")
        with self.library._session() as connection:
            usage = connection.execute(
                "SELECT COUNT(*) FROM usage WHERE artifact_id = ?",
                ("dalpha",)).fetchone()[0]
        self.assertEqual(usage, 1)

    def test_unsafe_and_legacy_manifests_are_skipped(self):
        write_project(self.root, "dalpha", title="A")
        # A directory whose name is not a safe artifact token is ignored.
        unsafe = os.path.join(self.root, "bad id")
        os.makedirs(unsafe)
        with open(os.path.join(unsafe, "display.manifest.json"), "w",
                  encoding="utf-8") as handle:
            json.dump({"artifact_id": "bad id", "files": []}, handle)
        # A manifest that claims a different id is also ignored.
        write_project(self.root, "dother", title="B")
        with open(os.path.join(self.root, "dother", "display.manifest.json"),
                  "w", encoding="utf-8") as handle:
            json.dump({"artifact_id": "dalpha", "files": []}, handle)
        self.library.sync()
        rows = self.library.recent(10)["projects"]
        self.assertEqual([row["artifact_id"] for row in rows], ["dalpha"])


class VisualMcpSurfaceTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = os.path.join(self.temporary.name, "display")
        os.makedirs(self.root, mode=0o700)
        self.index = os.path.join(self.temporary.name, "index.sqlite3")
        self.environment = mock.patch.dict(os.environ, {
            "KLINA_DISPLAY_ROOT": self.root,
            "KLINA_VISUAL_INDEX": self.index,
            "KLINA_TURN_ID": "turn-1",
        })
        self.environment.start()
        self.addCleanup(self.environment.stop)
        klina_mcp._DISPLAY_PUBLISHES[0] = 0
        klina_mcp._DISPLAY_VISUAL_FAILURES[0] = 0
        klina_mcp._DISPLAY_STAGES.clear()

    def test_tool_surface_uses_visual_project_names_only(self):
        names = {tool["name"] for tool in klina_mcp.TOOLS}
        for name in ("visual_project_search", "visual_project_get",
                     "visual_project_read_file", "visual_project_recent",
                     "visual_project_derive"):
            self.assertIn(name, names)
        self.assertFalse([name for name in names
                          if name.startswith("asset_")])
        self.assertFalse([name for name in klina_mcp.TOOL_HANDLERS
                          if name.startswith("asset_")])

    def test_metadata_records_prompt_identity_and_forces_license_unknown(self):
        with mock.patch.dict(os.environ, {
            "KLINA_VISUAL_PROMPT_VERSION": "klina.visual-prompt.v1",
            "KLINA_VISUAL_PROMPT_HASH": "b" * 64,
            "KLINA_SOURCE_MODEL": "claude-sonnet-5-5",
            "KLINA_SOURCE_EXECUTOR": "claude-code",
            "KLINA_TASK_ID": "task-9",
        }):
            metadata, error = klina_mcp._display_metadata({
                "summary": "  太阳系  ",
                "domain_tags": ["天文", "天文", "机械"],
                "license_summary": {"status": "verified",
                                    "summary": "MIT"},
            })
        self.assertIsNone(error)
        self.assertEqual(metadata["summary"], "太阳系")
        self.assertEqual(metadata["domain_tags"], ["天文", "机械"])
        self.assertEqual(metadata["visual_prompt_version"],
                         "klina.visual-prompt.v1")
        self.assertEqual(metadata["visual_prompt_hash"], "b" * 64)
        self.assertEqual(metadata["source_model"], "claude-sonnet-5-5")
        self.assertEqual(metadata["source_executor"], "claude-code")
        self.assertEqual(metadata["task_id"], "task-9")
        self.assertEqual(metadata["license_summary"]["status"], "unverified")
        self.assertEqual(metadata["license_summary"]["source"],
                         "agent-declared")

    def test_metadata_without_license_is_unknown_with_no_source(self):
        metadata, error = klina_mcp._display_metadata({})
        self.assertIsNone(error)
        self.assertEqual(metadata["license_summary"],
                         {"status": "unknown", "summary": "",
                          "source": "none"})

    def test_metadata_drops_invalid_prompt_hash(self):
        with mock.patch.dict(os.environ, {
            "KLINA_VISUAL_PROMPT_HASH": "not-a-digest",
        }):
            metadata, error = klina_mcp._display_metadata({})
        self.assertIsNone(error)
        self.assertEqual(metadata["visual_prompt_hash"], "")

    def test_metadata_rejects_unsafe_parent_id(self):
        metadata, error = klina_mcp._display_metadata(
            {"parent_artifact_id": "../escape"})
        self.assertIsNone(metadata)
        self.assertFalse(error["ok"])

    def test_third_party_inventory_is_declared_and_unverified(self):
        metadata, error = klina_mcp._display_metadata({
            "third_party_assets": [{
                "name": "Three.js",
                "kind": "code",
                "source": "https://threejs.org",
                "license": "MIT",
                "version": "0.169",
                "sha256": "a" * 64,
                "usage": "renderer",
            }],
        })
        self.assertIsNone(error)
        record = metadata["third_party_assets"][0]
        self.assertEqual(record["name"], "Three.js")
        self.assertEqual(record["verification"], "unverified")
        self.assertTrue(
            metadata["project_origin"]["includes_third_party_assets"])
        self.assertEqual(
            metadata["project_origin"]["distribution_review"],
            "not-performed")
        self.assertEqual(
            metadata["project_origin"]["verification"], "unverified")

    def test_third_party_inventory_rejects_malformed_records(self):
        for value in ("text", [{"kind": "code"}],
                      [{"name": "x", "sha256": "nothex"}]):
            metadata, error = klina_mcp._display_metadata(
                {"third_party_assets": value})
            self.assertIsNone(metadata)
            self.assertFalse(error["ok"])

    def test_third_party_inventory_is_bounded(self):
        records = [{"name": "asset-{}".format(index)}
                   for index in range(klina_mcp._MAX_THIRD_PARTY_ASSETS + 1)]
        metadata, error = klina_mcp._display_metadata(
            {"third_party_assets": records})
        self.assertIsNone(metadata)
        self.assertFalse(error["ok"])

    def test_search_and_get_are_bounded_index_reads(self):
        write_project(self.root, "dalpha", title="太阳轨道",
                      summary="比例视图", domain_tags=["天文"])
        search = json.loads(klina_mcp.tool_visual_project_search(
            {"query": "太阳", "limit": 3}))
        self.assertTrue(search["ok"])
        self.assertEqual(search["count"], 1)
        self.assertNotIn("files", search["projects"][0])

        fetched = json.loads(klina_mcp.tool_visual_project_get(
            {"artifact_id": "dalpha"}))
        self.assertTrue(fetched["ok"])
        self.assertEqual(fetched["project"]["entry"], "index.html")
        self.assertEqual(fetched["project"]["files"][0]["path"],
                         "index.html")

        invalid = json.loads(klina_mcp.tool_visual_project_search(
            {"limit": 500}))
        self.assertFalse(invalid["ok"])

    def test_read_file_goes_through_the_daemon_payload(self):
        captured = {}

        def fake_call(kind, payload):
            captured["kind"] = kind
            captured["payload"] = payload
            return {"ok": True, "artifact_id": payload["artifact_id"],
                    "path": payload["path"], "mime": "text/html",
                    "bytes": 12, "sha256": "c" * 64,
                    "encoding": "utf-8", "content": "<html></html>"}

        with mock.patch.object(klina_mcp, "_call", fake_call):
            result = json.loads(klina_mcp.tool_visual_project_read_file(
                {"artifact_id": "dalpha", "path": "index.html"}))
        self.assertEqual(captured["kind"], "read_visual_project_file")
        self.assertEqual(captured["payload"],
                         {"artifact_id": "dalpha", "path": "index.html"})
        self.assertTrue(result["ok"])
        self.assertEqual(result["text"], "<html></html>")
        self.assertNotIn("content", result)

    def test_read_file_forwards_stable_error_codes(self):
        with mock.patch.object(
                klina_mcp, "_call",
                lambda kind, payload: {"ok": False,
                                       "error_code": "unsafe_path",
                                       "error": "not listed"}):
            result = json.loads(klina_mcp.tool_visual_project_read_file(
                {"artifact_id": "dalpha", "path": "../secret"}))
        self.assertFalse(result["ok"])
        self.assertEqual(result["error_code"], "unsafe_path")

    def test_staged_commit_carries_metadata_and_links_index(self):
        with mock.patch.dict(os.environ, {
            "KLINA_VISUAL_PROMPT_VERSION": "klina.visual-prompt.v1",
            "KLINA_VISUAL_PROMPT_HASH": "f" * 64,
        }):
            begin = json.loads(klina_mcp.tool_display_stage_begin({
                "backend": "web",
                "kind": "web_bundle",
                "entry": "index.html",
                "title": "分块作品",
                "summary": "一次导入的完整页面",
                "domain_tags": ["机械"],
                "license_summary": {"status": "verified",
                                    "summary": "MIT"},
                "third_party_assets": [{
                    "name": "Kenney Space Kit",
                    "kind": "model",
                    "source": "https://kenney.nl/assets/space-kit",
                    "license": "CC0-1.0",
                    "version": "1.0",
                }],
            }))
            self.assertTrue(begin["ok"], begin)
            chunk = json.loads(klina_mcp.tool_display_stage_file({
                "stage_id": begin["stage_id"],
                "stage_token": begin["stage_token"],
                "path": "index.html",
                "mode": "create",
                "offset": 0,
                "text": "<html>staged</html>",
            }))
            self.assertTrue(chunk["ok"], chunk)
            status = json.loads(klina_mcp.tool_display_stage_status({
                "stage_id": begin["stage_id"],
                "stage_token": begin["stage_token"],
            }))
            self.assertTrue(status["ok"], status)
            commit = json.loads(klina_mcp.tool_display_commit({
                "stage_id": begin["stage_id"],
                "stage_token": begin["stage_token"],
            }))
        self.assertTrue(commit["ok"], commit)
        with open(os.path.join(self.root, commit["artifact_id"],
                               "display.manifest.json"),
                  "r", encoding="utf-8") as handle:
            manifest = json.load(handle)
        self.assertEqual(manifest["summary"], "一次导入的完整页面")
        self.assertEqual(manifest["domain_tags"], ["机械"])
        self.assertEqual(manifest["license_summary"]["status"],
                         "unverified")
        self.assertEqual(manifest["visual_prompt_version"],
                         "klina.visual-prompt.v1")
        self.assertEqual(
            manifest["project_origin"]["distribution_review"],
            "not-performed")
        self.assertEqual(
            manifest["third_party_assets"][0]["verification"],
            "unverified")
        indexed = visual_library.VisualProjectLibrary().get(
            commit["artifact_id"])
        self.assertTrue(indexed["ok"], indexed)
        self.assertEqual(indexed["project"]["summary"],
                         "一次导入的完整页面")
        self.assertEqual(indexed["project"]["third_party_assets"][0]["name"],
                         "Kenney Space Kit")
        self.assertEqual(indexed["project"]["project_origin"],
                         manifest["project_origin"])
        summary = visual_library.VisualProjectLibrary().search(
            query="分块")["projects"][0]
        self.assertEqual(summary["third_party_count"], 1)
        self.assertEqual(summary["license_status"], "unverified")

    def test_derive_requires_a_complete_payload(self):
        write_project(self.root, "dparent", title="Parent")
        result = json.loads(klina_mcp.tool_visual_project_derive(
            {"parent_artifact_id": "dparent"}))
        self.assertFalse(result["ok"])
        self.assertEqual(result["error_code"], "needs_files")

        missing = json.loads(klina_mcp.tool_visual_project_derive(
            {"parent_artifact_id": "dnope", "files": [
                {"path": "index.html", "text": "<html></html>"}]}))
        self.assertEqual(missing["error_code"], "not_found")

    def test_derive_publishes_fresh_id_and_links_parent(self):
        write_project(self.root, "dparent", title="Parent", version="1.0")
        with mock.patch.dict(os.environ, {
            "KLINA_VISUAL_PROMPT_VERSION": "klina.visual-prompt.v1",
            "KLINA_VISUAL_PROMPT_HASH": "d" * 64,
        }):
            result = json.loads(klina_mcp.tool_visual_project_derive({
                "parent_artifact_id": "dparent",
                "backend": "web",
                "kind": "web_bundle",
                "entry": "index.html",
                "title": "Derived",
                "files": [{"path": "index.html",
                           "text": "<html>derived</html>"}],
            }))
        self.assertTrue(result["ok"], result)
        derived_id = result["artifact_id"]
        self.assertNotEqual(derived_id, "dparent")
        second = json.loads(klina_mcp.tool_visual_project_derive({
            "parent_artifact_id": "dparent",
            "backend": "web",
            "kind": "web_bundle",
            "entry": "index.html",
            "title": "Derived again",
            "files": [{"path": "index.html",
                       "text": "<html>second</html>"}],
        }))
        self.assertTrue(second["ok"], second)
        self.assertNotEqual(second["artifact_id"], derived_id)
        manifest_path = os.path.join(self.root, derived_id,
                                     "display.manifest.json")
        with open(manifest_path, "r", encoding="utf-8") as handle:
            manifest = json.load(handle)
        self.assertEqual(manifest["parent_artifact_id"], "dparent")
        self.assertEqual(manifest["parent_version"], "1.0")
        self.assertEqual(manifest["visual_prompt_version"],
                         "klina.visual-prompt.v1")
        # The parent's manifest is unchanged.
        with open(os.path.join(self.root, "dparent",
                               "display.manifest.json"),
                  "r", encoding="utf-8") as handle:
            parent = json.load(handle)
        self.assertNotIn("parent_artifact_id", parent)


if __name__ == "__main__":
    unittest.main()
