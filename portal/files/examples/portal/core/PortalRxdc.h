#pragma once
// Portal RX duty cycle policy and wire format (portable, host-tested); layouts in portal/docs/protocol.md.
#include <stdint.h>

namespace portal {

// Saved mode: auto follows the power mode (Battery on, Mains off); off keeps continuous receive.
enum RxdcPortalMode : uint8_t { RXDC_AUTO = 0, RXDC_OFF = 1 };

// SetRxDutyCycle flags; zero is the default (FEM gate on, false-preamble timeout off).
enum : uint8_t { RXDC_FLAG_FEM_OFF = 0x01, RXDC_FLAG_TIMEOUT_ON = 0x02, RXDC_FLAGS_KNOWN = 0x03, RXDC_FLAGS_KNOWN_LR11X0 = 0x01 };

// Why the duty cycle is held off; GetRxDutyCycle reports the set bits.
enum : uint8_t {
  RXDC_HOLD_MAINS    = 0x01,
  RXDC_HOLD_SCAN     = 0x02,
  RXDC_HOLD_RADIO2   = 0x04,
  RXDC_HOLD_TRANSFER = 0x08,
  RXDC_HOLD_USB      = 0x10,
  RXDC_HOLD_WIFI     = 0x20,
  RXDC_HOLD_BOOT     = 0x40,
};

struct RxdcInputs {
  bool mains, scan, radio2, transfer, usb, wifi, boot;
};

uint8_t rxdcHolds(const RxdcInputs& in);

// Power-saving input for the engine; radio2 is excluded because the engine stands aside for it itself.
bool rxdcPowerWanted(uint8_t mode, uint8_t holds);

// A saved byte outside the known modes reads as auto.
uint8_t rxdcModeFromPrefs(uint8_t saved);

// Phone transfer: any host DATA frame or companion send holds the duty cycle off for HOLD_MS.
class TransferHold {
public:
  static const uint32_t HOLD_MS = 15000;   // outlasts the app's 10-15 s remote CLI reply wait
  void note(uint32_t now_ms) { _last = now_ms; _seen = true; }
  bool active(uint32_t now_ms) const { return _seen && (uint32_t)(now_ms - _last) < HOLD_MS; }
  uint32_t msLeft(uint32_t now_ms) const { return active(now_ms) ? HOLD_MS - (uint32_t)(now_ms - _last) : 0xFFFFFFFFu; }   // until the hold ends
private:
  uint32_t _last = 0;
  bool _seen = false;
};

// SetRxDutyCycle payload: [mode] or [mode, flags]; known is the board's flag set. Returns 0, or an error code (flags left unchanged with one byte).
uint8_t rxdcSetParse(const uint8_t* data, uint16_t len, uint8_t* mode, uint8_t* flags, uint8_t known = RXDC_FLAGS_KNOWN);

// Capability bits for the duty cycle and the FEM gate (CAP_RXDC, CAP_FEM_GATE).
uint32_t rxdcCapabilities(bool rxdc, bool fem_gate);

// GetRxDutyCycle state codes.
enum : uint8_t {
  RXDC_ST_OFF = 0, RXDC_ST_HELD = 1, RXDC_ST_ARMED = 2, RXDC_ST_CALIBRATING = 3, RXDC_ST_PAUSED = 4,
  RXDC_ST_NO_GEOMETRY = 5, RXDC_ST_FALLBACK = 6, RXDC_ST_RADIO2 = 7,
};

// Maps the engine's RxdcState (0 off, 1 armed, 2 calibrating, 3 paused, 4 no geometry, 5 fallback, 6 channels).
uint8_t rxdcStateCode(uint8_t mode, uint8_t holds, uint8_t engine_state);

// FEM gate state codes.
enum : uint8_t {
  RXDC_FEM_GATE_OFF = 0, RXDC_FEM_ACTING = 1, RXDC_FEM_LNA_OFF = 2, RXDC_FEM_NOT_ARMED = 3,
  RXDC_FEM_NO_LNA = 4, RXDC_FEM_RTC_IN_USE = 5, RXDC_FEM_UNSUPPORTED = 6,
};

struct RxdcStatus {
  uint8_t mode, flags, state, holds;
  uint32_t rx_us, sleep_us, arms, fails;
  int16_t last_error;
  uint16_t calib_age_s;   // 0xFFFF: never calibrated
  uint8_t fem_state;
  uint32_t fem_bypasses;
  uint32_t rx_caught, rx_asleep;          // packets that stopped an armed cycle; of those, the chip already asleep (0.2.28+)
  uint32_t wake_retries, wake_failed;     // wakes that needed a second NSS pulse; wakes that left BUSY high (0.2.28+)
  uint16_t rx_age_s;                      // s since the last packet read, 0xFFFF none (0.2.28+)
  uint32_t agc_max_us;                    // longest AGC reset since the last read (0.2.29+)
  uint32_t agc_wake_retries;              // AGC resets whose wake needed a second NSS pulse (0.2.29+)
  uint32_t radio_resets;                  // stuck-BUSY radio resets since boot; 0 on SX1262 boards (0.2.51+)
};

static const uint16_t RXDC_STATUS_LEN = 59;
uint16_t rxdcStatusEncode(const RxdcStatus& s, uint8_t out[RXDC_STATUS_LEN]);

}  // namespace portal
