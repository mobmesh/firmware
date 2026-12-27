#include "RxdcEngine.h"

void RxdcEngine::setMode(RxdcMode mode) {
  _mode = mode;
  _fails = 0;
}

void RxdcEngine::requestRearm() {
  _fails = 0;
  if (wanted()) _restart = true;
}

bool RxdcEngine::refreshGeometry(RxdcRadio& r) {
  if (_geo_dirty) {
    uint8_t sf = r.sf();
    _geo_ok = rxdcGeometry(sf, r.bw(), sf <= 8 ? 32 : 16, r.transitionUs(), &_geo);
    _geo_dirty = false;
  }
  return _geo_ok;
}

int16_t RxdcEngine::start(RxdcRadio& r, uint32_t now_ms) {
  stop(r);
  _rearm = false;
  if (!wanted() || _calib || _paused || _fails >= RXDC_MAX_ARM_FAILS || !refreshGeometry(r)) return RXDC_PASS;
  int16_t err = r.arm(_geo.rx_us, _geo.sleep_us);
  if (err == 0) {
    _armed = true;
    _arms++;
    _fails = 0;
    return 0;
  }
  // A failed arm never leaves the radio deaf: back to continuous receive this time.
  _err = err;
  _fails++;
  _fail_total++;
  r.stop();
  (void)now_ms;
  return r.continuous();
}

void RxdcEngine::stop(RxdcRadio& r) {
  if (!_armed) return;
  r.stop();
  _armed = false;
}

bool RxdcEngine::asleep(RxdcRadio& r) {
  return _armed && r.busy();
}

bool RxdcEngine::sampleOk(uint32_t now_ms) const {
  if (_armed) return false;
  if (_calib) return now_ms - _calib_start >= RXDC_CALIB_SETTLE_MS;
  if (_paused) return now_ms - _pause_start >= RXDC_CALIB_SETTLE_MS;
  return true;
}

// A false preamble needs no help here: the radio's post-preamble timer (the geometry's reload) returns it to cycling.
int16_t RxdcEngine::loop(RxdcRadio& r, uint32_t now_ms) {
  int16_t flags = _restart ? RXDC_RESTART : 0;
  _restart = false;
  // A reader on another task asked for a window: radio switching stays on this task.
  if (_pause_req && !_paused) {
    if (!_armed) _pause_req = false;
    else openPause(r, now_ms);
  }
  // Power saving or the mode changed: the next receive start picks the new state.
  if (configured() != _active) {
    _active = configured();
    _calib = _paused = false;
    _calib_due = true;
    flags |= RXDC_RESTART;
  }
  // A queued send switches to continuous receive and back without a calibration; a receive start that runs anyway (after a send) needs no restart.
  if (_tx_pending != _tx_held) {
    _tx_held = _tx_pending;
    if (_active && (_tx_held ? _armed : !r.transmitting())) flags |= RXDC_RESTART;
  }
  if (_paused && (_pause_done || now_ms - _pause_start >= RXDC_PAUSE_LIMIT_MS)) {
    _paused = _pause_done = false;
    flags |= RXDC_RESTART;
  }
  if (_calib && now_ms - _calib_start >= RXDC_CALIB_LIMIT_MS) {
    _calib = false;
    _calib_last = now_ms;
    flags |= RXDC_RESTART;
  }
  if (_active && !_calib && !_paused && _armed && (_calib_due || now_ms - _calib_last >= RXDC_CALIB_EVERY_MS)) {
    _calib = true;
    _calib_due = false;
    _calib_start = now_ms;
    flags |= RXDC_RESTART | RXDC_FRESH_FLOOR;
  }
  // Held awake until the restart re-arms, or the CPU could sleep with the radio left in continuous receive.
  if (flags & RXDC_RESTART) {
    _rearm = true;
    _rearm_since = now_ms;
  } else if (_rearm && now_ms - _rearm_since >= RXDC_REARM_LIMIT_MS) {
    _rearm = false;
  }
  if (flags == 0) recalStep(r, now_ms);
  return flags;
}

// Engaged, the AGC reset interval is paused and the receiver recalibrates on the clock or a CPU die temperature move; only on a listening, idle receiver, tried again until it is.
void RxdcEngine::recalStep(RxdcRadio& r, uint32_t now_ms) {
  if (!_recal_on) return;
  if (_recal_base) {   // any AGC reset, the boot one included, is the calibration the next one is measured from
    _recal_base = _recal_due = false;
    _recal_last = _temp_at = now_ms;
    _recal_temp = r.temperatureC();
  }
  if (!engaged()) {
    _recal_due = false;
    return;
  }
  if (!_recal_due) {
    if (now_ms - _recal_last >= RXDC_RECAL_EVERY_MS) {
      _recal_due = true;
    } else if (now_ms - _temp_at >= RXDC_RECAL_TEMP_MS) {
      _temp_at = now_ms;
      const float t = r.temperatureC();
      if (isnan(_recal_temp)) _recal_temp = t;
      else if (!isnan(t) && fabsf(t - _recal_temp) >= RXDC_RECAL_DELTA_C) _recal_due = true;
    }
  }
  if (!_recal_due || !_armed || busyHold() || now_ms - _recal_try < RXDC_RECAL_TRY_MS) return;
  _recal_try = now_ms;
  _recalling = true;
  if (r.recalibrate()) _recal_due = false;
  _recalling = false;
}

void RxdcEngine::params(RxdcRadio& r) {
  stop(r);
  _geo_dirty = true;
  _fails = 0;
  _calib_due = true;
  _restart = true;
}

// The restart's receive start finds the engine paused and passes, so upstream's continuous receive runs.
void RxdcEngine::openPause(RxdcRadio& r, uint32_t now_ms) {
  _paused = true;
  _pause_start = now_ms;
  if (r.restart(false)) _pause_req = false;
  else _paused = false;
}

int16_t RxdcEngine::pauseState(uint32_t now_ms) {
  if (_paused) return now_ms - _pause_start >= RXDC_CALIB_SETTLE_MS ? 0 : 1;
  if (!_armed) return 0;
  _pause_req = true;
  return 1;
}

void RxdcEngine::pauseNow(RxdcRadio& r, uint32_t now_ms) {
  if (_armed && !_paused) openPause(r, now_ms);
}

void RxdcEngine::resume() {
  if (_paused) _pause_done = true;
  else _pause_req = false;
}

void RxdcEngine::resumeNow(RxdcRadio& r, uint32_t now_ms) {
  _pause_req = false;
  if (!_paused) return;
  _paused = _pause_done = false;
  _rearm = true;   // held awake until the restart re-arms
  _rearm_since = now_ms;
  r.restart(true);
}

void RxdcEngine::floorDone(uint32_t now_ms) {
  if (!_calib) return;
  _calib = false;
  _calib_last = now_ms;
  _restart = true;
}

void RxdcEngine::agcReset(RxdcRadio& r) {
  stop(r);
  _calib_due = true;   // the wrapper zeroes its floor on every reset
  _recal_base = true;
}

RxdcState RxdcEngine::state() const {
  if (_mode == RXDC_MODE_AUTO && _power && _channels) return RXDC_S_CHANNELS;
  if (!configured()) return RXDC_S_OFF;
  if (_calib) return RXDC_S_CALIBRATING;
  if (_paused) return RXDC_S_PAUSED;
  if (!_geo_dirty && !_geo_ok) return RXDC_S_NO_GEOMETRY;
  if (_fails >= RXDC_MAX_ARM_FAILS) return RXDC_S_FALLBACK;
  if (_tx_pending) return RXDC_S_SENDING;
  return RXDC_S_ARMED;
}

// Mirrors loop() and recalStep(): the soonest of the calibration batch, the recalibration clock and its temperature read.
uint32_t RxdcEngine::msUntilDue(uint32_t now_ms) const {
  if (busyHold() || configured() != _active || _tx_pending != _tx_held) return 0;
  uint32_t best = 0xFFFFFFFFu;
  auto left = [now_ms](uint32_t start, uint32_t period) { const uint32_t e = now_ms - start; return e >= period ? 0u : period - e; };
  if (_active && _armed) {
    if (_calib_due) return 0;
    best = left(_calib_last, RXDC_CALIB_EVERY_MS);
  }
  if (_recal_on) {
    if (_recal_base) return 0;
    if (engaged()) {
      uint32_t r;
      if (_recal_due) r = _armed ? left(_recal_try, RXDC_RECAL_TRY_MS) : 0xFFFFFFFFu;
      else {
        r = left(_recal_last, RXDC_RECAL_EVERY_MS);
        const uint32_t t = left(_temp_at, RXDC_RECAL_TEMP_MS);
        if (t < r) r = t;
      }
      if (r < best) best = r;
    }
  }
  return best;
}
