"""Source contracts for the native owner command drain."""

from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[2]


class OwnerCommandWorldBudgetTests(unittest.TestCase):
    def test_world_hook_bounds_fifo_dispatch_and_leaves_backlog_cancellable(self):
        source = (ROOT / "src/AzerothFriendBotQueue.cpp").read_text(encoding="utf-8")
        drain = source.split("void DrainOnWorldUpdate()", 1)[1].split("void PurgeForGuid(", 1)[0]
        self.assertIn("processed < kMaxCommandsPerUpdate", drain)
        self.assertIn("processed && std::chrono::steady_clock::now() >= deadline", drain)
        self.assertNotIn("swap(gQueue)", drain)
        self.assertRegex(
            drain,
            r"gQueue\.front\(\)\);\s+gQueue\.pop_front\(\);\s+}\s+Player\* issuer",
        )


if __name__ == "__main__":
    unittest.main()
