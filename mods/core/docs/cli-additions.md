# core CLI reference

[↩ Back to core readme](../README.md)

Commands answered by `core` on every MobMesh build, over serial and authenticated remote CLI. Core answers after every other mod, so a mod that handles one of these first takes precedence.

## Command index

| Command | Purpose |
| --- | --- |
| [`ver`](#ver) | Upstream version and build, plus the MobMesh build |
| [`poweroff`](#poweroff--shutdown) | Refused unless a mod provides a power-off that wakes |
| [`shutdown`](#poweroff--shutdown) | Same as `poweroff` |
| [`stats-core`](#stats-core) | Read battery and system statistics |
| [`stats-radio`](#stats-radio) | Read radio statistics |
| [`stats-packets`](#stats-packets) | Read packet counters |
| [`ping`](#ping) | Is a repeater reachable: time, hops and the weakest link SNR, named by its hop |
| [`trace`](#trace) | The same probe with each link's SNR both ways |
| [`get tz`](#tz) | Local time offset used in reports |
| [`set tz <offset>`](#tz) | Set the local time offset |
| [`set radio2.ulp <on\|off>`](#radio2ulp) | Let the ULP make second-channel hops while the CPU sleeps |
| [`get radio2.ulp`](#radio2ulp) | ULP hop counters and timing |
| [`set radio.agc.guard <b5\|a3\|default>`](#radioagcguard) | Choose the SX1262 AGC lock-up guard |
| [`get radio.agc.guard`](#radioagcguard) | The guard in use, and whether it is the default |
| [`get radio.health`](#radiohealth) | Receiver counts: recovered packets, recalibrations, empty wakes and receive errors by cause |
| [`get sleep.stats`](#sleepstats) | Idle light sleeps by what ended them: the 30 s timer, a mod's deadline or a packet |
| [`q <item>;<item>…`](#q) | Run several read-only commands and return their replies in one |
| [`qr`](#qr) | Send the last `q` reply again |

## ver

```text
ver
```

**Response format:**

```text
<upstream-version> (<upstream-build-date>) + MobMesh (<build-date> - <commit>)
```

## poweroff / shutdown

```
poweroff
shutdown
```

Upstream's power-off never wakes, so a remote node would stay off until someone visits it. Without a mod that provides a timed power-off, such as power-guard, both commands are refused:

| Response | Meaning |
| --- | --- |
| `ERR: poweroff not available in this build` | No mod in this build can power off and wake again |

## stats-core

```text
stats-core
```

**Response:** Native MeshCore system statistics: battery, uptime, errors, and queue state.

**Extension:** Allows the existing serial command over authenticated remote CLI.
Read-only; response fields follow the upstream firmware version.

## stats-radio

```text
stats-radio
```

**Response:** Native MeshCore radio statistics: noise floor, RSSI/SNR, and airtime.

**Extension:** Allows the existing serial command over authenticated remote CLI.
Read-only; response fields follow the upstream firmware version.

## stats-packets

```text
stats-packets
```

**Response:** Native MeshCore packet counters.

**Extension:** Allows the existing serial command over authenticated remote CLI.
Read-only; response fields follow the upstream firmware version.

[↩ Back to core readme](../README.md)

## ping

```text
ping <hash>
ping <hash> via <hash>,<hash>,...
ping last
```

| Parameter | Definition |
| --- | --- |
| `<hash>` | A repeater's path hash as `neighbors` shows it, at the node's hash width (4 hex digits at 2 bytes) |
| `via` | The repeaters between this node and the destination, in order, up to 5 (6 hops in all) |
| `last` | Reprint the most recent `ping` or `trace` result with its age; nothing is sent |

**Response:** one line, a few seconds after the command (a late reply over the remote CLI):

```
Reply 4ea1: time=1334ms hops=2 weakest(c5fb)=+10.50
```

`time` is the round trip measured here, `hops` the hops to the destination one way, `weakest(<hash>)` the lowest link SNR on the path in either direction, in dB, named by the hop at the far end of that link (`trace` shows both ends of it). No reply: `Request timed out.`, after a wait that grows with the hop count and the radio's airtime.

Over the remote CLI nothing is sent until the result is in, so no reply crosses the mesh while the trace does; a not-in-neighbours note arrives as the first line of the result.

**Effect:** sends one MeshCore TRACE out along the path and back the same way; stock repeaters forward it with no login. Repeaters not in the neighbour table are tried anyway, with a note: `c5fb not in neighbours, trying direct`.

| Response | Meaning |
| --- | --- |
| `ERR: <text> is not a hash, use <n> hex digits` | Not a full-width hex hash |
| `ERR: <hash> is the destination, leave it out of via` | The destination repeated in the path |
| `ERR: path too long (max 6 hops)` | More than 5 `via` hops |
| `ERR: ping already running` | One probe at a time |
| `ERR: no ping result yet` | `ping last` before any probe |

## trace

```text
trace <hash>
trace <hash> via <hash>,<hash>,...
trace last
```

Parameters, effect and errors as [`ping`](#ping).

**Response:** a header line, then one numbered line per link, numbered as `tracert` numbers hops. Each link shows the way out, then the way back; the SNR in brackets is how well the node at the arrowhead heard the signal, in dB. `me` is this repeater.

```
Trace to 4ea1 over 2 hops, 1334ms:
1  me→c5fb(+11.50) c5fb→me(+11.50)
2  c5fb→4ea1(+12.25) 4ea1→c5fb(+11.75)
```

A long trace that needs more than one reply ends the last with `Summary: time=<ms>ms hops=<n> weakest(<hash>)=<dB>`. No reply: `Trace to 4ea1 over 2 hops: no reply in 7s`.

## tz

```text
get tz
set tz <offset>
get diag.tz
set diag.tz <offset>
```

| Parameter | Definition |
| --- | --- |
| `offset` | Whole hours from UTC, -12 to +14, with or without `h` (`-5h`, `-5`, `+9`) |

**Response:** `> <hours>` for `get`; `OK` or `Error, must be from -12 to +14` for `set`; `ERR: could not save` when the file cannot be written.

**Storage:** persistent, in core's own file, stored as upstream's companion stores `tz_offset` (whole hours). A fixed offset with no daylight-saving rules: update it when the clocks change. `diag.tz` is the same setting under the name diag-report used; a node upgraded from diag-report keeps the offset it had there.

**Effect:** reports print local times when the offset is not 0, and UTC times when it is 0.

## radio2.ulp

```text
set radio2.ulp <on|off>
get radio2.ulp
```

With a second channel on and power saving on, the ULP coprocessor makes the hops while the CPU sleeps; a finished packet wakes the CPU. On by default wherever it can run: an ESP32-S3 with an SX126x whose radio lines are all RTC-capable, checked at runtime. `off` lasts until the next reboot, for comparisons.

**Response:** `OK ulp on` or `OK ulp off`; `off` where the board cannot use the ULP. For `get`:

```text
> on|off; sleeps=<n> swaps=<n> holds=<n> wakes=<n> late=<n> fail=<n> err=0x<hex> size=<n> rst=<n> up=<s>s tick=<us>us corr=<us>us swap=<us>us guard=<n>
```

| Field | Meaning |
| --- | --- |
| `sleeps`, `swaps` | CPU sleeps with the ULP hopping, and the hops it made |
| `holds` | Ticks it stayed put while a packet was arriving |
| `wakes` | Times it stopped for a finished packet |
| `late` | Times it was still busy when the CPU took the radio back |
| `fail`, `err`, `size` | Last refusal (1 load, 2 script, 3 packet waiting, 4 start, 5 ULP in use, 6 IRQ map), the loader's result and the program length |
| `rst`, `up` | Reset reason and seconds since boot |
| `tick`, `corr`, `swap` | Measured tick, the correction applied to its timer, and the time one hop takes |
| `guard` | Sleeps that found the selected AGC lock-up guard (`radio.agc.guard`) off and set it again |

## radio.agc.guard

```text
set radio.agc.guard <b5|a3|default>
get radio.agc.guard
```

SX1262 receivers can lock up after a strong signal. Two register settings stop it; one is on at a time.

| Parameter | Definition |
| --- | --- |
| `b5` | Register 0x08B5 bit 0 set, as upstream sets it; 0x08A3 left at its reset value 0x20 |
| `a3` | Register 0x08A3 reduced to its bit 0 (`0x08A3 &= 0x01`), as ST's STM32WL driver does; 0x08B5 bit 0 cleared. The default. With an LNA on, it keeps weak packets that `b5` loses to a strong signal off the channel |
| `default` | Forget the choice and follow the firmware's default, including a later firmware's |

**Response:** `> a3 (default)` while following the default, `> a3` or `> b5` after an explicit `set`. `OK` for `set`; `ERR: usage: set radio.agc.guard b5|a3|default`, `ERR: could not save`, or on other radios `ERR: radio.agc.guard needs an SX1262`.

**Storage:** persistent, in core's own file, and only after an explicit `set`; `set radio.agc.guard default` deletes it.

**Effect:** at once while the radio is awake and idle (standby or continuous receive), otherwise on the first loop pass that finds it so; a duty-cycled radio opens a short continuous window for it. Sleep resets both registers, so the chosen guard is applied again at boot, after every AGC reset, before every rx duty cycle sleep (its register joins the retained ones) and before every ULP sleep. diag judges and reports the chosen guard.

## radio.health

```text
get radio.health
```

Receiver counts since boot or the last `clear stats`, which also zeroes them:

| Field | Counts |
| --- | --- |
| `missed` | Receive interrupts that never reached the radio driver, so the packet was found by the radio's interrupt line instead: after a light sleep or a ULP sleep. Each one is read and relayed as normal; a count that climbs fast points at the sleep path. |
| `recal` | Receiver recalibrations: an AGC reset run on request instead of `agc.reset.interval`, which waits while rx duty cycle is armed, calibrating or paused. One runs every 30 minutes, or when the CPU die temperature has moved 5 °C either way since the last calibration, and only when the receiver is listening with no packet unread or arriving and none being sent; otherwise it is tried again until it can. Stays 0 on builds without rx duty cycle and while the radio is not duty-cycling. |
| `rxto` | Times the radio woke the driver without a packet to read: a receive timeout or a header error with no packet received. While rx duty cycle is armed these wake the driver, which reads nothing and restarts receive at once. `missed` counts only recovered packets, never these. Stays 0 on builds without rx duty cycle. |
| `crc` | Packets lost to a failed payload CRC: the radio flagged a CRC error, or reported no flags to tell the cause (radios other than SX126x and LR11x0). Counted in `recv_errors`. |
| `hdr` | Header errors with no valid header, which the radio library reports as a CRC failure: noise, not a lost packet. Not counted in `recv_errors`. |
| `nocrc` | Packets whose header says no payload CRC; MeshCore always sends one, so this is usually a damaged header. Counted in `recv_errors`. |
| `spi` | Any other failed read, such as a radio command timeout: driver timing, not a lost packet. Not counted in `recv_errors`. |

`recv_errors` in `stats-packets` and the app status counts `crc` + `nocrc`; stock firmware counts all four, so `crc` + `hdr` + `nocrc` + `spi` is the figure to compare against stock.

**Response:** `> missed=<n> recal=<n> rxto=<n> crc=<n> hdr=<n> nocrc=<n> spi=<n>`

## sleep.stats

```text
get sleep.stats
```

ESP32 only. With power saving on, the idle loop light-sleeps for up to 30 s, or less when a mod has timed work due sooner (a ping's timeout, a radio migration's cutover). Counts since boot or the last `clear stats`, which also zeroes them:

| Field | Counts |
| --- | --- |
| `timer` | Sleeps that ran the full 30 s |
| `deadline` | Sleeps cut short for a mod's timed work |
| `dio1` | Sleeps ended by the radio: a packet, or a receive timeout while rx duty cycle is armed |
| `other` | Sleeps ended by any other wake source |
| `refused` | Sleeps the board did not enter: sleep inhibited (OTA, hotspot), or a packet already waiting |
| `asleep` | Seconds spent in these sleeps |
| `secs` | Seconds the counts cover |

Wakes per hour are `(timer + deadline + dio1 + other) * 3600 / secs`. Work due within 50 ms is served awake rather than with a sleep, so two timers due close together share one wake. On nRF52 the reply is `ERR: ESP32 only; nRF52 sleeps until any interrupt`.

**Response:** `> timer=<n> deadline=<n> dio1=<n> other=<n> refused=<n> asleep=<n>s secs=<n>`

## q

```text
q <item>;<item>…
```

Each item is a read command, optionally followed by filters: `<command>|<filter>|<filter>…`. At most 16 items.

| Filter | Keeps |
| --- | --- |
| `N` | Field N (1-based), split on commas when the reply has one, else on spaces |
| `key=` or `key:` | The value after the key, up to the next comma, space or line end; JSON `"key":` works too |
| `LN` | Line N |
| `~text` | The first line containing `text` |
| `#` | The first number, sign and decimals included |

**Response:** one value per item in request order, separated by the unit separator (0x1F). `?` marks an unknown command or setting, `!` a command that is not a read (or an unknown filter), and an empty value a filter that matched nothing. When the next value does not fit in one reply, the reply ends with 0x1E and the item number to resend from.

**Effect:** none; only `get <setting>` and these reads run: `ver`, `board`, `clock`, `region`, `powersaving`, `powersaving auto`, `powersaving safe`, `tryset`, `diag`, `sinkhole stats`, `sinkhole advert`, `sinkhole list [from]`, `sync.region`, `sync.region|radio|time|policy publish.status`, `stats-core`, `stats-radio`, `stats-packets`, `power`. Each runs with the caller's own permissions.

## qr

```text
qr
```

**Response:** the last `q` reply exactly as sent, or `?` when there is none since boot.

**Effect:** none; nothing runs again.
