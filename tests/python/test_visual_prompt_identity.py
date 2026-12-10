import hashlib
import json
import os
import pathlib
import re
import shutil
import sys
import unittest
from unittest import mock

BRIDGE_DIR = (pathlib.Path(__file__).resolve().parents[2]
              / "tools" / "claude_agent_bridge")
sys.path.insert(0, str(BRIDGE_DIR))

import bridge  # noqa: E402
import turn_metrics  # noqa: E402

# The v1 visual identity, kept only to prove historical records stay distinct.
V1_HASH = "da0fb6134eaa259ca22e76d8f67319427d8d1147160c4d84fc8b8cfac2b922f5"


class VisualPromptIdentityTest(unittest.TestCase):
    def test_hash_covers_exactly_the_visual_policy_text(self):
        self.assertEqual(
            bridge.VISUAL_POLICY_TEXT,
            bridge.DISPLAY_INSTRUCTIONS + "\n" + bridge.CRAFT_INSTRUCTIONS)
        expected = hashlib.sha256(
            bridge.VISUAL_POLICY_TEXT.encode("utf-8")).hexdigest()
        self.assertEqual(bridge.VISUAL_PROMPT_SHA256, expected)
        self.assertEqual(bridge.VISUAL_PROMPT_VERSION,
                         "klina.visual-prompt.v4")
        self.assertIn("<visual_runtime>", bridge.VISUAL_POLICY_TEXT)
        self.assertIn("viewport_css", bridge.VISUAL_POLICY_TEXT)
        self.assertNotIn("默认约 1280×720", bridge.VISUAL_POLICY_TEXT)

    def test_full_instructions_are_execution_plus_visual_policy(self):
        self.assertEqual(
            bridge.FULL_INSTRUCTIONS,
            bridge.EXECUTION_INSTRUCTIONS + "\n" + bridge.VISUAL_POLICY_TEXT)

    def test_execution_prompt_contains_no_visual_policy(self):
        # Any rule that can change visual form, technology or completeness
        # must live in the hashed visual policy, not in the executor block.
        forbidden = (
            "场景中的视图",
            "整页不能是一张图表",
            "先定场景",
            "三维投影",
            "第一次提交就是完整最终作品",
            "KHSE",
            "静态图",
        )
        for phrase in forbidden:
            self.assertNotIn(phrase, bridge.EXECUTION_INSTRUCTIONS)

    def test_visual_policy_is_2d_first_and_scopes_3d_checks(self):
        policy = bridge.VISUAL_POLICY_TEXT
        self.assertIn("完整主视觉", policy)
        self.assertIn("默认 2D", policy)
        self.assertIn("2D 不等于静态占位", policy)
        self.assertIn("3D 需有等效投影", policy)
        self.assertNotIn("整页不能是一张图表", policy)
        self.assertNotIn("图表只作为场景中的一层", policy)
        self.assertNotIn("先定场景", policy)

    def test_runtime_has_no_complexity_router(self):
        source = (BRIDGE_DIR / "bridge.py").read_text(encoding="utf-8")
        self.assertIsNone(
            re.search(r"\b(L1|L2|L3)\b|complexity_level", source))

    def test_historical_visual_identity_stays_distinct(self):
        self.assertNotEqual(bridge.VISUAL_PROMPT_VERSION,
                            "klina.visual-prompt.v1")
        self.assertNotEqual(bridge.VISUAL_PROMPT_SHA256, V1_HASH)

    def test_mcp_config_carries_prompt_and_source_identity(self):
        with mock.patch.dict(os.environ, {
            "KLINA_DISPLAY_ROOT": os.path.join("/tmp", "klina-test-display"),
        }):
            directory, path, audit = bridge.write_mcp_config(
                "/tmp/device.sock", "token")
        self.addCleanup(shutil.rmtree, directory, True)
        self.assertEqual(os.stat(path).st_mode & 0o777, 0o600)
        with open(path, "r", encoding="utf-8") as handle:
            config = json.load(handle)
        environment = config["mcpServers"]["klina"]["env"]
        self.assertEqual(environment["KLINA_VISUAL_PROMPT_VERSION"],
                         bridge.VISUAL_PROMPT_VERSION)
        self.assertEqual(environment["KLINA_VISUAL_PROMPT_HASH"],
                         bridge.VISUAL_PROMPT_SHA256)
        self.assertEqual(environment["KLINA_SOURCE_EXECUTOR"],
                         "claude-code")
        self.assertEqual(environment["KLINA_SOURCE_MODEL"], bridge.MODEL)
        self.assertEqual(environment["KLINA_MCP_AUDIT_FILE"], audit)

    def test_metrics_record_prompt_identity_without_prompt_text(self):
        record = turn_metrics.build(
            visual_prompt_version="klina.visual-prompt.v3",
            visual_prompt_hash="e" * 64)
        self.assertEqual(record["visual_prompt"],
                         {"version": "klina.visual-prompt.v3",
                          "sha256": "e" * 64,
                          "availability": "reported"})
        self.assertNotIn("instructions", json.dumps(record).lower())

    def test_visual_benchmark_set_is_fixed_and_categorized(self):
        path = pathlib.Path(BRIDGE_DIR) / "visual_benchmarks.json"
        with open(path, "r", encoding="utf-8") as handle:
            document = json.load(handle)
        self.assertEqual(document["schema"], "klina.visual-benchmarks.v1")
        tasks = document["tasks"]
        self.assertGreaterEqual(len(tasks), 6)
        self.assertEqual(len({task["id"] for task in tasks}), len(tasks))
        self.assertEqual(len({task["category"] for task in tasks}), len(tasks))
        for task in tasks:
            self.assertTrue(task["prompt"].strip())
            self.assertTrue(task["focus"].strip())
        by_id = {task["id"]: task for task in tasks}
        self.assertIn("2D", by_id["math-parabola"]["focus"])
        self.assertNotIn("场景化", by_id["data-temperature-trend"]["focus"])

    def test_metrics_mark_missing_prompt_identity_unavailable(self):
        record = turn_metrics.build()
        self.assertEqual(record["visual_prompt"]["availability"],
                         "unavailable")
        self.assertIsNone(record["visual_prompt"]["version"])
        self.assertIsNone(record["visual_prompt"]["sha256"])

    def test_metrics_record_the_runtime_viewport_verbatim(self):
        record = turn_metrics.build(runtime_context={
            "revision": 4,
            "viewport_css": {"width": 1600, "height": 900},
            "source": "wkwebview_js",
            "status": "available",
            "measured_at": "2026-12-03T10:00:00+08:00",
            "heartbeat_at": "2026-12-03T10:00:10+08:00",
            "context_id": "vrctx-1-2",
            "desktop_pid": 123,
        })
        self.assertEqual(record["runtime_context"]["availability"],
                         "reported")
        self.assertEqual(record["runtime_context"]["viewport_css"],
                         {"width": 1600, "height": 900})
        self.assertEqual(record["runtime_context"]["source"],
                         "wkwebview_js")
        self.assertEqual(record["runtime_context"]["revision"], 4)

    def test_metrics_never_invent_a_viewport(self):
        record = turn_metrics.build(runtime_context={
            "viewport_css": {"width": 0, "height": 0}})
        self.assertEqual(record["runtime_context"]["availability"],
                         "reported")
        self.assertIsNone(record["runtime_context"]["viewport_css"])
        record = turn_metrics.build()
        self.assertEqual(record["runtime_context"]["availability"],
                         "unavailable")
        self.assertIsNone(record["runtime_context"]["viewport_css"])

    def test_prompt_builder_preserves_the_visual_runtime_block(self):
        prompt = bridge.build_agent_prompt({
            "request": "画一颗心脏",
            "context": ("<visual_runtime>\nstatus: available\n"
                        "viewport_css: 1600x900\n</visual_runtime>"),
        })
        self.assertIn("<local_context>", prompt)
        self.assertIn("<visual_runtime>", prompt)
        self.assertIn("viewport_css: 1600x900", prompt)
        self.assertIn("<user_request>\n画一颗心脏\n</user_request>", prompt)


if __name__ == "__main__":
    unittest.main()
