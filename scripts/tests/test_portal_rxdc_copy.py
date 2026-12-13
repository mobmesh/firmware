"""The portal's copy of the rx-duty-cycle engine, geometry and nRF52 PPI FEM gate must match the repeater mod's, include lines aside."""

import re
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
MOD = REPO_ROOT / "mods" / "rx-duty-cycle" / "files" / "src" / "helpers" / "rx_duty_cycle"
PORTAL = REPO_ROOT / "portal" / "files" / "examples" / "portal" / "core" / "rxdc"
FILES = ("RxdcEngine.h", "RxdcEngine.cpp", "RxdcGeometry.h", "RxdcGeometry.cpp")
PPI_START = "#if defined(RXDC_FEM_PPI)\n// GPIOTE and PPI"
PPI_END = "static void femBoot() {}\n#endif\n"
MOD_INCLUDE = re.compile(r'#include <helpers/rx_duty_cycle/([A-Za-z]+\.h)>')


class PortalRxdcCopyTestCase(unittest.TestCase):
    def test_copies_match(self):
        for name in FILES:
            with self.subTest(name=name):
                mod = MOD_INCLUDE.sub(r'#include "\1"', (MOD / name).read_text())
                portal = (PORTAL / name).read_text()
                self.assertEqual(portal, mod, f"portal/…/core/rxdc/{name} drifted from mods/rx-duty-cycle; change both together")

    def test_ppi_gate_matches(self):
        def block(path):
            text = path.read_text()
            start = text.index(PPI_START)
            return text[start:text.index(PPI_END, start) + len(PPI_END)]
        mod = block(MOD / "RxDutyCycleIntegration.cpp")
        portal = block(PORTAL.parent.parent / "PortalRxdc.cpp")
        self.assertEqual(portal, mod, "portal PortalRxdc.cpp's nRF52 PPI gate drifted from mods/rx-duty-cycle; change both together")


if __name__ == "__main__":
    unittest.main()
