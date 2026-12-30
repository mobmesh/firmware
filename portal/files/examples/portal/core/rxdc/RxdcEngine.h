#pragma once

#include <math.h>
#include <stdint.h>
#include "RxdcGeometry.h"

// Receive duty cycle control: when to arm, stop, pause and calibrate. Pure; the integration supplies the radio.

#define RXDC_PASS            1         // the wrapper starts upstream's continuous receive
#define RXDC_RESTART         1         // loop flags, as the shim reads them
#define RXDC_FRESH_FLOOR     2
#define RXDC_MAX_ARM_FAILS   3         // in a row, then continuous receive until settings change
#define RXDC_CALIB_EVERY_MS  60000UL   // a noise-floor batch from continuous receive at least this often
#define RXDC_CALIB_SETTLE_MS 20UL      // readings straight after entering receive are garbage
#define RXDC_CALIB_LIMIT_MS  5000UL    // a batch that cannot finish (busy channel) gives up
#define RXDC_PAUSE_LIMIT_MS  300UL     // a window whose reader never says it is done closes anyway
#define RXDC_REARM_LIMIT_MS  500UL     // a restart the wrapper could not apply stops holding the CPU
#define RXDC_RECAL_EVERY_MS  1800000UL // engaged: the receiver recalibrates this often, in place of the AGC reset interval
#define RXDC_RECAL_TEMP_MS   60000UL   // CPU die temperature is read at most this often
#define RXDC_RECAL_DELTA_C   5.0f      // or when the die has moved this far, either way, since the last calibration
#define RXDC_RECAL_TRY_MS    50UL      // a refused recalibration is tried again this often, never forced

class RxdcRadio {
public:
  virtual ~RxdcRadio() = default;
  virtual int16_t arm(uint32_t rx_us, uint32_t sleep_us) = 0;   // RadioLib status
  virtual int16_t continuous() = 0;
  virtual void stop() = 0;                                      // standby, sleep timer stopped and its event cleared
  virtual bool busy() = 0;                                      // BUSY pin: high through the sleep phase
  virtual bool restart(bool retry) = 0;                         // guarded receive restart; false = refused, nothing changed; retry queues it for the loop
  virtual uint8_t sf() = 0;
  virtual float bw() = 0;
  virtual uint32_t transitionUs() = 0;                          // TCXO delay + 1000, as RadioLib subtracts it
  virtual bool recalibrate() { return false; }                  // the board's AGC reset, only on a listening, idle receiver; false = refused, nothing changed
  virtual float temperatureC() { return NAN; }                  // CPU die; NAN where the board has no sensor
  virtual bool transmitting() { return false; }                 // a send is on air; its end starts receive, so no restart is needed
  virtual bool geometry(uint8_t preamble, RxdcGeometry* out) { return rxdcGeometry(sf(), bw(), preamble, transitionUs(), out); }   // the radio family's timing; SX1262 by default
};

enum RxdcState : uint8_t {
  RXDC_S_OFF,                          // mode off, or power saving off
  RXDC_S_ARMED,
  RXDC_S_CALIBRATING,
  RXDC_S_PAUSED,
  RXDC_S_NO_GEOMETRY,                  // these radio settings have no safe pair
  RXDC_S_FALLBACK,                     // arming failed too often
  RXDC_S_CHANNELS,                     // a second channel is time-sharing the radio
  RXDC_S_SENDING,                      // a send is queued: continuous receive so listen-before-talk hears a neighbor start
};

// Auto follows power saving; off keeps continuous receive.
enum RxdcMode : uint8_t { RXDC_MODE_OFF = 0, RXDC_MODE_AUTO = 1 };

inline RxdcMode rxdcStoredMode(uint8_t mode, uint8_t legacy_auto) {
  // Saved mode 2 was forced on and now follows power saving.
  if (mode == 2) return RXDC_MODE_AUTO;
  if (mode <= RXDC_MODE_AUTO) return static_cast<RxdcMode>(mode);
  return legacy_auto ? RXDC_MODE_AUTO : RXDC_MODE_OFF;
}

class RxdcEngine {
public:
  void setMode(RxdcMode mode);         // `set radio.rxdc auto|off`
  RxdcMode mode() const { return _mode; }
  void setPowerSaving(bool on) { _power = on; }
  void setChannels(bool on) { _channels = on; }   // a second channel owns retuning; stand aside while it hops
  void setTxPending(bool on) { _tx_pending = on; }   // the outbound queue is not empty; continuous receive until it is
  void requestRearm();
  void setRecal(bool on) { _recal_on = on; }      // pause the AGC reset interval while engaged and recalibrate instead

  int16_t start(RxdcRadio& r, uint32_t now_ms);
  void stop(RxdcRadio& r);
  bool asleep(RxdcRadio& r);
  bool sampleOk(uint32_t now_ms) const;
  int16_t loop(RxdcRadio& r, uint32_t now_ms);
  void params(RxdcRadio& r);
  int16_t pauseState(uint32_t now_ms);         // any task: 0 read now, 1 wait (a window is requested or settling)
  void pauseNow(RxdcRadio& r, uint32_t now_ms); // the radio's own task: ask for the window now
  void resume();                                // any task: the reading is done
  void resumeNow(RxdcRadio& r, uint32_t now_ms);// the radio's own task: close the window now
  void floorDone(uint32_t now_ms);
  void agcReset(RxdcRadio& r);
  bool engaged() const { const RxdcState s = state(); return s == RXDC_S_ARMED || s == RXDC_S_CALIBRATING || s == RXDC_S_PAUSED || s == RXDC_S_SENDING; }
  bool agcResetPaused() const { return _recal_on && !_recalling && engaged(); }   // the scheduled AGC reset waits; the recalibration's own passes
  uint32_t msUntilDue(uint32_t now_ms) const;   // until loop() next has timed work; 0 = run every pass
  bool busyHold() const { return _calib || _paused || _pause_req || _restart || _rearm; }

  RxdcState state() const;
  bool armed() const { return _armed; }   // the radio is duty-cycling now; false from STOP (transmit, standby) to the next arm
  const RxdcGeometry& geometry() const { return _geo; }
  uint32_t arms() const { return _arms; }
  uint32_t armFailures() const { return _fail_total; }
  int16_t lastError() const { return _err; }
  uint32_t lastCalibMs() const { return _calib_last; }

private:
  bool configured() const { return _mode == RXDC_MODE_AUTO && _power && !_channels; }
  bool wanted() const { return configured() && !_tx_pending; }
  bool refreshGeometry(RxdcRadio& r);
  void recalStep(RxdcRadio& r, uint32_t now_ms);
  void openPause(RxdcRadio& r, uint32_t now_ms);   // false from the radio's restart leaves the window shut and the request standing

  RxdcMode _mode = RXDC_MODE_AUTO;
  bool _power = false, _active = false, _channels = false, _tx_pending = false, _tx_held = false;
  bool _armed = false, _geo_ok = false, _geo_dirty = true;
  bool _calib = false, _calib_due = true, _restart = false, _rearm = false;
  volatile bool _paused = false, _pause_req = false, _pause_done = false;   // shared with readers on other tasks
  bool _recal_on = false, _recal_base = true, _recal_due = false, _recalling = false;
  float _recal_temp = NAN;
  uint32_t _recal_last = 0, _temp_at = 0, _recal_try = 0;
  uint8_t _fails = 0;
  uint32_t _arms = 0, _fail_total = 0;
  int16_t _err = 0;
  uint32_t _calib_start = 0, _calib_last = 0, _rearm_since = 0;
  volatile uint32_t _pause_start = 0;
  RxdcGeometry _geo = {0, 0, 0, 0, 0};
};
