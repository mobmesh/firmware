"""Shim's radio-path contract from the 2026-12 repeater audit, checked in the patch text since CI has no upstream tree.

The FEM kept on the PA mid-send, and a wrap-safe first sleep.
"""
import re
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
PATCH = REPO_ROOT / "mods" / "shim" / "patches" / "0001_mod-hook-points.patch"
GENERATOR = REPO_ROOT / "scripts" / "generate-board-config.py"
FEM_VARIANTS = (
    "variants/heltec_v4/HeltecV4Board.cpp",
    "variants/heltec_tracker_v2/HeltecTrackerV2Board.cpp",
    "variants/heltec_t096/T096Board.cpp",
)


def file_hunks(text):
    """Patch text per file: {path: (added lines, removed lines)}."""
    out, current = {}, None
    for line in text.splitlines():
        if line.startswith("+++ b/"):
            current = line[6:]
            out[current] = ([], [])
        elif current and line.startswith("+") and not line.startswith("+++"):
            out[current][0].append(line[1:])
        elif current and line.startswith("-") and not line.startswith("---"):
            out[current][1].append(line[1:])
    return out


class ShimRadioContractTestCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.hunks = file_hunks(PATCH.read_text())

    def added(self, path):
        self.assertIn(path, self.hunks, f"shim no longer patches {path}")
        return "\n".join(self.hunks[path][0])

    def test_fem_stays_on_pa_mid_send(self):
        for path in FEM_VARIANTS:
            with self.subTest(path=path):
                self.assertIn("if (!modRadioTransmitting()) loRaFEMControl.setRxModeEnable();", self.added(path))
        body = re.search(r"void modFemLnaSet\(bool on\) \{\{\n(.*?)\}\}", GENERATOR.read_text(), re.S)
        self.assertIsNotNone(body)
        self.assertIn("if (!modRadioTransmitting()) board.loRaFEMControl.setRxModeEnable();", body.group(1))

    def test_first_sleep_gate_is_latched(self):
        text = self.added("examples/simple_repeater/main.cpp")
        self.assertIn("modFirstSleepPassed(millis(), POWERSAVING_FIRSTSLEEP_SECS * 1000)", text)
        self.assertNotIn("millisHasNowPassed(POWERSAVING_FIRSTSLEEP_SECS", text)


if __name__ == "__main__":
    unittest.main()
