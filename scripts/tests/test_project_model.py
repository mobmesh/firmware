import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "scripts"))

from project_config import ProjectModel, ProjectModelError


class CurrentProjectModelTestCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.model = ProjectModel.load(REPO_ROOT)

    def test_resolved_targets_preserve_release_identity(self):
        rows = {
            (target.board_id, target.role): target
            for target in self.model.build_plan.targets
        }
        self.assertEqual(set(rows), {
            ("heltec_v4", "repeater"),
            ("heltec_v4", "room_server"),
            ("heltec_v4_r8", "repeater"),
            ("heltec_v4_r8", "room_server"),
            ("xiao_c3", "repeater"),
            ("xiao_c3", "room_server"),
            ("grumpy_node", "repeater"),
            ("grumpy_node", "room_server"),
            ("heltec_v3", "repeater"),
            ("heltec_v3", "room_server"),
            ("xiao_s3_wio", "repeater"),
            ("xiao_s3_wio", "room_server"),
            ("rak3112", "repeater"),
            ("rak3112", "room_server"),
            ("ebyte_eora_s3", "repeater"),
            ("ebyte_eora_s3", "room_server"),
            ("station_g3_esp32", "repeater"),
            ("station_g3_esp32", "room_server"),
            ("waveshare_esp32s3_lr1121", "repeater"),
            ("waveshare_esp32s3_lr1121", "room_server"),
            ("heltec_t1", "repeater"),
            ("rak4631", "repeater"),
            ("rak3401", "repeater"),
            ("heltec_t114", "repeater"),
            ("sensecap_solar", "repeater"),
            ("xiao_nrf52", "repeater"),
            ("heltec_mesh_solar", "repeater"),
            ("heltec_tower_v2", "repeater"),
            ("heltec_t096", "repeater"),
            ("heltec_tracker_v2", "repeater"),
        })
        self.assertEqual(rows[("heltec_v4", "repeater")].asset_basename, "heltec_v4_rep_mobmesh")
        self.assertEqual(rows[("xiao_c3", "room_server")].asset_basename, "xiao_c3_room_mobmesh_beta")
        self.assertEqual(rows[("station_g3_esp32", "repeater")].asset_basename,
                         "station_g3_esp32_rep_mobmesh_beta")
        self.assertEqual(rows[("station_g3_esp32", "room_server")].ota_board_id, 7)
        self.assertEqual(rows[("waveshare_esp32s3_lr1121", "repeater")].ota_board_id, 8)
        self.assertEqual(rows[("grumpy_node", "repeater")].asset_basename, "grumpy_node_rep_mobmesh_beta")
        self.assertEqual(rows[("grumpy_node", "room_server")].ota_board_id, 9)
        self.assertEqual(rows[("waveshare_esp32s3_lr1121", "repeater")].asset_basename,
                         "waveshare_esp32s3_lr1121_rep_mobmesh_beta")
        self.assertEqual(rows[("heltec_v4", "room_server")].ota_role_id, 2)
        self.assertEqual(rows[("heltec_v4_r8", "repeater")].asset_basename, "heltec_v4_r8_rep_mobmesh_beta")
        self.assertEqual(rows[("heltec_v4_r8", "room_server")].ota_board_id, 20)
        self.assertEqual(rows[("heltec_v4_r8", "repeater")].mods, rows[("heltec_v4", "repeater")].mods)
        self.assertEqual(rows[("heltec_v4_r8", "room_server")].mods, rows[("heltec_v4", "room_server")].mods)
        self.assertEqual(rows[("heltec_v4", "repeater")].mods,
                         ("shim", "core", "hotspot-ota", "timing-safety", "try-settings", "power-guard", "sync-settings",
                          "flood-gate", "diag-reports", "direct-retry", "rx-duty-cycle", "media-mesh"))
        self.assertEqual(rows[("xiao_c3", "repeater")].mods,
                         ("shim", "core", "hotspot-ota", "timing-safety", "try-settings", "sync-settings", "flood-gate",
                          "diag-reports", "direct-retry", "rx-duty-cycle", "media-mesh"))
        for board in ("heltec_v4", "xiao_c3"):
            self.assertEqual(rows[(board, "room_server")].mods,
                             ("shim", "core", "hotspot-ota", "timing-safety", "try-settings", "sync-settings", "direct-retry"))
        self.assertEqual(rows[("heltec_t1", "repeater")].asset_basename, "heltec_t1_rep_mobmesh_beta")
        self.assertEqual(rows[("heltec_t1", "repeater")].ota_board_id, 10)
        self.assertEqual(rows[("heltec_t1", "repeater")].mods,
                         ("shim", "core", "timing-safety", "try-settings", "sync-settings", "flood-gate", "diag-reports",
                          "direct-retry", "rx-duty-cycle", "media-mesh"))
        self.assertTrue(rows[("heltec_t1", "repeater")].qemu_boot_check)
        self.assertEqual(rows[("rak4631", "repeater")].asset_basename, "rak4631_rep_mobmesh")
        self.assertEqual(rows[("rak4631", "repeater")].ota_board_id, 11)
        self.assertEqual(rows[("rak4631", "repeater")].mods, rows[("heltec_t1", "repeater")].mods)
        self.assertEqual(rows[("rak3401", "repeater")].asset_basename, "rak3401_rep_mobmesh_beta")
        self.assertEqual(rows[("rak3401", "repeater")].ota_board_id, 12)
        self.assertEqual(rows[("rak3401", "repeater")].mods, rows[("heltec_t1", "repeater")].mods)
        for board, board_id in (("heltec_t114", 13), ("sensecap_solar", 14), ("xiao_nrf52", 15), ("heltec_mesh_solar", 16), ("heltec_tower_v2", 17)):
            self.assertEqual(rows[(board, "repeater")].asset_basename, f"{board}_rep_mobmesh_beta")
            self.assertEqual(rows[(board, "repeater")].ota_board_id, board_id)
            self.assertEqual(rows[(board, "repeater")].mods, rows[("heltec_t1", "repeater")].mods)
        self.assertEqual(rows[("heltec_t096", "repeater")].asset_basename, "heltec_t096_rep_mobmesh_beta")
        self.assertEqual(rows[("heltec_t096", "repeater")].ota_board_id, 18)
        self.assertEqual(rows[("heltec_t096", "repeater")].mods, rows[("heltec_t1", "repeater")].mods)
        self.assertEqual(rows[("heltec_tracker_v2", "repeater")].asset_basename, "heltec_tracker_v2_rep_mobmesh_beta")
        self.assertEqual(rows[("heltec_tracker_v2", "repeater")].ota_board_id, 19)
        self.assertEqual(rows[("heltec_tracker_v2", "repeater")].mods, rows[("xiao_c3", "repeater")].mods)

    def test_platform_defaults_to_esp32_and_marks_nrf52(self):
        platforms = {(t.board_id, t.role): t.platform for t in self.model.build_plan.targets}
        self.assertEqual(platforms.pop(("heltec_t1", "repeater")), "nrf52")
        self.assertEqual(platforms.pop(("rak4631", "repeater")), "nrf52")
        self.assertEqual(platforms.pop(("rak3401", "repeater")), "nrf52")
        for board in ("heltec_t114", "sensecap_solar", "xiao_nrf52", "heltec_mesh_solar", "heltec_tower_v2", "heltec_t096"):
            self.assertEqual(platforms.pop((board, "repeater")), "nrf52")
        self.assertEqual(set(platforms.values()), {"esp32"})

    def test_build_plan_serialization_is_deterministic(self):
        self.assertEqual(self.model.build_plan.to_json(), ProjectModel.load(REPO_ROOT).build_plan.to_json())

    def test_build_plan_has_no_unused_schema(self):
        self.assertNotIn("schema", self.model.build_plan.as_dict())

    def test_rx_duty_cycle_is_gated_to_sx1262_boards(self):
        from project_config import Capability
        mod = self.model.mods["rx-duty-cycle"]
        self.assertIn(Capability.SX1262_RADIO, mod.required_capabilities)
        self.assertFalse(self.model.boards["waveshare_esp32s3_lr1121"].capability(Capability.SX1262_RADIO).satisfies_requirement)
        self.assertTrue(self.model.boards["heltec_v4"].capability(Capability.SX1262_RADIO).satisfies_requirement)

    def test_capability_state_is_present_in_every_target(self):
        for target in self.model.build_plan.targets:
            self.assertEqual(set(target.capabilities), {
                "wifi_station",
                "dual_ota",
                "battery_measurement",
                "external_power_control",
                "fem_lna_control",
                "deep_sleep_rail_shutdown",
                "sx1262_radio",
            })


class InvalidProjectModelTestCase(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.addCleanup(self.temp.cleanup)

    def write(self, relative: str, content: str):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content)

    def project(self, capability="unverified", requirement="required", core_mods="[shim, feature]"):
        self.write("build-targets.yaml", f"""
core_mods: {core_mods}
roles:
  repeater:
    ota_role_id: 1
    asset_role_abbrev: rep
    upstream_tag_prefix: repeater
    release_title: Repeater
    make_latest: true
targets:
  - board: board
    role: repeater
    build_env: board_repeater
    vendor_flasher_assets: true
    mods: []
    qemu_boot_check: false
""")
        self.write("variants/board/overrides.yaml", f"""
ota_board_id: 1
capabilities:
  battery_measurement: {capability}
build_values: {{}}
qemu:
  enabled: false
flasher:
  label: Board
  connect_note: Connect
  post_flash_note: Reset
""")
        self.write("variants/ota-board-ids.yaml", "board_ids:\n  - id: 1\n    board: board\n")
        self.write("mods/shim/mod.yaml", "name: shim\n")
        self.write("mods/feature/mod.yaml", f"""
name: feature
requirements:
  {requirement}: [battery_measurement]
""")

    def test_unverified_capability_does_not_satisfy_required_contract(self):
        self.project()
        with self.assertRaisesRegex(ProjectModelError, "board capabilities do not satisfy"):
            ProjectModel.load(self.root)

    def test_unverified_capability_is_allowed_for_optional_contract(self):
        self.project(requirement="optional")
        plan = ProjectModel.load(self.root).build_plan
        self.assertEqual(plan.targets[0].capabilities["battery_measurement"], "unverified")

    def test_calibrated_capability_is_rejected(self):
        self.project(capability="calibrated", requirement="optional")
        with self.assertRaisesRegex(ProjectModelError, "expected true, false, or unverified"):
            ProjectModel.load(self.root)

    def test_beta_target_marks_its_asset_name(self):
        self.project(requirement="optional")
        targets = self.root / "build-targets.yaml"
        targets.write_text(targets.read_text().replace("    qemu_boot_check: false\n", "    qemu_boot_check: false\n    beta: true\n"))
        self.assertEqual(ProjectModel.load(self.root).build_plan.targets[0].asset_basename, "board_rep_mobmesh_beta")

    def test_upstream_variant_defaults_to_board_id(self):
        self.project(requirement="optional")
        self.assertEqual(ProjectModel.load(self.root).boards["board"].upstream_variant, "board")

    def test_upstream_variant_is_carried_into_the_plan(self):
        self.project(requirement="optional")
        path = self.root / "variants/board/overrides.yaml"
        path.write_text("upstream_variant: long_upstream_name\n" + path.read_text())
        target = ProjectModel.load(self.root).build_plan.targets[0]
        self.assertEqual((target.board_id, target.upstream_variant), ("board", "long_upstream_name"))

    def test_numeric_ota_ids_are_carried_into_plan(self):
        self.project(requirement="optional")
        target = ProjectModel.load(self.root).build_plan.targets[0]
        self.assertEqual((target.ota_board_id, target.ota_role_id), (1, 1))

    def test_out_of_range_board_id_is_rejected(self):
        self.project(requirement="optional")
        path = self.root / "variants/board/overrides.yaml"
        path.write_text(path.read_text().replace("ota_board_id: 1", "ota_board_id: 65536"))
        with self.assertRaisesRegex(ProjectModelError, "ota_board_id: expected an integer"):
            ProjectModel.load(self.root)

    def test_duplicate_board_id_is_rejected(self):
        self.project(requirement="optional")
        target = self.root / "variants/board_identifier_far_too_long/overrides.yaml"
        target.parent.mkdir(parents=True)
        target.write_text((self.root / "variants/board/overrides.yaml").read_text())
        targets = self.root / "build-targets.yaml"
        targets.write_text(targets.read_text() + """
  - board: board_identifier_far_too_long
    role: repeater
    build_env: second_repeater
    vendor_flasher_assets: true
    mods: []
    qemu_boot_check: false
""")
        with self.assertRaisesRegex(ProjectModelError, "duplicate ota_board_id"):
            ProjectModel.load(self.root)

    def test_board_id_registry_is_required(self):
        self.project(requirement="optional")
        (self.root / "variants/ota-board-ids.yaml").unlink()
        with self.assertRaisesRegex(ProjectModelError, "ota-board-ids.yaml: file does not exist"):
            ProjectModel.load(self.root)

    def test_board_id_must_match_registry(self):
        self.project(requirement="optional")
        path = self.root / "variants/board/overrides.yaml"
        path.write_text(path.read_text().replace("ota_board_id: 1", "ota_board_id: 2"))
        with self.assertRaisesRegex(ProjectModelError, "registry reserves this ID"):
            ProjectModel.load(self.root)

    def test_retired_board_id_cannot_be_reused(self):
        self.project(requirement="optional")
        self.write("variants/ota-board-ids.yaml", "board_ids:\n  - id: 1\n    board: retired_board\n")
        with self.assertRaisesRegex(ProjectModelError, "registry reserves this ID for 'retired_board'"):
            ProjectModel.load(self.root)

    def test_registry_rejects_duplicate_ids(self):
        self.project(requirement="optional")
        path = self.root / "variants/ota-board-ids.yaml"
        path.write_text(path.read_text() + "  - id: 1\n    board: retired_board\n")
        with self.assertRaisesRegex(ProjectModelError, "duplicate OTA board ID 1"):
            ProjectModel.load(self.root)

    def test_registry_rejects_duplicate_board_names(self):
        self.project(requirement="optional")
        path = self.root / "variants/ota-board-ids.yaml"
        path.write_text(path.read_text() + "  - id: 2\n    board: board\n")
        with self.assertRaisesRegex(ProjectModelError, "duplicate OTA board 'board'"):
            ProjectModel.load(self.root)

    def test_unknown_qemu_console_is_rejected(self):
        self.project()
        path = self.root / "variants/board/overrides.yaml"
        path.write_text(path.read_text().replace("  enabled: false\n", "  enabled: false\n  console: uart1\n"))
        with self.assertRaisesRegex(ProjectModelError, "qemu.console"):
            ProjectModel.load(self.root)

    def test_duplicate_tag_prefix_is_rejected(self):
        self.project(requirement="optional")
        path = self.root / "build-targets.yaml"
        text = path.read_text().replace(
            "targets:\n",
            "  room_server:\n"
            "    ota_role_id: 2\n"
            "    asset_role_abbrev: room\n"
            "    upstream_tag_prefix: repeater\n"
            "    release_title: Room\n"
            "    make_latest: false\n"
            "targets:\n",
        )
        path.write_text(text)
        with self.assertRaisesRegex(ProjectModelError, "upstream_tag_prefix: also belongs to 'repeater'"):
            ProjectModel.load(self.root)

    def test_unknown_field_reports_its_source(self):
        self.project(requirement="optional")
        path = self.root / "variants/board/overrides.yaml"
        path.write_text(path.read_text() + "build_flags: {}\n")
        with self.assertRaisesRegex(ProjectModelError, r"overrides.yaml:root: unknown field.*build_flags"):
            ProjectModel.load(self.root)

    def test_patch_dependency_must_precede_dependent_patch(self):
        self.project(requirement="optional", core_mods="[feature, shim]")
        self.write("mods/shim/patches/0001_test.patch", "")
        self.write("mods/shim/patches/0001.meta.yaml", 'id: "0001"\ntitle: shim\n')
        self.write("mods/feature/patches/0001_test.patch", "")
        self.write(
            "mods/feature/patches/0001.meta.yaml",
            'id: "0001"\ntitle: feature\nrequires: [shim/0001]\n',
        )
        with self.assertRaisesRegex(ProjectModelError, "must be applied before feature/0001"):
            ProjectModel.load(self.root)

    def test_mod_bits_are_globally_unique(self):
        self.project(requirement="optional")
        self.write("mods/shim/mod.yaml", 'name: shim\nbit: 1\nimage_marker: "SHIM"\n')
        self.write(
            "mods/feature/mod.yaml",
            'name: feature\nbit: 1\nimage_marker: "FEATURE"\n',
        )
        with self.assertRaisesRegex(ProjectModelError, "bit: 1 also belongs to 'feature'"):
            ProjectModel.load(self.root)

    def test_mod_build_flags_are_globally_unique(self):
        self.project(requirement="optional")
        self.write("mods/shim/mod.yaml", "name: shim\nenv_flags: [WITH_FEATURE]\n")
        self.write("mods/feature/mod.yaml", "name: feature\nenv_flags: [WITH_FEATURE]\n")
        with self.assertRaisesRegex(ProjectModelError, "env_flags: 'WITH_FEATURE' also belongs"):
            ProjectModel.load(self.root)


if __name__ == "__main__":
    unittest.main(verbosity=2)
