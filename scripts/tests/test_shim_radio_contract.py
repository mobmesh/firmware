"""Shim's radio-path contract from the 2026-12 repeater audit, checked in the patch text since CI has no upstream tree.

The FEM kept on the PA mid-send, no SPI to an armed duty cycle, and a wrap-safe first sleep.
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

    def test_no_spi_reaches_an_armed_duty_cycle(self):
        wrappers = self.added("src/helpers/radiolib/RadioLibWrappers.cpp")
        self.assertIn("return modRadioRawAirtimeUs(len_bytes) / 1000;", wrappers)
        self.assertIn("return _radio->getTimeOnAir(len_bytes) / 1000;", "\n".join(self.hunks["src/helpers/radiolib/RadioLibWrappers.cpp"][1]))
        self.assertIn("if (modRxQuiesce(_radio)) rxToIdle();", wrappers)
        sx1262 = self.added("src/helpers/radiolib/CustomSX1262Wrapper.h")
        self.assertIn("    modRxQuiesce(_radio);", sx1262)
        self.assertIn("if (modRxQuiesce(_radio)) rxToIdle();", sx1262)
        self.assertNotIn("MOD_RX_ARMED", wrappers + sx1262)
        sx126x = re.search(r"#if defined\(USE_SX1262\) \|\| defined\(USE_SX1268\)\n(.*?)\n#elif defined\(USE_LR1110\)",
                           GENERATOR.read_text(), re.S)
        self.assertIsNotNone(sx126x)
        self.assertIn("return coreSx126xAirtimeUs(radio, (size_t)len);", sx126x.group(1))
        self.assertNotIn("getTimeOnAir", sx126x.group(1))
        lr = re.search(r"#elif defined\(USE_LR1110\)\n(.*?)\n#else\n", GENERATOR.read_text(), re.S)
        self.assertIsNotNone(lr)
        self.assertIn("return coreLrAirtimeUs(radio, (size_t)len);", lr.group(1))
        self.assertNotIn("getTimeOnAir", lr.group(1))
        self.assertNotIn("ModLr", GENERATOR.read_text())

    def test_lr1110_wrapper_matches_the_sx1262_guards(self):
        path = "src/helpers/radiolib/CustomLR1110Wrapper.h"
        lr = self.added(path)
        removed = "\n".join(self.hunks[path][1])
        self.assertIn("    modRxMode(MOD_RX_PARAMS, _radio);", lr)
        self.assertIn("    if (modRxMode(MOD_RX_ASLEEP, _radio)) return false;", lr)
        self.assertIn("float getLastRSSI() const override { return modLastRssi(); }", lr)
        self.assertIn("float getLastSNR() const override { return modLastSnr(); }", lr)
        self.assertIn("getRSSI()", removed)
        self.assertIn("getSNR()", removed)
        self.assertIn("if (modRxQuiesce(_radio)) rxToIdle();", lr)
        self.assertNotIn("MOD_RX_ARMED", lr)
        base = self.added("src/helpers/radiolib/RadioLibWrappers.h")
        self.assertIn("virtual void powerOff() { modRxQuiesce(_radio); _radio->sleep(); }", base)

    def test_first_sleep_gate_is_latched(self):
        text = self.added("examples/simple_repeater/main.cpp")
        self.assertIn("modFirstSleepPassed(millis(), POWERSAVING_FIRSTSLEEP_SECS * 1000)", text)
        self.assertNotIn("millisHasNowPassed(POWERSAVING_FIRSTSLEEP_SECS", text)


if __name__ == "__main__":
    unittest.main()
