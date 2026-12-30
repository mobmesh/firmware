"""The T1000-E portal's LR1110 duty cycle: every portal path that reached the chip over SPI has its guard, checked in the source since CI has no LR1110."""
import re
import unittest
from pathlib import Path

import yaml

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
PATCH = REPO_ROOT / "mods" / "shim" / "patches" / "0001_mod-hook-points.patch"
GENERATOR = REPO_ROOT / "scripts" / "generate-board-config.py"
PORTAL = REPO_ROOT / "portal" / "files" / "examples" / "portal"
CORE = REPO_ROOT / "mods" / "core" / "files" / "src" / "helpers"


def added(path):
    """Lines the shim patch adds to one upstream file."""
    out, current = [], None
    for line in PATCH.read_text().splitlines():
        if line.startswith("+++ b/"):
            current = line[6:]
        elif current == path and line.startswith("+") and not line.startswith("+++"):
            out.append(line[1:])
    return "\n".join(out)


def hunk(path):
    """The raw patch text for one upstream file, context lines included."""
    return PATCH.read_text().split("+++ b/" + path + "\n")[1].split("diff --git")[0]


def function(text, signature):
    """The body of the first function whose definition starts with signature, braces balanced."""
    start = text.index(signature)
    depth, i = 0, text.index("{", start)
    while True:
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
        i += 1


class PortalLrSpiGuardTestCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.lr = added("src/helpers/radiolib/CustomLR1110Wrapper.h")
        cls.base_cpp = added("src/helpers/radiolib/RadioLibWrappers.cpp")
        cls.base_h = added("src/helpers/radiolib/RadioLibWrappers.h")
        cls.main = (PORTAL / "main.cpp").read_text()
        cls.rxdc = (PORTAL / "PortalRxdc.cpp").read_text()

    def test_t1000e_builds_the_duty_cycle(self):
        targets = yaml.safe_load((REPO_ROOT / "portal" / "targets.yaml").read_text())["targets"]
        t1000e = next(t for t in targets if t["board"] == "t1000e")
        self.assertIn("-D PORTAL_RXDC", t1000e["build_flags"])
        self.assertNotIn("-D MOBMESH_HAS_SX1262", t1000e["build_flags"])
        self.assertIn("#if defined(PORTAL_RXDC) && (defined(MOBMESH_HAS_SX1262) || defined(USE_LR1110))", self.rxdc)

    def test_get_current_rssi_uses_the_pause_window(self):
        body = function(self.main, "float onGetCurrentRssi()")
        self.assertIn("if (!portalRxdcArmed()) return radio_driver.getCurrentRSSI();", body)
        self.assertIn("coreRadioRssiNow(&rssi)", body)

    def test_is_channel_busy_and_rssi_try_skip_a_sleeping_chip(self):
        # KISS IsChannelBusy, TX_WAIT_CLEAR and core's coreRadioRssiTry all reach isReceivingPacket.
        self.assertIn("   bool isReceivingPacket() override {\n+    if (modRxMode(MOD_RX_ASLEEP, _radio)) return false;", hunk("src/helpers/radiolib/CustomLR1110Wrapper.h"))
        self.assertIn("modRadioRxArriving()", (CORE / "CoreRadioScan.cpp").read_text())

    def test_airtime_needs_no_spi(self):
        # KISS GetAirtime and both TX timeouts: the base estimate from cached settings, the LR1110 path through CoreLr.
        self.assertIn("return modRadioRawAirtimeUs(len_bytes) / 1000;", self.base_cpp)
        lr_block = re.search(r"#elif defined\(USE_LR1110\)\n(.*?)\n#else\n", GENERATOR.read_text(), re.S).group(1)
        self.assertIn("coreLrAirtimeUs(radio, (size_t)len)", lr_block)
        self.assertNotIn("getTimeOnAir", lr_block)
        self.assertIn("getEstAirtimeFor", "\n".join(PATCH.read_text().splitlines()))
        self.assertNotIn("getEstAirtimeFor", self.lr)   # the wrapper's 200 ms floor stays upstream's, over the base estimate

    def test_last_rssi_and_snr_come_from_the_read_cache(self):
        # pollRadioRx after recvRaw and companionFill on every app request.
        self.assertIn("float getLastRSSI() const override { return modLastRssi(); }", self.lr)
        self.assertIn("float getLastSNR() const override { return modLastSnr(); }", self.lr)
        self.assertIn("modRxPacketRead(_radio->getRSSI(), _radio->getSNR());", self.base_cpp)

    def test_packet_waiting_stops_the_cycle_before_any_read(self):
        loop = function(self.main, "void loop()")
        self.assertLess(loop.index("portalRxdcPacketWaiting();"), loop.index("pollRadioRx();"))
        self.assertIn("len = modRadioRxDone() ? _radio->getPacketLength() : 0;", self.base_cpp)

    def test_boosted_gain_tx_power_and_settings_stop_the_cycle(self):
        self.assertIn("if (!rxdcWindowOpen()) return false;", function(self.main, "bool onSetRxBoostedGain(bool enable)"))
        self.assertIn("if (modRxQuiesce(_radio)) rxToIdle();", self.lr)
        # SetTxPower: the LR1110 wrapper keeps the base setter, which quiesces first.
        self.assertNotIn("setTxPower", self.lr)
        self.assertIn("if (modRxQuiesce(_radio)) rxToIdle();", self.base_cpp)
        # SetRadio: standby, then the owner hears the settings change.
        self.assertIn("    idle();  // standby while reconfiguring; the next recvRaw() restarts Rx\n    modRxMode(MOD_RX_PARAMS, _radio);", self.lr)
        self.assertIn(" void RadioLibWrapper::idle() {\n+  modRxMode(MOD_RX_STOP, _radio);\n   _radio->standby();", hunk("src/helpers/radiolib/RadioLibWrappers.cpp"))

    def test_power_off_wakes_the_chip_first(self):
        self.assertIn("virtual void powerOff() { modRxQuiesce(_radio); _radio->sleep(); }", self.base_h)
        self.assertNotIn("powerOff", self.lr)
        loop = function(self.main, "void loop()")
        self.assertLess(loop.index("radio_driver.powerOff();"), loop.index("board.powerOff();"))

    def test_radio2_scan_and_cad_paths(self):
        self.assertIn("if (modRxMode(MOD_RX_ARMED, nullptr)) return false;", function((CORE / "CoreRadioChannels.cpp").read_text(), "bool modRadioCanRetune()"))
        self.assertIn("!modRxMode(MOD_RX_ASLEEP, _radio) && getCurrentRSSI()", self.base_cpp)
        self.assertIn(" int16_t RadioLibWrapper::performChannelScan() {\n+  modRxMode(MOD_RX_STOP, _radio);\n   return _radio->scanChannel();", hunk("src/helpers/radiolib/RadioLibWrappers.cpp"))
        lr_block = re.search(r"#elif defined\(USE_LR1110\)\n(.*?)\n#else\n", GENERATOR.read_text(), re.S).group(1)
        self.assertIn("bool  modRadioScanAvailable()          {{ return false; }}", lr_block)

    def test_lr1110_owner_never_sends_spi_to_a_chip_that_did_not_wake(self):
        lr = self.rxdc[self.rxdc.index("class Lr1110Radio"):self.rxdc.index("static Lr1110Radio radio_io;")]
        arm = function(lr, "int16_t arm(uint32_t rx_us, uint32_t sleep_us) override")
        self.assertTrue(arm.split("\n")[2].strip().startswith("if (!wake()) return"), arm)
        stop = function(lr, "void stop() override")
        self.assertIn("if (!wake()) return;", stop.split("\n")[1])
        self.assertNotIn("clearIrq", stop)   # the RX-done gate still reads the flags
        self.assertIn("rxdcGeometryLr11x0(", lr)
        self.assertIn("modRadioTransmitting()", lr)
        # No AGC guard or AGC reset reads on the LR1110 status path.
        status = function(self.rxdc, "void portalRxdcStatus(portal::RxdcStatus* out)")
        self.assertIn("#if defined(MOBMESH_HAS_SX1262)\n  out->agc_max_us = sx126xAgcMaxUs();", status)

    def test_stuck_busy_resets_the_radio_from_the_loop(self):
        self.assertIn("watchBusy(now);", function(self.rxdc, "int16_t portalRxdcRxMode(ModRxEvent event, PhysicalLayer* radio)"))
        self.assertIn("if (portalRxdcTakeReset()) radioRecover();", function(self.main, "void loop()"))
        recover = function(self.main, "static void radioRecover()")
        for step in ("radio_init();", "radio_driver.setParams(", "radio_driver.setTxPower(", "radio_driver.setRxBoostedGainMode(boosted);"):
            self.assertIn(step, recover)
        self.assertLess(recover.index("getRxBoostedGainMode()"), recover.index("radio_init();"))

    def test_set_rx_duty_cycle_refuses_the_timeout_on_lr11x0(self):
        body = self.main[self.main.index("case portal::CMD_SET_RXDC:"):self.main.index("case portal::CMD_SET_AGC_GUARD:")]
        self.assertIn("portal::rxdcSetParse(data, len, &mode, &flags, portalRxdcFlagsKnown())", body)
        known = function(self.rxdc, "uint8_t portalRxdcFlagsKnown()")
        self.assertIn("return portal::RXDC_FLAGS_KNOWN_LR11X0;", known)
        self.assertIn("cfg_flags = flags & portalRxdcFlagsKnown();", self.rxdc)


if __name__ == "__main__":
    unittest.main()
