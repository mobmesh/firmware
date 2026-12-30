# Owner's Manual and Quick Reference

[↩ Back to firmware readme](../README.md)

**For:** MeshCore operators who are new to MeshCore Enhanced+  
**Document date:** 6 December 2026

MeshCore Enhanced+ is MeshCore with added safety protections and features for remote and regionally
coordinated mesh nodes. It is built against new upstream MeshCore releases as they occur.
Independent **mods** add remote firmware updates, battery protection, reversible settings,
signed settings distribution, and control over what a repeater forwards. The native radio,
routing, identity, CLI, repeater, and room-server behavior remain the foundation.

---

## Table of contents

1. [How the project is layered](#1-how-the-project-is-layered)
2. [`hotspot-ota`: remote updates and rollback](#2-hotspot-ota-remote-updates-and-rollback)
3. [`power-guard`: battery survival](#3-power-guard-battery-survival)
4. [`try-settings`: reversible configuration](#4-try-settings-reversible-configuration)
5. [`timing-safety`: clock and timer fixes](#5-timing-safety-clock-and-timer-fixes)
6. [`sync-settings`: fleet settings over the mesh](#6-sync-settings-fleet-settings-over-the-mesh)
   - [Publishers and subscribers](#publishers-and-subscribers)
   - [How a campaign works](#how-a-campaign-works)
   - [Region campaigns](#region-campaigns)
   - [Policy campaigns](#policy-campaigns)
   - [Radio campaigns](#radio-campaigns)
   - [Time campaigns](#time-campaigns)
   - [Status, reports, and aborts](#status-reports-and-aborts)
7. [`flood-gate`: what a repeater repeats](#7-flood-gate-what-a-repeater-repeats)
8. [`direct-retry`: resending missed direct packets](#8-direct-retry-resending-missed-direct-packets)
9. [`rx-duty-cycle`: lower power while listening](#9-rx-duty-cycle-lower-power-while-listening)
10. [`media-mesh`: a second channel for photos and audio](#10-media-mesh-a-second-channel-for-photos-and-audio)
11. [`diag-reports`: finding what is wrong](#11-diag-reports-finding-what-is-wrong)
12. [`core`: version, probes and time zone](#12-core-version-probes-and-time-zone)
13. [`shim`: the integration layer](#13-shim-the-integration-layer)
14. [Browser tools and initial flashing](#14-browser-tools-and-initial-flashing)
15. [Complete command and syntax reference](#15-complete-command-and-syntax-reference)

---

## 1. How the project is layered

Each build begins with a clean copy of the selected upstream MeshCore release. The project
then copies in mod-owned source, generates the connections between those mods and MeshCore,
and applies two small maintained patches where upstream code itself must change.

| Layer | Responsibility |
|---|---|
| **Upstream MeshCore** | Radio, packet routing, identity, native settings, CLI, repeater and room-server applications |
| **Shim** | Shared hook points and generated dispatch between MeshCore and installed mods |
| **Feature mods** | OTA, power management, reversible settings, synchronization, forwarding control, timing fixes, direct-path resends, receive power saving, a second radio channel, and diagnostics |
| **Board configuration** | Hardware facts such as GPIOs, battery thresholds, partitions, and supported capabilities |
| **Build and release checks** | Composition tests, strict patch application, compatibility builds, identity stamping, and emulated boot |

The repository runs its automated tests on every change. Separately, each release
target must pass patch application, compilation, partition-size and metadata checks. Where
emulation is configured, the exact app image slated for release must boot and answer its CLI.

### Installed mods

| Mod | What it adds | Where it ships |
|---|---|---|
| [hotspot‑ota](#2-hotspot-ota-remote-updates-and-rollback) | Remote Wi-Fi/cellular firmware updates, OTA slot tools, WAN/NTP verification, and rollback protection | ESP32 targets |
| [power‑guard](#3-power-guard-battery-survival) | Battery-aware power saving, brownout avoidance, deep-sleep rail control, and bounded power-off | Heltec V4 repeater |
| [try‑settings](#4-try-settings-reversible-configuration) | Timed trials for settings that may strand a remote node | All targets |
| [timing‑safety](#5-timing-safety-clock-and-timer-fixes) | Long-uptime timer correction and safe elapsed-time reporting after reboot | All targets |
| [sync‑settings](#6-sync-settings-fleet-settings-over-the-mesh) | Signed region, policy, radio, and time campaigns | All targets |
| [flood‑gate](#7-flood-gate-what-a-repeater-repeats) | Allows an operator to temporarily opt out of repeating channel floods; useful to protect the mesh from attack | Repeaters |
| [direct‑retry](#8-direct-retry-resending-missed-direct-packets) | Resends a direct packet when the next hop misses it | All targets |
| [rx‑duty‑cycle](#9-rx-duty-cycle-lower-power-while-listening) | Lets the radio sleep between short listens while power saving is on | SX1262 repeaters |
| [media‑mesh](#10-media-mesh-a-second-channel-for-photos-and-audio) | A second channel for photos and audio from MediaMesh apps | SX1262 repeaters |
| [diag‑reports](#11-diag-reports-finding-what-is-wrong) | Finds the cause behind link, noise, battery and radio problems and suggests one fix | Repeaters |
| [core](#12-core-version-probes-and-time-zone) | Shared code, plus version, reachability probes and the report time zone | All targets |
| [`shim`](#13-shim-the-integration-layer) | Generated integration and shared safety interlocks | All targets |

The [complete command reference](#15-complete-command-and-syntax-reference) is at the end of
this manual. The command tables inside each feature section focus on common tasks and
examples.

---

## 2. [<u>hotspot-ota</u>↗](../mods/hotspot-ota/README.md): remote updates and rollback

`hotspot-ota` lets a repeater or room server update itself without a person at the site. It
can power an attached cellular hotspot, join configured Wi-Fi, verify WAN access, download
the correct firmware, write the inactive OTA slot, and reboot. It also hardens MeshCore's
local `start ota` upload mode and protects a newly installed image with a probation
period that rolls back an image that crashes or cannot hear the mesh.

### Common tasks

| Scenario | Commands | Result |
|---|---|---|
| Configure Wi-Fi | `set ota.wan.wifi <ssid>,<password>` | Saves credentials independently of normal node preferences |
| Find nearby Wi-Fi | `ota wan survey` | Scans once; use the suggested `next` offset to page through results |
| Prove WAN and NTP | `ota wan verify`, then `ota wan verify` again | Tests the path and restores the Wi-Fi/GPIO state it found; the second run shows the result |
| Save the normal firmware URL | `set ota.fw.url <url>` | Keeps future remote update commands short |
| Start a remote update | `start ota wan update` | Queues the saved URL for background download and installation |
| Update on a schedule | `set ota.wan.auto on`, then `get ota.wan.auto.status` | Checks every `ota.wan.auto.interval` days; installs a new image once `ota.wan.auto.confirm` checks in a row find it |
| Watch progress | `get ota.status` | Shows join, check, download, verify, then `succeeded`, `done` (nothing to install, such as the same build), `failed` or `canceled` |
| Cancel safely | `ota cancel` | Stops work before verification or partition commit begins |
| Inspect fallback | `get ota.slot` | Shows both OTA slots and whether the standby image is actually valid |
| Check probation | `get ota.slot`, `ota slot confirm` | Shows whether new firmware is still proving itself; `ota slot confirm` accepts it early |
| Use local upload mode | `start ota`, `get ota.ap`, `stop ota` | Starts, inspects, or ends the local Wi-Fi upload page |

The [full OTA and WAN syntax](#15-complete-command-and-syntax-reference) is included in the
final command table.

### Example: configure Wi-Fi

If the network name is unknown, run `ota wan survey`; follow a `next N` result with
`ota wan survey N`, or use `ota wan survey refresh` to scan again.

One-time setup:

```text
set ota.wan.wifi MyHotspot,my-password
ota wan verify
```

`ota wan verify` runs in the background. Run it again to see how it went, as with
`ota wan survey`:

```text
ota wan verify
  -> OK - verifying
ota wan verify
  -> WAN OK; NTP OK; state restored (proven)
```

The result is shown for 2 minutes; after that, `ota wan verify` starts a new check, and
`ota wan verify refresh` always does. `get ota.wan.health` keeps the latest result and the
`proven` flag.

### Example: start a remote firmware update

The MobMesh web flasher automatically saves the correct firmware URL for supported repeater
images. After a manual flash, set it once before using the short update command:

```text
set ota.fw.url <url>
```

Start the update:

```text
start ota wan update
get ota.status
```

After reboot, inspect both slots:

```text
get ota.slot
```

The active image reports `pending: boot <seconds>s` for the first 90 seconds, then
`pending: mesh <adverts>/3 <minutes>m` while it waits to hear the mesh, and finally `valid`.
The other slot reports `standby`; `dirty` there means a failed download partly overwrote it.

### Example: timed automatic updates

Needs a proven WAN setup. The schedule counts from the moment it is turned on:

```text
ota wan verify
ota wan verify          (again, once it shows proven)
set ota.wan.auto.interval 7d
set ota.wan.auto.confirm 2
set ota.wan.auto on
```

The reply states the schedule:

```text
OK - checks every 7d at 14:05 UTC, next 10-26; installs on the 2nd check that finds a new release
```

After a check that found a new release, status shows it being counted:

```text
> on; next 11-02 14:05 UTC; v1.18.1 (a1b2c3d) 1 of 2
```

Checks skip while the clock is unset, while a sync-settings campaign holds a lock, or while
another update is active, and wait for the next interval. A release this node rolled back
from is never reinstalled automatically.

### Example: diagnose the WAN path without updating

```text
ota wan join
ota wan check
ota wan leave
get ota.wan.radio
```

The final command shows whether the Wi-Fi driver, link, and hotspot power are off after leaving.

Or use the combined verification routine:

```text
ota wan verify
```

Use `ota wan verify` when the goal is an unattended health check that also attempts NTP and
proves the original Wi-Fi and hotspot-power states were restored.

### What protects the node

- The image identity is checked early, before paying to download the complete image.
- An image for another board or role is refused.
- An image without `hotspot-ota` is refused because installing it would remove remote WAN
  updating.
- The complete image's appended SHA-256 must match; this check has no override.
- Destructive commands are refused while flash is being written.
- A new image remains on probation for 90 seconds, then, if the node heard the mesh before the
  update, until it hears the mesh again (up to an hour, prompting neighbors with an advert).
- A probation failure returns to the previous slot automatically.
- The hotspot rail is forced off during startup so a reset cannot leave the modem powered.

`set ota.fw.marker off` is a one-attempt recovery override for installing an unstamped image.
It never bypasses SHA-256, and it may deliberately remove the ability to update remotely.

### Hardware note

The Heltec V4 hotspot-power output is validated on GPIO47. The Xiao ESP32-C3 can use Wi-Fi
already in range, but its external hotspot-power GPIO remains unverified. Do not connect or
rely on that rail-control output until its board configuration has been measured and updated.

---

## 3. [<u>power-guard</u>↗](../mods/power-guard/README.md): battery survival

`power-guard` keeps a weak battery from becoming an unrecoverable boot loop. It can engage
normal power saving as voltage falls, leave service before the pack reaches the measured
boot floor, deep-sleep with the radio rails off, and wake periodically until the battery has
recovered. It currently ships only on the Heltec V4 repeater because that is the target whose
battery divider and thresholds have been measured.

Automatic power saving and safe sleep have separate controls: `powersaving auto` manages
normal savings as voltage falls and rises; `powersaving safe` controls when the repeater
leaves service to protect the battery.

### Common tasks

| Scenario | Commands | Result |
|---|---|---|
| Inspect automatic power saving | `powersaving auto` | Shows whether automatic saving is enabled and active |
| Enable automatic saving | `powersaving auto on` | Lets the measured battery ladder control normal power saving |
| Inspect brownout protection | `powersaving safe` | Shows the failsafe state, threshold, and latest reading |
| Enable the failsafe | `powersaving safe on` | Allows the node to leave service before a boot loop |
| Set the safe threshold | `powersaving safe.mv <mv>` | Saves a gauge-millivolt threshold; `0` disables it |
| Sleep temporarily | `poweroff <seconds>` | Sleeps for 60–86400 seconds and then wakes |
| Read remote diagnostics | `stats-core`, `stats-radio`, `stats-packets` | Makes native statistics available through authenticated remote CLI |

See the [full power command syntax](#15-complete-command-and-syntax-reference) at the end.

### What happens during a low-battery event

1. Several agreeing measurements are required; one transmit dip does not trigger a state
   change.
2. Normal power saving engages at the board's automatic threshold.
3. At the safe threshold, the node leaves service and deep-sleeps.
4. Each wake measures the battery before starting the LoRa radio.
5. If the pack is still weak, the node sleeps again on a widening schedule.
6. At the measured resume threshold, normal operation returns.

The Heltec V4 build also turns off and latches the LoRa front-end rail during deep sleep.
Measured sleep current is about 14 µA rather than roughly 4 mA with that rail left on.

### Safety boundaries

- Voltage values are board facts, not portable defaults.
- An unmeasured board gets zero thresholds, which disables automatic action.
- `poweroff` always requires a wake duration. Builds without power-guard refuse upstream's
  permanent form.
- While the battery is below the hotspot resume level, OTA joins, verification, and updates
  are refused so the modem load cannot cause the brownout being avoided.

---

## 4. [<u>try-settings</u>↗](../mods/try-settings/README.md): reversible configuration

`try-settings` is for changes that may sever remote contact or need to be judged at the
installation site. It snapshots the current value, applies a replacement for a bounded time,
and restores the old value unless the operator confirms the trial while the node is still
reachable on the new setting.

### Common tasks

| Scenario | Commands | Result |
|---|---|---|
| Try a setting for five minutes | `tryset 300 tx 14` | Applies the value and starts a revert timer |
| Inspect the trial | `tryset` | Shows the key, trial state, and time remaining |
| Keep the value | `tryset keep` | Persists the active trial |
| Revert now | `tryset revert` | Restores the saved value immediately |
| Try radio parameters | `tryset 300 radio 910.525,62.5,7,6` | Uses MeshCore's native temporary-radio mechanism |

The [complete `tryset` syntax and key list](#15-complete-command-and-syntax-reference) appear
in the final reference.

### Example workflow

```text
tryset 300 flood.max 4
tryset
```

If the node still answers from the far side:

```text
tryset keep
```

If the change behaves badly:

```text
tryset revert
```

Doing nothing is also safe: the timer restores the previous value.

### Why `keep` has a deadline

`tryset keep` is accepted only while the trial is active. Reaching the node on the trial
setting is evidence that the setting did not strand it. A confirmation after automatic
reversion would prove nothing.

The rollback record is written before the setting changes. A reboot ends and reverts a trial
rather than attempting to resume a countdown whose context may no longer be trustworthy.

---

## 5. [<u>timing-safety</u>↗](../mods/timing-safety/README.md): clock and timer fixes

`timing-safety` has no operator commands. It carries two small upstream corrections that are
important on unattended hardware: deadline comparisons continue working when the 32-bit
millisecond counter wraps after about 49 days, and elapsed “last heard” output no longer
turns into years of nonsense when a reboot resets the wall clock.

The mod works automatically whenever the firmware runs. NTP from `hotspot-ota` and signed
time campaigns from `sync-settings` provide the actual clock-setting mechanisms described in
their own sections.

---

## 6. [<u>sync-settings</u>↗](../mods/sync-settings/README.md): fleet settings over the mesh

`sync-settings` distributes selected configuration from trusted publishers to participating
repeaters and room servers. It uses ordinary MeshCore flood routing, so intermediate relays
can run stock firmware. The mod supports four campaign types: region, policy, radio, and
time.

| Campaign | What a subscriber receives |
|---|---|
| [Region](#region-campaigns) | A managed region overlay; the native region list stays intact. |
| [Policy](#policy-campaigns) | Selected operating settings for its area. |
| [Radio](#radio-campaigns) | A coordinated move to new LoRa settings, with fallback if confirmation fails. |
| [Time](#time-campaigns) | Signed clock samples that correct a materially wrong clock. |

### Publishers and subscribers

A **publisher** captures or defines an update, signs it with the node's MeshCore identity,
and transmits it in repeated rounds. Publishing does not require the publisher to subscribe
to that campaign type.

A **subscriber**—also called a receiver—accepts a campaign only when:

1. that campaign type is on;
2. the campaign's channel matches the subscriber's configured channel; and
3. the signing public key is in the subscriber's trusted publisher list.

Receiver setup:

```text
sync.publisher add <full-public-key>
set sync.channel release
sync.region on
sync.policy on
sync.radio on
sync.time on
```

Enable only the campaign types wanted. The full public key can be read on the publisher with
the native `get public.key` command or copied through the browser configurator.

| Concept | Purpose |
|---|---|
| Trusted publisher key | Defines who has authority to change enabled sync types |
| Channel | Selects a stream such as `release` or `early`; it is not a password |
| Per-publisher generation | Rejects old campaigns without forcing independent publishers to coordinate |
| Campaign lock | Keeps an incomplete dataset bound to one publisher and one signed update |

Trust is shared across region, policy, radio, and time. Removing a publisher revokes future
authority but retains replay history. `forget` is a separate action that erases that history.
The [full trust and channel command reference](#15-complete-command-and-syntax-reference) is
at the end.

### How a campaign works

Region, policy, and radio publication use repeated rounds. The dataset or migration plan is
captured once; every round sends the same signed campaign.
Policy and radio campaigns, and small region overlays, need two LoRa messages per round:
an announcement and one data chunk. Time uses a single signed message per sample.

| Step | Publisher | Subscriber |
|---:|---|---|
| 1 | Captures data and signs an announcement | Checks type, channel, publisher, generation, scope, and signature |
| 2 | Sends signed chunks | Retains valid chunks for the locked campaign |
| 3 | Repeats the same round later | Fills any gaps from later rounds |
| 4 | Finishes the bounded schedule | Verifies the complete digest, saves safely, then activates |

Larger region overlays use more chunks; later rounds can fill gaps left by lost frames.

Security and resilience are layered:

- announcements, chunks, confirmations, aborts, and time samples are signed;
- replay history is stored per publisher and dataset;
- complete datasets carry a SHA-256 digest;
- storage records are versioned, paired, and validated before use;
- decompression is bounded and happens only after frame authentication;
- incomplete data never replaces a working region overlay; and
- standard MeshCore relays can forward campaigns without acting on them.

#### What these protections mean in practice

| Scenario | Protection and result |
|---|---|
| Someone replays an old valid campaign | Stored generation history rejects it. |
| Someone creates a campaign with an unapproved key | The subscriber ignores untrusted publishers. |
| Someone pretends to be an approved publisher | The signature fails without the publisher's private key. |
| A valid publisher uses a different channel | The subscriber rejects the channel mismatch. |
| A packet changes or is damaged in transit | Signature and integrity checks discard it. |
| Chunks from different campaigns become mixed | The campaign lock rejects unrelated chunks. |
| One or more chunks are lost | Later rounds fill gaps; incomplete data is never applied. |
| A complete transfer contains the wrong bytes | The complete SHA-256 digest must match. |
| Compressed input is malformed or expands too far | Bounded decompression rejects it safely. |
| A forged abort or radio confirmation is transmitted | Signed control messages reject it. |
| Power fails while persistent state is being updated | Startup selects a complete, validated storage record. |
| A standard MeshCore repeater forwards campaign traffic | It relays packets without gaining authority or applying them. |

These protections establish authenticity and safe application, not secrecy. Campaign traffic
can cross a public mesh, and the channel name is visible. A trusted publisher is deliberately
being granted authority over every enabled campaign type, so its private key must be protected.

Publication means the publisher started the campaign. It does not prove that every possible
subscriber received it. Status and reports describe the local node's view only.

### [<u>Region campaigns</u>↗](../mods/sync-settings/docs/region.md)

#### What region sync does

Region campaigns carry a separate 32-entry region **overlay**. The native MeshCore list
remains untouched and keeps its own 32 entries.

| Native region list | Synchronized overlay |
|---|---|
| Managed with native `region` commands | Managed with `sync.region` commands |
| Locally controlled | Publisher-managed while sync is enabled |
| Never overwritten by sync | Atomically replaced by an accepted campaign |
| Up to 32 entries | Up to 32 additional entries |

Overlay matches take priority, while an exact flood deny in either table wins. Turning
`sync.region off` immediately removes the overlay from routing but does not erase it.

While `sync.region` is on, native `region`, `region list allowed` and `region list denied`
also list the overlay after the native entries, each name ending in `~`, so native tools
such as the MeshCore app and config.meshcore.io show it.
Those entries are read-only to native commands, and
`region load` skips them, so saving from a native tool never copies them.

#### Subscriber example

```text
sync.publisher add <full-public-key>
set sync.channel release
sync.region on
sync.region publish.status
```

After a campaign arrives:

```text
sync.region
sync.region publish.report 1
```

#### Publisher example

Build and save the publishing overlay:

```text
sync.region def us us-al|us us-fl
sync.region save
```

Publish unscoped on channel `release`:

```text
sync.region publish * release
sync.region publish.status
```

A named scope can be used instead of `*` when the publisher has a matching flood-enabled
native or overlay region:

```text
sync.region publish us-al release
```

Region payloads compress automatically when doing so saves at least one whole LoRa frame.
`-raw` forces one campaign to remain uncompressed for diagnosis.

Publishing an intentionally empty overlay requires explicit confirmation:

```text
sync.region publish * release -empty
```

Without `-empty`, a cleared working list is refused rather than becoming a mesh-wide erase.

#### Local overlay management

```text
sync.region put us
sync.region put us-al us
sync.region denyf us-al
sync.region save
```

Changes are live in RAM immediately and persistent only after `save`. `reload` discards
unsaved edits. A future accepted campaign replaces local overlay edits while sync remains on.

See the [complete region command reference](#15-complete-command-and-syntax-reference) for
listing, hierarchy definition, flood flags, removal, clear, reload, publication, schedules,
status, reports, and generation recovery.

### [<u>Policy campaigns</u>↗](../mods/sync-settings/docs/policy.md)

#### What policy sync does

Policy campaigns carry selected native operating settings that a mesh may want consistent:

```text
flood.max              flood.max.unscoped     flood.max.advert
advert.interval        flood.advert.interval  path.hash.mode
loop.detect            multi.acks             af
txdelay                agc.reset.interval     repeat.gate
```

Credentials and radio settings are not included. Once a policy is applied, its native
settings remain even if `sync.policy` is later turned off.

`repeat.gate` is the one added policy setting. Upstream room servers normally forward floods
without consulting regions. With `repeat.gate on`, a room server uses its region view as a
forwarding gate. It remains off by default to preserve upstream behavior.

#### Subscriber example

```text
sync.publisher add <full-public-key>
set sync.channel release
sync.policy on
sync.policy publish.status
```

After application:

```text
sync.policy publish.report 1
```

#### Publisher example

Set and verify the desired native values on the publisher, then capture them:

```text
sync.policy publish * release
sync.policy publish.status
```

The default schedule sends one round every 12 hours for 3 days. Region and policy schedules
are independent and configurable for the next campaign:

```text
set sync.policy.publish.interval 12h
set sync.policy.publish.duration 3d
```

An interrupted multi-setting apply is recovered at boot so a receiver is not left with an
unexplained mixture. See the [full policy syntax](#15-complete-command-and-syntax-reference)
for schedules, raw transmission, reports, abort, and exceptional generation reset.

### [<u>Radio campaigns</u>↗](../mods/sync-settings/docs/radio.md)

#### What radio sync does

A radio campaign coordinates movement from current settings **R1** to new settings **R2**.
A frequency, bandwidth, or spreading-factor change separates R2 nodes from R1 immediately,
so the migration is announced repeatedly, can include temporary rehearsals, and is not saved
until the publisher proves the new path by transmitting a matching signed confirmation on R2.

```text
R1 plans -> optional R2 test windows -> common cutover to temporary R2
         -> signed R2 confirmations -> save R2 or fall back to R1
```

Receivers do not need an accurate wall clock. The signed publisher time establishes the
schedule and each receiver advances it with a monotonic timer. Later campaign copies can
improve that estimate only by moving the publisher's apparent time forward; a slower route
cannot postpone cutover.

#### Subscriber example

```text
sync.publisher add <full-public-key>
set sync.channel release
sync.radio on
sync.radio publish.status
```

A receiver stages the complete plan while remaining on R1. At cutover it moves temporarily
to R2. If no matching confirmation arrives during the confirmation window, it returns to R1
without saving R2.

#### Publisher example

Review the six-value schedule:

```text
get sync.radio.schedule
```

Default:

```text
10m,0m,0m,360m,5m,45m
```

The fields are campaign interval, test interval, test window, campaign duration,
confirmation interval, and confirmation window.

Arm the exact migration:

```text
sync.radio publish.arm * release 915,125,8,0
```

Launch by repeating it exactly:

```text
sync.radio publish.go * release 915,125,8,0
```

Coding rate `0` preserves each receiver's current CR. The arm is RAM-only and expires after
six hours. Frequency, bandwidth, and spreading-factor bounds match native MeshCore.

Optional absolute UTC cutover:

```text
sync.radio publish.arm * release 915,125,8,0 @2026-10-01T03:00Z
sync.radio publish.go  * release 915,125,8,0 @2026-10-01T03:00Z
```

Radio owns the campaign lock while active. Region and policy campaigns cannot start or be
accepted, and time samples wait, because moving the transport underneath another update
would strand it.

Cancellation is signed and repeated. Before cutover it is sent on R1; during confirmation it
is sent on R2. Once durable saving begins, cancellation is too late. The [full radio command
reference](#15-complete-command-and-syntax-reference) includes schedule, status, reports, and
abort.

### [<u>Time campaigns</u>↗](../mods/sync-settings/docs/time.md)

#### What time sync does

Time campaigns repair clocks that are materially wrong. They are intentionally coarse: a
few seconds of LoRa flood delay are acceptable, while a clock wrong by tens of minutes,
months, or years is not.

Each sample is one signed frame containing the publisher's time and **action tolerance**.
The receiver changes its clock only when its difference exceeds that publisher-selected
tolerance in either direction.

| Receiver difference with a 20-minute tolerance | Action |
|---|---|
| 19 minutes slow or fast | Leave the clock unchanged |
| 21 minutes slow | Set it forward |
| 21 minutes fast | Set it backward |

There are no chunks and no time payload to store or roll back. Replay protection is based on
the publisher's campaign generation, not on whether the published epoch is numerically larger.

#### Subscriber example

```text
sync.publisher add <full-public-key>
set sync.channel release
sync.time on
sync.time publish.status
```

Every trusted publisher is authorized to correct the clock while time sync is on.

#### Publisher example

Create a weekly heartbeat lasting six months:

```text
set sync.time.tolerance 20m
set sync.time.publish.interval 7d
set sync.time.publish.duration 180d
sync.time publish * release
```

One fresh sample is sent immediately and then at each interval. The schedule survives reboot;
missed intervals collapse into one fresh sample rather than a burst.

If `ota wan verify` has previously proven a hotspot path, set an independent NTP refresh
cadence:

```text
set sync.time.ntp.interval 7d
```

The publisher refreshes its own clock before the next qualifying sample, then signs the time
it trusts. Without a proven hotspot it uses the local clock, and after a reset it waits until
that clock is believable.

See the [full time command reference](#15-complete-command-and-syntax-reference) for tolerance,
sample duration, NTP cadence, status, and local schedule abort.

### Status, reports, and aborts

| Campaign | Current state | Last outcome | Abort behavior |
|---|---|---|---|
| Region | `sync.region publish.status` | `sync.region publish.report 1` | Stops outbound work or incomplete reception; never rolls back an applied overlay |
| Policy | `sync.policy publish.status` | `sync.policy publish.report 1` | Stops outbound work or incomplete reception; never rolls back applied policy |
| Radio | `sync.radio publish.status` | `sync.radio publish.report 1` | Cancels a pending migration before durable commit |
| Time | `sync.time publish.status` | Included in status | Stops future samples on this publisher only |

Status shows this node's current work. For example, a region publisher that has finished
one of seven rounds may report:

```text
sync.region publish.status
  -> sync:on layr:on step:publishing rnd:1/7
gen:42 tout:- lock:-
regn:* chnl:release
rpts:0 ERR:0
```

A policy subscriber receiving one of three chunks may report:

```text
sync.policy publish.status
  -> sync:on step:receiving chnk:1/3
gen:42 tout:11m lock:-
regn:* chnl:release
rpts:0 ERR:0
```

`gen` is the campaign generation, `tout` the receiving timeout, `lock` the publication
guard, and `rpts` the number of available reports or warnings. `ERR` counts current errors.
Unlike status, a report records how the latest campaign ended:

```text
sync.region publish.report 1
  -> 1/1 gen 42 applied; replay settled hops 0x1,1x3
```

The hop tally `0x1,1x3` means one frame arrived directly and three arrived through one
relay. It describes this receiver's successful path, not a mesh census.

For region and policy, abort sends two signed notices. A subscriber that already applied the
campaign keeps it. A public flood cannot guarantee that every receiver heard an undo request,
so abort means **stop unfinished work**, not **reverse history**.

---

## 7. [<u>flood-gate</u>↗](../mods/flood-gate/README.md): what a repeater repeats

`flood-gate` lets an operator stop a repeater forwarding channel floods that entered the mesh
through a listed repeater near their origin, or that carry a path hash narrower than a set
width. Its command is `sinkhole`. Every entry is a timeout: 24 hours by default, 168 at most.
It ships on every repeater target.

### Common tasks

| Scenario | Commands | Result |
|---|---|---|
| Check an entry before enforcing it | `sinkhole watch a1b2 chan public` | Counts matching floods but still forwards them |
| See what it would catch | `sinkhole show 1` | Match count, hop position, path width, last match |
| Enforce it | `sinkhole add a1b2 24 chan public` | Drops matching floods for 24 hours |
| Drop narrow-path floods from anyone | `sinkhole add * 168 minbytes 2` | Floods with 1-byte path hashes stop at this repeater |
| List entries | `sinkhole list` | One line per entry by slot |
| Lift an entry | `sinkhole remove a1b2` | Forwarding resumes at once |
| Check totals | `sinkhole stats` | Drops, watch matches and entries in use since boot |

See the [full sinkhole syntax](#15-complete-command-and-syntax-reference) at the end.

### What an entry matches

- Only channel messages and datagrams; adverts, direct messages, requests and logins always pass.
- The listed repeater must be among the first three hops from the origin (`depth` changes this);
  further down the path the flood forwards normally.
- Scoped and unscoped floods are treated alike. Direct-routed traffic is untouched.
- A repeater's own packets leave with an empty path, so an entry catches what it relays, not what
  it sends.

### Safety boundaries

- Matching packets are still received and processed locally; only forwarding stops.
- Every entry expires. Time left counts uptime, is saved every 10 minutes, and survives a reboot.
- Up to 16 entries. Re-adding the same hash and channel replaces the entry and restarts its timer.
- `*` needs `minbytes`, so one entry can never silence every channel flood.

---

## 8. [<u>direct-retry</u>↗](../mods/direct-retry/README.md): resending missed direct packets

Stock MeshCore sends a direct message along one fixed path, once. If any repeater on that path
misses it, the message is lost. `direct-retry` lets a repeater notice the miss and send the
packet again. It ships on every target and is off until you turn it on.

### Common tasks

| Scenario | Commands | Result |
|---|---|---|
| Turn resends on | `set direct.retry on` | Saved and working at once |
| Check whether it is on | `get direct.retry` | Shows `on` or `off` |
| See whether it helps | `get direct.retry.stats` | Packets resent, and how many were then delivered, since boot |
| Find a weak next hop | `get direct.retry.hops` | Resends and successes for each next repeater, up to 8 |

See the [full direct-retry syntax](#15-complete-command-and-syntax-reference) at the end.

### How it works

- After passing a direct packet on, the repeater listens for the next repeater to pass it on in turn.
- If it hears nothing, it sends the packet again, up to twice.
- The last hop to a phone or companion gets one resend, because a stock device cannot answer.
- A repeater that is itself the destination sends one short reply, so the sender stops resending.

### Safety boundaries

- Turning it off drops any resends still waiting.
- With `repeat` off the node relays nothing, so only its own direct messages are protected.
- A packet that waits 10 seconds without going out is given up rather than sent late.

---

## 9. [<u>rx-duty-cycle</u>↗](../mods/rx-duty-cycle/README.md): lower power while listening

Normally the radio listens all the time. With `rx-duty-cycle`, while power saving is on, the
radio sleeps between short listens and still wakes in time to catch every packet's start. It
ships on every SX1262 repeater. It is on by default on the Heltec V4, Heltec T096 and Heltec
Wireless Tracker V2, and off on other boards until it has been tested on them.

### Common tasks

| Scenario | Commands | Result |
|---|---|---|
| See what the radio is doing | `get radio.rxdc` | The mode, and whether the radio is sleeping between listens now |
| Save power while power saving is on | `set radio.rxdc auto` | The radio sleeps between listens whenever power saving runs |
| Always listen continuously | `set radio.rxdc off` | Stock behavior, even with power saving on |
| Also save the LNA's power | `set radio.fem.rxdc on` | Heltec V4.3, V4.3 R8, T096 and Wireless Tracker V2 only; on by default |

See the [full rx-duty-cycle syntax](#15-complete-command-and-syntax-reference) at the end.

### Measured savings

Idle current with power saving on:

| Board | LNA | Listening continuously | With `rx-duty-cycle` |
|---|---|---|---|
| Heltec V4 repeater | off | 8.4 mA | 4.8 mA |
| Heltec V4.3 repeater | on | 15.0 mA | 9.5 mA |
| Heltec T096 | on | 16.3 mA | 12.4 mA |
| Heltec Wireless Tracker V2 | on | 18.8 mA | 11.5 mA |

### Safety boundaries

- The radio listens continuously again before every send, channel scan and receiver reset.
- Three failed attempts to start sleeping in a row return the radio to continuous listening; it
  is never left deaf.
- Radio settings too fast to sleep safely (SF7 at 500 kHz, for example) keep continuous listening.
- Noise-floor readings are taken only while listening continuously, so they stay accurate.
- It stands aside while a second channel (`radio2`) is on.

---

## 10. [<u>media-mesh</u>↗](../mods/media-mesh/README.md): a second channel for photos and audio

`media-mesh` lets one radio take turns listening on the main channel and on a second channel.
Photos and short audio from MediaMesh apps then travel on the second channel without loading
the main mesh. It ships on every SX1262 repeater and is off until you turn it on.

### Common tasks

| Scenario | Commands | Result |
|---|---|---|
| Join the MediaMesh channel | `set radio2 mediamesh` | 911.150 MHz, 250 kHz, SF7, CR 4/5, listening and sending |
| Favor range over speed | `set radio2 mediamesh-range` | The same channel at 125 kHz |
| Use your own channel | `set radio2 <freq>,<bw>,<sf>,<cr>,<rx\|rxtx>` | `rx` only listens there; `rxtx` also sends |
| Check traffic and switching | `get radio2.status` | Packets on each channel, number of switches, and anything holding it on main |
| Turn it off | `set radio2 off` | The node stays on its main channel |

See the [full media-mesh syntax](#15-complete-command-and-syntax-reference) at the end.

### How it works

- While idle, the radio switches between the two channels. It stays put while a packet is
  arriving or being sent.
- A packet goes back out on the channel it arrived on. Traffic never crosses between channels.
- The main channel is unchanged, so stock nodes need nothing.
- Setting a MediaMesh channel also adds the `mediamesh` flood region if it is missing. Turning
  `radio2` off removes it again, but a region you added yourself is left alone.
- Apps that ask for the second channel can find the repeater and mark it.

### What it costs

- **Shared time, not a second receiver:** while busy on one channel, the radio misses the other.
- **Power:** about 9 mA with power saving on, against about 4.7 mA with `radio2` off (Heltec V4,
  LNA off). Boards that cannot sleep between switches use about 15 mA. USB stops answering while
  the board sleeps.
- **Stock senders on the second channel:** a short message start can fall between visits and be missed.
- **One duplicate check for both channels:** a packet sent on both is relayed only on the first one heard.

### Safety boundaries

- A second channel that overlaps the main one is refused.
- The radio stays on main during a `diag` scan, an LNA study or test, a hotspot or OTA session,
  and while a temporary radio trial overlaps the second channel.

---

## 11. [<u>diag-reports</u>↗](../mods/diag-reports/README.md): finding what is wrong

`diag-reports` watches links, noise, the receiver, the battery and temperature, and connects
them by time of day. Instead of a page of numbers, it names the one cause that explains what
is going wrong and suggests one fix. It ships on every repeater.

### Common tasks

| Scenario | Commands | Result |
|---|---|---|
| See everything at once | `diag` | Every area on one screen, the leading cause, and one fix |
| Confirm the cause | `diag probe` | Runs the one live check that fits the leading cause |
| Check each neighbor | `diag radio.links` | How solid each neighbor link is |
| Check channel noise | `diag radio.noise` | Noise over the last 24 hours in 4-hour blocks |
| Look for nearby interference | `diag radio.rfscan` | A scan 4 MHz either side of the mesh frequency |
| Decide whether the LNA helps | `diag radio.lna start` | Switches the LNA on and off for up to 48 hours, then advises |
| Check the battery | `diag batt`, `diag batt.history` | The last 24 hours, and the morning low over 30 days |
| Check the temperature | `diag temp` | CPU temperature now and over 30 days |
| Start over | `clear diag` | Clears every diag history |

See the [full diag-reports syntax](#15-complete-command-and-syntax-reference) at the end.

### Example: the summary

```text
diag
  -> 🔗 Links    🟡 C5FB drops in noise
     📶 LNA      🟢 on helps (+18%)
     📡 Nearby   🟢 nothing close
     🔊 Noise    🔴 Loud 8am-5pm
     🛡 Guard    🟢 No Freezes
     📉 Decodes  🟡 4.5%, from noise
     🔋 Battery  🟢 holding, 3.98V
     📊 Load     🟢 channel 6% busy
     🧭 Paths    🟢 spread over 3
     🕐 Clock    🟢 in step
     ~
     🩺 Diag     🔴 noise 8am-5pm
     Best fix: scan at 9am to find it.
     See: diag radio.rfscan
     (sure: seen 5 of 5 days)
```

Green is fine, yellow is worth watching, red needs action. The last lines name the cause, the
fix, the command that shows the evidence, and how sure the report is.

### How it works

- Everything is kept by hour of day, so a problem is blamed on the cause active in the same
  hours. A link that drops only in the loud hours is a noise problem, not a link problem.
- "How sure" counts the days the same cause showed up in the same hours.
- The **Guard** line watches for receiver freezes, which SX126x radios can suffer after a strong signal.
- Slow commands answer `ok, scanning ~5s` at once and send the report when done.
- Reports use local time once `set tz` is set (see [core](#12-core-version-probes-and-time-zone)).

### Safety boundaries

- Automatic captures are limited in number and never transmit. `diag auto off` turns them off;
  `diag auto pause` stops them for a while.
- Of the live checks, only a ping to a neighbor transmits.
- The LNA study runs only on boards that can switch the LNA, and puts it back when finished.
- Temperatures are the CPU's own, not the air or the battery.

---

## 12. [<u>core</u>↗](../mods/core/README.md): version, probes and time zone

`core` is code that several mods share, and it ships on every target. It also adds a few
everyday commands: the firmware version, reachability probes, and the time zone used in reports.

### Common tasks

| Scenario | Commands | Result |
|---|---|---|
| Show the firmware version | `ver` | The MeshCore version and build, plus the MobMesh build |
| Check a repeater is reachable | `ping <hash>` | Round-trip time, hop count, and the weakest link on the way |
| See every link on the way | `trace <hash>` | Signal quality of each link, in both directions |
| Probe along a chosen path | `ping <hash> via <hash>,<hash>` | Up to 5 repeaters between, in order |
| Show the last result again | `ping last` | Nothing is sent |
| Use local time in reports | `set tz -5` | Whole hours from UTC, -12 to +14 |

`<hash>` is the repeater's short ID as `neighbors` shows it.

See the [full core syntax](#15-complete-command-and-syntax-reference) at the end.

### Example: ping and trace

```text
ping 4ea1
  -> Reply 4ea1: time=1334ms hops=2 weakest(c5fb)=+10.50

trace 4ea1
  -> Trace to 4ea1 over 2 hops, 1334ms:
     1  me→c5fb(+11.50) c5fb→me(+11.50)
     2  c5fb→4ea1(+12.25) 4ea1→c5fb(+11.75)
```

Each number in brackets is how well the node at the arrowhead heard the other, in dB. No answer
gives `Request timed out.`

### Good to know

- `ping` and `trace` work through stock repeaters, with no login. One probe runs at a time.
- Over the remote CLI, the result arrives as one reply once the probe has finished.
- The time zone has no daylight-saving rules: change it when the clocks change.
- `poweroff` and `shutdown` are refused unless the build can wake itself again (power-guard), so
  a remote node is never switched off for good.

---

## 13. [<u>shim</u>↗](../mods/shim/README.md): the integration layer

`shim` is the shared boundary between upstream MeshCore and the feature mods. It provides
generated startup, loop, CLI, packet, region, radio, and safety hook dispatch so each feature
does not maintain its own patch against upstream. Its ordering also lets safety checks act
before a lower-priority command handler—for example, refusing `poweroff` while an OTA write
is active.

Shim has no user configuration. With no feature mod claiming a command, normal MeshCore
dispatch continues. Build-time validation rejects incompatible hook ownership instead of
allowing an invalid mod combination to reach a device.

---

## 14. Browser tools and initial flashing

The browser tools at `https://tools.mobmesh.org/` flash both Enhanced+ and stock MeshCore.
Connect the device with a data-capable USB cable, select the board and role, and follow the
prompts in Chrome, Edge, or another Chromium-based browser.

The flasher can:

- enter flash mode automatically on supported boards;
- preserve identity and settings during an upgrade;
- rebuild SPIFFS safely when the partition layout changes;
- apply the selected radio and regional setup after flashing; and
- choose native or synchronized region commands according to the feature bits in the image
  actually flashed.

After first boot, confirm normal MeshCore radio and routing behavior before enabling sync or
attempting a remote WAN update.

---

## 15. Complete command and syntax reference

Parameters in angle brackets are required. Values in square brackets are optional.
Alternatives separated by `|` mean choose one value; do not type the brackets themselves.

### MeshCore commands

These are native MeshCore commands whose behavior or availability is extended by this
project.

| Command / syntax | Purpose and important limits |
|---|---|
| `ver` | Show running firmware version information. |
| `start ota` | Start the native local upload AP through the hardened handler. |
| `poweroff <seconds>` / `shutdown <seconds>` | Deep sleep for 60–86400 seconds, then wake. Needs power-guard; refused in builds without it. |
| `stats-core` | Show native core and battery statistics; also allowed over authenticated remote CLI. |
| `stats-radio` | Show native radio statistics; also allowed remotely. |
| `stats-packets` | Show native packet counters; also allowed remotely. |

### hotspot-ota commands

| Command / syntax | Purpose and important limits |
|---|---|
| `set ota.wan.wifi <ssid>,<password>` | Save WAN Wi-Fi credentials; changing them clears proven WAN health. |
| `get ota.fw.url` | Show the saved default firmware URL. |
| `set ota.fw.url <url>` | Save the URL used by `start ota wan update`. |
| `start ota wan <url>` | Queue a WAN firmware update from the supplied URL. |
| `start ota wan update` | Queue an update using the saved URL. |
| `get / set ota.wan.auto <on\|off>` | Timed automatic updates; default off. `on` needs `proven=yes` WAN health. |
| `get / set ota.wan.auto.interval <N>d` | Days between automatic checks, 4–90; default `7d`. |
| `get / set ota.wan.auto.confirm <N>` | Checks in a row that must find the same new image before it installs, 2–10; default 2. |
| `get ota.wan.auto.status` | Next check time, last result, or the image being counted. |
| `get ota.status` | Show background OTA or WAN-verification progress and result. |
| `ota cancel` | Cancel before verification or commit begins. |
| `set ota.fw.marker <on\|off>` | One-attempt, RAM-only identity-check override; SHA-256 remains mandatory. |
| `get ota.slot` | Inspect both slots: the active one's state or probation stage, the standby one's state and image validity. |
| `ota slot confirm` | Accept firmware on probation now. |
| `ota slot boot <A\|B>` | Reboot immediately into a verified image in the selected slot. |
| `get ota.ap` | Show local upload AP state and remaining lifetime. |
| `stop ota` | End local upload AP mode; refused during an active write. |
| `ota wan join` | Join configured Wi-Fi without downloading. |
| `ota wan check` | Check WAN reachability while joined. |
| `ota wan survey` | Scan nearby Wi-Fi networks once; show names and whether each is open. |
| `ota wan survey <offset>` | Show the saved results starting at the suggested `next` offset. |
| `ota wan survey refresh` | Discard saved results and start a fresh scan. |
| `ota wan verify [refresh]` | Check WAN and NTP, then restore the initial Wi-Fi/GPIO state; run again for the result, `refresh` to recheck. |
| `ota wan leave` | Disconnect Wi-Fi and drop hotspot power. |
| `get ota.wan.health` | Show latest `WAN_n\|NTP_n`, restore state, and durable `proven` flag. |
| `get ota.wan.radio` | Show ESP32 Wi-Fi, driver, link, and hotspot-power states. |
| `get ota.wan.pwr` | Show hotspot power state; external rail control is currently validated only on Heltec V4. |
| `set ota.wan.pwr <on\|off>` | Drive hotspot power directly; refused during active OTA service. Do not use an unverified board pin. |

### power-guard commands

These commands are available on the Heltec V4 repeater.

| Command / syntax | Purpose and important limits |
|---|---|
| `powersaving auto` | Show automatic power-saving state and transitions. |
| `powersaving auto <on\|off>` | Enable or disable automatic power saving. |
| `powersaving safe` | Show brownout failsafe state, threshold, and reading. |
| `powersaving safe <on\|off>` | Enable or disable the failsafe without changing its threshold. |
| `powersaving safe.mv <mv>` | Set safe threshold in gauge millivolts; `0` disables it. |

### try-settings commands

| Command / syntax | Purpose and important limits |
|---|---|
| `tryset <seconds> <key> <value>` | Trial an allowlisted setting for 60–86400 seconds. |
| `tryset <seconds> radio <freq>,<bw>,<sf>,<cr>` | Trial radio parameters through native `tempradio`. |
| `tryset` | Show the running trial and time remaining. |
| `tryset keep` | Persist the active trial; refused after it expires. |
| `tryset revert` | Restore the previous value immediately. |

### timing-safety

`timing-safety` has no operator commands.

### flood-gate commands

These commands are available on repeaters, over serial and authenticated remote CLI.

| Command / syntax | Purpose and important limits |
|---|---|
| `sinkhole list [from]` | List entries by slot from `from` (default 1); a full reply ends with `next <slot>`. |
| `sinkhole show <slot>` | Show one entry with its match, hop-position, path-width and last-match counters. |
| `sinkhole add <hash\|*> [hours] [chan <channel>] [depth <n\|any>] [minbytes <2\|3>]` | Drop matching channel floods. Hash is 2–6 hex digits; hours 1–168, default 24; depth 1–63, default 3. |
| `sinkhole watch <hash\|*> [hours] [chan <channel>] [depth <n\|any>] [minbytes <2\|3>]` | As `add`, but count matches without dropping. |
| `sinkhole remove <hash\|*> [chan <channel>]` | Lift entries; without a channel, every entry for that hash. |
| `sinkhole clear` | Lift every entry. |
| `sinkhole stats` | Drops, watch matches and entries in use since boot. |

### sync-settings commands

#### Shared configuration and publisher trust

| Command / syntax | Purpose and important limits |
|---|---|
| `get sync.channel` | Show the subscriber's receive channel. |
| `set sync.channel <channel>` | Save 1–16 letters, digits, `-`, or `_`; all sync types must be off. |
| `sync.publisher list [offset]` | List complete trusted/retained keys; zero-based offset, up to two per reply. |
| `sync.publisher add <full-public-key>` | Authorize a 64-character hexadecimal public key for all enabled campaign types. |
| `sync.publisher remove <full-public-key>` | Revoke trust and cancel its inbound work; retain replay history. |
| `sync.publisher forget <full-public-key>` | After removal, erase the record and replay history. |

#### Region campaigns and overlay

| Command / syntax | Purpose and important limits |
|---|---|
| `sync.region [offset]` | Show the RAM overlay as an indented tree; use the final `next` offset for another page. |
| `sync.region put <name> [<parent>]` | Add or update a flood-enabled entry; parent must already exist. |
| `sync.region def <token> [<token> ...]` | Load compact MeshCore-style hierarchy notation into RAM. |
| `sync.region allowf <name>` | Flood-enable an existing overlay entry. |
| `sync.region denyf <name>` | Flood-deny an existing overlay entry. |
| `sync.region remove <name>` | Remove an entry; children must be removed first. |
| `sync.region save` | Persist RAM edits; incoming campaigns may later replace them. |
| `sync.region clear` | Empty RAM only; follow with `save` to persist. |
| `sync.region reload` | Discard RAM edits and reload the saved overlay. |
| `sync.region <on\|off>` | Enable or disable campaign acceptance and overlay participation. A subscriber needs a channel to enable it. |
| `sync.region publish <region\|*> <channel> [-empty] [-raw]` | Publish the captured overlay; `-empty` confirms a clear and `-raw` disables compression. |
| `sync.region publish.reset <region\|*> <channel> [-empty] [-raw]` | Publish exceptional generation-history recovery. |

#### Policy campaigns

| Command / syntax | Purpose and important limits |
|---|---|
| `sync.policy <on\|off>` | Enable or disable future policy acceptance; applied settings remain. |
| `get repeat.gate` | Show whether room-server repeats use region eligibility. |
| `set repeat.gate <on\|off>` | Gate room-server forwarding by regions; off preserves upstream behavior. |
| `sync.policy publish <region\|*> <channel> [-raw]` | Publish the current selected native policy values. |
| `sync.policy publish.reset <region\|*> <channel> [-raw]` | Publish exceptional generation-history recovery. |

#### Shared region and policy campaign controls

| Command / syntax | Purpose and important limits |
|---|---|
| `get sync.<region\|policy>.publish.interval` | Show the publication round interval. |
| `set sync.<region\|policy>.publish.interval <N>h` | Save a 3–24 hour interval for the next campaign. |
| `get sync.<region\|policy>.publish.duration` | Show publication duration. |
| `set sync.<region\|policy>.publish.duration <N>d` | Save a 1–4 day duration for the next campaign. |
| `sync.<region\|policy> publish.abort` | Abort outbound work or cancel inbound reception; no rollback. |
| `sync.<region\|policy> publish.status` | Show local publishing, receiving, quiet, recovery, or idle state. |
| `sync.<region\|policy> publish.report [page]` | Show local outcome and warnings; pages start at 1. |

#### Radio campaigns

| Command / syntax | Purpose and important limits |
|---|---|
| `sync.radio <on\|off>` | Enable or disable radio plans; enable requires a channel and trusted publisher. |
| `get sync.radio.schedule` | Show six radio campaign timing values. |
| `set sync.radio.schedule <campaign>,<test-interval>,<test-window>,<duration>,<confirm-interval>,<confirm-window>` | Save the six minute-valued fields. |
| `sync.radio publish.arm <region\|*> <channel> <freq>,<bw>,<sf>,<cr> [@UTC]` | Validate and preview; the RAM-only arm expires after six hours. |
| `sync.radio publish.go <region\|*> <channel> <freq>,<bw>,<sf>,<cr> [@UTC]` | Launch only when it exactly matches the arm. `cr=0` preserves local CR. |
| `sync.radio publish.abort` | Cancel a pending publish or received migration before durable commit. |
| `sync.radio publish.status` | Show phase, radio side, channel, and cutover. |
| `sync.radio publish.report [page]` | Show `committed`, `identical`, `cr-only`, `fallback`, `aborted`, or `fault`. |

#### Time campaigns

| Command / syntax | Purpose and important limits |
|---|---|
| `sync.time <on\|off>` | Enable or disable trusted time samples. A subscriber needs a channel to enable it. |
| `get sync.time.tolerance` | Show the action tolerance placed in samples. |
| `set sync.time.tolerance <N>m` | Save the required tolerance, 1–1440 minutes. |
| `get sync.time.publish.interval` | Show the sample interval. |
| `set sync.time.publish.interval <N>h\|<N>d` | Save 1 hour–30 days; it must not exceed duration. |
| `get sync.time.publish.duration` | Show schedule duration. |
| `set sync.time.publish.duration <N>d` | Save 1–365 days. |
| `get sync.time.ntp.interval` | Show the publisher's NTP refresh cadence. |
| `set sync.time.ntp.interval <N>h\|<N>d\|0` | Save 1 hour–365 days, or `0` for every sample. |
| `sync.time publish <region\|*> <channel>` | Start a persistent signed time-sample schedule. |
| `sync.time publish.abort` | Stop future samples locally; previously accepted corrections stand. |
| `sync.time publish.status` | Show on/off, active schedule, next/final sample, and latest received result. |

### core commands

| Command / syntax | Purpose and important limits |
|---|---|
| `ping <hash>` | Probe a repeater: round-trip time, hops and the weakest link SNR. One probe at a time. |
| `ping <hash> via <hash>,<hash>,...` | Probe along a given path; up to 5 repeaters between (6 hops in all). |
| `ping last` | Show the most recent `ping` or `trace` result again; nothing is sent. |
| `trace <hash>` / `trace <hash> via ...` / `trace last` | As `ping`, with each link's SNR in both directions. |
| `get tz` | Show the report time offset. |
| `set tz <offset>` | Whole hours from UTC, -12 to +14 (`-5`, `+9`); no daylight-saving rules. |
| `get radio2.ulp` | Show how the second channel's switching runs while the CPU sleeps. |
| `set radio2.ulp <on\|off>` | `off` lasts until the next reboot, for comparisons; default on where the board supports it. |

### direct-retry commands

These commands are available on every target, over serial and authenticated remote CLI.

| Command / syntax | Purpose and important limits |
|---|---|
| `get direct.retry` | Show whether resends are on. |
| `set direct.retry <on\|off>` | Turn resends on or off; default off. Turning off drops pending resends. |
| `get direct.retry.stats` | Counters since boot: resent, stopped by echo or reply, given up, won. |
| `get direct.retry.hops` | Resends and wins per next hop, up to 8; `none` before any resend. |

### rx-duty-cycle commands

These commands are available on SX1262 repeaters.

| Command / syntax | Purpose and important limits |
|---|---|
| `get radio.rxdc` | Show the mode and what the radio is doing now. |
| `set radio.rxdc <auto\|off>` | `auto` sleeps between listens while power saving runs; default `auto` on Heltec V4, T096 and Wireless Tracker V2, `off` elsewhere. |
| `get radio.rxdc.timeout` | Show the false-preamble timeout setting. |
| `set radio.rxdc.timeout <on\|off>` | Stop listening early on a false packet start; default off. |
| `get radio.fem.rxdc` | Show whether the LNA is bypassed while the radio sleeps. |
| `set radio.fem.rxdc <on\|off>` | KCT8103L FEM boards only; default on. |

### media-mesh commands

These commands are available on SX1262 repeaters.

| Command / syntax | Purpose and important limits |
|---|---|
| `get radio2` | Show the second channel's settings, or `off`. |
| `set radio2 <mediamesh\|mediamesh-range\|off>` | Use a preset or turn the second channel off; default off. |
| `set radio2 <freq>,<bw>,<sf>,<cr>,<rx\|rxtx>[,<preamble>]` | Custom channel: 150–960 MHz, SF 5–12, CR 5–8, preamble 8–512 or `auto`. Refused if it overlaps the main channel. |
| `get radio2.status` | Packets per channel, switches, switch timing, and any hold on main. |
| `get radio2.cross`, `get tx.reply`, `get tempradio2` | Fixed values (`off`, `auto`, `off`) kept for app compatibility; other values are refused. |

### diag-reports commands

These commands are available on repeaters, over serial and authenticated remote CLI.

| Command / syntax | Purpose and important limits |
|---|---|
| `diag` / `diag radio` | Every area on one screen, one cause, one fix. |
| `diag probe` | Run the one live check that matches the leading cause; only a ping transmits. |
| `diag auto [on\|off\|pause [min]]` | Switch the automatic captures, which never transmit. |
| `diag radio.links` | How solid each neighbor link is. |
| `diag radio.noise` | Channel noise over 24 hours, in 4-hour blocks. |
| `diag radio.rfscan` | Scan the mesh frequency ±4 MHz for nearby interference. |
| `diag radio.lna` | LNA study progress, or the last result. |
| `diag radio.lna start [hours]` | Start an LNA study, 6–168 hours, default 48; boards with a switchable LNA only. |
| `diag radio.lna stop` | End the study early. |
| `set radio.fem.rxgain auto` | Let the LNA switch on or off per 2-hour block, learned from ping tests. |
| `diag batt` | Battery over the last 24 hours. |
| `diag batt.history` | Morning battery low over 30 days. |
| `diag temp` | CPU temperature now and over 30 days. |
| `clear diag` | Clear every diag history and start over. |

[↩ Back to firmware readme](../README.md)
