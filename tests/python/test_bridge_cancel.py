import pathlib
import sys
import time
import unittest

BRIDGE_DIR = (pathlib.Path(__file__).resolve().parents[2]
              / "tools" / "claude_agent_bridge")
sys.path.insert(0, str(BRIDGE_DIR))

import bridge  # noqa: E402


class FakeController:
    """The slice of SubprocessController that cancellation touches."""

    def __init__(self, dies_on_term=True, dies_on_kill=True):
        self.dies_on_term = dies_on_term
        self.dies_on_kill = dies_on_kill
        self.alive = True
        self.pid = 4242
        self.pgid = 4242
        self.terminate_calls = 0
        self.kill_calls = 0
        self.term_at = None
        self.kill_at = None

    def terminate(self):
        self.terminate_calls += 1
        self.term_at = time.monotonic()
        if self.dies_on_term:
            self.alive = False

    def kill(self):
        self.kill_calls += 1
        self.kill_at = time.monotonic()
        if self.dies_on_kill:
            self.alive = False

    def poll(self):
        return None if self.alive else 0

    def group_alive(self):
        return self.alive


class TurnRegistryTest(unittest.TestCase):
    def setUp(self):
        bridge._TURN_REGISTRY.clear()
        self._grace = bridge._TURN_CANCEL_TERM_GRACE_S
        self._kill_wait = bridge._TURN_CANCEL_KILL_WAIT_S
        bridge._TURN_CANCEL_TERM_GRACE_S = 0.02
        bridge._TURN_CANCEL_KILL_WAIT_S = 0.05

    def tearDown(self):
        bridge._TURN_REGISTRY.clear()
        bridge._TURN_CANCEL_TERM_GRACE_S = self._grace
        bridge._TURN_CANCEL_KILL_WAIT_S = self._kill_wait

    def test_duplicate_turn_is_refused(self):
        entry = bridge._register_turn("turn-a", "task-a", "s1")
        self.assertIsNotNone(entry)
        self.assertIsNone(bridge._register_turn("turn-a"))
        self.assertEqual(bridge._active_turn_count(), 1)
        bridge._unregister_turn("turn-a", entry)
        self.assertEqual(bridge._active_turn_count(), 0)
        # After release the same id is usable again (a retried turn).
        self.assertIsNotNone(bridge._register_turn("turn-a"))

    def test_unregister_only_removes_the_matching_entry(self):
        first = bridge._register_turn("turn-a")
        bridge._unregister_turn("turn-a", first)
        second = bridge._register_turn("turn-a")
        bridge._unregister_turn("turn-a", first)  # stale entry must not win
        self.assertIn("turn-a", bridge._TURN_REGISTRY)
        bridge._unregister_turn("turn-a", second)

    def test_cancel_before_spawn_is_remembered(self):
        bridge._register_turn("turn-a", "task-a")
        result = bridge.request_turn_cancel("turn-a", reason="user")
        self.assertTrue(result["accepted"])
        self.assertTrue(result["cancelled"])
        self.assertEqual(result["state"], "pending_spawn")
        self.assertTrue(bridge._cancel_requested("turn-a"))

        controller = FakeController()
        self.assertFalse(bridge._attach_controller("turn-a", controller))
        self.assertEqual(controller.terminate_calls, 0)

    def test_cancel_unknown_turn_is_reported_as_unknown(self):
        result = bridge.request_turn_cancel("turn-missing")
        self.assertFalse(result["accepted"])
        self.assertFalse(result["cancelled"])
        self.assertEqual(result["state"], "unknown")

    def test_cancel_sends_sigterm_and_does_not_escalate(self):
        bridge._register_turn("turn-a", "task-a")
        controller = FakeController(dies_on_term=True)
        self.assertTrue(bridge._attach_controller("turn-a", controller))

        result = bridge.request_turn_cancel("turn-a", reason="user")
        self.assertTrue(result["accepted"])
        self.assertTrue(result["cancelled"])
        self.assertEqual(result["pid"], 4242)
        self.assertEqual(result["pgid"], 4242)
        self.assertEqual(result["state"], "cancelled")
        self.assertTrue(result["sigterm_sent"])
        self.assertFalse(result["escalated"])
        self.assertEqual(controller.terminate_calls, 1)
        self.assertEqual(controller.kill_calls, 0)

    def test_cancel_escalates_to_sigkill(self):
        bridge._register_turn("turn-a", "task-a")
        controller = FakeController(dies_on_term=False, dies_on_kill=True)
        bridge._attach_controller("turn-a", controller)

        result = bridge.request_turn_cancel("turn-a")
        self.assertEqual(result["state"], "cancelled")
        self.assertTrue(result["escalated"])
        self.assertEqual(controller.terminate_calls, 1)
        self.assertEqual(controller.kill_calls, 1)
        self.assertGreaterEqual(controller.kill_at, controller.term_at)

    def test_cancel_times_out_when_the_group_survives(self):
        bridge._register_turn("turn-a")
        controller = FakeController(dies_on_term=False, dies_on_kill=False)
        bridge._attach_controller("turn-a", controller)

        result = bridge.request_turn_cancel("turn-a")
        self.assertEqual(result["state"], "kill_timeout")
        self.assertTrue(result["escalated"])
        self.assertEqual(controller.kill_calls, 1)

    def test_cancel_is_idempotent(self):
        bridge._register_turn("turn-a")
        controller = FakeController(dies_on_term=True)
        bridge._attach_controller("turn-a", controller)
        first = bridge.request_turn_cancel("turn-a")
        second = bridge.request_turn_cancel("turn-a")
        self.assertTrue(first["cancelled"] and second["cancelled"])
        self.assertEqual(second["state"], "cancelled")
        self.assertEqual(controller.terminate_calls, 2)


if __name__ == "__main__":
    unittest.main()
