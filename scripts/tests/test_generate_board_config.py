#!/usr/bin/env python3
"""Unit tests for generate-board-config.py's inject-env logic.

Run: python3 scripts/tests/test_generate_board_config.py
"""
import argparse
import importlib.util
import json
import re
import struct
import tempfile
import unittest
from pathlib import Path

SCRIPT_PATH = Path(__file__).resolve().parent.parent / "generate-board-config.py"
spec = importlib.util.spec_from_file_location("generate_board_config", SCRIPT_PATH)
gbc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gbc)

SAMPLE_INI = """[env:heltec_v4_repeater]
board = heltec_v4
build_flags =
  -D ADVERT_LON=0.0
  -D MAX_NEIGHBOURS=50
build_src_filter = ${heltec_v4_oled.build_src_filter}
  +<helpers/ui/SSD1306Display.cpp>
lib_deps =
  foo

[env:heltec_v4_room_server]
board = heltec_v4
build_flags =
  -D ADVERT_LON=0.0
build_src_filter = ${heltec_v4_oled.build_src_filter}
  +<helpers/ui/SSD1306Display.cpp>
"""

NO_BUILD_FLAGS_INI = """[env:heltec_v4_repeater]
board = heltec_v4
build_src_filter = foo
"""

# Mirrors the real upstream variant: commented-out flags sit at column 0 between
# the last real flag and the next key.
COMMENTED_FLAGS_INI = """[env:heltec_v4_repeater]
board = heltec_v4
build_flags =
  ${heltec_v4_oled.build_flags}
  -D DISPLAY_CLASS=SSD1306Display
  -D MAX_NEIGHBOURS=50
;  -D MESH_PACKET_LOGGING=1
;  -D MESH_DEBUG=1
build_src_filter = ${heltec_v4_oled.build_src_filter}
  +<helpers/ui/SSD1306Display.cpp>
lib_deps =
  foo
"""


class InjectEnvTestCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.repo_root = Path(self.tmp.name)
        self._orig_repo_root = gbc.REPO_ROOT
        gbc.REPO_ROOT = self.repo_root
        self.addCleanup(self._restore)
        self.addCleanup(self.tmp.cleanup)

    def _restore(self):
        gbc.REPO_ROOT = self._orig_repo_root

    def _write(self, rel_path: str, content: str) -> Path:
        path = self.repo_root / rel_path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content)
        return path

    def _make_mod(self, name: str, patches: dict):
        self._write(f"mods/{name}/mod.yaml", f"name: {name}\n")
        for patch_id, sidecar in patches.items():
            self._write(f"mods/{name}/patches/{patch_id}.meta.yaml", sidecar)
            self._write(f"mods/{name}/patches/{patch_id}_test.patch", "")

    def _make_overrides(self, board: str, content: str):
        if "capabilities:" not in content:
            content = "capabilities: {}\n" + content
        if "qemu:" not in content:
            content += "qemu:\n  enabled: false\n"
        if "flasher:" not in content:
            content += "flasher:\n  label: test\n  connect_note: test\n  post_flash_note: test\n"
        self._write(f"variants/{board}/overrides.yaml", content)

    def _run(self, ini_path: Path, board="heltec_v4", env="heltec_v4_repeater", mods="hotspot-ota",
             append_flags=""):
        args = argparse.Namespace(
            board=board, env=env, platformio_ini=str(ini_path), mods=mods,
            append_flags=append_flags,
        )
        gbc.cmd_inject_env(args)

    def test_normal_insertion(self):
        self._make_mod("hotspot-ota", {
            "0001": (
                "id: \"0001\"\ntitle: hotspot-fetch-ota\nrequires: []\n"
                "env_flag: WITH_HOTSPOT_OTA\n"
                "build_src_filter: [\"+<helpers/esp32/HotspotOTA.cpp>\"]\n"
            ),
        })
        self._make_overrides("heltec_v4", (
            "build_values:\n  PIN_HOTSPOT_PWR: 47\npartitions_override: null\n"
        ))
        ini_path = self._write("platformio.ini", SAMPLE_INI)

        self._run(ini_path)

        result = ini_path.read_text()
        repeater_section = result.split("[env:heltec_v4_room_server]")[0]
        self.assertIn("-D WITH_HOTSPOT_OTA=1", repeater_section)
        self.assertIn("-D PIN_HOTSPOT_PWR=47", repeater_section)
        self.assertIn("+<helpers/esp32/HotspotOTA.cpp>", repeater_section)
        # untouched env must not pick up the other env's injected flags
        room_section = result.split("[env:heltec_v4_room_server]")[1]
        self.assertNotIn("WITH_HOTSPOT_OTA", room_section)

    def test_active_low_hotspot_power_level(self):
        self._make_mod("hotspot-ota", {
            "0001": (
                "id: \"0001\"\ntitle: hotspot-fetch-ota\nrequires: []\n"
                "env_flag: WITH_HOTSPOT_OTA\n"
                "build_src_filter: [\"+<helpers/esp32/HotspotOTA.cpp>\"]\n"
            ),
        })
        self._make_overrides("heltec_v4", (
            "build_values:\n  PIN_HOTSPOT_PWR: 2\n  PIN_HOTSPOT_PWR_ON: 0\npartitions_override: null\n"
        ))
        ini_path = self._write("platformio.ini", SAMPLE_INI)

        self._run(ini_path)

        repeater_section = ini_path.read_text().split("[env:heltec_v4_room_server]")[0]
        self.assertIn("-D PIN_HOTSPOT_PWR=2", repeater_section)
        self.assertIn("-D PIN_HOTSPOT_PWR_ON=0", repeater_section)

    def _minimal_mod_and_overrides(self):
        self._make_mod("hotspot-ota", {"0001": "id: \"0001\"\ntitle: x\nrequires: []\n"})
        self._make_overrides("heltec_v4", "build_values: {}\npartitions_override: null\n")

    def _flag_order(self, section: str, *needles):
        return [section.index(n) for n in needles]

    def test_appended_flag_lands_after_upstreams_own(self):
        # The whole point of appending: a later -U beats the env's earlier -D.
        # Prepended, it would be silently re-defined and the override would do nothing.
        self._minimal_mod_and_overrides()
        ini_path = self._write("platformio.ini", COMMENTED_FLAGS_INI)

        self._run(ini_path, append_flags="-UDISPLAY_CLASS")

        section = ini_path.read_text()
        define_at, undef_at = self._flag_order(
            section, "-D DISPLAY_CLASS=SSD1306Display", "-UDISPLAY_CLASS"
        )
        self.assertLess(define_at, undef_at)

    def test_commented_flags_do_not_truncate_the_block(self):
        # ";  -D ..." lines sit at column 0, so a naive "stop at the first
        # unindented line" would insert before the last real flag.
        self._minimal_mod_and_overrides()
        ini_path = self._write("platformio.ini", COMMENTED_FLAGS_INI)

        self._run(ini_path, append_flags="-UDISPLAY_CLASS")

        section = ini_path.read_text()
        last_real_at, undef_at, next_key_at = self._flag_order(
            section, "-D MAX_NEIGHBOURS=50", "-UDISPLAY_CLASS", "build_src_filter"
        )
        self.assertLess(last_real_at, undef_at)
        self.assertLess(undef_at, next_key_at)

    def test_real_flag_after_a_comment_still_counts_as_the_block_end(self):
        # The case that makes comment-skipping load-bearing: stopping at the first
        # comment would insert before -D DISPLAY_CLASS, so the -U would not win.
        self._minimal_mod_and_overrides()
        ini_path = self._write("platformio.ini", COMMENTED_FLAGS_INI.replace(
            ";  -D MESH_DEBUG=1\n",
            ";  -D MESH_DEBUG=1\n  -D DISPLAY_CLASS=SSD1306Display\n",
        ))

        self._run(ini_path, append_flags="-UDISPLAY_CLASS")

        section = ini_path.read_text()
        last_define_at = section.rindex("-D DISPLAY_CLASS=SSD1306Display")
        self.assertLess(last_define_at, section.index("-UDISPLAY_CLASS"))

    def test_multiple_appended_flags_keep_their_order(self):
        self._minimal_mod_and_overrides()
        ini_path = self._write("platformio.ini", COMMENTED_FLAGS_INI)

        self._run(ini_path, append_flags="-UDISPLAY_CLASS,-UFOO")

        section = ini_path.read_text()
        first_at, second_at = self._flag_order(section, "-UDISPLAY_CLASS", "-UFOO")
        self.assertLess(first_at, second_at)

    def test_no_append_flags_leaves_the_block_alone(self):
        self._minimal_mod_and_overrides()
        ini_path = self._write("platformio.ini", COMMENTED_FLAGS_INI)

        self._run(ini_path, append_flags="")

        self.assertNotIn("-U", ini_path.read_text())

    def test_board_level_append_from_overrides_yaml(self):
        # Same mechanism, declared per-board instead of per-target.
        self._make_mod("hotspot-ota", {"0001": "id: \"0001\"\ntitle: x\nrequires: []\n"})
        self._make_overrides("heltec_v4", (
            "build_values: {}\nbuild_flags_append: [\"-UDISPLAY_CLASS\"]\n"
            "partitions_override: null\n"
        ))
        ini_path = self._write("platformio.ini", COMMENTED_FLAGS_INI)

        self._run(ini_path)

        section = ini_path.read_text()
        define_at, undef_at = self._flag_order(
            section, "-D DISPLAY_CLASS=SSD1306Display", "-UDISPLAY_CLASS"
        )
        self.assertLess(define_at, undef_at)

    def test_partitions_override_vendors_file_and_uses_project_relative_path(self):
        self._make_mod("hotspot-ota", {"0001": "id: \"0001\"\ntitle: x\nrequires: []\n"})
        self._make_overrides("xiao_c3", (
            "build_values: {}\npartitions_override: partitions_xiao_c3.csv\n"
        ))
        self._write("variants/xiao_c3/partitions_xiao_c3.csv", "# Name,Type,SubType,Offset,Size\n")
        # Mirrors the real layout: the target ini lives under upstream-src/variants/<board>/,
        # a different directory from this repo's own variants/<board>/ where the CSV is authored.
        ini_path = self._write("upstream-src/variants/xiao_c3/platformio.ini", SAMPLE_INI.replace(
            "heltec_v4", "xiao_c3"
        ))

        self._run(ini_path, board="xiao_c3", env="xiao_c3_repeater")

        result = ini_path.read_text()
        self.assertIn("board_build.partitions = variants/xiao_c3/partitions_xiao_c3.csv", result)
        vendored = ini_path.parent / "partitions_xiao_c3.csv"
        self.assertTrue(vendored.exists(), "partitions CSV was not copied next to the target platformio.ini")

    def test_missing_partitions_file_hard_fails(self):
        self._make_mod("hotspot-ota", {"0001": "id: \"0001\"\ntitle: x\nrequires: []\n"})
        self._make_overrides("xiao_c3", (
            "build_values: {}\npartitions_override: does_not_exist.csv\n"
        ))
        ini_path = self._write("upstream-src/variants/xiao_c3/platformio.ini", SAMPLE_INI.replace(
            "heltec_v4", "xiao_c3"
        ))

        with self.assertRaises(SystemExit):
            self._run(ini_path, board="xiao_c3", env="xiao_c3_repeater")

    def test_load_upstream_board_json_falls_back_to_vendored_copy(self):
        # Mirrors xiao_c3: upstream ships no boards/<board>.json for this board, but this
        # repo vendors an equivalent fact file at variants/<board>/board.json.
        upstream_dir = self.repo_root / "upstream-src"
        (upstream_dir / "boards").mkdir(parents=True)
        self._write("variants/xiao_c3/board.json", '{"build": {"mcu": "esp32c3"}, "upload": {"flash_size": "4MB"}}')

        result = gbc.load_upstream_board_json(upstream_dir, "xiao_c3")

        self.assertEqual(result["build"]["mcu"], "esp32c3")

    def test_load_upstream_board_json_hard_fails_with_no_fallback(self):
        upstream_dir = self.repo_root / "upstream-src"
        (upstream_dir / "boards").mkdir(parents=True)

        with self.assertRaises(FileNotFoundError):
            gbc.load_upstream_board_json(upstream_dir, "some_board_with_no_data_anywhere")

    def test_missing_section_hard_fails(self):
        self._make_mod("hotspot-ota", {"0001": "id: \"0001\"\ntitle: x\nrequires: []\n"})
        self._make_overrides("heltec_v4", "build_values: {}\npartitions_override: null\n")
        ini_path = self._write("platformio.ini", SAMPLE_INI)

        with self.assertRaises(SystemExit):
            self._run(ini_path, env="does_not_exist")

    def test_missing_build_flags_key_hard_fails(self):
        self._make_mod("hotspot-ota", {"0001": "id: \"0001\"\ntitle: x\nrequires: []\n"})
        self._make_overrides("heltec_v4", "build_values: {}\npartitions_override: null\n")
        ini_path = self._write("platformio.ini", NO_BUILD_FLAGS_INI)

        with self.assertRaises(SystemExit):
            self._run(ini_path)

    def test_duplicate_env_flag_across_mods_hard_fails(self):
        self._make_mod("mod-a", {"0001": "id: \"0001\"\ntitle: a\nrequires: []\nenv_flag: WITH_SAME_FLAG\n"})
        self._make_mod("mod-b", {"0001": "id: \"0001\"\ntitle: b\nrequires: []\nenv_flag: WITH_SAME_FLAG\n"})
        self._make_overrides("heltec_v4", "build_values: {}\npartitions_override: null\n")
        ini_path = self._write("platformio.ini", SAMPLE_INI)

        with self.assertRaises(SystemExit):
            self._run(ini_path, mods="mod-a,mod-b")

    def test_generated_composition_sources_are_injected(self):
        self._write(
            "mods/shim/mod.yaml",
            "name: shim\ncomposition:\n  outputs:\n"
            "    hooks: src/helpers/ModHooks.cpp\n"
            "    cli: src/helpers/esp32/CommonCliMods.cpp\n",
        )
        self._make_overrides("heltec_v4", "build_values: {}\npartitions_override: null\n")
        ini_path = self._write("platformio.ini", SAMPLE_INI)

        self._run(ini_path, mods="shim")

        result = ini_path.read_text()
        self.assertIn("+<helpers/ModHooks.cpp>", result)
        self.assertIn("+<helpers/esp32/CommonCliMods.cpp>", result)


# Mirrors upstream's nRF52 layout: the env inherits its extra scripts through a board section.
NRF52_INI = """[env:RAK_4631_repeater]
extends = rak4631
build_flags =
  ${rak4631.build_flags}
  -D MAX_NEIGHBOURS=50
;  -D MESH_DEBUG=1
build_src_filter = ${rak4631.build_src_filter}
  +<../examples/simple_repeater>
lib_deps =
  foo
"""
NRF52_BASE_INI = """[nrf52_base]
extra_scripts = create-uf2.py

[rak4631]
extends = nrf52_base
"""


class SizeScriptTestCase(InjectEnvTestCase):
    """nRF52 envs get scripts/pio_mobmesh_os.py and the list of MobMesh sources it builds at -Os."""

    def _setup(self, platform="nrf52", ini=NRF52_INI):
        self._write(
            "mods/shim/mod.yaml",
            "name: shim\ncomposition:\n  outputs:\n"
            "    hooks: src/helpers/ModHooks.cpp\n"
            "    cli: src/helpers/esp32/CommonCliMods.cpp\n",
        )
        self._write("mods/core/mod.yaml", "name: core\n")
        self._write("mods/core/files/src/helpers/CoreCli.cpp", "")
        self._write("mods/core/files/src/helpers/query/QueryCore.cpp", "")
        self._write("mods/core/files/src/helpers/CoreIntegration.h", "")
        self._make_overrides("rak4631", f"platform: {platform}\nbuild_values: {{}}\npartitions_override: null\n")
        self._write("up/platformio.ini", NRF52_BASE_INI)
        return self._write("up/variants/rak4631/platformio.ini", ini)

    def test_nrf52_env_keeps_inherited_scripts_and_lists_mobmesh_sources(self):
        ini_path = self._setup()
        self._run(ini_path, board="rak4631", env="RAK_4631_repeater", mods="shim,core")
        lines = ini_path.read_text().splitlines()
        start = lines.index("extra_scripts =")
        self.assertEqual(lines[start + 1:start + 3], ["  ${rak4631.extra_scripts}", "  pre:pio_mobmesh_os.py"])
        listed = lines.index("custom_mobmesh_sources =")
        self.assertEqual(lines[listed + 1:listed + 5], [
            "  src/helpers/ModHooks.cpp", "  src/helpers/esp32/CommonCliMods.cpp",
            "  src/helpers/CoreCli.cpp", "  src/helpers/query/QueryCore.cpp"])
        self.assertTrue(lines[listed + 5].startswith("lib_deps"))
        self.assertEqual((ini_path.parents[2] / "pio_mobmesh_os.py").read_text(), gbc.SIZE_SCRIPT.read_text())

    def test_existing_extra_scripts_gain_their_own_line(self):
        ini_path = self._setup(ini=NRF52_INI.replace("lib_deps =", "extra_scripts = ${rak4631.extra_scripts}\nlib_deps ="))
        self._run(ini_path, board="rak4631", env="RAK_4631_repeater", mods="shim,core")
        text = ini_path.read_text()
        self.assertIn("extra_scripts = ${rak4631.extra_scripts}\n  pre:pio_mobmesh_os.py\n", text)
        self.assertEqual(text.count("extra_scripts"), 2)

    def test_chain_without_extra_scripts_gets_the_script_alone(self):
        ini_path = self._setup()
        self._write("up/platformio.ini", "[nrf52_base]\n\n[rak4631]\nextends = nrf52_base\n")
        self._run(ini_path, board="rak4631", env="RAK_4631_repeater", mods="shim,core")
        self.assertIn("extra_scripts =\n  pre:pio_mobmesh_os.py\ncustom_mobmesh_sources =\n", ini_path.read_text())

    def test_two_extends_hard_fail(self):
        ini_path = self._setup(ini=NRF52_INI.replace("extends = rak4631", "extends = rak4631, other"))
        with self.assertRaises(SystemExit):
            self._run(ini_path, board="rak4631", env="RAK_4631_repeater", mods="shim,core")

    def test_esp32_env_is_left_at_its_framework_flags(self):
        ini_path = self._setup(platform="esp32")
        self._run(ini_path, board="rak4631", env="RAK_4631_repeater", mods="shim,core")
        text = ini_path.read_text()
        self.assertNotIn("pio_mobmesh_os", text)
        self.assertNotIn("custom_mobmesh_sources", text)
        self.assertFalse((ini_path.parents[2] / "pio_mobmesh_os.py").exists())


class SizeScriptFlagsTestCase(unittest.TestCase):
    """The pre-script's flag rewrite, and the listed sources it applies to, run outside SCons."""

    def _load(self, project, listed):
        class Env(dict):
            def subst(self, value):
                return str(project) if value == "$PROJECT_DIR" else value

            def GetProjectOption(self, name, default=None):
                return listed if name == "custom_mobmesh_sources" else default

            def AddBuildMiddleware(self, callback):
                self.middleware = callback

        env = Env()
        source = gbc.SIZE_SCRIPT.read_text()
        scope = {"Import": lambda name: None, "env": env, "__name__": "pio_mobmesh_os"}
        exec(compile(source, str(gbc.SIZE_SCRIPT), "exec"), scope)
        return env, scope

    def test_ofast_becomes_os_and_the_inline_limit_goes(self):
        with tempfile.TemporaryDirectory() as tmp:
            _env, scope = self._load(tmp, "")
            flags = ["-mthumb", "-Ofast", "-ffunction-sections", "--param", "max-inline-insns-single=500",
                     "--param", "max-unrolled-insns=4", "--param=max-inline-insns-single=9", "-Wall"]
            self.assertEqual(scope["size_flags"](flags),
                             ["-mthumb", "-Os", "-ffunction-sections", "--param", "max-unrolled-insns=4", "-Wall"])

    def test_only_listed_sources_are_rebuilt(self):
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp)
            for rel in ("src/helpers/CoreCli.cpp", "src/Mesh.cpp", "examples/portal/main.cpp"):
                (project / rel).parent.mkdir(parents=True, exist_ok=True)
                (project / rel).write_text("")
            env, _scope = self._load(project, "src/helpers/CoreCli.cpp\nexamples/portal/")

            class Node:
                def __init__(self, rel):
                    self.path = str(project / rel)

                def srcnode(self):
                    return self

                def get_abspath(self):
                    return self.path

            class Builder(dict):
                def Object(self, node, **kw):
                    return ("rebuilt", node.path, kw["CCFLAGS"])

            benv = Builder(CCFLAGS=["-Ofast", "--param", "max-inline-insns-single=500"])
            for rel, rebuilt in (("src/helpers/CoreCli.cpp", True), ("examples/portal/main.cpp", True),
                                 ("src/Mesh.cpp", False)):
                with self.subTest(rel=rel):
                    node = Node(rel)
                    got = env.middleware(benv, node)
                    self.assertEqual(got == ("rebuilt", node.path, ["-Os"]), rebuilt)
                    self.assertEqual(got is node, not rebuilt)

    def test_a_listed_source_missing_from_the_tree_fails_the_build(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(SystemExit):
                self._load(tmp, "src/helpers/Gone.cpp")


class BoardsJsonTestCase(unittest.TestCase):
    """cmd_boards_json: the per-variant postFlashCommands passthrough."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.repo_root = Path(self.tmp.name)
        self._orig_repo_root = gbc.REPO_ROOT
        gbc.REPO_ROOT = self.repo_root
        self.addCleanup(self._restore)
        self.addCleanup(self.tmp.cleanup)

    def _restore(self):
        gbc.REPO_ROOT = self._orig_repo_root

    def _partitions_bin(self) -> Path:
        """Minimal dual-OTA table: otadata + ota_0 + ota_1, then a stop byte."""
        entries = [
            (gbc.PARTITION_TYPE_DATA, gbc.DATA_SUBTYPE_OTA, 0xE000, 0x2000),
            (gbc.PARTITION_TYPE_APP, gbc.APP_SUBTYPE_OTA_0, 0x10000, 0x640000),
            (gbc.PARTITION_TYPE_APP, gbc.APP_SUBTYPE_OTA_1, 0x650000, 0x640000),
        ]
        blob = b""
        for ptype, subtype, offset, size in entries:
            blob += gbc.PARTITION_MAGIC + bytes([ptype, subtype])
            blob += struct.pack("<II", offset, size)
            blob += b"\x00" * (gbc.PARTITION_ENTRY_SIZE - 12)
        blob += b"\xff" * gbc.PARTITION_ENTRY_SIZE
        path = self.repo_root / "partitions.bin"
        path.write_bytes(blob)
        return path

    def _run(self, overrides_yaml: str, variant_id: str) -> dict:
        (self.repo_root / "variants" / "heltec_v4").mkdir(parents=True, exist_ok=True)
        (self.repo_root / "variants" / "heltec_v4" / "overrides.yaml").write_text(overrides_yaml)

        upstream = self.repo_root / "upstream" / "boards"
        upstream.mkdir(parents=True, exist_ok=True)
        (upstream / "heltec_v4.json").write_text('{"build": {"mcu": "esp32s3"}}')

        out = self.repo_root / "boards.json"
        gbc.cmd_boards_json(argparse.Namespace(
            board="heltec_v4",
            upstream_dir=str(self.repo_root / "upstream"),
            partitions_bin=str(self._partitions_bin()),
            variant_id=variant_id,
            variant_label="Repeater",
            asset_basename="heltec_v4_rep_mobmesh",
            version="1.16.0",
            output=str(out),
        ))
        return json.loads(out.read_text())["heltec_v4"]["variants"][variant_id]

    FLASHER_BASE = (
        "capabilities: {}\nbuild_values: {}\npartitions_override: null\n"
        "qemu:\n  enabled: false\n"
        "flasher:\n  label: \"Heltec V4\"\n  connect_note: \"c\"\n  post_flash_note: \"p\"\n"
    )

    def test_post_flash_commands_reach_the_variant(self):
        variant = self._run(
            self.FLASHER_BASE
            + "  post_flash_commands:\n    repeater:\n      - \"set ota.fw.url https://x/f.bin\"\n",
            "repeater",
        )
        self.assertEqual(
            variant["postFlashCommands"],
            ["set ota.fw.url https://x/f.bin"],
        )

    def test_flasher_paths_are_flat_under_bin(self):
        self._run(self.FLASHER_BASE, "room_server")
        board = json.loads((self.repo_root / "boards.json").read_text())["heltec_v4"]
        self.assertEqual(board["variants"]["room_server"]["firmwareFile"], "bin/room_server/heltec_v4.bin")
        self.assertEqual(board["bootloaderFile"], "bin/boot/heltec_v4_bootloader.bin")
        self.assertEqual(board["partitionsFile"], "bin/boot/heltec_v4_partitions.bin")
        self.assertEqual(board["bootApp0"], "bin/boot/boot_app0.bin")

    def test_variant_without_commands_omits_the_key(self):
        # the flasher reads a missing key as an empty list, so don't emit noise.
        variant = self._run(
            self.FLASHER_BASE
            + "  post_flash_commands:\n    repeater:\n      - \"set a b\"\n",
            "room_server",
        )
        self.assertNotIn("postFlashCommands", variant)

    def test_absent_post_flash_commands_block_is_fine(self):
        variant = self._run(self.FLASHER_BASE, "repeater")
        self.assertNotIn("postFlashCommands", variant)


class AllBoardsJsonTestCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.repo_root = Path(self.tmp.name)
        self._orig_repo_root = gbc.REPO_ROOT
        gbc.REPO_ROOT = self.repo_root
        self.addCleanup(self._restore)
        self.addCleanup(self.tmp.cleanup)

    def _restore(self):
        gbc.REPO_ROOT = self._orig_repo_root

    def _write(self, rel_path: str, content: str) -> Path:
        path = self.repo_root / rel_path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content)
        return path

    def _partitions_bin(self, path: Path):
        entries = [
            (gbc.PARTITION_TYPE_DATA, gbc.DATA_SUBTYPE_OTA, 0xE000, 0x2000),
            (gbc.PARTITION_TYPE_APP, gbc.APP_SUBTYPE_OTA_0, 0x10000, 0x300000),
            (gbc.PARTITION_TYPE_APP, gbc.APP_SUBTYPE_OTA_1, 0x310000, 0x300000),
        ]
        blob = b""
        for ptype, subtype, offset, size in entries:
            blob += gbc.PARTITION_MAGIC + bytes([ptype, subtype])
            blob += struct.pack("<II", offset, size)
            blob += b"\x00" * (gbc.PARTITION_ENTRY_SIZE - 12)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(blob + b"\xff" * gbc.PARTITION_ENTRY_SIZE)

    def test_complete_catalogue_contains_every_target_and_firmware_path(self):
        self._write("mods/shim/mod.yaml", "name: shim\n")
        self._write("build-targets.yaml", (
            "core_mods: [shim]\n"
            "roles:\n"
            "  repeater:\n"
            "    ota_role_id: 1\n"
            "    asset_role_abbrev: rep\n"
            "    upstream_tag_prefix: repeater\n"
            "    release_title: Repeater\n"
            "    make_latest: true\n"
            "  room_server:\n"
            "    ota_role_id: 2\n"
            "    asset_role_abbrev: room\n"
            "    upstream_tag_prefix: room-server\n"
            "    release_title: Room\n"
            "    make_latest: false\n"
            "targets:\n"
            "  - board: test_board\n"
            "    role: repeater\n"
            "    build_env: test_repeater\n"
            "    vendor_flasher_assets: true\n"
            "    qemu_boot_check: false\n"
            "    mods: []\n"
            "  - board: test_board\n"
            "    role: room_server\n"
            "    build_env: test_room\n"
            "    vendor_flasher_assets: false\n"
            "    qemu_boot_check: false\n"
            "    beta: true\n"
            "    mods: []\n"
        ))
        self._write("variants/test_board/overrides.yaml", (
            "ota_board_id: 1\n"
            "capabilities: {}\n"
            "build_values: {}\n"
            "partitions_override: null\n"
            "qemu:\n  enabled: false\n"
            "flasher:\n"
            "  label: Test Board\n"
            "  connect_note: Connect it.\n"
            "  post_flash_note: Reset it.\n"
            "  post_flash_commands:\n"
            "    repeater:\n"
            "      - set example value\n"
        ))
        self._write("variants/ota-board-ids.yaml", "board_ids:\n  - id: 1\n    board: test_board\n")
        self._write("variants/test_board/board.json", '{"build":{"mcu":"esp32s3"}}')
        flasher = self.repo_root / "flasher"
        self._partitions_bin(flasher / "bin/boot/test_board_partitions.bin")
        output = self.repo_root / "auto_boards.json"

        gbc.cmd_boards_json_all(argparse.Namespace(
            upstream_dir=str(self.repo_root / "upstream"),
            flasher_dir=str(flasher),
            version="v1.17.1",
            output=str(output),
        ))

        catalogue = json.loads(output.read_text())
        variants = catalogue["test_board"]["variants"]
        self.assertEqual(set(variants), {"repeater", "room_server"})
        self.assertEqual(variants["repeater"]["firmwareFile"],
                         "bin/repeater/test_board.bin")
        self.assertEqual(variants["room_server"]["firmwareFile"],
                         "bin/room_server/test_board.bin")
        self.assertEqual(variants["repeater"]["assetBasename"],
                         "test_board_rep_mobmesh")
        self.assertEqual(variants["room_server"]["assetBasename"],
                         "test_board_room_mobmesh_beta")
        self.assertEqual(variants["repeater"]["postFlashCommands"],
                         ["set example value"])


class ResolveTargetsTestCase(unittest.TestCase):
    """cmd_resolve_targets: mod resolution and the fixed asset_basename."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.repo_root = Path(self.tmp.name)
        self._orig_repo_root = gbc.REPO_ROOT
        gbc.REPO_ROOT = self.repo_root
        self.addCleanup(self._restore)
        self.addCleanup(self.tmp.cleanup)

    def _restore(self):
        gbc.REPO_ROOT = self._orig_repo_root

    def _write(self, rel_path: str, content: str) -> Path:
        path = self.repo_root / rel_path
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content)
        return path

    def _make_mod(self, name: str):
        self._write(f"mods/{name}/mod.yaml", f"name: {name}\n")

    def _run(self, mods, core=None) -> dict:
        head = f"core_mods: [{', '.join(core or [])}]\n"
        self._write("variants/heltec_v4/overrides.yaml", (
            "ota_board_id: 1\n"
            "capabilities: {}\nbuild_values: {}\npartitions_override: null\n"
            "qemu:\n  enabled: false\n"
            "flasher:\n  label: test\n  connect_note: test\n  post_flash_note: test\n"
        ))
        self._write("variants/ota-board-ids.yaml", "board_ids:\n  - id: 1\n    board: heltec_v4\n")
        self._write("build-targets.yaml", head + (
            "roles:\n"
            "  repeater:\n"
            "    ota_role_id: 1\n"
            "    asset_role_abbrev: rep\n"
            "    upstream_tag_prefix: repeater\n"
            "    release_title: Repeater\n"
            "    make_latest: true\n"
            "targets:\n"
            "  - board: heltec_v4\n"
            "    role: repeater\n"
            "    build_env: heltec_v4_repeater\n"
            "    vendor_flasher_assets: true\n"
            "    qemu_boot_check: false\n"
            f"    mods: [{', '.join(mods)}]\n"
        ))
        out = self.repo_root / "out.json"
        gbc.cmd_resolve_targets(argparse.Namespace(out=str(out), plan_out=None))
        return json.loads(out.read_text())["include"][0]

    def test_asset_basename_does_not_vary_with_the_mod_set(self):
        self._make_mod("hotspot-ota")
        self._make_mod("shim")

        one = self._run(["shim"])
        both = self._run(["hotspot-ota", "shim"])

        self.assertEqual(one["asset_basename"], "heltec_v4_rep_mobmesh")
        self.assertEqual(both["asset_basename"], "heltec_v4_rep_mobmesh")

    def test_core_mods_apply_before_target_mods(self):
        self._make_mod("shim")
        self._make_mod("hotspot-ota")
        self._make_mod("batt-saver")

        row = self._run(["batt-saver"], core=["shim", "hotspot-ota"])

        self.assertEqual(row["mods"], ["shim", "hotspot-ota", "batt-saver"])

    def test_core_mods_alone_are_enough(self):
        self._make_mod("shim")
        self._make_mod("hotspot-ota")

        row = self._run([], core=["shim", "hotspot-ota"])

        self.assertEqual(row["mods"], ["shim", "hotspot-ota"])

    def test_target_repeating_a_core_mod_does_not_duplicate_or_reorder(self):
        self._make_mod("shim")
        self._make_mod("hotspot-ota")

        row = self._run(["hotspot-ota"], core=["shim", "hotspot-ota"])

        self.assertEqual(row["mods"], ["shim", "hotspot-ota"])

    def test_no_mods_anywhere_is_an_error(self):
        with self.assertRaises(ValueError):
            self._run([])


# The upstream root ini the generator reads [esp32_ota] from, plus the env line that
# references it. Mirrors upstream's real shape: the server pin lives in one place.
OTA_ROOT_INI = """[esp32_ota]
lib_deps =
  ESP32Async/ESPAsyncWebServer @ 9.9.9
  file://arch/esp32/AsyncElegantOTA

[env:unused]
board = x
"""

OTA_ENV_INI = """[env:heltec_v4_repeater]
board = heltec_v4
build_flags =
  -D MAX_NEIGHBOURS=50
build_src_filter = foo
lib_deps =
  ${heltec_v4_oled.lib_deps}
  ${esp32_ota.lib_deps}
  bakercp/CRC32 @ ^2.0.0
"""


class OtaWebPageTestCase(InjectEnvTestCase):
    """The mod serves its own OTA page, so upstream's OTA web library is left out of the build."""

    PAGE = "<!doctype html><title>t</title><p>hello"

    def _setup(self, board="heltec_v4", ota_web_page=True, page=True):
        # Activation rides on the selected mod, not the board: declaring it here is what turns
        # the replacement on for any target that composes this mod.
        self._make_mod("hotspot-ota", {"0001": "id: \"0001\"\ntitle: x\nrequires: []\n"})
        if ota_web_page:
            self._write("mods/hotspot-ota/mod.yaml",
                        "name: hotspot-ota\nota_web_page: web/ota-page.min.html\n")
        self._make_overrides(board, "build_values: {}\n")
        if page:
            self._write("mods/hotspot-ota/web/ota-page.min.html", self.PAGE)
        self._write("upstream-src/platformio.ini", OTA_ROOT_INI)
        return self._write(f"upstream-src/variants/{board}/platformio.ini", OTA_ENV_INI)

    def _header(self, ini_path):
        return ini_path.parent.parent.parent / "src/helpers/esp32/OtaWebPage.h"

    def test_page_round_trips_and_is_deterministic(self):
        import gzip
        page = self._write("mods/hotspot-ota/web/ota-page.min.html", self.PAGE)
        first = gbc.render_ota_web_page(page)
        self.assertEqual(first, gbc.render_ota_web_page(page), "output is not reproducible")
        blob = bytes(int(b, 16) for b in re.findall(r"0x([0-9a-f]{2})", first))
        self.assertEqual(gzip.decompress(blob).decode(), self.PAGE)
        self.assertIn(f"MOBMESH_OTA_PAGE_LEN = {len(blob)};", first)

    def test_header_is_generated_into_the_tree(self):
        ini_path = self._setup()
        self._run(ini_path)
        header = self._header(ini_path)
        self.assertTrue(header.exists(), "OtaWebPage.h was not generated")
        self.assertIn("MOBMESH_OTA_PAGE[]", header.read_text())

    def test_ota_library_is_dropped_but_server_pin_kept(self):
        ini_path = self._setup()
        self._run(ini_path)
        result = ini_path.read_text()
        self.assertIn("ESP32Async/ESPAsyncWebServer @ 9.9.9", result,
                      "the server pin must come from upstream, not a copy in the generator")
        self.assertNotIn("AsyncElegantOTA", result)
        self.assertNotIn("${esp32_ota.lib_deps}", result)
        self.assertIn("bakercp/CRC32", result)

    def test_absent_key_leaves_lib_deps_alone(self):
        ini_path = self._setup(ota_web_page=False)
        self._run(ini_path)
        self.assertIn("${esp32_ota.lib_deps}", ini_path.read_text())
        self.assertFalse(self._header(ini_path).exists())

    def test_missing_page_fails(self):
        ini_path = self._setup(page=False)
        with self.assertRaises(SystemExit):
            self._run(ini_path)

    def test_no_placeholder_to_rewrite_fails(self):
        ini_path = self._setup()
        ini_path.write_text(OTA_ENV_INI.replace("  ${esp32_ota.lib_deps}\n", ""))
        with self.assertRaises(SystemExit):
            self._run(ini_path)

    def test_upstream_without_a_file_dependency_fails(self):
        ini_path = self._setup()
        self._write("upstream-src/platformio.ini",
                    OTA_ROOT_INI.replace("  file://arch/esp32/AsyncElegantOTA\n", ""))
        with self.assertRaises(SystemExit):
            self._run(ini_path)

    def test_page_path_escaping_the_mod_is_rejected(self):
        from project_config import ProjectModelError
        for bad in ("../../etc/passwd", "/etc/passwd", ""):
            with self.subTest(path=bad):
                self._setup()
                self._write("mods/hotspot-ota/mod.yaml",
                            f"name: hotspot-ota\nota_web_page: {bad!r}\n")
                ini_path = self.repo_root / "upstream-src/variants/heltec_v4/platformio.ini"
                with self.assertRaises((SystemExit, ProjectModelError)):
                    self._run(ini_path)

    def test_target_without_the_mod_keeps_upstream_ota(self):
        # A board cannot disable upstream's OTA while the replacement is absent, because
        # the same selection decides both.
        ini_path = self._setup(ota_web_page=False)
        self._run(ini_path)
        result = ini_path.read_text()
        self.assertIn("${esp32_ota.lib_deps}", result)
        self.assertNotIn("DISABLE_WIFI_OTA", result)
        self.assertFalse(self._header(ini_path).exists())




class HotspotPowerLevelTestCase(unittest.TestCase):
    def test_level_defaults_to_high_and_every_write_uses_it(self):
        source = (SCRIPT_PATH.parents[1] / "mods/hotspot-ota/files/src/helpers/esp32/HotspotOTA.cpp").read_text()
        self.assertIn("#ifndef PIN_HOTSPOT_PWR_ON\n#define PIN_HOTSPOT_PWR_ON HIGH", source)
        writes = [line for line in source.splitlines() if "digitalWrite(PIN_HOTSPOT_PWR" in line]
        self.assertTrue(writes)
        self.assertFalse([line for line in writes if "HIGH" in line or "LOW" in line])


if __name__ == "__main__":
    unittest.main()
