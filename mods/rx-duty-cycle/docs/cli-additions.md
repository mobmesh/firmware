# rx-duty-cycle CLI reference

[↩ Back to rx-duty-cycle readme](../README.md)

Commands added by `rx-duty-cycle`, available over serial and authenticated remote CLI.

`<value>` denotes a required parameter. `[value]` is optional.

## Command index

| Command | Purpose |
| --- | --- |
| [`get radio.rxdc`](#get-radiorxdc) | Read the duty-cycle mode and what the radio is doing now |
| [`set radio.rxdc <auto\|off>`](#set-radiorxdc) | Choose when the radio duty-cycles |
| [`get radio.rxdc.timeout`](#get-radiorxdctimeout) | Read the saved false-preamble timeout setting |
| [`set radio.rxdc.timeout <on\|off>`](#set-radiorxdctimeout) | Enable or disable the false-preamble timeout |
| [`get radio.fem.rxdc`](#get-radiofemrxdc) | Read whether the LNA is bypassed while the radio sleeps |
| [`set radio.fem.rxdc <on\|off>`](#set-radiofemrxdc) | Bypass the LNA while the radio sleeps, during CPU light sleep |

## get radio.rxdc

```text
get radio.rxdc
```

| Response | Meaning |
| --- | --- |
| `> <mode>, armed, rx <us>us sleep <us>us, arms <n>, fails <n>, calib <s>s ago` | Duty-cycling; `calibrating` or `paused for a reading` in place of `armed` while the noise floor is measured, `continuous (send queued)` while a packet waits to be sent |
| `> auto, idle (power saving off)` | Mode is auto; power saving is not running |
| `> auto, inactive (radio2)` | A second channel (`set radio2`) is time-sharing the radio; continuous receive until it is off or held on main |
| `> <mode>, continuous (no safe timing at these radio settings)` | The current SF and bandwidth leave no safe listen and sleep pair |
| `> <mode>, continuous (arming failed), err <code>` | Three arms in a row failed; continuous until the mode or radio settings change |
| `> off` | Mode is off |
| `ERR: rx duty cycle needs an SX1262` | The board's radio is not an SX1262 |

While the state is `armed`, `calibrating`, `paused for a reading` or `continuous (send queued)` the scheduled AGC reset (`agc.reset.interval`) is paused and the receiver recalibrates every 30 minutes or on a 5 °C CPU temperature move instead; [`get radio.recal`](../../core/docs/cli-additions.md#radiorecal) counts them.

## set radio.rxdc

```text
set radio.rxdc auto
set radio.rxdc off
```

| Parameter | Effect |
| --- | --- |
| `auto` | Duty-cycle the radio whenever power saving runs (default) |
| `off` | Keep continuous receive, with power saving on or off |

| Response | Meaning |
| --- | --- |
| `OK - radio.rxdc <mode>` | Mode set and saved |
| `ERR: radio.rxdc <mode>, not saved` | Previous mode remains active until reboot; the settings file could not be written, so saved settings may be lost |
| `ERR: usage: set radio.rxdc auto\|off` | Unknown mode |
| `ERR: rx duty cycle needs an SX1262` | The board's radio is not an SX1262 |

Only the first word of the value is read, so the full `get radio.rxdc` line can be given back as a value (as `tryset` does when it restores).

## get radio.rxdc.timeout

```text
get radio.rxdc.timeout
```

| Response | Meaning |
| --- | --- |
| `> on` | Enabled for eligible duty-cycle receive windows |
| `> off` | Disabled |
| `ERR: rx duty cycle needs an SX1262` | The board's radio is not an SX1262 |

## set radio.rxdc.timeout

```text
set radio.rxdc.timeout on
set radio.rxdc.timeout off
```

| Parameter | Effect |
| --- | --- |
| `on` | Use a 96-symbol timeout to end reception after a false preamble when the receive window and header fit |
| `off` | Disable the timeout (default) |

| Response | Meaning |
| --- | --- |
| `OK - radio.rxdc.timeout <on\|off>` | Set and saved |
| `ERR: radio.rxdc.timeout <on\|off>, not saved` | Previous setting remains active until reboot; the settings file could not be written, so saved settings may be lost |
| `ERR: usage: set radio.rxdc.timeout on\|off` | Unknown value |
| `ERR: rx duty cycle needs an SX1262` | The board's radio is not an SX1262 |

Changes apply when RX duty cycling next arms. The radio uses its regular timeout in continuous receive.

## get radio.fem.rxdc

```text
get radio.fem.rxdc
```

| Response | Meaning |
| --- | --- |
| `> on, <n> observed bypasses` | Enabled; `<n>` sleep windows since boot in which the LNA was switched to bypass (by the ULP on ESP32-S3, by GPIOTE and PPI on nRF52) |
| `> on, waiting for first bypass` | Enabled and eligible; no bypass has been observed since boot |
| `> on, inactive (<reason>), <n> observed bypasses` | Enabled but not acting now: `LNA off`, `rxdc not armed`, `no switchable LNA`, `RTC memory in use` or `MCU power saving off` |
| `> off` | Disabled |
| `ERR: radio.fem.rxdc not supported on this board` | The board has no KCT8103L FEM on an ESP32-S3 or nRF52 |

The counter records one bypass per sleep window. The wake hook does not distinguish a completed light sleep from a rejected sleep attempt.

## set radio.fem.rxdc

```text
set radio.fem.rxdc on
set radio.fem.rxdc off
```

| Parameter | Effect |
| --- | --- |
| `on` | While the CPU is in light sleep and the radio is duty-cycling with the LNA on, bypass the LNA whenever the radio sleeps (default; KCT8103L FEM boards) |
| `off` | Leave the LNA as set through every radio sleep |

| Response | Meaning |
| --- | --- |
| `OK - radio.fem.rxdc <on\|off>` | Set and saved |
| `ERR: radio.fem.rxdc <on\|off>, not saved` | Previous setting remains active until reboot; the settings file could not be written, so saved settings may be lost |
| `ERR: usage: set radio.fem.rxdc on\|off` | Unknown value |

**Storage:** these settings persist across reboots and firmware updates.

[↩ Back to rx-duty-cycle readme](../README.md)
