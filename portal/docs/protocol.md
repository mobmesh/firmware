# Portal host protocol

[↩ Back to portal readme](../README.md)

A portal speaks upstream MeshCore's KISS modem protocol (`examples/kiss_modem`, protocol version 2) over every host link at once, with the changes below. Multi-byte values are little-endian.

## Host links

| Link | Index in GetPortalInfo | Notes |
| --- | --- | --- |
| USB serial | 0 | Always present |
| BLE KISS service | 1–3 (one per phone) | Service `E8700001-2EA8-4ACD-B7EB-B50DC56FF1FA`: write to RX `E8700002-…`, notifications on TX `E8700003-…`. Pairing requests are refused (no bonds kept). Advertised as `MobMesh XXXX 📡` (last two bytes of the BLE address) with the Nordic UART Service UUID and manufacturer data `FF FF 'P' <0x10 \| board kind> <power byte>`; the KISS service is found by service discovery |
| Wi-Fi TCP (ESP32) | 4, 5 | Port 5055; see Wi-Fi below |

- USB hosts open the port with DTR on and RTS off: an ESP32-S3 resets on some RTS changes.
- Replies go to the link that sent the request.
- Each link gets at most one write per loop pass (0.2.41+). A link that stays nearly full for 2 s while taking only a trickle stops holding the other links until it drains to half; its own replies and pushes are dropped meanwhile (0.2.42+). On ESP32 BLE, at most 4 notifications per phone wait in the stack for its confirm (cleared after 1 s with none), and none are sent while Bluedroid reports the link congested.
- Received radio packets (DATA, then RX_META) go to every connected link; a link that turned on SetRxSeq also gets RX_SEQ after them.

## AGC reset (0.2.46+)

The portal no longer resets the radio's AGC on a timer. Codes 0x1C and 0x1D (formerly SetAgcResetInterval and GetAgcResetInterval) are reserved and answer `ERROR 0x05` (UnknownCmd), locked or not.

- SX1262 boards (Heltec V4, V4 R8, Wireless Tracker V2, T096, T1, RAK WisMesh Tag) keep the selected AGC lock-up guard on (SetAgcGuard, 0.2.49+): a3, 0x08A3 reduced to bit 0 with 0x08B5 bit 0 clear (the default), or b5, register 0x08B5 bit 0 set with 0x08A3 at 0x20; never both. Applied at init, after SetRadio, after a scan and after every AGC reset, and kept through duty-cycle sleep. The T1000-E (LR1110) does not need it.
- Lock watch: at most once a minute, only on a pass where the radio is already in continuous receive (never waking a duty-cycled radio), the portal reads 0x08B5, 0x08A3 and 0x08BF. 0x08BF reading 08 12 twice, 2 s apart, is a lock: one AGC reset, the selected guard set again, `agc_locks` counted. The selected guard found off is set again and counted in `agc_fixes`.
- The AGC is still reset when a scan ends, as the radio is restored.
- **0x41 SetAgcGuard** (0.2.49+) `[u8 0 follow the firmware default, 1 b5, 2 a3]` → OK; ERROR 0x01 (length), 0x02 (value), 0x08 (not an SX1262), 0x09 (locked like SetRadio while claimed). Saved; only 1 or 2 is a choice, so a portal left at 0 follows a later firmware's default. Takes effect at once while the radio is awake and idle, else on the next loop pass that finds it so.
- **0x42 GetAgcGuard** (0.2.49+) → 0xC2: saved choice u8 (0 default, 1 b5, 2 a3), guard in use u8 (1 b5, 2 a3); ERROR 0x08 off SX1262. Open to every link. Older portals answer both with ERROR 0x05.
- Noise floor (GetNoiseFloor): samples wait 20 ms after every receive start (after a send, a retune, an AGC reset), so with no periodic reset to clear it the floor cannot latch at -120 dBm.
- SetRadio and the scan's restore put the radio in standby while they retune; receive restarts at once on the new settings.

## Removed upstream commands

Answer `ERROR 0x08` (unsupported). The user's identity and keys live only in the app; the portal stores none.

| Code | Command |
| --- | --- |
| 0x01 | GetIdentity |
| 0x03–0x08 | VerifySignature, SignData, EncryptData, DecryptData, KeyExchange, Hash |

0x02 GetRandom stays.

## Locked commands

Once the portal is claimed (an owner key is set), these answer `ERROR 0x09` (locked) until the link has unlocked:

- 0x09 SetRadio, 0x0A SetTxPower, 0x18 Reboot, 0x1E SetFemState, 0x20 SetRxBoostedGain
- 0x60 SetNetworks, 0x63 SetWifi, 0x6B SetPowerMode, 0x5C SetRxDutyCycle, 0x5E SetLocation, 0x41 SetAgcGuard

DATA, every Get command and the KISS parameter frames stay open.

## Capabilities

GetCapabilities (0x1B) adds the bits below. Bit 0 (formerly AGC reset interval control) is reserved and sent as 0 (0.2.46+).

| Bit | Meaning |
| --- | --- |
| 16 | Portal |
| 17 | BLE link |
| 18 | Wi-Fi link |
| 19 | MediaMesh second network |
| 20 | ULP channel switching |
| 21 | Frequency scanner |
| 24 | Buzzer (Beep works): T1000-E and RAK WisMesh Tag (0.2.17+) |
| 25 | Status light (SetLight has an effect) (0.2.17+) |
| 26 | Link list: GetLinks, Hello and DropLink (0.2.20+) |
| 27 | Companion sessions per Bluetooth slot: per-link SetCompanionId, APP_START refusal, EndCompanion (0.2.22+) |
| 28 | RX duty cycle: SetRxDutyCycle and GetRxDutyCycle (0.2.23+) |
| 29 | FEM gate: the LNA is bypassed while the duty-cycled radio sleeps (0.2.23+) |
| 30 | Location: SetLocation and GetLocation (0.2.32+). Portals have no GPS (compiled out, module held unpowered, 0.2.45+); the location is the one the host sets. |
| 31 | Received-packet seq: SetRxSeq and RX_SEQ (0.2.34+) |

## MobMesh commands (0x60–0x6F)

Answers are the command code | 0x80 (0xE0–0xEF), or `OK 0xF0` / `ERROR 0xF1 <code>`.

| Code | Name | Request | Answer |
| --- | --- | --- | --- |
| 0x68 | GetChallenge | – | 0xE8: nonce (16 bytes) |
| 0x69 | Unlock | proof (16 bytes) | OK, or ERROR 0x09 (wrong), 0x0B (wait), 0x02 (no challenge) |
| 0x6A | SetOwner | owner key (32 bytes), or empty to clear | OK, or ERROR 0x0A (USB only) |
| 0x6B | SetPowerMode | u8: 0 battery, 1 mains | OK |
| 0x6C | GetPowerMode | – | 0xEC: u8 mode |
| 0x6D | GetPortalInfo | – | 0xED: protocol version u8, device id (6 bytes), power mode u8, claimed u8, this link unlocked u8, this link's index u8, connected links u8 (bit per link index), firmware version length u8, firmware version text (ASCII, e.g. `0.2.13`; absent before 0.2.13), clients connected u8 (as the status light counts them; absent before 0.2.19) |
| 0x6F | FactoryReset | – | OK, then the portal formats its filesystem and reboots; ERROR 0x0A (USB only). Used by the app's Device Flasher after a flash. |

| 0x60 | SetNetworks | MediaMesh setting as text: `off`, `mediamesh`, `mediamesh-range`, or `<freq>,<bw>,<sf>,<cr>,<rx\|rxtx>[,<preamble>]` | 0xE0: media-mesh's reply text (`OK…` or `Error…`) |
| 0x61 | GetNetworks | – | 0xE1: text, as `get radio2` |
| 0x62 | GetNetworkStats | – | 0xE2: text, as `get radio2.status` |
| 0x65 | GetBufferInfo | – | 0xE5: oldest seq, next seq, count, bytes used, capacity, dropped (6 × u32); oldest and count include the flash log, bytes and capacity are the RAM ring's, dropped counts records lost from both |
| 0x66 | ReadBuffer | since seq u32, optional max bytes u16 (≤ 400) | 0xE6: count u8, next seq u32, then records: len u8, seq u32, rx epoch u32 (0 = clock unknown), age s u32 (0xFFFFFFFF = unknown), port u8, SNR×4 i8, RSSI i8, packet |
| 0x67 | SetTime | epoch seconds u32 | OK |
| 0x6E | GetDebug | – | 0xEE: loop health text since the last read, the counters reset by each read (passes, longest pass including time asleep in Battery mode, max_awake_us = longest pass with its sleep left out (0.2.23+), max_awake_at = the loop section that took longest in that pass and max_radio_us = longest time one pass spent in radio receive and upkeep (0.2.25+), max_gate_us = longest time one pass spent engaging and releasing the FEM gate (0.2.26+), received per channel), then heap= heap_min= heap_boot= (free heap bytes now, lowest since boot, at boot end), ble_slots=, ble_conns=, comp= (companion clients; on ESP32 in battery mode with Wi-Fi set, wifi_radio=, wifi_phase=, wifi_tries=, wifi_left_s=, wifi_gap_s= come just before heap=, 0.2.43+, see Wi-Fi; on nRF52 dcdc= instead, 1 = the core runs on the DC-DC regulator, 0.2.44+), then on boards with the ESP32 FEM gate fem_waits=, fem_wait_ms=, fem_loops=, fem_listens=, fem_stalled=, fem_rx_waits=, fem_late=, fem_early= (gate counters since boot, not reset by a read; 0.2.25+), the CTX pad as left while awake: ctx_in= (pin level), ctx_out= (output latch), ctx_oe= (output enable), ctx_rtc= (1 = on the RTC IO mux), ctx_hold=, csd_in= (0.2.26+; fem_lead_us= dropped in 0.2.46). On SX1262 boards agc_guard= (1 when the selected guard reads back on from the radio; `-` while a scan or a send has it) and agc_locks= come just before the FEM counters, then agc_fixes= once any (since boot, not reset by a read; see AGC reset, 0.2.46+), then agc_sel= (`b5` or `a3`, 0.2.49+) |

The networks commands use media-mesh's own `radio2` grammar (mods/media-mesh/docs/cli-additions.md). MediaMesh is off until set; the setting is saved.

| 0x63 | SetWifi | SSID, 0x00, password: join and save. `01`: turn off, keep the network (0.2.14+). `02`: rejoin the saved network (0.2.14+; ERROR 0x02 if none). Empty: forget the network and turn off. ESP32 only | OK |
| 0x64 | GetWifi | – | 0xE4: state u8 (0 no network, 1 joining, 2 joined, 3 saved but off in battery mode, 4 saved but turned off (0.2.14+)), IPv4 (4 bytes), RSSI i8, SSID length u8, SSID. Never the password. |
| 0x5E | SetLocation | latitude i32, longitude i32 (little-endian, degrees × 1e6; latitude ±90, longitude ±180), saved in the portal's prefs; empty: clear (0.2.32+) | OK, or ERROR 0x01 (length), 0x02 (out of range), 0x09 (locked: owner only while claimed) |
| 0x5F | GetLocation | – | 0xDF: set u8 (0 unset: nothing follows), then latitude i32, longitude i32 as stored (0.2.32+). Open to every link. |

## Frequency scanner (0x50–0x51)

Receive only: the scanner never transmits. While it runs the radio is out of service: no packets are received, DATA frames are refused, and SetRadio, SetTxPower, SetFemState, SetRxBoostedGain and SetNetworks answer `ERROR 0x0B` (retry later). It ends at its time limit, on StopScan, or when the link count changes, and the radio, MediaMesh and channel switching return exactly as they were.

| Code | Name | Request | Answer |
| --- | --- | --- | --- |
| 0x50 | StartScan | start kHz u32, stop kHz u32, step kHz u16, bandwidth u16 (10 Hz units: 6250, 12500 or 25000), duration s u16 (0 = 30, at most 120), mode u8 (0 sweep, 1 zero-span on start), settle µs u16 (0 = 1000, 200–5000) | 0xD0: bins per sweep u16, step kHz u16, duration s u16; or ERROR 0x01 (length), 0x02 (out of range), 0x08 (main channel outside a covered band), 0x09 (locked), 0x0B (another link is connected, a send is in progress, or a scan is running) |
| 0x51 | StopScan | – | OK, then ScanEnded |

- Only with exactly one host link connected. Locked like SetRadio while claimed.
- Range: the band holding the main channel (902–928, 863–876 or 433.05–434.79 MHz). Sweeps hold 2–512 bins.
- Readings are signal strength in whole dBm (−128 to 0), averaged from four samples after the settle time.

Unsolicited frames (sent to every link):

| Code | Name | Payload |
| --- | --- | --- |
| 0xFC | ScanData | sweep seq u16, first bin u16, bins per sweep u16 (0 in zero-span), start kHz u32, step kHz u16 (0 in zero-span), count u8, then count readings i8 dBm |
| 0xFD | ScanEnded | reason u8: 0 stopped, 1 time limit, 2 link change, 3 error |

- A sweep arrives as one or more ScanData frames in bin order; seq increases with each sweep. In zero-span, each frame holds the next readings in time, one per settle interval.
- The scanner waits while the host link is backed up, so no reading is dropped; a slow link gives slower sweeps.

## Companion clients (Bluetooth)

The primary advertisement carries the Nordic UART service UUID and Portal manufacturer data on ESP32 and nRF52. The scan response carries the device name.

The manufacturer data's last byte (0.2.38+) is `0x80 | mains << 6 | max dBm (0–63)`: bit 7 set means the power mode is present, bit 6 is the manual Mains (1) or Battery (0) setting from SetPowerMode. The advertisement changes at once when the mode does. Before 0.2.38 the byte is the max dBm alone (bit 7 clear): no mode.

Apps written for a MeshCore companion radio (MeshMapper) can connect to a portal over Bluetooth with no setup. They use the Nordic UART Service (`6E400001-B5A3-F393-E0A9-E50E24DCCA9E`): each write is one MeshCore companion command, answered in one notification (upstream `examples/companion_radio` layouts). This protocol never uses NUS, so an app on the KISS service and a companion app can share one connection (Android shares one link between apps on the same phone). Each Bluetooth slot (one phone) holds at most one companion session. The session starts at APP_START, which copies the identity the MobMesh app on the same connection set with SetCompanionId; it keeps that copy, its own 8 channel slots and its own clock until the connection ends or EndCompanion ends it. A new APP_START on the slot replaces the session. A companion client gets received-packet pushes while its session runs and it has NUS notifications on.

| Command | Reply |
|---|---|
| APP_START (1) | SELF_INFO: the key and name from this connection's SetCompanionId (the Hello name when it gave none); main radio, TX power. ERR bad state (4) when the MobMesh app on this connection has not sent SetCompanionId: open MobMesh first |
| DEVICE_QUERY (22) | DEVICE_INFO: board name as upstream reports it, version `v<MeshCore>-portal`, path hash mode from the session (else this connection's SetCompanionId, else 1-byte) |
| any other command before APP_START | ERR bad state (4) |
| SET_DEVICE_TIME (6) / GET_DEVICE_TIME (5) | OK / CURR_TIME |
| GET_STATS (56), radio | noise floor, last RSSI and SNR; airtime counters 0 |
| GET_CHANNEL (31) / SET_CHANNEL (32) | 8 slots per session in RAM; past the last slot: ERR not found |
| GET_BATTERY (20) | battery mV |
| SEND_CHANNEL_TXT_MSG (3) | OK once queued: a flood channel message on the main radio, `<name>: <text>`, with the session's name and hop hash width. A `#` slot's key comes from its name; any other slot uses its stored secret. One send waits at a time (ERR table full); an empty or unknown slot: ERR not found |
| SYNC_NEXT_MESSAGE (10) | NO_MORE_MESSAGES |
| anything else | ERR unsupported |

- **0x52 SetCompanionId** `[public key 32][path hash mode: 0 = 1-byte, 1 = 2-byte, 2 = 3-byte][name 0–31 bytes]`, or empty to clear; open to every link, per link (0.2.22+). It sets the identity a companion session on the same connection copies at APP_START; a running session keeps its copy. Kept until the link goes; RAM only: a reboot, a new owner or the owner-reset button clears it.
- **0x53 GetCompanionId** → this link's `[0xFFFFFFFF u32][key 32][path hash mode][name]` (the first field was seconds left before 0.2.22; the identity now lasts as long as the link), or `[0 0 0 0]` when none.
- **0x54 UsbClaim** `[1]` claim / `[0]` release, USB only (`0x0A` on Bluetooth): the phone app on USB asks for Bluetooth off. In battery mode the portal drops Bluetooth phones and stops advertising until the claim is released or the USB session ends (unplugged, or 15 s without USB frames); other USB hosts leave Bluetooth on. Mains mode ignores the claim.
- **0x55 Beep** (0.2.17+) `[]` beeps for 10 s, `[0]` stops, `[n]` beeps n seconds (at most 30); open to every link. ERROR 0x08 on a board without a buzzer (capability bit 24 clear).
- **0x56 SetLight** (0.2.17+) `[mode]`: 0 quiet (one short blink every 4 s only while no host is connected; the default), 1 normal (blink every 4 s, two while connected, steady with a host on mains), 2 off. Saved. Locked like SetRadio while claimed.
- **0x57 GetLight** (0.2.17+) → 0xD7: `[mode]`.
- **0x58 GetLinks** (0.2.20+) → 0xD8: count u8, Bluetooth phones the portal takes at once u8, then per connected link: slot u8 (the link index above), transport u8 (0 USB, 1 Bluetooth, 2 Wi-Fi), kind u8 (bit 0 the MobMesh app on the KISS service, bit 1 a running companion session), flags u8 (bit 0 this link), connected s u32, s since its last frame u32, IPv4 (4 bytes a.b.c.d; Wi-Fi links only, else zero), name length u8, name (the profile name from Hello; with no Hello name and a companion session running, the name the session copied at APP_START). Open to every link. USB is listed only while a host has the port open.
- **0x59 Hello** (0.2.20+) `[name 0–31 bytes]`: a MobMesh app sends its active profile name right after connecting; kept per link in RAM, cleared when the link goes; empty clears it. Open to every link; ERROR 0x01 past 31 bytes.
- **0x5A DropLink** (0.2.20+) `[slot]`: disconnects that link at once. Bluetooth drops the phone (both services), Wi-Fi closes the socket, USB ends the session (UsbClaim released, unlock and name cleared; the cable stays attached, so the link stays listed). Locked like SetRadio while claimed (ERROR 0x09); ERROR 0x02 for the caller's own slot or an empty one; ERROR 0x01 for a wrong length.
- **0x5B EndCompanion** (0.2.22+) `[slot]`: ends that slot's companion session only; the MobMesh link and the connection stay, and the companion app gets ERR bad state until it starts again. Any link may end its own slot's session; another slot's is locked like SetRadio while claimed (ERROR 0x09). ERROR 0x02 when no session runs there; ERROR 0x01 for a wrong length.
- Every packet received on the main channel is pushed as LOG_RX_DATA (0x88): SNR x4, RSSI, raw bytes.
- Nothing is transmitted, decrypted or stored for a companion client; the radio settings are never changed.
- A companion client counts as a connected link: the frequency scanner refuses while one is connected.

## RX duty cycle (0.2.23+, capability bit 28)

In Battery mode the radio sleeps between short listen windows instead of receiving continuously, waking inside each packet's 32-symbol preamble. SX1262 (SF7 / 62.5 kHz: listen ~28 ms, sleep 44.6 ms): Heltec V4, V4 R8, Wireless Tracker V2, T096 and T1, and RAK WisMesh Tag. LR1110 (0.2.51+, SF7 / 62.5 kHz: listen ~29.1 ms, sleep 40.6 ms with the 6 ms wake): Seeed T1000-E.

- Auto (the default) runs it in Battery mode with none of these holds; Mains keeps continuous receive.
- Holds (continuous receive while any is set): Mains, frequency scanner running, MediaMesh switching channels, a send in the last 15 s (DATA or a companion send; outlasts a remote CLI reply wait), a USB host (ESP32: the cable enumerated by a host; nRF52: the port open; both: USB frames in the last 15 s), Wi-Fi joined and the first 60 s after boot (ESP32 only).
- Senders on MeshCore v1.15 or older (16-symbol preamble) can be missed while it runs.
- Received packets keep their real RSSI and SNR. GetCurrentRssi opens a ~20 ms continuous window first. The noise floor is measured only in continuous windows: after each AGC reset and at least once a minute. The lock watch reads the radio only in these windows.
- FEM gate (capability bit 29; V4, V4 R8, Tracker V2, T096): the LNA is bypassed while the radio sleeps and the CPU waits; FEM power is never switched.
- T1000-E (LR1110): no FEM gate (FEM state 6), no false-preamble timeout (flags bit 1 answers ERROR 0x02), no AGC reset; listen-before-talk hears a preamble that started during a sleep up to one sleep later.

| Code | Name | Request | Answer |
| --- | --- | --- | --- |
| 0x5C | SetRxDutyCycle | `[mode]` or `[mode, flags]`. mode: 0 auto, 1 off. flags: bit 0 FEM gate off, bit 1 false-preamble timeout on (96 symbols; SX1262 only); other bits 0. One byte keeps the saved flags | OK; ERROR 0x01 (length), 0x02 (value, or bit 1 on an LR1110), 0x08 (no duty cycle on this board), 0x09 (locked). Saved |
| 0x5D | GetRxDutyCycle | – | 0xDD: mode u8, flags u8, state u8, holds u8, listen µs u32, sleep µs u32, arms u32, arm failures u32, last arm error i16, s since the last noise-floor window u16 (0xFFFF never), FEM state u8, FEM bypasses u32 (29 bytes), then from 0.2.28 packets caught armed u32, of those caught asleep u32, wake retries u32, failed wakes u32, s since the last packet read u16 (0xFFFF none) (47 bytes), then from 0.2.29 longest AGC reset µs u32 (since the last read), AGC wakes that needed a retry u32 (55 bytes; from 0.2.46 AGC resets happen only when a scan ends or on a confirmed lock; both 0 on the T1000-E), then from 0.2.51 radio resets u32 (59 bytes); ERROR 0x08 on boards without it |

- state: 0 off, 1 held (see holds), 2 armed, 3 measuring the noise floor, 4 paused for a reading, 5 continuous (no safe timing at these radio settings), 6 continuous (arming failed), 7 inactive while MediaMesh switches channels.
- holds: bit 0 Mains, 1 scanner, 2 MediaMesh, 3 recent send, 4 USB host, 5 Wi-Fi, 6 boot.
- FEM state: 0 gate off, 1 acting, 2 LNA off, 3 duty cycle not armed, 4 no switchable LNA, 5 RTC memory in use, 6 no FEM gate on this board.
- FEM bypasses: loop waits since boot in which the LNA was bypassed at least once.
- Packets caught armed: received packets that stopped an armed cycle before being read. Caught asleep: of those, the radio was already asleep (BUSY high). Counters run since boot.
- Wake retries and failed wakes: wakes before a stop or arm that needed more than one NSS pulse, or left BUSY high after three.
- Radio resets (LR1110): BUSY still high 1 s after a stop and three more wake pulses: the radio is reset through RESET and set up again (frequency, modem, TX power, boosted gain). Since boot; always 0 on SX1262 boards.

## Networks and ports

| KISS port | Network |
| --- | --- |
| 0 | Main (MeshCore), set with 0x09 |
| 1 | MediaMesh second channel, set with 0x60 |

- A received packet comes up on the port of the channel it was heard on.
- DATA on port 1 is sent on the MediaMesh channel; TX_DONE is 0x00 when MediaMesh is off or `rx` only.

## Reserved for Ratatosk

Ratatosk's portal build adds Reticulum as a third radio network. MobMesh never uses these, and its portals answer the commands with ERROR 0x08.

| Item | Reserved |
| --- | --- |
| KISS port | 2: Reticulum (Radio3) |
| Commands | 0x30–0x3F, replies 0xB0–0xBF |
| GetCapabilities bits | 22: Radio3 / Reticulum; 23: future Ratatosk extension |

## Owner key

- The app keeps one random user token T for all of its user's portals.
- Device key: `K = HMAC-SHA256(T, "mobmesh-portal" || device id)`, where the device id is the 6 bytes from GetPortalInfo. The app sends K with SetOwner over USB; the portal never sees T.
- Unlock: GetChallenge, then Unlock with the first 16 bytes of `HMAC-SHA256(K, nonce)`. Each nonce allows one try. The unlock lasts until the link disconnects.
- A wrong proof doubles a per-link wait, from 0.5 s up to 30 s.
- Recovery: an empty SetOwner over USB, or press the board's button 3 times quickly and hold the third press 10 s. On boards without a power switch (T1000-E, WisMesh Tag) a 3 s hold powers the portal off; the next press turns it on.

## Received-packet seq (0.2.34+, capability bit 31)

- **0x40 SetRxSeq** `[u8 0 off, 1 on]` → OK, or ERROR 0x01 (length), 0x02 (value). Per link, cleared when the link goes. Open to every link.
- With it on, each received packet's DATA and RX_META are followed by **RX_SEQ**: SetHardware sub 0xFA, the packet's rolling-buffer seq u32. Sent only when the packet was buffered; a link gets all three frames or none.
- A client that sees a seq jump reads the gap with ReadBuffer; between packets it needs no buffer polls. Compare seqs with signed 32-bit difference; seq 0 is never used.

## Rolling buffer

- Every packet heard is kept, on any port, oldest dropped first. Nothing is removed when read.
- A client reads with ReadBuffer from the last seq it saw, repeating with `next` until count is 0. The portal keeps no per-client state.
- RAM ring: 1 MB in PSRAM where present, else 32 KB (nRF52) or, on an ESP32 without PSRAM, up to 16 KB with 48 KB of heap left free for Wi-Fi and BLE (0.2.39+; up to 96 KB before).
- ESP32 without PSRAM (0.2.38+): records also go to a flash log on SPIFFS, a 4 KB sector at a time, about 700 KB (at most 45 % of the partition) in 32 KB segments, oldest deleted first. ReadBuffer serves seqs older than the RAM ring from it, in the same seq space, and GetBufferInfo's oldest seq and count include it. The log's index is rebuilt at boot and seqs carry on after a reboot, 8192 past the log's last record (0.2.39+), so a seq lost from RAM in the reboot is never reused; ages of records from an earlier boot need SetTime.
- Everywhere else the buffer is RAM only: a reboot or power loss empties it (0.2.37+; earlier builds saved it to flash).

## Wi-Fi (ESP32)

- KISS over TCP port 5055, up to 2 clients, each its own link (index 4 and 5).
- Writes to a client never block (0.2.41+): at most 1460 bytes per link per loop pass, and a full socket takes nothing until it drains.
- A dead client is dropped (0.2.41+): TCP keepalive after 30 s of silence, probes every 5 s, gone after 3 misses; also when its socket takes nothing for 20 s while output waits.
- With both slots taken, a new client takes the slot of the one idle longest (0.2.41+); it is adopted one loop pass after the old one goes, so the old link's unlock never carries over.
- mDNS: `<portal-xxxx>.local`, service `_mobmesh-portal._tcp`.
- Modem sleep stays on (ESP32 Wi-Fi with BLE requires it): light on mains, deep on battery.
- Joining on mains: the driver reconnects on its own, and a fresh join is tried every 15 s while not joined.
- Joining on battery (0.2.43+): no driver auto-reconnect. Each try gets 15 s, then the Wi-Fi radio is turned off until the next one. Gaps double from 15 s to 5 min. A join resets the gap; a joined network that drops is retried after 15 s. Boot, SetWifi and a power mode change start over with a try at once. GetDebug shows `wifi_radio`, `wifi_phase` (0 trying, 1 joined, 2 waiting), `wifi_tries`, `wifi_left_s` and `wifi_gap_s` while on battery.

## Error codes

| Code | Meaning |
| --- | --- |
| 0x01–0x08 | Upstream |
| 0x09 | Locked |
| 0x0A | USB only |
| 0x0B | Retry later |

## Power mode

| Setting | Battery (default) | Mains |
| --- | --- | --- |
| BLE advertising | 20 ms for 30 s after boot, a connect, a disconnect or a power-mode change, 152.5 ms for 90 s, then 318.75 ms | 20 ms |
| BLE connection interval requested | 90–150 ms, latency 2 | 15–30 ms, latency 0 |
| First 10 s of each connection | 15–30 ms, latency 0 (quick setup), then the row above | same |
| Status light | Set by SetLight; quiet by default: a short blink every 4 s only while no host is connected | Normal mode: on while connected |
| CPU | nRF52: WFE sleep between passes. ESP32: 80 MHz with 1 ms rests (light sleep would drop BLE) | Full speed |
| Wi-Fi power save | Maximum modem sleep | Minimum modem sleep |
| Buffer flush | Every 10 minutes | Every minute |
| Radio receive | Duty-cycled (RX duty cycle, unless held or set off) | Continuous |
