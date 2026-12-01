# media-mesh

[↩ Back to firmware readme](../../README.md)

Lets one LoRa radio take turns listening on the main channel and a second channel, so photos and low-bandwidth audio from MediaMesh clients can travel without loading the main mesh.

```text
set radio2 mediamesh
get radio2.status
set radio2 off
```

## What it does

- Off by default. With `radio2` off, the node stays on its main channel.
- Hops between the two channels while idle, and stays put while a packet is arriving or being sent.
- A packet goes back out on the channel it arrived on. Traffic never crosses between channels.
- Stays on the main channel during a `diag` scan, an LNA study or LNA auto test, hotspot or OTA, and while a tempradio or try-settings channel overlaps the second one.
- The main channel keeps its stock preamble, so stock nodes need no changes.
- A MediaMesh channel also adds the `mediamesh` flood region if it's missing. Turning `radio2` off removes it again, but a region you added yourself is left alone.
- Answers discovery requests that ask for the second channel, so apps can mark the repeater.

## What it costs

- **Time-shared, not a second receiver:** while receiving or sending on one channel, the other is on hold.
- **Power:** `powersaving on` sleeps the CPU while the ULP coprocessor makes the hops: about 9 mA, against about 4.7 mA with `radio2` off, where the receive duty cycle runs (heltec_v4, LNA off). Boards without a usable ULP sleep between hops instead, at about 15 mA. The duty cycle stands aside while `radio2` is on. USB drops while sleeping.
- **Stock senders on `radio2`:** a short preamble can fall between visits.
- **One duplicate check for both channels:** a packet sent on both channels is relayed only on the first channel heard.

## CLI Commands

Detailed syntax and responses are in the [media-mesh CLI reference](docs/cli-additions.md).

[↩ Back to firmware readme](../../README.md)
