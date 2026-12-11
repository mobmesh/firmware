"""The RadioLib contract check finds a missing member, a dropped GODMODE flag and a clean pin."""
import importlib.util
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parent.parent / "check_radiolib_contracts.py"
spec = importlib.util.spec_from_file_location("check_radiolib_contracts", SCRIPT)
crc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(crc)

SX126X = """class SX126x {
    uint8_t bandwidth = 0;
    float freqMHz = 0;
    uint8_t spreadingFactor = 0, codingRate = 0, ldrOptimize = 0, crcTypeLoRa = 0, headerType = 0;
    uint16_t preambleLengthLoRa = 0;
    float bandwidthKhz = 0;
    size_t implicitLen = 0;
    uint8_t invertIQEnabled = 0;
};"""


def radiolib(root, drop=None):
    files = {
        "src/hal/Arduino/ArduinoHal.h": "    SPIClass* spi = NULL;\n",
        "src/Module.h": "    RadioLibHal* hal = NULL;\n",
        "src/modules/SX126x/SX126x.h": SX126X,
        "src/modules/LR11x0/LR_common.h": SX126X,
    }
    for rel, text in files.items():
        if drop:
            text = text.replace(drop, drop + "Renamed")
        path = Path(root) / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)


class RadioLibContractsTestCase(unittest.TestCase):
    def test_all_present(self):
        with tempfile.TemporaryDirectory() as tmp:
            radiolib(tmp)
            self.assertEqual(crc.check(tmp), [])

    def test_renamed_member_is_reported(self):
        with tempfile.TemporaryDirectory() as tmp:
            radiolib(tmp, drop="codingRate")
            missing = crc.check(tmp)
            self.assertEqual(len(missing), 2)
            self.assertIn("codingRate", missing[0])

    def test_renamed_bus_is_reported(self):
        with tempfile.TemporaryDirectory() as tmp:
            radiolib(tmp, drop="spi")
            self.assertTrue(any("`spi`" in m for m in crc.check(tmp)))

    def test_pin_and_godmode(self):
        with tempfile.TemporaryDirectory() as tmp:
            ini = Path(tmp) / "platformio.ini"
            ini.write_text("lib_deps =\n  jgromes/RadioLib @ 7.8.1\nbuild_flags = -w -DRADIOLIB_GODMODE=1\n")
            self.assertEqual(crc.pin_of(tmp), ("7.8.1", True))
            ini.write_text("lib_deps =\n  jgromes/RadioLib @ 7.9.0\nbuild_flags = -w\n")
            self.assertEqual(crc.pin_of(tmp), ("7.9.0", False))


if __name__ == "__main__":
    unittest.main()
