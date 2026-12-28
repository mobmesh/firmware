# timing-safety

[↩ Back to firmware readme](../../README.md)

## Small Clock and Timer Fixes for MeshCore

This mod fixes three counter and wraparound problems in MeshCore:

| When | Visible effect | Fix |
| --- | --- | --- |
| After many weeks of uptime, an internal timer rolls over. | Screen refreshes or GPS checks may fire at the wrong time. | Compare elapsed time correctly across rollover. |
| After reboot, the clock resets but saved neighbor timestamps remain. | A neighbor's “last heard” age may show a nonsense value. | Show `0` until the age can be calculated reliably. |
| An ESP32 board's CPU drops below 0 °C. | Telemetry reports a constant -0.1 °C. | Average the temperature readings as floats. |

## Why This Exists

The first two fixes remain unmerged upstream (PRs 1972 and 1349). Their status is tracked in
`patches/0001.meta.yaml` and checked daily by `patch-drift-canary`. The temperature fix is merged
upstream but not yet in a release.

The second upstream PR also removes the `time` command's guard against setting the clock
backward. This mod keeps that guard. `hotspot-ota` can already correct the clock in either
direction through NTP when it joins WiFi, without changing the rule for manual commands.

[↩ Back to firmware readme](../../README.md)
