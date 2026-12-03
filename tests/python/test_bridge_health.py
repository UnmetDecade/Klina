import json
import os
import pathlib
import stat
import sys
import tempfile
import unittest
from unittest import mock

BRIDGE_DIR = (pathlib.Path(__file__).resolve().parents[2]
              / "tools" / "claude_agent_bridge")
sys.path.insert(0, str(BRIDGE_DIR))

import bridge  # noqa: E402


class BridgeHealthTest(unittest.TestCase):
    def setUp(self):
        bridge._HEALTH_LAST_AGENT_OK = None
        bridge._HEALTH_LAST_AGENT_AT_MS = 0
        bridge._HEALTH_LAST_AGENT_ERROR = ""
        bridge._HEALTH_LAST_AGENT_CODE = ""
        bridge._HEALTH_LAST_CANCEL_RESULT = None
        bridge._HEALTH_LAST_CANCEL_AT_MS = 0

    def components(self, snapshot):
        return {item["name"]: item for item in snapshot["components"]}

    def test_snapshot_is_unknown_before_any_turn(self):
        snapshot = bridge._health_snapshot()
        self.assertEqual(snapshot["process"], "bridge")
        self.assertEqual(snapshot["pid"], os.getpid())
        self.assertEqual(snapshot["schema_version"], 1)
        self.assertEqual(snapshot["ttl_seconds"], 15)
        components = self.components(snapshot)
        self.assertEqual(components["agent"]["status"], "unknown")
        self.assertEqual(components["mcp"]["status"], "unknown")
        self.assertEqual(components["cancel_channel"]["status"],
                         "not_applicable")
        self.assertNotEqual(snapshot["status"], "healthy")

    def test_failed_turn_degrades_agent_until_a_success(self):
        # Overall status is the worst component, so an environment without the
        # claude CLI would report "unavailable" for a reason unrelated to the
        # agent. Pin the CLI probe to a known executable to keep this test
        # about the agent's own transition.
        with mock.patch.object(bridge, "CLAUDE_BIN", sys.executable):
            bridge._record_agent_result(False, "timeout", "Claude 响应超时")
            snapshot = bridge._health_snapshot()
            agent = self.components(snapshot)["agent"]
            self.assertEqual(agent["status"], "degraded")
            self.assertEqual(agent["error_code"], "timeout")
            self.assertIn("超时", agent["error_summary"])
            self.assertGreater(agent["last_error_at"], 0)
            self.assertEqual(snapshot["status"], "degraded")

            bridge._record_agent_result(True)
            snapshot = bridge._health_snapshot()
            agent = self.components(snapshot)["agent"]
            self.assertEqual(agent["status"], "healthy")
            self.assertEqual(agent["error_code"], "")
            self.assertGreater(agent["last_success_at"], 0)

    def test_cancel_kill_timeout_is_reported(self):
        bridge._record_cancel_result({"cancelled": True, "state": "cancelled"})
        channel = self.components(bridge._health_snapshot())["cancel_channel"]
        self.assertEqual(channel["status"], "healthy")

        bridge._record_cancel_result({"cancelled": True,
                                      "state": "kill_timeout"})
        channel = self.components(bridge._health_snapshot())["cancel_channel"]
        self.assertEqual(channel["status"], "degraded")
        self.assertEqual(channel["error_code"], "cancel_kill_timeout")

    def test_snapshot_file_is_private_and_atomic(self):
        with tempfile.TemporaryDirectory() as runtime:
            previous = os.environ.get("KLINA_RUNTIME_DIR")
            os.environ["KLINA_RUNTIME_DIR"] = runtime
            try:
                bridge._write_health_once()
            finally:
                if previous is None:
                    os.environ.pop("KLINA_RUNTIME_DIR", None)
                else:
                    os.environ["KLINA_RUNTIME_DIR"] = previous

            directory = pathlib.Path(runtime) / "health"
            target = directory / "bridge.json"
            self.assertTrue(target.exists())
            self.assertEqual(stat.S_IMODE(directory.stat().st_mode), 0o700)
            self.assertEqual(stat.S_IMODE(target.stat().st_mode), 0o600)
            document = json.loads(target.read_text(encoding="utf-8"))
            self.assertEqual(document["process"], "bridge")
            self.assertIn("components", document)
            # The snapshot is a status channel; it must not leak credentials.
            text = target.read_text(encoding="utf-8")
            self.assertNotIn("daemon.token", text)
            self.assertNotIn("Authorization", text)


if __name__ == "__main__":
    unittest.main()
