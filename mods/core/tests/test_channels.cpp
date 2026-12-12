#include <helpers/CoreIntegration.h>

#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// A fake SX126x: the frequency it is on, its IRQ flags, the wrapper's counts and what core asked of it.
static float freq;
static uint16_t irq;
static uint32_t raw_recv, raw_errors;
static int full_rx, fast_rx, xosc;
static bool armed, inhibited, waiting, in_recv = true;
static uint16_t preamble;

bool     modRadioRawChannelsAvailable() { return true; }
void     modRadioRawXoscStandby(bool on) { xosc = on; }
void     modRadioRawStandbyXosc() { }
void     modRadioRawTune(float mhz) { freq = mhz; }
void     modRadioRawModem(float, uint8_t, uint8_t) { }
void     modRadioRawPreamble(uint16_t symbols) { preamble = symbols; }
void     modRadioRawHoldFor(float, uint8_t, uint8_t, uint16_t, uint32_t* a, uint32_t* b) { *a = 10; *b = 100; }
static uint32_t held_preamble_ms, held_payload_ms;
void     modRadioRawHold(uint32_t p, uint32_t q) { held_preamble_ms = p; held_payload_ms = q; }
bool     modRadioRawRxAgain() { fast_rx++; irq = 0; return true; }
// The retune script carries its frequency, so a run shows which channel's bytes were cached.
static bool script_ok;
static int script_runs;
size_t   modRadioRawRxScript(float mhz, float, uint8_t, uint8_t, uint16_t, uint32_t* out, size_t cap) {
  if (cap < 6) return 0;
  uint8_t b[4];
  memcpy(b, &mhz, 4);
  out[0] = 4;
  for (int i = 0; i < 4; i++) out[1 + i] = b[i];
  out[5] = 0;
  return 6;
}
bool     modRadioRawRunScript(const uint8_t* s, size_t len) {
  if (!script_ok || len < 5 || s[0] != 4) return false;
  memcpy(&freq, &s[1], 4);
  script_runs++;
  irq = 0;
  return true;
}
void     modRadioRawAdopt(float, float, uint8_t, uint8_t, uint16_t) { }
bool     modRadioRawStartReceive() { full_rx++; irq = 0; return true; }
uint16_t modRadioRawIrqFlags() { return irq; }
bool     modRadioRawPacketWaiting() { return waiting; }
bool     modRadioRawIsReceiving() { return false; }
bool     modRadioInRecvMode() { return in_recv; }
void     modRadioRawCounters(uint32_t* recv, uint32_t* errors) { *recv = raw_recv; *errors = raw_errors; }
bool     modBoardSleepInhibited() { return inhibited; }
int16_t  modRxMode(ModRxEvent event, PhysicalLayer*) { return event == MOD_RX_ARMED && armed ? 1 : 0; }

int main() {
  ModRadioChannel main_ch = {910.525f, 62.5f, 7, 5, 16, 0};
  ModRadioChannel second = {911.150f, 250.0f, 7, 5, 40, 128};

  // Off: every packet is on main, sends go only to main, nothing tunes.
  CHECK(!modRadioChannelsOn() && !modRadioChannelsActive());
  CHECK(modRadioPrepareTx(0) && !modRadioPrepareTx(1) && full_rx == 0);
  CHECK(modRadioNoteRecv() == 0);

  // On: the first hop takes the full receive path, later hops the fast one.
  modRadioChannelsSet(main_ch, second, true, true);
  CHECK(xosc && modRadioChannelsOn() && modRadioChannelsActive());
  CHECK(modRadioTune(1) && freq == 911.150f && full_rx == 1 && modRadioChannelNow() == 1);
  CHECK(modRadioTune(0) && freq == 910.525f && fast_rx == 1);

  // A duty-cycled receiver still armed, or a packet waiting, blocks a hop.
  armed = true;
  CHECK(!modRadioCanRetune());
  armed = false;
  waiting = true;
  CHECK(!modRadioCanRetune());
  waiting = false;
  CHECK(modRadioCanRetune());

  // Main-channel IRQ flags survive the hop that clears them, once.
  irq = 0x0004;
  modRadioTune(1);
  CHECK(modRadioIrqPeek() == 0x0004 && modRadioIrqPeek() == 0);

  // Counts while on the second channel leave main's figures, whether it is still there or has left.
  raw_recv = 10;
  raw_errors = 2;
  uint32_t r, e;
  modRadioCounters(&r, &e);
  CHECK(r == 0 && e == 0);
  modRadioTune(0);
  raw_recv = 13;
  modRadioCounters(&r, &e);
  CHECK(r == 3 && e == 0);

  // A send on the second channel tunes there and sets its preamble; the next hop rebuilds receive in full.
  CHECK(modRadioPrepareTx(1) && freq == 911.150f && preamble == 40 && modRadioChannelSent(1) == 1);
  int full = full_rx;
  modRadioTune(0);
  CHECK(full_rx == full + 1);

  // A parameter change from outside: on main, setup gone, the counter moves; counts so far stay attributed.
  modRadioTune(1);
  raw_recv = 20;
  uint32_t gen = modRadioSettingsGen();
  modRadioRxObserve(MOD_RX_PARAMS);
  CHECK(modRadioChannelNow() == 0 && modRadioSettingsGen() == gen + 1);
  modRadioCounters(&r, &e);
  CHECK(r == 3);
  full = full_rx;
  modRadioTune(1);
  CHECK(full_rx == full + 1);
  modRadioRxObserve(MOD_RX_STOP);
  CHECK(modRadioSettingsGen() == gen + 1);

  // An AGC reset mid-visit lands on main first.
  CHECK(modRadioChannelNow() == 1);
  coreAgcReset();
  CHECK(modRadioChannelNow() == 0 && freq == 910.525f);

  // A hold keeps sends off the second channel; it counts for the receiver only once the radio is on main.
  modRadioTune(1);
  coreRadioChannelsHold(CORE_HOLD_STUDY, true);
  CHECK(coreRadioChannelsHeld() == CORE_HOLD_STUDY && modRadioChannelsActive());
  CHECK(!modRadioPrepareTx(1));
  modRadioTune(0);
  CHECK(!modRadioChannelsActive() && strcmp(coreRadioHoldText(coreRadioChannelsHeld()), "lna study") == 0);
  coreRadioChannelsHold(CORE_HOLD_STUDY, false);
  CHECK(modRadioChannelsActive());
  inhibited = true;
  CHECK(coreRadioChannelsHeld() == CORE_HOLD_OTA);
  inhibited = false;

  // Received packets carry their channel through processing.
  modRecvBegin(1);
  CHECK(modRecvChannel() == 1);
  modRecvEnd();
  CHECK(modRecvChannel() == 0);

  // Deep sleep and clear both end on main with the crystal standby off.
  modRadioTune(1);
  coreBeforeDeepSleep();
  CHECK(modRadioChannelNow() == 0 && !xosc && !modRadioChannelsOn());

  // With the one-pass script: RX-to-RX hops run the cached bytes instead of RadioLib's sequence.
  modRadioChannelsSet(main_ch, second, true, true);
  script_ok = true;
  full = full_rx;
  int fast = fast_rx;
  CHECK(modRadioTune(1) && full_rx == full + 1 && script_runs == 0);
  CHECK(modRadioTune(0) && freq == 910.525f && script_runs == 1 && fast_rx == fast && !modRadioTuneWasFull());
  CHECK(modRadioTune(1) && freq == 911.150f && script_runs == 2);

  // A send rebuilds receive in full; the script waits for the next RX-to-RX hop.
  CHECK(modRadioPrepareTx(0) && freq == 910.525f && script_runs == 3);
  full = full_rx;
  CHECK(modRadioTune(1) && full_rx == full + 1 && script_runs == 3);
  CHECK(modRadioTune(0) && script_runs == 4);

  // New settings rebuild the cached bytes, including after a ULP hand-back marks the channel known.
  ModRadioChannel moved = {911.250f, 250.0f, 7, 5, 40, 128};
  modRadioChannelsSet(main_ch, moved, true, true);
  modRadioChannelsAdopt(1);
  modRadioTune(0);
  CHECK(modRadioTune(1) && freq == 911.250f);

  // A pass that fails (BUSY stuck) falls back to RadioLib's sequence.
  script_ok = false;
  fast = fast_rx;
  CHECK(modRadioTune(0) && freq == 910.525f && fast_rx == fast + 1);
  script_ok = false;

  // Receive holds come from each channel's own settings, whichever channel the radio was on when they were worked out.
  {
    uint32_t pre_main, pay_main, pre_second, pay_second;
    coreLoraHoldMs(62.5f, 7, 5, 16, &pre_main, &pay_main);
    coreLoraHoldMs(250.0f, 7, 5, 40, &pre_second, &pay_second);
    // 62.5 kHz SF7: a 255-byte packet is about 816 ms on air; the hold covers its payload at the slowest coding rate.
    CHECK(pay_main >= 1150 && pay_main <= 1300);
    CHECK(pre_main >= 55 && pre_main <= 60);
    CHECK(pay_main > 3 * pay_second);
    // A full 167-byte media packet (about 560 ms at CR 4/5) fits inside the hold with room to spare.
    CHECK(pay_main > 600);
    // Switching to main from the second channel arms main's own hold, not one timed at the second channel's speed.
    modRadioChannelsSet(main_ch, second, true, true);
    modRadioTune(1);
    modRadioTune(0);
    CHECK(held_payload_ms == pay_main);
    modRadioTune(1);
    CHECK(held_payload_ms == pay_second);
    // Unknown settings fall back to a long hold rather than none.
    uint32_t a, b;
    coreLoraHoldMs(0.0f, 7, 5, 16, &a, &b);
    CHECK(a == 4000 && b == 4000);
    modRadioChannelsClear();
  }

  if (failures) printf("%d failure(s)\n", failures);
  return failures ? 1 : 0;
}
