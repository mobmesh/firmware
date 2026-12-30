"""Compile and run rx-duty-cycle's host tests; the geometry and the engine are pure, so the shipping files compile on the host unchanged."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
MOD = REPO_ROOT / "mods" / "rx-duty-cycle"
SOURCES = MOD / "files" / "src" / "helpers" / "rx_duty_cycle"


@unittest.skipIf(shutil.which("g++") is None, "g++ not available")
class RxDutyCycleHostTestCase(unittest.TestCase):
    def run_case(self, test_name, *source_names):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / test_name
            built = subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-Werror", "-I", str(MOD / "files" / "src"),
                 "-o", str(binary), str(MOD / "tests" / f"{test_name}.cpp"), *[str(SOURCES / name) for name in source_names]],
                capture_output=True, text=True,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_geometry(self):
        self.run_case("test_geometry", "RxdcGeometry.cpp")

    def test_engine(self):
        self.run_case("test_engine", "RxdcEngine.cpp", "RxdcGeometry.cpp")


ARMS = (SOURCES / "RxDutyCycleIntegration.cpp", REPO_ROOT / "portal" / "files" / "examples" / "portal" / "PortalRxdc.cpp")
ARM_START = "  int16_t arm(uint32_t rx_us, uint32_t sleep_us) override {\n"
SWITCH_RX = "r->getMod()->setRfSwitchState(Module::MODE_RX);"


class RxDutyCycleRfSwitchTestCase(unittest.TestCase):
    """RadioLib's standby() drives an RXEN/TXEN switch idle and startReceiveDutyCycle never sets it back, so arm() must."""

    def arm_statements(self, path):
        text = path.read_text()
        start = text.index(ARM_START) + len(ARM_START)
        body = text[start:text.index("\n  }\n", start)]
        return [line.strip() for line in body.splitlines() if line.strip() and not line.strip().startswith("//")]

    def test_switch_selects_receive_right_before_the_duty_cycle_starts(self):
        for path in ARMS:
            with self.subTest(path=path.relative_to(REPO_ROOT)):
                statements = self.arm_statements(path)
                start = next(i for i, s in enumerate(statements) if "startReceiveDutyCycle(" in s)
                self.assertEqual(statements[start - 1], SWITCH_RX)
                self.assertEqual(sum(SWITCH_RX in s for s in statements), 1)


if __name__ == "__main__":
    unittest.main()
