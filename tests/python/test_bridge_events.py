import json
import pathlib
import sys
import unittest
from unittest import mock

BRIDGE_DIR = (pathlib.Path(__file__).resolve().parents[2]
              / "tools" / "claude_agent_bridge")
sys.path.insert(0, str(BRIDGE_DIR))

import bridge  # noqa: E402


class DurableEventTest(unittest.TestCase):
    def make_stream(self):
        return bridge._TurnStream("session", "turn", lambda _payload: None)

    def test_tool_calls_become_durable_events(self):
        stream = self.make_stream()
        stream.observe({
            "type": "assistant",
            "message": {"content": [
                {"type": "tool_use", "id": "c1", "name": "home.turn_on"},
            ]},
        })
        stream.observe({
            "type": "user",
            "message": {"content": [
                {"type": "tool_result", "tool_use_id": "c1",
                 "content": "ok", "is_error": False},
            ]},
        })

        events = stream.durable_events()
        self.assertEqual([item["kind"] for item in events],
                         ["tool_call_started", "tool_call_finished"])
        self.assertEqual(events[0]["payload"]["tool_call_id"], "c1")
        self.assertEqual(events[1]["payload"]["outcome"], "succeeded")

    def test_process_lifecycle_is_recorded(self):
        stream = self.make_stream()
        stream.process_started(123, 123)
        stream.process_exited(0)
        stream.process_crashed("TimeoutExpired")
        kinds = [item["kind"] for item in stream.durable_events()]
        self.assertEqual(kinds, ["agent_process_started",
                                 "agent_process_exited",
                                 "agent_process_crashed"])

    def test_event_array_is_bounded(self):
        stream = self.make_stream()
        for index in range(300):
            stream._durable("tool_call_progress", {
                "tool_call_id": "c{}".format(index),
                "message": "x" * 200,
            })
        events = stream.durable_events()
        self.assertLessEqual(len(events), 256)
        total = sum(len(json.dumps(item["payload"],
                                   ensure_ascii=False,
                                   separators=(",", ":")).encode("utf-8"))
                    for item in events)
        self.assertLessEqual(total, 32 * 1024)

    def test_ask_mode_forwards_turn_identity_to_the_runner(self):
        captured = {}

        def fake_run(arguments, env, timeout, **kwargs):
            captured.update(kwargs)
            return {"reply": "好的", "rationale": "", "calls": []}

        brain = {"executor": "claude_code", "permission": "ask",
                 "model": "", "base_url": "http://127.0.0.1:9",
                 "brain_token": "", "socket_path": "", "daemon_token": ""}
        with mock.patch.object(bridge, "_run_cli", side_effect=fake_run):
            document = bridge.run_full_agent(
                "prompt", brain, stream_sink=self.make_stream(),
                workspace_session="session-1", workspace_turn="turn-1")

        self.assertEqual(document["reply"], "好的")
        self.assertEqual(captured["turn_id"], "turn-1")
        self.assertEqual(captured["session_id"], "session-1")

    def test_normalize_forwards_valid_events_and_drops_bad_ones(self):
        document = {
            "result": '{"reply":"好的"}',
            "_klina_events": [
                {"kind": "tool_call_started",
                 "payload": {"tool": "light", "tool_call_id": "c1"}},
                {"kind": "", "payload": {}},
                {"kind": "tool_call_finished", "payload": "not-an-object"},
                {"kind": "agent_process_exited",
                 "payload": {"exit_code": 0}},
            ],
        }
        result = bridge.normalize_agent_result(document)
        self.assertEqual([item["kind"] for item in result["events"]],
                         ["tool_call_started", "agent_process_exited"])


if __name__ == "__main__":
    unittest.main()
