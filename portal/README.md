# MobMesh Portal

A LoRa radio for the MobMesh app. The app runs MeshCore and holds the user's identity and keys; the portal only moves packets between the radio and the app, over USB and BLE at the same time.

- Built from upstream MeshCore's `examples/kiss_modem` at a pinned tag, with this folder's files and patches on top.
- Separate from the repeater and room server builds: nothing under `mods/` or the shim changes for it.
- No identity, keys or crypto on the device. Configuration is guarded by an owner key once claimed.
- Battery or mains power mode, set by the app, picks the BLE timings, status light and RX duty cycle.
- RX duty cycle (every SX1262 board: Heltec V4, V4 R8, Wireless Tracker V2, T096, T1, RAK WisMesh Tag; and the LR1110 on the Seeed T1000-E): `files/examples/portal/core/rxdc/` is a copy of `mods/rx-duty-cycle`'s engine and geometry, and `PortalRxdc.cpp` holds a copy of its nRF52 PPI FEM gate; a CI test fails when they differ.

Protocol: [docs/protocol.md](docs/protocol.md).

## Layout

| Path | Holds |
| --- | --- |
| `targets.yaml` | Upstream tag, version, boards and their flags |
| `files/` | New files, copied into the upstream checkout at the same paths |
| `files/examples/portal/` | `main.cpp`, host links (USB, BLE), the reply router, owner key, settings |
| `files/examples/portal/core/` | Portable code, host-tested; `KissCore` comes from Ratatosk Modem 0.6.1 |
| `patches/` | Edits to upstream files, applied in filename order |
| `tests/` | Host tests (`python3 portal/build.py test`) |
| `build.py` | The build, the same locally and in `.github/workflows/build-portal.yml` |

## Build

```text
python3 portal/build.py test                       # host tests
python3 portal/build.py modem-test                 # upstream's KissModem tests on the patched modem
python3 portal/build.py build                      # every board
python3 portal/build.py build heltec_t096          # one board
python3 portal/build.py build --default-freq 907.525   # bench: test frequency until a host sets the radio
python3 portal/build.py catalog --out DIR           # catalog.json for the images in DIR (CI joins the per-board jobs)
```

Firmware lands in `~/.cache/mobmesh/portal-build/out/` as `<board>_portal_mobmesh.*` (`--out` to change).

## Boards

| Board | Status light |
| --- | --- |
| Heltec V4 | GPIO 35 (shared with the TX light) |
| Heltec Mesh Node T096 | – |
| Heltec V4.3 R8 | GPIO 46 (shared with the TX light) |
| Heltec Wireless Tracker V2 | – |
| Seeed T1000-E | – |
| RAK WisMesh Tag | – |
| Heltec T1 | – |
