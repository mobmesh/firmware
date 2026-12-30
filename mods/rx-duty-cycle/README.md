# rx-duty-cycle

[↩ Back to firmware readme](../../README.md)

While the node runs power saving, the SX1262 sleeps between short listen windows instead of receiving continuously, waking inside each packet's preamble. On a Heltec V4 repeater (LNA off, power saving on) idle draw fell from 8.4 mA to 4.8 mA.

- `set radio.rxdc auto` (default on Heltec V4, T096 and Wireless Tracker V2; other boards ship `off` until tested on them) runs it whenever power saving is enabled by the operator or requested by a mod such as power-guard. `set radio.rxdc off` keeps continuous receive.
- `set radio.rxdc.timeout on` enables the 96-symbol false-preamble timeout during RX duty cycling when the listen window and header fit. It defaults to `off`.
- With `radio.fem.rxdc` on (the default), boards with a KCT8103L FEM (Heltec V4.3, Heltec V4.3 R8, Heltec T096, Heltec Wireless Tracker V2) also bypass the LNA while the radio sleeps: during CPU sleep the radio's BUSY pin is copied onto the FEM's CTX pin (by the ULP coprocessor on ESP32-S3, by GPIOTE and PPI on nRF52), and the pin is handed back on every wake and never taken while the radio is transmitting. Power saving and LNA on: Heltec V4.3 repeater 15.0 mA to 9.5 mA, Heltec T096 16.3 mA to 12.4 mA, Heltec Wireless Tracker V2 18.8 mA to 11.5 mA. `set radio.fem.rxdc off` leaves the LNA as set.
- Sleep is the preamble less 10.2 symbols still to catch. The listen window starts from the SX126x datasheet's timer rule and is lengthened to the SX1262's measured post-preamble timer, so preamble, sync and header always fit.
- At SF7 / 62.5 kHz: listen ~28 ms, sleep 44.6 ms. Radio settings with no safe timing (SF7 at 500 kHz, for example) keep continuous receive.
- The cycle stops before every send, channel scan, AGC reset, TX power change and RX boosted gain change, and re-arms afterwards; it also stops before the radio powers off. Airtime estimates come from the cached radio settings, so they never reach a sleeping radio. While a packet waits in the send queue the radio receives continuously, so listen-before-talk hears a neighbor's transmission start; it re-arms when the queue empties, without a noise-floor measurement. Three failed arms in a row fall back to continuous receive; the radio is never left deaf.
- The noise floor is measured only from continuous receive: once a minute, and after every AGC reset, the radio receives continuously until the next floor is published.
- While duty-cycling (armed, calibrating, paused or waiting to send) the scheduled AGC reset (`agc.reset.interval`) waits, since each reset stops the cycle and measures the noise floor again. In its place the receiver recalibrates through the same AGC reset every 30 minutes, or when the CPU die temperature has moved 5 °C either way since the last calibration (checked once a minute; boards without a sensor use the 30 minutes). A recalibration runs only when the receiver is listening with nothing unread or arriving and is retried until it can; `get radio.health` counts them (`recal`). With continuous receive, power saving off, `set radio.rxdc off` or a second channel on, the interval runs as set.
- While duty-cycling, the radio's interrupt line also reports a receive timeout and a header error, so the driver restarts receive rather than leaving the radio idle; a wake without RX done reads nothing, as the chip's receive buffer still holds the last packet (`rxto` in `get radio.health` counts them). Continuous receive keeps the RX-done-only interrupt.
- Instantaneous RSSI readings by other mods (diag-reports' noise watch and LNA auto) briefly switch to continuous receive, so they read the true floor. The reader asks again on later passes while the window settles, and gives the window up at once for a packet or a send.
- SX1262 boards only; the build refuses this mod on a board without the `sx1262_radio` capability.

## CLI Commands

Detailed syntax and responses are in the [rx-duty-cycle CLI reference](docs/cli-additions.md).

[↩ Back to firmware readme](../../README.md)
