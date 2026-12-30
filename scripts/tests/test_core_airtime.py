"""Core's cached-settings LoRa airtime equals RadioLib's SX126x and LR11x0 getTimeOnAir, with RadioLib from MOBMESH_RADIOLIB_SRC, a pinned libdeps copy or a clone."""

import glob
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
MOD = REPO_ROOT / "mods" / "core"
# RadioLib pinned by upstream repeater-v1.19.0's platformio.ini.
RADIOLIB_PIN = "7.8.1"
RADIOLIB_URL = "https://github.com/jgromes/RadioLib.git"
LIBDEPS_GLOBS = [
    "~/.cache/mobmesh/portal-build/upstream/.pio/libdeps/*/RadioLib",
    "~/git/mobmesh/*/.pio/libdeps/*/RadioLib",
]


def version_of(root):
    props = Path(root) / "library.properties"
    if not props.exists():
        return None
    m = re.search(r"^version=(\S+)", props.read_text(encoding="utf-8"), re.M)
    return m.group(1) if m else None


def find_radiolib(tmp):
    env = os.environ.get("MOBMESH_RADIOLIB_SRC")
    if env:
        return Path(env)
    for pattern in LIBDEPS_GLOBS:
        for root in sorted(glob.glob(os.path.expanduser(pattern))):
            if version_of(root) == RADIOLIB_PIN:
                return Path(root) / "src"
    if shutil.which("git") is None:
        return None
    dest = Path(tmp) / "RadioLib"
    got = subprocess.run(["git", "clone", "--quiet", "--depth", "1", "--branch", RADIOLIB_PIN, RADIOLIB_URL, str(dest)],
                         capture_output=True, text=True)
    return dest / "src" if got.returncode == 0 else None


@unittest.skipIf(shutil.which("g++") is None, "g++ not available")
class CoreAirtimeHostTestCase(unittest.TestCase):
    def test_airtime_matches_radiolib(self):
        with tempfile.TemporaryDirectory() as tmp:
            rl = find_radiolib(tmp)
            if rl is None or not (rl / "RadioLib.h").exists():
                self.skipTest(f"RadioLib {RADIOLIB_PIN} source not found and not fetchable")
            srcs = [rl / "Module.cpp", rl / "Hal.cpp", rl / "protocols" / "PhysicalLayer" / "PhysicalLayer.cpp"]
            srcs += sorted((rl / "utils").glob("*.cpp")) + sorted((rl / "modules" / "SX126x").glob("*.cpp")) + sorted((rl / "modules" / "LR11x0").glob("*.cpp"))
            binary = Path(tmp) / "test_airtime"
            built = subprocess.run(
                ["g++", "-std=c++17", "-O1", "-Wall", "-Wno-cpp", "-DRADIOLIB_GODMODE=1", "-I", str(rl),
                 "-I", str(MOD / "files" / "src"), "-o", str(binary), str(MOD / "tests" / "test_airtime.cpp")]
                + [str(s) for s in srcs],
                capture_output=True, text=True,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == "__main__":
    unittest.main()
