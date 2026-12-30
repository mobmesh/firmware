#include "PortalRxdc.h"
#include "PortalProtocol.h"
#include <string.h>

namespace portal {

uint8_t rxdcHolds(const RxdcInputs& in) {
  uint8_t h = 0;
  if (in.mains) h |= RXDC_HOLD_MAINS;
  if (in.scan) h |= RXDC_HOLD_SCAN;
  if (in.radio2) h |= RXDC_HOLD_RADIO2;
  if (in.transfer) h |= RXDC_HOLD_TRANSFER;
  if (in.usb) h |= RXDC_HOLD_USB;
  if (in.wifi) h |= RXDC_HOLD_WIFI;
  if (in.boot) h |= RXDC_HOLD_BOOT;
  return h;
}

bool rxdcPowerWanted(uint8_t mode, uint8_t holds) {
  return rxdcModeFromPrefs(mode) == RXDC_AUTO && (holds & (uint8_t)~RXDC_HOLD_RADIO2) == 0;
}

uint8_t rxdcModeFromPrefs(uint8_t saved) {
  return saved == RXDC_OFF ? RXDC_OFF : RXDC_AUTO;
}

uint8_t rxdcSetParse(const uint8_t* data, uint16_t len, uint8_t* mode, uint8_t* flags, uint8_t known) {
  if (len < 1 || len > 2) return ERR_INVALID_LENGTH;
  if (data[0] > RXDC_OFF) return ERR_INVALID_PARAM;
  if (len == 2 && (data[1] & (uint8_t)~(known & RXDC_FLAGS_KNOWN))) return ERR_INVALID_PARAM;
  *mode = data[0];
  if (len == 2) *flags = data[1];
  return 0;
}

uint32_t rxdcCapabilities(bool rxdc, bool fem_gate) {
  return (rxdc ? (uint32_t)CAP_RXDC : 0u) | (rxdc && fem_gate ? (uint32_t)CAP_FEM_GATE : 0u);
}

uint8_t rxdcStateCode(uint8_t mode, uint8_t holds, uint8_t engine_state) {
  if (rxdcModeFromPrefs(mode) == RXDC_OFF) return RXDC_ST_OFF;
  if (holds & (uint8_t)~RXDC_HOLD_RADIO2) return RXDC_ST_HELD;
  if ((holds & RXDC_HOLD_RADIO2) || engine_state == 6) return RXDC_ST_RADIO2;
  switch (engine_state) {
    case 1: return RXDC_ST_ARMED;
    case 2: return RXDC_ST_CALIBRATING;
    case 3: return RXDC_ST_PAUSED;
    case 4: return RXDC_ST_NO_GEOMETRY;
    case 5: return RXDC_ST_FALLBACK;
    default: return RXDC_ST_HELD;
  }
}

static uint8_t* put32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); return p + 4; }

uint16_t rxdcStatusEncode(const RxdcStatus& s, uint8_t out[RXDC_STATUS_LEN]) {
  uint8_t* p = out;
  *p++ = s.mode;
  *p++ = s.flags;
  *p++ = s.state;
  *p++ = s.holds;
  p = put32(p, s.rx_us);
  p = put32(p, s.sleep_us);
  p = put32(p, s.arms);
  p = put32(p, s.fails);
  memcpy(p, &s.last_error, 2); p += 2;
  memcpy(p, &s.calib_age_s, 2); p += 2;
  *p++ = s.fem_state;
  p = put32(p, s.fem_bypasses);
  p = put32(p, s.rx_caught);
  p = put32(p, s.rx_asleep);
  p = put32(p, s.wake_retries);
  p = put32(p, s.wake_failed);
  memcpy(p, &s.rx_age_s, 2); p += 2;
  p = put32(p, s.agc_max_us);
  p = put32(p, s.agc_wake_retries);
  p = put32(p, s.radio_resets);
  return (uint16_t)(p - out);
}

}  // namespace portal
