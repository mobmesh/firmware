#include <helpers/CoreIntegration.h>

// One radio time-sharing two channels. Standby on the crystal keeps the TCXO running; restarting it costs 5 ms a hop.
static ModRadioChannel channels[2];
static uint8_t now_on;
static bool second_on, second_tx;
static uint32_t recv_on[2], sent_on[2];
static uint32_t hold_preamble_ms[2], hold_payload_ms[2];
static bool hold_known[2];
static bool rx_setup_valid;   // cleared by a send, a settings change or an AGC reset, which rewrite the IRQ map and buffer bases
static uint8_t holds;
static uint32_t settings_gen;
static uint16_t irq_latch;    // main-channel IRQ flags a hop would otherwise clear
static uint32_t second_recv, second_errors, entered_recv, entered_errors;
static uint8_t recv_channel;

// The second channel's share of the wrapper's counts, so main figures can leave it out.
static void leaveChannel(bool read_irq) {
  if (now_on == 1) {
    uint32_t r, e;
    modRadioRawCounters(&r, &e);
    second_recv += r - entered_recv;
    second_errors += e - entered_errors;
  } else if (read_irq) {
    irq_latch |= modRadioRawIrqFlags();
  }
}

static void enterChannel(uint8_t channel) {
  if (channel == 1) modRadioRawCounters(&entered_recv, &entered_errors);
  now_on = channel;
}

bool modRadioChannelsAvailable() { return modRadioRawChannelsAvailable(); }

void modRadioChannelsSet(const ModRadioChannel& main, const ModRadioChannel& second, bool on, bool tx) {
  channels[0] = main;
  channels[1] = second;
  second_on = on;
  second_tx = tx;
  hold_known[0] = hold_known[1] = false;
  rx_setup_valid = false;
  modRadioRawXoscStandby(on);
}

void modRadioChannelsClear() {
  if (now_on != 0) modRadioTune(0);
  second_on = second_tx = false;
  modRadioRawXoscStandby(false);
}

bool modRadioChannelsOn() { return second_on; }

bool modRadioChannelsActive() {
  // A hold counts only once the radio is back on main, so a duty-cycled receiver never arms on the second channel.
  return second_on && (coreRadioChannelsHeld() == 0 || now_on != 0);
}

bool modRadioCanRetune() {
  // DIO1 shows a finished packet without an SPI read; the one read is the in-progress check.
  if (!modRadioInRecvMode() || modRadioRawPacketWaiting()) return false;
  if (modRxMode(MOD_RX_ARMED, nullptr)) return false;
  return !modRadioRawIsReceiving();
}

bool modRadioTune(uint8_t channel) {
  const ModRadioChannel& c = channels[channel];
  leaveChannel(true);
  modRadioRawStandbyXosc();
  modRadioRawTune(c.freq);
  modRadioRawModem(c.bw, c.sf, c.cr);
  modRadioRawPreamble(c.tx_preamble);
  if (!hold_known[channel]) {
    modRadioRawHoldFor(c.bw, c.sf, c.cr, c.rx_hold_preamble, &hold_preamble_ms[channel], &hold_payload_ms[channel]);
    hold_known[channel] = true;
  }
  modRadioRawHold(hold_preamble_ms[channel], hold_payload_ms[channel]);
  enterChannel(channel);
  rx_setup_valid = rx_setup_valid ? modRadioRawRxAgain() : modRadioRawStartReceive();
  return rx_setup_valid;
}

uint8_t modRadioChannelNow() { return now_on; }

const ModRadioChannel* modRadioChannelInfo(uint8_t channel) { return channel < 2 ? &channels[channel] : nullptr; }

// Not cached: the payload half of the reckoning follows whichever channel the radio is on now, so only the tune sets the cache.
uint32_t modRadioChannelHoldMs(uint8_t channel) {
  if (channel > 1) return 0;
  if (hold_known[channel]) return hold_preamble_ms[channel];
  const ModRadioChannel& c = channels[channel];
  uint32_t preamble_ms, payload_ms;
  modRadioRawHoldFor(c.bw, c.sf, c.cr, c.rx_hold_preamble, &preamble_ms, &payload_ms);
  return preamble_ms;
}

void modRadioChannelsAdopt(uint8_t channel) {
  if (channel == now_on || channel > 1) return;
  const ModRadioChannel& c = channels[channel];
  leaveChannel(false);
  modRadioRawAdopt(c.freq, c.bw, c.sf, c.cr, c.tx_preamble);
  if (!hold_known[channel]) {
    modRadioRawHoldFor(c.bw, c.sf, c.cr, c.rx_hold_preamble, &hold_preamble_ms[channel], &hold_payload_ms[channel]);
    hold_known[channel] = true;
  }
  modRadioRawHold(hold_preamble_ms[channel], hold_payload_ms[channel]);
  enterChannel(channel);
}

uint8_t modRadioNoteRecv() {
  recv_on[now_on]++;
  return now_on;
}

bool modRadioPrepareTx(uint8_t channel) {
  if (!second_on) return channel == 0;
  if (channel == 1 && (!second_tx || coreRadioChannelsHeld())) return false;
  if (channel != now_on && !modRadioTune(channel)) return false;
  rx_setup_valid = false;   // after the tune: the send itself rewrites the IRQ map and buffer bases
  modRadioRawPreamble(channels[channel].tx_preamble);
  sent_on[channel]++;
  return true;
}

uint32_t modRadioChannelRecv(uint8_t channel) { return recv_on[channel]; }
uint32_t modRadioChannelSent(uint8_t channel) { return sent_on[channel]; }
uint32_t modRadioSettingsGen() { return settings_gen; }

void modRecvBegin(uint8_t channel) { recv_channel = channel; }
void modRecvEnd() { recv_channel = 0; }
uint8_t modRecvChannel() { return recv_channel; }

// Any parameter change from outside (tempradio, try-settings, the scan's return) lands the radio on main with its RX setup gone.
void modRadioRxObserve(ModRxEvent event) {
  // Upstream's startReceive follows (no duty cycle while hopping) and restores the IRQ map and buffer bases, so the next hop takes the short restart.
  if (event == MOD_RX_START) {
    if (second_on && coreRadioChannelsHeld() == 0) rx_setup_valid = true;
    return;
  }
  if (event != MOD_RX_PARAMS) return;
  leaveChannel(false);
  now_on = 0;
  rx_setup_valid = false;
  hold_known[0] = false;
  settings_gen++;
}

// Image calibration follows the current frequency, so the reset runs on main; it cuts a second-channel visit short.
void coreAgcReset() {
  if (second_on && now_on != 0) modRadioTune(0);
  rx_setup_valid = false;
}

void coreBeforeDeepSleep() {
  if (second_on) modRadioChannelsClear();
}

void modRadioCounters(uint32_t* recv, uint32_t* errors) {
  uint32_t r, e;
  modRadioRawCounters(&r, &e);
  uint32_t r2 = second_recv, e2 = second_errors;
  if (now_on == 1) {
    r2 += r - entered_recv;
    e2 += e - entered_errors;
  }
  *recv = r - r2;
  *errors = e - e2;
}

uint16_t modRadioIrqPeek() {
  uint16_t flags = irq_latch;
  irq_latch = 0;
  if (now_on == 0) flags |= modRadioRawIrqFlags();
  return flags;
}

void coreRadioChannelsHold(uint8_t reason, bool on) {
  if (on) holds |= reason;
  else holds &= (uint8_t)~reason;
}

uint8_t coreRadioChannelsHeld() {
  return holds | (modBoardSleepInhibited() ? CORE_HOLD_OTA : 0);
}

const char* coreRadioHoldText(uint8_t held) {
  if (held & CORE_HOLD_SCAN) return "scan";
  if (held & CORE_HOLD_STUDY) return "lna study";
  if (held & CORE_HOLD_OVERLAP) return "overlaps main";
  if (held & CORE_HOLD_OTA) return "ota";
  return "";
}
