# core

[↩ Back to firmware readme](../../README.md)

## Shared Code for Every MobMesh Build

`core` holds the code several mods share, so each mod does not carry its own copy. Every
target includes it, as it includes `shim`.

| File | What it provides |
| --- | --- |
| `ModFS.h` | One storage name for mods: SPIFFS on ESP32, InternalFS on nRF52 |
| `ModPlatform.h` | Chip-family mapping for mod code |
| `ModCliRows.cpp` | Commands that answer with up to 6 replies, each sent as its own message over LoRa |
| `CoreCli.cpp` | `ver`, the `stats-` commands over the remote CLI, and the refusal of a `poweroff` that would never wake ([CLI reference](docs/cli-additions.md)) |
| `CoreAgcGuard.cpp`, `CoreAgcGuardCli.cpp` | The SX1262 AGC lock-up guard: `b5` (0x08B5 bit 0) or `a3` (0x08A3 masked), applied at boot, after every AGC reset and before every warm sleep; `get`/`set radio.agc.guard` ([CLI reference](docs/cli-additions.md#radioagcguard)) |
| `ModTemperature.h` | The CPU die temperature for mods (not ambient or battery), averaged as floats so readings below 0 °C hold |
| `ModIdle.h` | The ESP32 1 ms idle rest, inlined into the main loop, and the first-sleep gate, latched so a `millis()` wrap never stops light sleep; the idle light sleep's length, up to 30 s and cut to the nearest mod deadline |
| `ModSleepDeadline.h` | Deadline arithmetic for `sleep_deadline` hooks (wrap-safe time left, the 50 ms minimum sleep that lets near-equal deadlines share a wake) |
| `CoreSleepStats.cpp` | The idle light sleep's length and `get sleep.stats`: wakes by cause (30 s timer, mod deadline, packet) ([CLI reference](docs/cli-additions.md#sleepstats)) |
| `esp32/CoreSleepClock.cpp`, `esp32/SleepClockMath.h` | ESP32 light-sleep timekeeping: ESP-IDF times each sleep with the RC slow clock calibrated warm, so the clock gains (about 500 ppm on a Heltec V4); each sleep is re-timed with a calibration taken as it ends, on boards that set `MOBMESH_SLEEP_CLOCK_CAL_CYCLES` |
| `CoreDcdc.cpp` | nRF52840 REG1 on DC-DC at boot, on boards whose `overrides.yaml` sets `MOBMESH_NRF52_DCDC` (the schematic has the DCC inductor, but upstream's `begin()` skips the step) |
| `ModProbe.cpp`, `CoreProbe.cpp` | `ping` and `trace` over MeshCore TRACE: one probe at a time, results sent to serial or as a late reply to the admin who asked; the light sleep ends at the probe's timeout ([CLI reference](docs/cli-additions.md#ping)) |
| `ModServices.cpp` | What mods ask of MeshCore: read settings and regions, send group and direct packets, sign, follow a tempradio trial. One copy serves the repeater and the room server, acting on what MyMesh hands over at startup. |
| `query/QueryCore.cpp`, `query/QueryIntegration.cpp` | `q`: batched, filtered reads of settings and status, so an app fills a page in one round trip instead of one per field. It reuses every existing `get` and read command, other mods' included, so nothing is frozen per page in the firmware; the app sends the filters, so reply formats stay the app's concern; anything not on the read list is refused. `qr` resends the last reply when it is lost in transit, without running anything again ([CLI reference](docs/cli-additions.md#q)) |

## Where code goes

- **shim:** only what has to sit inside an upstream file: hook call points and the accessors that read upstream internals.
- **core:** code used by two or more mods, or that applies to the whole board. It reaches upstream only through shim's hooks.
- **A feature mod:** code used by that mod alone.

[↩ Back to firmware readme](../../README.md)
