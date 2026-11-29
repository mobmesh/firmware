"""Compile and run media-mesh's host tests.

MediaMeshProfile.cpp is pure arithmetic and text, with no radio, clock or storage, so the
shipping source compiles on the host unchanged and the timing rules are checked against what ships.
"""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
MOD = REPO_ROOT / "mods" / "media-mesh"


@unittest.skipIf(shutil.which("g++") is None, "g++ not available")
class MediaMeshHostTestCase(unittest.TestCase):
    def test_profile_host_cases(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "test_media_mesh"
            built = subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-I", str(MOD / "files" / "src"), "-o", str(binary),
                 str(MOD / "tests" / "test_media_mesh.cpp"),
                 str(MOD / "files" / "src" / "helpers" / "media_mesh" / "MediaMeshProfile.cpp")],
                capture_output=True, text=True,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == "__main__":
    unittest.main()
