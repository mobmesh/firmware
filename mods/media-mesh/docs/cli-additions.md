# media-mesh CLI reference

[↩ Back to media-mesh readme](../README.md)

Commands added by `media-mesh`, available over serial and authenticated remote CLI.

`<value>` denotes a required parameter. `[value]` is optional.

## Command index

| Command | Purpose |
| --- | --- |
| [`get radio2`](#radio2) | The second channel's settings |
| [`set radio2 <value>`](#radio2) | Set, or turn off, the second channel |
| [`get radio2.status`](#radio2status) | Counters and switch timing |
| [`set radio2.ulp <on\|off>`](#radio2ulp) | Hand hops to the ULP while the CPU sleeps |
| [`get radio2.ulp`](#radio2ulp) | ULP hop counters and timing |
| [`get radio2.cross`](#fixed-settings) | Always `off` |
| [`set radio2.cross off`](#fixed-settings) | Accepted; any other value is refused |
| [`get tx.reply`](#fixed-settings) | Always `auto` |
| [`set tx.reply auto`](#fixed-settings) | Accepted; any other value is refused |
| [`get tempradio2`](#fixed-settings) | Always `off` |
| [`set tempradio2 off`](#fixed-settings) | Accepted; any other value is refused |

## radio2

```text
get radio2
set radio2 off
set radio2 mediamesh
set radio2 mediamesh-range
set radio2 <freq>,<bw>,<sf>,<cr>,<mode>[,<preamble>]
```

| Parameter | Definition |
| --- | --- |
| `mediamesh` | 911.150 MHz, 250 kHz, SF7, CR 4/5, `rxtx` |
| `mediamesh-range` | 911.150 MHz, 125 kHz, SF7, CR 4/5, `rxtx` |
| `freq` | 150-960 MHz |
| `bw` | 7.8, 10.4, 15.6, 20.8, 31.25, 41.7, 62.5, 125, 250 or 500 kHz |
| `sf` | 5-12 |
| `cr` | 5-8, the coding rate's denominator |
| `mode` | `rx` listens only; `rxtx` also sends |
| `preamble` | 8-512 symbols, or `auto` (the default) |

**Response:** `> off`, or `> <freq>,<bw>,<sf>,<cr>,<mode>,<preamble>` with ` (auto)` after an automatic preamble, for `get`. `OK` for `set`, or one of `Error: use set radio2 ...`, `Error: overlaps the main channel`, `ERR: radio2 needs an SX126x radio`, `ERR: radio settings unavailable`, `ERR: could not save`.

**Effect:** saved and applied at once. A channel at 911.150 MHz, 125 or 250 kHz, SF7, CR 4/5 adds the `mediamesh` flood region if it is missing; any other setting or `off` removes it, unless it was already there. `OK - mediamesh region not added` means the channel is set but the region table refused the entry. While on, `powersaving on` sleeps between hops instead of for long spells. Channels overlap when their centres are closer than half of both bandwidths added together, plus 6 kHz. A tempradio or try-settings change that overlaps the second channel is not refused: the radio stays on main until it moves away.

## radio2.status

```text
get radio2.status
```

**Response:** `> off`, or:

```text
> rxtx[ held (<reason>)]; RX=<main>,<second> TX=<main>,<second> switches=<n> errors=<n> avg=<us>us max=<us>us preamble=<main>,<second>; test ready|pending budget=<us>us; visit=<main>,<second>us sleeps=<n> late=<us>us
```

| Field | Meaning |
| --- | --- |
| `held` | The radio is staying on main: `scan`, `lna study`, `overlaps main` or `ota`; sends on the second channel are dropped meanwhile |
| `RX`, `TX` | Packets on each channel since boot |
| `switches` | Hops since `radio2` was last set |
| `errors` | Hops where the radio refused to start receiving |
| `avg`, `max` | Mean and slowest time deaf during a hop, since `radio2` was last set |
| `preamble` | Symbols this node sends on each channel; main stays stock |
| `visit` | Listen time per visit on each channel |
| `sleeps` | Sleeps between hops since boot |
| `late` | Latest wake past its target; the wake margin follows it |
| `test`, `budget` | Whether the switch time has been measured since `radio2` was last set, and the time allowed per switch in the timing |

**Method:** the first 16 hops, less the first, measure the switch time, and the visits and automatic preamble are worked out from it with a 10% guard. Two visits to the slower channel fit inside its preamble, and the faster channel takes what is left.

## radio2.ulp

```text
set radio2.ulp <on|off>
get radio2.ulp
```

With power saving on, the ULP coprocessor makes the hops while the CPU sleeps; a finished packet wakes the CPU. ESP32-S3 boards whose radio pins are all RTC-capable only. Off at every boot.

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
| `fail`, `err`, `size` | Last refusal (1 load, 2 script, 3 packet waiting, 4 start), the loader's result and the program length |
| `rst`, `up` | Reset reason and seconds since boot |
| `tick`, `corr`, `swap` | Measured tick, the correction applied to its timer, and the time one hop takes |
| `guard` | Sleeps that found the AGC lock-up guard cleared and set it again |

## Fixed settings

```text
get radio2.cross
set radio2.cross off
get tx.reply
set tx.reply auto
get tempradio2
set tempradio2 off
```

Present so apps that manage `radio2` get an answer. Traffic does not cross channels, replies go back on the channel the request came in on, and there is no temporary second channel.

**Response:** `> off` or `> auto` for `get`. `OK` for the values above; `Error: not supported` for any other.

[↩ Back to media-mesh readme](../README.md)
