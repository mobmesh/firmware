#include <Arduino.h>
#include <helpers/CoreIntegration.h>

// Transmitting, not exactly listening, or a packet unread or arriving: no reading and no scan now; never asks the chip while a duty-cycled radio sleeps.
bool coreRadioOnAir() {
  if (modRadioRxState() != MOD_RXS_RX) return true;
  return modRadioRxBusy() || modRadioRxArriving();
}

CoreRssiResult coreRadioRssiTry(float* out) {
  if (modRadioChannelNow() != 0) return CORE_RSSI_BUSY;   // a reading from a second channel is not this channel's floor
  if (coreRadioOnAir()) {
    modRxMode(MOD_RX_RESUME, nullptr);   // drops a window this reader asked for: the packet comes first
    return CORE_RSSI_BUSY;
  }
  if (modRxMode(MOD_RX_PAUSE, nullptr) == 1) return CORE_RSSI_WAIT;   // a duty-cycled receiver opens a continuous window and lets it settle; ask again on a later pass
  *out = modRadioCurrentRssi();
  modRxMode(MOD_RX_RESUME, nullptr);
  return CORE_RSSI_OK;
}

bool coreRadioRssiNow(float* out) {
  const uint32_t asked = millis();
  for (;;) {
    const CoreRssiResult r = coreRadioRssiTry(out);
    if (r != CORE_RSSI_WAIT) return r == CORE_RSSI_OK;
    if (millis() - asked > 250) break;
    delay(2);
  }
  modRxMode(MOD_RX_RESUME, nullptr);
  return false;
}

void coreRadioScanEnter(float bw) {
  coreRadioChannelsHold(CORE_HOLD_SCAN, true);
  modRadioIdle();
  modRadioSetScanBandwidth(bw);
}

float coreRadioScanRead(float mhz) {
  modRadioRawStandby();
  modRadioRawTune(mhz);
  modRadioRawStartReceive();
  delayMicroseconds(5000);
  float sum = 0;
  for (int i = 0; i < 16; i++) {
    sum += modRadioRawRssi();
    delayMicroseconds(100);
  }
  return sum / 16;
}

void coreRadioScanLeave(float freq, float bw, uint8_t sf, uint8_t cr) {
  modRadioIdle();
  modRadioSetParams(freq, bw, sf, cr);
  modRadioResetAgc();
  coreRadioChannelsHold(CORE_HOLD_SCAN, false);
}
