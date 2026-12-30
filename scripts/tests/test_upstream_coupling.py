"""Mods reach upstream only from the adapter or from variant mechanism code.

Anywhere else is coupling that breaks silently when upstream refactors: on 2026-08-27 a
deleted MainBoard virtual stopped power-guard compiling while its patch still applied
(issue #21). ALLOWED_REACHES is the exception list, and is currently empty.
"""
import argparse
import glob
import importlib.util
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GENERATOR_PATH = Path(REPO_ROOT) / "scripts/generate-board-config.py"
GENERATOR_SPEC = importlib.util.spec_from_file_location("generate_board_config_coupling", GENERATOR_PATH)
generator = importlib.util.module_from_spec(GENERATOR_SPEC)
GENERATOR_SPEC.loader.exec_module(generator)

# Matched in `x->y` and `x.y` form both: power-guard reaches enterDeepSleep by the global
# `board` and by `_board->`, so the arrow form alone sees half the surface.
HOLDERS = ["board", "_board", "prefs", "_prefs", "callbacks", "_callbacks",
           "rtc_clock", "radio_driver", "sensors", r"getRTCClock\(\)"]

CALL_RE = re.compile(
    r"(?<![A-Za-z0-9_.>])(" + "|".join(HOLDERS) + r")\s*(->|\.)\s*([A-Za-z_][A-Za-z0-9_]*)"
)
COMMENT_RE = re.compile(r"//.*$|/\*.*?\*/", re.DOTALL)

# Reaching upstream is the job of these files, not a violation in them: ModHooks is the
# adapter, variants/ is board mechanism. Any mod may add a body to either.
ADAPTER_FILES = {"src/helpers/ModHooks.cpp", "src/helpers/ModHooks.h"}


def is_adapter(path):
    return path in ADAPTER_FILES or path.startswith("variants/")


ALLOWED_REACHES = set()


def reaches_in_source(path, repo_rel):
    """(file, call) for each direct upstream reach in a mod's own source file."""
    out = set()
    with open(path, encoding="utf-8") as handle:
        for line in handle:
            for holder, op, member in CALL_RE.findall(COMMENT_RE.sub("", line)):
                out.add((repo_rel, f"{holder}{op}{member}"))
    return out


def reaches(patch_path):
    """(file, call) for each direct upstream reach in the lines this patch adds.

    A call already on a removed line in the same hunk is upstream's own code being
    edited in place, not a mod reaching out -- timing-safety rewrites
    `getRTCClock()->getCurrentTime() - neighbour->heard_timestamp` into a safe helper
    and adds no coupling by doing it.
    """
    out, removed, added, target = set(), [], [], None

    def flush():
        prior = "\n".join(removed).replace(" ", "")
        for line in added:
            for holder, op, member in CALL_RE.findall(COMMENT_RE.sub("", line)):
                if f"{holder}{op}{member}" not in prior:
                    out.add((target, f"{holder}{op}{member}"))

    with open(patch_path, encoding="utf-8") as handle:
        for line in handle:
            if line.startswith("+++ b/"):
                flush()
                removed, added = [], []
                target = line[6:].strip()
            elif line.startswith("@@"):
                flush()
                removed, added = [], []
            elif line.startswith("-") and not line.startswith("---"):
                removed.append(line[1:].rstrip())
            elif line.startswith("+") and not line.startswith("+++"):
                added.append(line[1:].rstrip())
    flush()
    return out


def added_source(patch_path):
    """Added source lines grouped by their upstream target."""
    out, target = {}, None
    with open(patch_path, encoding="utf-8") as handle:
        for line in handle:
            if line.startswith("+++ b/"):
                target = line[6:].strip()
            elif line.startswith("+") and not line.startswith("+++") and target:
                out.setdefault(target, []).append(line[1:])
    return {target: "".join(lines) for target, lines in out.items()}


def survey():
    """Every non-adapter reach a mod makes, from its patches and from its own source.

    Both halves are needed: mods ship code two ways now, and scanning only patches went
    quiet the moment shim's adapter moved into mods/shim/files/.
    """
    found = set()
    for patch in sorted(glob.glob(os.path.join(REPO_ROOT, "mods", "*", "patches", "*.patch"))):
        mod = os.path.basename(os.path.dirname(os.path.dirname(patch)))
        if mod == "shim":
            continue
        pid = os.path.basename(patch).split("_")[0]
        for target, call in reaches(patch):
            if not is_adapter(target):
                found.add(f"{mod}/{pid} {target} {call}")
    for src in sorted(glob.glob(os.path.join(REPO_ROOT, "mods", "*", "files", "**", "*"), recursive=True)):
        if not os.path.isfile(src):
            continue
        mod = src.split(os.sep + "mods" + os.sep)[1].split(os.sep)[0]
        if mod == "shim":
            continue
        rel = src.split(os.sep + "files" + os.sep)[1]
        for target, call in reaches_in_source(src, rel):
            if not is_adapter(target):
                found.add(f"{mod}/files {target} {call}")
    return found


class UpstreamCouplingTestCase(unittest.TestCase):
    def test_no_new_direct_reach(self):
        new = sorted(survey() - ALLOWED_REACHES)
        self.assertEqual(
            new, [],
            "mod code reaches upstream outside the adapter:\n  " + "\n  ".join(new) +
            "\nAdd a hook to mods/shim's ModHooks.h and call that instead.",
        )

    def test_no_stale_exception(self):
        """An exception left behind after its call moves would let the next one in unnoticed."""
        stale = sorted(ALLOWED_REACHES - survey())
        self.assertEqual(stale, [], f"permitted reaches no longer found in any patch: {stale}")

    def test_the_pattern_still_matches(self):
        """Guards the regex and the source scan: the adapter reaches upstream by definition."""
        with tempfile.TemporaryDirectory() as temp:
            generator.cmd_compose_mods(argparse.Namespace(upstream=temp, mods="shim"))
            adapter = os.path.join(temp, "src", "helpers", "ModHooks.cpp")
            hits = reaches_in_source(adapter, "src/helpers/ModHooks.cpp")
        self.assertTrue(hits, "regex matches nothing even in ModHooks.cpp")

    def test_group_send_reports_upstream_airtime_in_both_roles(self):
        header = Path(REPO_ROOT, "mods/shim/files/src/helpers/ModHooks.h").read_text()
        self.assertRegex(
            header,
            r"modSendGroup\([^;]+uint32_t\* packet_id, uint32_t\* airtime_ms\);",
        )

        services = Path(REPO_ROOT, "mods/core/files/src/helpers/ModServices.cpp").read_text()
        self.assertRegex(
            services,
            re.compile(
                r"bool modSendGroup\(.*?uint32_t\* packet_id, uint32_t\* airtime_ms\)"
                r".*?(?:sendFlood|flood_scoped)\([^;]+;.*?"
                r"\*airtime_ms = bound\.radio->getEstAirtimeFor"
                r"\(packet->getRawLength\(\)\);",
                re.DOTALL,
            ),
            "modSendGroup no longer returns the configured packet's upstream airtime",
        )
        patch = Path(REPO_ROOT, "mods/shim/patches/0001_mod-hook-points.patch")
        source = added_source(patch)
        for role in ("simple_repeater", "simple_room_server"):
            target = f"examples/{role}/MyMesh.cpp"
            self.assertIn(target, source)
            # The radio MyMesh was constructed with is the one airtime is estimated on.
            self.assertRegex(source[target], r"ModBindings mod_bindings = \{[^}]*&radio,", target)

    def test_tempradio_snapshot_tracks_cli_and_loop_transitions(self):
        patch = Path(REPO_ROOT, "mods/shim/patches/0001_mod-hook-points.patch")
        source = added_source(patch)
        snapshot = re.compile(
            r"modTempRadioSet\(\s*pending_freq,\s*pending_bw,\s*"
            r"pending_sf,\s*pending_cr,\s*set_radio_at\s*==\s*0\s*&&\s*"
            r"revert_radio_at\s*!=\s*0\s*&&\s*"
            r"!millisHasNowPassed\(revert_radio_at\)\s*\);",
            re.DOTALL,
        )
        for role in ("simple_repeater", "simple_room_server"):
            target = f"examples/{role}/MyMesh.cpp"
            body = source[target]
            matches = list(snapshot.finditer(body))
            self.assertEqual(len(matches), 2, f"{target} must refresh after CLI and timers")
            dispatch = body.index("if (!modHandleCliCommand")
            self.assertGreater(matches[0].start(), dispatch)

        patch_text = patch.read_text()
        self.assertEqual(
            patch_text.count('MESH_DEBUG_PRINTLN("Radio params restored");\n   }\n \n+  modTempRadioSet'),
            2,
            "both role loops refresh only after the revert timer is processed",
        )

    def test_radio_campaign_adapters_exist_in_both_roles(self):
        header = Path(REPO_ROOT, "mods/shim/files/src/helpers/ModHooks.h").read_text()
        self.assertIn("bool modRadioPrefsGet(ModRadioValues* out);", header)
        self.assertNotIn("modRandomFill", header)
        source = added_source(
            Path(REPO_ROOT, "mods/shim/patches/0001_mod-hook-points.patch")
        )
        services = Path(REPO_ROOT, "mods/core/files/src/helpers/ModServices.cpp").read_text()
        self.assertIn("bool modRadioPrefsGet(ModRadioValues* out)", services)
        self.assertNotIn("modRandomFill", services)
        for role in ("simple_repeater", "simple_room_server"):
            body = source[f"examples/{role}/MyMesh.cpp"]
            self.assertIn("modBind(&mod_bindings);", body)
            self.assertNotIn("modRadioPrefsGet", body)

        integration = Path(
            REPO_ROOT,
            "mods/sync-settings/files/src/helpers/esp32/SyncIntegration.cpp",
        ).read_text()
        self.assertIn("modFillRandom(&plan.payload.migration_id", integration)
        platform = Path(REPO_ROOT, "mods/core/files/src/helpers/ModPlatform.h").read_text()
        self.assertIn("#define modFillRandom esp_fill_random", platform)

    def test_owner_marker_is_a_bounded_repeater_reply_hook(self):
        header = Path(REPO_ROOT, "mods/shim/files/src/helpers/ModHooks.h").read_text()
        self.assertIn("size_t modOwnerInfoMarker(uint8_t out[4]);", header)
        self.assertNotIn("modAppendOwnerInfo", header)
        source = added_source(
            Path(REPO_ROOT, "mods/shim/patches/0001_mod-hook-points.patch")
        )
        repeater = source["examples/simple_repeater/MyMesh.cpp"]
        room = source["examples/simple_room_server/MyMesh.cpp"]
        self.assertEqual(repeater.count("modOwnerInfoMarker("), 1)
        self.assertIn("uint8_t marker[4]", repeater)
        self.assertIn("marker_len == sizeof(marker)", repeater)
        self.assertIn("#ifdef MOD_WITH_OWNER_INFO_HOOK", repeater)
        self.assertNotIn("modOwnerInfoMarker(", room)

        generator = Path(REPO_ROOT, "scripts/generate-board-config.py").read_text()
        self.assertIn("has_owner_info_hook = any(", generator)
        self.assertIn('all_build_flags_lines.append("-D MOD_WITH_OWNER_INFO_HOOK=1")', generator)

        integration = Path(
            REPO_ROOT,
            "mods/sync-settings/files/src/helpers/esp32/SyncIntegration.cpp",
        ).read_text()
        self.assertIn("size_t syncOwnerInfoMarker(uint8_t out[4])", integration)
        self.assertNotIn("syncOwnerInfo(char*", integration)
        self.assertIn("8 + 31 + 1 + 119 + 4 + 2 + 15 <= MAX_PACKET_PAYLOAD", integration)
        self.assertIn("{0xf0, 0x9f, 0x93, 0xa1}", integration)
        self.assertIn("{0xf0, 0x9f, 0x93, 0xbb}", integration)

    def test_drift_canary_builds_sync_settings_per_role_and_chip_family(self):
        workflow = Path(REPO_ROOT, ".github/workflows/patch-drift-canary.yml").read_text()
        self.assertIn("CANARY_EXTRA_MODS: sync-settings", workflow)
        self.assertIn("groups.setdefault((t['role'], family(t['board_id'])), [])", workflow)
        self.assertIn("t['mods'] + extras", workflow)
        self.assertIn('compose-mods --upstream dev-src --mods "$mods"', workflow)

    def test_drift_canary_parses_the_env_from_every_spec_loop(self):
        """The vanilla rebuild once took the upstream variant for the env, so a patch break always read as upstream's."""
        workflow = Path(REPO_ROOT, ".github/workflows/patch-drift-canary.yml").read_text()
        printed = re.search(r"print\('\|'\.join\(\[(.*)\]\)\)", workflow).group(1)
        self.assertEqual(printed, "','.join(mods), t['board_id'], t['build_env'], t['upstream_variant']")
        parses = [line.strip() for line in workflow.splitlines() if "env=${" in line and "SPEC" in line]
        self.assertEqual(len(parses), 2, parses)
        for parse in parses:
            with self.subTest(parse=parse):
                script = f'SPEC="shim,core|heltec_v4|heltec_v4_repeater|heltec_v4_variant"; {parse}; printf %s "$env"'
                got = subprocess.run(["bash", "-c", script], capture_output=True, text=True, check=True).stdout
                self.assertEqual(got, "heltec_v4_repeater")

    def test_radio_build_epoch_reaches_release_and_canary_builds(self):
        for name in ("build-release.yml", "patch-drift-canary.yml"):
            workflow = Path(REPO_ROOT, ".github/workflows", name).read_text()
            self.assertIn("MOBMESH_BUILD_EPOCH", workflow, name)

    def test_drift_canary_probes_the_stats_serial_gate(self):
        """core's remote stats forward breaks silently; only the canary grep sees it."""
        workflow = Path(REPO_ROOT, ".github/workflows/patch-drift-canary.yml").read_text()
        source = Path(REPO_ROOT, "mods/core/files/src/helpers/CoreCli.cpp").read_text()
        for cmd in ("stats-core", "stats-radio", "stats-packets"):
            self.assertIn(f'"{cmd}"', source)
            self.assertIn(cmd, workflow)



if __name__ == "__main__":
    unittest.main(verbosity=2)
