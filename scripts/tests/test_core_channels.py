"""Compile and run core's radio host tests: two channels, ULP plan, guarded restart, floor readings and the first-sleep gate.

CoreRadioChannels.cpp reaches the radio only through the shim's raw primitives, so the
shipping source compiles on the host against a fake radio.
"""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
MOD = REPO_ROOT / "mods" / "core"
SHIM = REPO_ROOT / "mods" / "shim"


@unittest.skipIf(shutil.which("g++") is None, "g++ not available")
class CoreChannelsHostTestCase(unittest.TestCase):
    def test_channels_host_cases(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "test_channels"
            built = subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-I", str(MOD / "files" / "src"), "-I", str(SHIM / "files" / "src"),
                 "-o", str(binary), str(MOD / "tests" / "test_channels.cpp"),
                 str(MOD / "files" / "src" / "helpers" / "CoreRadioChannels.cpp")],
                capture_output=True, text=True,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_restart_host_cases(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "test_restart"
            built = subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-I", str(MOD / "tests" / "stubs"), "-I", str(MOD / "files" / "src"),
                 "-I", str(SHIM / "files" / "src"), "-o", str(binary), str(MOD / "tests" / "test_restart.cpp"),
                 str(MOD / "files" / "src" / "helpers" / "CoreRadioRestart.cpp")],
                capture_output=True, text=True,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_restart_fuzz(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "test_restart_fuzz"
            built = subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-I", str(MOD / "tests" / "stubs_fuzz"), "-I", str(MOD / "files" / "src"),
                 "-I", str(SHIM / "files" / "src"), "-o", str(binary), str(MOD / "tests" / "test_restart_fuzz.cpp")],
                capture_output=True, text=True,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_rssi_host_cases(self):
        rxdc = REPO_ROOT / "mods" / "rx-duty-cycle" / "files" / "src"
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "test_rssi"
            built = subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-I", str(MOD / "tests" / "stubs"), "-I", str(MOD / "files" / "src"),
                 "-I", str(SHIM / "files" / "src"), "-I", str(rxdc), "-o", str(binary), str(MOD / "tests" / "test_rssi.cpp"),
                 str(MOD / "files" / "src" / "helpers" / "CoreRadioScan.cpp"),
                 str(MOD / "files" / "src" / "helpers" / "CoreRadioRestart.cpp"),
                 str(rxdc / "helpers" / "rx_duty_cycle" / "RxdcEngine.cpp"),
                 str(rxdc / "helpers" / "rx_duty_cycle" / "RxdcGeometry.cpp")],
                capture_output=True, text=True,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_boot_host_cases(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "test_boot"
            built = subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-DESP32", "-I", str(MOD / "tests" / "stubs"), "-I", str(MOD / "files" / "src"),
                 "-I", str(SHIM / "files" / "src"), "-o", str(binary), str(MOD / "tests" / "test_boot.cpp")],
                capture_output=True, text=True,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_ulp_plan_host_cases(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "test_ulp_plan"
            built = subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-I", str(MOD / "files" / "src"), "-I", str(SHIM / "files" / "src"),
                 "-o", str(binary), str(MOD / "tests" / "test_ulp_plan.cpp"),
                 str(MOD / "files" / "src" / "helpers" / "CoreUlpPlan.cpp")],
                capture_output=True, text=True,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == "__main__":
    unittest.main()
