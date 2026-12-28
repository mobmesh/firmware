import argparse
import importlib.util
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPT_PATH = Path(__file__).resolve().parent.parent / "generate-board-config.py"
spec = importlib.util.spec_from_file_location("generate_board_config_composition", SCRIPT_PATH)
gbc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gbc)


class RealCompositionTestCase(unittest.TestCase):
    def compose(self, mods):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        upstream = Path(temp.name)
        gbc.cmd_compose_mods(argparse.Namespace(upstream=str(upstream), mods=mods))
        return (
            (upstream / "src/helpers/ModHooks.cpp").read_text(),
            (upstream / "src/helpers/esp32/CommonCliMods.cpp").read_text(),
        )

    def test_shipped_target_order_matches_existing_behavior(self):
        hooks, cli = self.compose("shim,hotspot-ota,timing-safety,power-guard")
        self.assertLess(hooks.index("hotspotOtaLoop();"), hooks.index("powerGuardLoop();"))
        # hotspot-ota must reach the CLI first: power-guard consumes poweroff/shutdown
        # unconditionally, so the OTA interlock would never see them from behind it.
        self.assertLess(cli.index("hotspotOtaHandleCli"), cli.index("powerGuardHandleCli"))
        self.assertIn("if (!hotspotOtaRadioInit(build_id)) return false;", hooks)
        self.assertIn("powerGuardBeforeRadioInit();", hooks)

    def test_selecting_a_mod_only_adds_its_calls(self):
        base_hooks, base_cli = self.compose("shim,timing-safety")
        ota_hooks, ota_cli = self.compose("shim,hotspot-ota,timing-safety")
        power_hooks, power_cli = self.compose("shim,timing-safety,power-guard")

        self.assertNotIn("hotspotOta", base_hooks + base_cli)
        self.assertNotIn("powerGuard", base_hooks + base_cli)
        self.assertIn("hotspotOta", ota_hooks + ota_cli)
        self.assertNotIn("powerGuard", ota_hooks + ota_cli)
        self.assertIn("powerGuard", power_hooks + power_cli)
        self.assertNotIn("hotspotOta", power_hooks + power_cli)
        self.assertIn("if (!modBoardRadioInit()) return false;", power_hooks)

    def test_before_deep_sleep_lists_only_selected_mods(self):
        expected = {
            "shim,hotspot-ota,timing-safety,power-guard": "  powerGuardBeforeDeepSleep();\n",
            "shim,hotspot-ota,timing-safety": "",
            "shim,timing-safety,power-guard": "  powerGuardBeforeDeepSleep();\n",
            "shim,timing-safety": "",
        }
        for mods, body in expected.items():
            with self.subTest(mods=mods):
                hooks, _ = self.compose(mods)
                self.assertIn("void modBeforeDeepSleep() {\n" + body + "}\n", hooks)

    def test_poweroff_falls_back_to_a_refusal_after_every_mod(self):
        root = SCRIPT_PATH.parent.parent
        for mods in ("shim,core,timing-safety", "shim,core,hotspot-ota,timing-safety,power-guard"):
            with self.subTest(mods=mods):
                _, cli = self.compose(mods)
                last = cli.rfind("HandleCli(context, command, reply)")
                self.assertEqual(cli.rfind("if (coreHandleCli(context, command, reply)) return true;"),
                                 last - len("if (core"))
                self.assertLess(last, cli.index("  return false;\n}"))
        core = (root / "mods/core/files/src/helpers/CoreCli.cpp").read_text()
        self.assertIn('"ERR: poweroff not available in this build"', core)
        self.assertIn('"%s (%s) + MobMesh (%s)"', core)
        # Core answers after every mod, so its priority stays below all of theirs.
        priorities = {}
        for path in (root / "mods").glob("*/mod.yaml"):
            match = re.search(r"cli:\s*\n\s*handler: \S+\n(?:\s*#.*\n)*\s*priority: (-?\d+)", path.read_text())
            if match:
                priorities[path.parent.name] = int(match.group(1))
        self.assertEqual(min(priorities, key=priorities.get), "core", priorities)

    def test_generation_is_byte_deterministic(self):
        first = self.compose("shim,hotspot-ota,timing-safety,power-guard")
        second = self.compose("shim,hotspot-ota,timing-safety,power-guard")
        self.assertEqual(first, second)

    def test_feature_patches_no_longer_exist(self):
        root = SCRIPT_PATH.parent.parent
        self.assertEqual(list((root / "mods/hotspot-ota/patches").glob("*")), [])
        self.assertEqual(list((root / "mods/power-guard/patches").glob("*")), [])

    def test_aggregate_sources_are_generated_only(self):
        root = SCRIPT_PATH.parent.parent
        outputs = gbc.composition_outputs(["shim"])
        for output in outputs.values():
            self.assertFalse((root / "mods/shim/files" / output).exists())


class InvalidCompositionTestCase(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.original_root = gbc.REPO_ROOT
        gbc.REPO_ROOT = self.root
        self.addCleanup(self.restore)
        self.write_manifest("shim", "name: shim\ncomposition:\n  outputs:\n    hooks: src/helpers/ModHooks.cpp\n    cli: src/helpers/esp32/CommonCliMods.cpp\n")

    def restore(self):
        gbc.REPO_ROOT = self.original_root
        self.temp.cleanup()

    def write_manifest(self, mod, text):
        path = self.root / "mods" / mod / "mod.yaml"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def write_header(self, mod, text):
        path = self.root / "mods" / mod / "files/src/helpers/TestIntegration.h"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def integration(self, symbol="testRadioInit", phase="radio_init_policy"):
        return (
            "name: feature\n"
            "integration:\n"
            "  header: helpers/TestIntegration.h\n"
            "  hooks:\n"
            f"    {phase}: {symbol}\n"
        )

    def test_two_radio_policies_are_rejected(self):
        self.write_header("first", "bool firstRadio(const char*);\n")
        self.write_manifest("first", self.integration("firstRadio").replace("name: feature", "name: first"))
        self.write_header("second", "bool secondRadio(const char*);\n")
        self.write_manifest("second", self.integration("secondRadio").replace("name: feature", "name: second"))
        with self.assertRaisesRegex(ValueError, "radio_init_policy is exclusive"):
            gbc.load_integrations(["first", "second"])

    def test_two_rx_mode_owners_are_rejected(self):
        self.write_header("first", "int16_t firstRx(ModRxEvent, PhysicalLayer*);\n")
        self.write_manifest("first", self.integration("firstRx", "rx_mode").replace("name: feature", "name: first"))
        self.write_header("second", "int16_t secondRx(ModRxEvent, PhysicalLayer*);\n")
        self.write_manifest("second", self.integration("secondRx", "rx_mode").replace("name: feature", "name: second"))
        with self.assertRaisesRegex(ValueError, "rx_mode is exclusive"):
            gbc.load_integrations(["first", "second"])

    def test_rx_mode_owner_receives_every_event(self):
        self.write_header("feature", "int16_t featureRx(ModRxEvent, PhysicalLayer*);\n")
        self.write_manifest("feature", self.integration("featureRx", "rx_mode"))
        hooks = gbc.render_mod_hooks(gbc.load_integrations(["feature"]))
        self.assertIn("return featureRx(event, radio);", hooks)
        self.assertNotIn("MOD_RX_PASS :", hooks)

    def test_unknown_phase_is_rejected(self):
        self.write_header("feature", "void testHook();\n")
        self.write_manifest("feature", self.integration("testHook", "unknown_phase"))
        with self.assertRaisesRegex(ValueError, "unknown integration phase"):
            gbc.load_integrations(["feature"])

    def test_symbol_must_be_declared_in_header(self):
        self.write_header("feature", "bool anotherSymbol();\n")
        self.write_manifest("feature", self.integration())
        with self.assertRaisesRegex(ValueError, "is not declared"):
            gbc.load_integrations(["feature"])

    def test_existing_output_is_not_overwritten(self):
        upstream = self.root / "upstream"
        output = upstream / "src/helpers/ModHooks.cpp"
        output.parent.mkdir(parents=True)
        output.write_text("upstream\n")
        with self.assertRaises(FileExistsError):
            gbc.cmd_compose_mods(argparse.Namespace(upstream=str(upstream), mods="shim"))


class SleepDeadlineCompositionTestCase(unittest.TestCase):
    """modSleepDeadlineMs: the least of the sleep_deadline hooks, 0 while a sleep_busy hook is busy, UINT32_MAX with none."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.original_root = gbc.REPO_ROOT
        gbc.REPO_ROOT = self.root
        self.addCleanup(self.restore)

    def restore(self):
        gbc.REPO_ROOT = self.original_root
        self.temp.cleanup()

    def mod(self, name, hooks):
        header = "".join(
            f"uint32_t {symbol}();\n" if phase == "sleep_deadline" else f"bool {symbol}();\n"
            for phase, symbol in hooks.items())
        path = self.root / "mods" / name / "files/src/helpers" / f"{name}.h"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(header)
        lines = "".join(f"    {phase}: {symbol}\n" for phase, symbol in hooks.items())
        (self.root / "mods" / name / "mod.yaml").write_text(
            f"name: {name}\nintegration:\n  header: helpers/{name}.h\n  hooks:\n{lines}")

    def function(self, hooks, name):
        match = re.search(r"^(uint32_t|bool) " + name + r"\(\) \{\n.*?^\}\n", hooks, re.S | re.M)
        self.assertIsNotNone(match, name)
        return match.group(0)

    def compose(self, mods):
        return gbc.render_mod_hooks(gbc.load_integrations(mods))

    def test_no_deadline_hooks_means_nothing_pending(self):
        self.mod("plain", {"loop": "plainLoop"})
        body = self.function(self.compose(["plain"]), "modSleepDeadlineMs")
        self.assertEqual(body, "uint32_t modSleepDeadlineMs() {\n  if (modSleepBusy()) return 0;\n  return UINT32_MAX;\n}\n")

    def test_one_deadline_hook(self):
        self.mod("one", {"sleep_deadline": "oneDeadlineMs"})
        body = self.function(self.compose(["one"]), "modSleepDeadlineMs")
        self.assertIn("  if ((next = oneDeadlineMs()) < ms) ms = next;\n", body)
        self.assertIn("  if (modSleepBusy()) return 0;\n", body)

    def test_many_deadline_hooks_in_mod_order(self):
        self.mod("first", {"sleep_deadline": "firstDeadlineMs"})
        self.mod("second", {"sleep_deadline": "secondDeadlineMs", "sleep_busy": "secondBusy"})
        self.mod("third", {"sleep_deadline": "thirdDeadlineMs"})
        hooks = self.compose(["first", "second", "third"])
        body = self.function(hooks, "modSleepDeadlineMs")
        self.assertLess(body.index("firstDeadlineMs"), body.index("secondDeadlineMs"))
        self.assertLess(body.index("secondDeadlineMs"), body.index("thirdDeadlineMs"))
        self.assertIn("return secondBusy();", self.function(hooks, "modSleepBusy"))

    def test_two_mods_may_both_declare_a_deadline(self):
        self.mod("first", {"sleep_deadline": "firstDeadlineMs"})
        self.mod("second", {"sleep_deadline": "secondDeadlineMs"})
        self.assertEqual(len([i for i in gbc.load_integrations(["first", "second"]) if "sleep_deadline" in i["hooks"]]), 2)

    @unittest.skipIf(shutil.which("g++") is None, "g++ not available")
    def test_generated_function_returns_the_minimum(self):
        self.mod("first", {"sleep_deadline": "firstDeadlineMs"})
        self.mod("second", {"sleep_deadline": "secondDeadlineMs", "sleep_busy": "secondBusy"})
        self.mod("third", {"sleep_deadline": "thirdDeadlineMs"})
        hooks = self.compose(["first", "second", "third"])
        program = (
            "#include <stdint.h>\n#include <stdio.h>\n"
            "static uint32_t a, b, c; static bool busy;\n"
            "uint32_t firstDeadlineMs() { return a; }\nuint32_t secondDeadlineMs() { return b; }\n"
            "uint32_t thirdDeadlineMs() { return c; }\nbool secondBusy() { return busy; }\n"
            + self.function(hooks, "modSleepBusy") + self.function(hooks, "modSleepDeadlineMs") +
            "static int fails;\n"
            "static void expect(uint32_t x, uint32_t y, uint32_t z, bool bz, uint32_t want) {\n"
            "  a = x; b = y; c = z; busy = bz;\n"
            "  uint32_t got = modSleepDeadlineMs();\n"
            "  if (got != want) { printf(\"%u %u %u %d: got %u want %u\\n\", x, y, z, bz, got, want); fails++; }\n"
            "}\n"
            "int main() {\n"
            "  expect(UINT32_MAX, UINT32_MAX, UINT32_MAX, false, UINT32_MAX);\n"
            "  expect(500, UINT32_MAX, UINT32_MAX, false, 500);\n"
            "  expect(UINT32_MAX, 30, UINT32_MAX, false, 30);\n"
            "  expect(9000, 7000, 8000, false, 7000);\n"
            "  expect(9000, 7000, 0, false, 0);\n"
            "  expect(9000, 7000, 8000, true, 0);\n"
            "  return fails;\n"
            "}\n")
        source = self.root / "deadline.cpp"
        binary = self.root / "deadline"
        source.write_text(program)
        built = subprocess.run(["g++", "-std=c++17", "-Wall", "-Werror", "-o", str(binary), str(source)],
                               capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr)
        ran = subprocess.run([str(binary)], capture_output=True, text=True)
        self.assertEqual(ran.returncode, 0, ran.stdout)

    def test_shipped_mods_declare_their_deadlines(self):
        gbc.REPO_ROOT = self.original_root
        integrations = gbc.load_integrations(["shim", "core", "try-settings", "power-guard", "sync-settings",
                                              "diag-reports", "direct-retry", "rx-duty-cycle"])
        deadlines = [i["hooks"]["sleep_deadline"]["symbol"] for i in integrations if "sleep_deadline" in i["hooks"]]
        busy = [i["hooks"]["sleep_busy"]["symbol"] for i in integrations if "sleep_busy" in i["hooks"]]
        self.assertEqual(deadlines, ["coreSleepDeadlineMs", "trySetSleepDeadlineMs", "syncSleepDeadlineMs",
                                     "diagReportsSleepDeadlineMs", "directRetrySleepDeadlineMs"])
        self.assertEqual(busy, ["diagReportsSleepBusy"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
