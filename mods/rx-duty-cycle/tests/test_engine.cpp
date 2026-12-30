#include <helpers/rx_duty_cycle/RxdcEngine.h>

#include "check.h"

class FakeRadio : public RxdcRadio {
public:
  int arms = 0, conts = 0, stops = 0;
  int16_t arm_result = 0;
  bool busy_pin = false;
  uint8_t sf_ = 7;
  int16_t arm(uint32_t, uint32_t) override { arms++; return arm_result; }
  int16_t continuous() override { conts++; return 0; }
  void stop() override { stops++; }
  bool busy() override { return busy_pin; }
  // The core's guarded restart: a refusal changes nothing; an accepted one lets the wrapper's receive start run the engine.
  RxdcEngine* eng = nullptr;
  bool refuse = false, queued = false;
  int restarts = 0;
  bool restart(bool retry) override {
    restarts++;
    if (refuse) {
      if (retry) queued = true;
      return false;
    }
    queued = false;
    if (eng) eng->start(*this, 0);
    return true;
  }
  void poll() { if (queued) restart(true); }   // the loop's retry
  bool tx = false;   // a send on air
  bool transmitting() override { return tx; }
  uint8_t sf() override { return sf_; }
  float bw() override { return 62.5f; }
  uint32_t transitionUs() override { return 6000; }
  // The recalibration: the core refuses unless the receiver is listening and idle; an accepted one resets the AGC, whose hook reaches the engine.
  float temp = 20.0f;
  int temp_reads = 0, tries = 0, recals = 0, gate_shut = 0;
  bool recal_ok = true, idle = false;
  float temperatureC() override { temp_reads++; return temp; }
  bool recalibrate() override {
    tries++;
    if (eng && eng->agcResetPaused()) gate_shut++;   // the reset must pass the gate it is the exception to
    if (!recal_ok) return false;
    recals++;
    idle = true;
    if (eng) eng->agcReset(*this);
    return true;
  }
};

// One wrapper pass: the loop, then the receive start it asks for or an idle receiver gets, and a published floor ends a calibration.
static int16_t pass(RxdcEngine& e, FakeRadio& r, uint32_t t) {
  const int16_t f = e.loop(r, t);
  if (f & RXDC_RESTART) e.start(r, t);
  else if (r.idle) e.start(r, t);
  r.idle = false;
  if (e.state() == RXDC_S_CALIBRATING) e.floorDone(t);
  return f;
}

// Power saving on, armed, first calibration done; returns the time the recalibration clock started.
static uint32_t settle(RxdcEngine& e, FakeRadio& r, uint32_t& t) {
  e.setPowerSaving(true);
  e.setRecal(true);
  const uint32_t base = t;
  for (int i = 0; i < 10; i++, t += 100) pass(e, r, t);
  CHECK(e.armed() && e.state() == RXDC_S_ARMED && !e.busyHold());
  return base;
}

// Whole seconds of passes, one a second; returns the recalibrations run.
static int run(RxdcEngine& e, FakeRadio& r, uint32_t& t, uint32_t secs) {
  const int before = r.recals;
  for (uint32_t i = 0; i < secs; i++, t += 1000) pass(e, r, t);
  return r.recals - before;
}

int main() {
  FakeRadio r;
  RxdcEngine e;
  r.eng = &e;
  uint32_t t = 1000;

  // Power saving off: upstream's continuous receive, the wrapper samples freely, no hold.
  CHECK(e.start(r, t) == RXDC_PASS && r.arms == 0 && e.state() == RXDC_S_OFF);
  CHECK(e.sampleOk(t) && !e.busyHold());

  // Power saving on: the loop asks for a restart, the start arms, and the armed radio is never sampled.
  e.setPowerSaving(true);
  CHECK(e.loop(r, t) & RXDC_RESTART);
  CHECK(e.start(r, t) == 0 && r.arms == 1 && e.state() == RXDC_S_ARMED);
  CHECK(!e.sampleOk(t));
  r.busy_pin = true;
  CHECK(e.asleep(r));
  r.busy_pin = false;
  CHECK(!e.asleep(r));

  // First armed loop opens a calibration: restart into continuous receive with a fresh batch, CPU held awake.
  int16_t f = e.loop(r, t + 10);
  CHECK((f & RXDC_RESTART) && (f & RXDC_FRESH_FLOOR) && e.busyHold());
  CHECK(e.start(r, t + 11) == RXDC_PASS && e.state() == RXDC_S_CALIBRATING);
  CHECK(!e.sampleOk(t + 20) && e.sampleOk(t + 11 + RXDC_CALIB_SETTLE_MS));
  // The published floor ends it at once and the next loop re-arms.
  e.floorDone(t + 60);
  CHECK(e.busyHold() && (e.loop(r, t + 61) & RXDC_RESTART) && e.busyHold());
  CHECK(e.start(r, t + 62) == 0 && r.arms == 2 && !e.busyHold());
  // No new window until a minute after the last one.
  CHECK(e.loop(r, t + 30000) == 0);
  CHECK(e.loop(r, t + 60 + RXDC_CALIB_EVERY_MS) & RXDC_FRESH_FLOOR);
  // A batch the channel never lets finish gives up after five seconds.
  uint32_t c0 = t + 60 + RXDC_CALIB_EVERY_MS;
  e.start(r, c0);
  CHECK(e.loop(r, c0 + RXDC_CALIB_LIMIT_MS - 1) == 0 && e.busyHold());
  CHECK((e.loop(r, c0 + RXDC_CALIB_LIMIT_MS) & RXDC_RESTART) && e.busyHold());
  t = c0 + RXDC_CALIB_LIMIT_MS + 1;
  CHECK(e.start(r, t) == 0 && !e.busyHold());

  // A reader on another task asks for a window; only the radio's own loop restarts the radio, then holds the CPU until re-armed.
  int rs = r.restarts;
  CHECK(e.pauseState(t) == 1 && e.busyHold() && r.restarts == rs);
  CHECK(e.loop(r, t + 1) == 0 && r.restarts == rs + 1 && e.state() == RXDC_S_PAUSED && !e.armed());
  CHECK(e.pauseState(t + 5) == 1 && e.pauseState(t + 1 + RXDC_CALIB_SETTLE_MS) == 0);
  CHECK(e.sampleOk(t + 1 + RXDC_CALIB_SETTLE_MS));
  e.resume();
  CHECK(e.busyHold());
  CHECK((e.loop(r, t + 30) & RXDC_RESTART) && e.busyHold());
  CHECK(e.start(r, t + 31) == 0 && !e.busyHold());
  // A reader that never says it is done: the window closes on its own.
  t += 100;
  e.pauseState(t);
  e.loop(r, t);
  CHECK(e.loop(r, t + RXDC_PAUSE_LIMIT_MS - 1) == 0);
  CHECK(e.loop(r, t + RXDC_PAUSE_LIMIT_MS) & RXDC_RESTART);
  t += RXDC_PAUSE_LIMIT_MS + 1;
  CHECK(e.start(r, t) == 0);
  // A request withdrawn before the window opened (the reader timed out) opens nothing.
  e.pauseState(t);
  e.resume();
  rs = r.restarts;
  CHECK(e.loop(r, t + 1) == 0 && r.restarts == rs && !e.busyHold());
  // Called on the radio's own task: the window opens through one restart and closes straight back into the duty cycle.
  int arms = r.arms;
  e.pauseNow(r, t + 2);
  CHECK(e.state() == RXDC_S_PAUSED && e.pauseState(t + 2) == 1 && e.pauseState(t + 2 + RXDC_CALIB_SETTLE_MS) == 0);
  e.resumeNow(r, t + 30);
  CHECK(r.arms == arms + 1 && e.state() == RXDC_S_ARMED && !e.busyHold());
  // A packet waiting or arriving makes the restart refuse: no window opens over it, and the request is retried on every pass.
  t += 40;
  rs = r.restarts;
  r.refuse = true;
  e.pauseState(t);
  CHECK(e.loop(r, t + 1) == 0 && r.restarts == rs + 1 && e.state() != RXDC_S_PAUSED && e.armed());
  CHECK(e.loop(r, t + 2) == 0 && r.restarts == rs + 2 && e.state() != RXDC_S_PAUSED && e.armed());
  e.pauseNow(r, t + 2);
  CHECK(r.restarts == rs + 3 && e.state() != RXDC_S_PAUSED && e.armed() && !e.sampleOk(t + 3));
  r.refuse = false;
  CHECK(e.loop(r, t + 3) == 0 && r.restarts == rs + 4 && e.state() == RXDC_S_PAUSED && !e.armed());
  // The close is refused the same way: it stays queued with the CPU held awake, and re-arms when the restart applies.
  arms = r.arms;
  r.refuse = true;
  e.resumeNow(r, t + 30);
  CHECK(r.queued && r.arms == arms && e.busyHold() && e.state() == RXDC_S_ARMED);
  r.poll();
  CHECK(r.queued && r.arms == arms);
  r.refuse = false;
  r.poll();
  CHECK(!r.queued && r.arms == arms + 1 && e.armed() && !e.busyHold());
  // Not duty-cycling: read straight away, no window.
  e.setMode(RXDC_MODE_OFF);
  e.loop(r, t + 40);
  e.start(r, t + 41);
  CHECK(e.pauseState(t + 42) == 0 && !e.busyHold());
  e.setMode(RXDC_MODE_AUTO);
  e.loop(r, t + 43);
  e.start(r, t + 44);
  t += 50;

  // A restart the wrapper could not apply stops holding the CPU after a while.
  e.params(r);
  CHECK((e.loop(r, t) & RXDC_RESTART) && e.busyHold());
  CHECK(e.loop(r, t + RXDC_REARM_LIMIT_MS) == 0 && !e.busyHold());
  e.start(r, t + RXDC_REARM_LIMIT_MS + 1);

  // An AGC reset stops the cycle and calibrates again, since the wrapper zeroed its floor.
  int stops = r.stops;
  e.agcReset(r);
  CHECK(r.stops == stops + 1);
  CHECK(e.start(r, t) == 0);
  CHECK(e.loop(r, t + 1) & RXDC_FRESH_FLOOR);
  e.floorDone(t + 2);
  e.loop(r, t + 3);
  e.start(r, t + 3);

  // Three failed arms in a row fall back to continuous receive (never deaf), and stay there until settings change.
  r.arm_result = -708;
  int before = r.conts;
  for (int i = 0; i < RXDC_MAX_ARM_FAILS; i++) e.start(r, t + 10 + i);
  CHECK(r.conts == before + RXDC_MAX_ARM_FAILS && e.armFailures() == RXDC_MAX_ARM_FAILS && e.lastError() == -708);
  CHECK(e.state() == RXDC_S_FALLBACK);
  arms = r.arms;
  CHECK(e.start(r, t + 20) == RXDC_PASS && r.arms == arms);
  r.arm_result = 0;
  e.params(r);
  CHECK(e.loop(r, t + 21) & RXDC_RESTART);
  CHECK(e.start(r, t + 22) == 0 && e.state() == RXDC_S_ARMED);

  // Settings with no safe pair (SF7 at 500 kHz) run continuous and say why.
  struct WideRadio : FakeRadio { float bw() override { return 500.0f; } } w;
  RxdcEngine e2;
  e2.setPowerSaving(true);
  CHECK(e2.start(w, t) == RXDC_PASS && w.arms == 0 && e2.state() == RXDC_S_NO_GEOMETRY);

  // `set radio.rxdc off` keeps continuous receive with power saving on.
  e.setMode(RXDC_MODE_OFF);
  CHECK(e.loop(r, t + 30) & RXDC_RESTART);
  CHECK(e.start(r, t + 31) == RXDC_PASS && e.state() == RXDC_S_OFF && e.sampleOk(t + 31));

  CHECK(rxdcStoredMode(0, 1) == RXDC_MODE_OFF);
  CHECK(rxdcStoredMode(1, 0) == RXDC_MODE_AUTO);
  CHECK(rxdcStoredMode(2, 0) == RXDC_MODE_AUTO);
  CHECK(rxdcStoredMode(0xFF, 0) == RXDC_MODE_OFF);
  CHECK(rxdcStoredMode(0xFF, 1) == RXDC_MODE_AUTO);

  // Auto disarms when power saving ends and arms again when it returns.
  e.setMode(rxdcStoredMode(2, 0));
  CHECK(e.loop(r, t + 40) & RXDC_RESTART);
  CHECK(e.start(r, t + 41) == 0);
  e.setPowerSaving(false);
  CHECK(e.loop(r, t + 50) & RXDC_RESTART);
  CHECK(e.start(r, t + 51) == RXDC_PASS && e.state() == RXDC_S_OFF);
  e.setPowerSaving(true);
  CHECK(e.loop(r, t + 60) & RXDC_RESTART);
  CHECK(e.start(r, t + 61) == 0);
  CHECK(e.loop(r, t + 62) & RXDC_FRESH_FLOOR);
  CHECK(e.start(r, t + 63) == RXDC_PASS);
  e.floorDone(t + 64);
  CHECK(e.loop(r, t + 65) & RXDC_RESTART);
  CHECK(e.start(r, t + 66) == 0);
  // A timeout setting change schedules the stop and re-arm on the radio loop.
  stops = r.stops;
  arms = r.arms;
  e.requestRearm();
  CHECK(r.stops == stops && r.arms == arms && e.busyHold());
  CHECK(e.loop(r, t + 72) & RXDC_RESTART);
  CHECK(e.start(r, t + 73) == 0 && r.stops == stops + 1 && r.arms == arms + 1);
  e.setPowerSaving(false);
  e.loop(r, t + 74);
  CHECK(e.start(r, t + 75) == RXDC_PASS);
  e.requestRearm();
  CHECK(e.loop(r, t + 76) == 0 && !e.busyHold());

  // A second channel turns on: the loop restarts, the start disarms into continuous receive, and the status says why.
  t += 100;
  e.setPowerSaving(true);
  e.loop(r, t);
  CHECK(e.start(r, t + 1) == 0 && e.armed());
  e.loop(r, t + 2);
  e.start(r, t + 3);
  e.floorDone(t + 4);
  e.loop(r, t + 4);
  CHECK(e.start(r, t + 4) == 0 && e.armed());
  e.setChannels(true);
  stops = r.stops;
  CHECK((e.loop(r, t + 5) & RXDC_RESTART) && e.busyHold());
  CHECK(e.start(r, t + 6) == RXDC_PASS && !e.armed() && r.stops == stops + 1);
  CHECK(e.state() == RXDC_S_CHANNELS && !e.busyHold());
  // Later receive starts stay continuous while it hops, and nothing calibrates.
  arms = r.arms;
  CHECK(e.loop(r, t + 6 + RXDC_CALIB_EVERY_MS) == 0 && e.start(r, t + 7 + RXDC_CALIB_EVERY_MS) == RXDC_PASS && r.arms == arms);
  // Off again: the next start re-arms.
  e.setChannels(false);
  t += 2 * RXDC_CALIB_EVERY_MS;
  CHECK(e.loop(r, t) & RXDC_RESTART);
  CHECK(e.start(r, t + 1) == 0 && e.armed() && e.state() == RXDC_S_ARMED);
  // With power saving off the second channel changes nothing visible.
  e.setPowerSaving(false);
  e.setChannels(true);
  CHECK(e.state() == RXDC_S_OFF);
  {
    // A transmit stops the duty cycle: the reported state stays armed, the radio is not, so the FEM gate must not take CTX.
    FakeRadio tr;
    RxdcEngine te;
    te.setPowerSaving(true);
    te.loop(tr, 1000);
    CHECK(te.start(tr, 1000) == 0 && te.armed());
    te.stop(tr);
    CHECK(te.state() == RXDC_S_ARMED && !te.armed());
  }
  // The AGC reset interval is paused exactly while the duty cycle is engaged: armed, calibrating or paused.
  {
    FakeRadio gr;
    RxdcEngine g;
    gr.eng = &g;
    g.setPowerSaving(true);
    CHECK(g.state() == RXDC_S_ARMED && !g.agcResetPaused());   // no recalibration wired in: nothing is ever paused
    g.setRecal(true);
    CHECK(g.agcResetPaused() && g.engaged());
    uint32_t gt = 5000;
    settle(g, gr, gt);
    CHECK(g.state() == RXDC_S_ARMED && g.agcResetPaused());
    g.stop(gr);   // a transmit: reported armed, the radio is not
    CHECK(g.state() == RXDC_S_ARMED && !g.armed() && g.agcResetPaused());
    g.start(gr, gt);
    gt += RXDC_CALIB_EVERY_MS;
    CHECK((g.loop(gr, gt) & RXDC_FRESH_FLOOR) && g.state() == RXDC_S_CALIBRATING && g.agcResetPaused());
    g.start(gr, gt);
    g.floorDone(gt);
    pass(g, gr, gt + 1);
    gt += 10;
    CHECK(g.pauseState(gt) == 1);
    CHECK(g.loop(gr, gt + 1) == 0 && g.state() == RXDC_S_PAUSED && g.agcResetPaused());
    g.resumeNow(gr, gt + 30);
    gt += 40;
    CHECK(g.state() == RXDC_S_ARMED && g.agcResetPaused());
    g.setMode(RXDC_MODE_OFF);
    CHECK(g.state() == RXDC_S_OFF && !g.agcResetPaused());
    g.setMode(RXDC_MODE_AUTO);
    g.setPowerSaving(false);
    CHECK(g.state() == RXDC_S_OFF && !g.agcResetPaused());
    g.setPowerSaving(true);
    g.setChannels(true);
    CHECK(g.state() == RXDC_S_CHANNELS && !g.agcResetPaused());
    g.setChannels(false);
    gr.arm_result = -708;
    for (int i = 0; i < RXDC_MAX_ARM_FAILS; i++) g.start(gr, gt + i);
    CHECK(g.state() == RXDC_S_FALLBACK && !g.agcResetPaused());
    struct WideRadio : FakeRadio { float bw() override { return 500.0f; } } wr;
    RxdcEngine wide;
    wide.setPowerSaving(true);
    wide.setRecal(true);
    wide.start(wr, gt);
    CHECK(wide.state() == RXDC_S_NO_GEOMETRY && !wide.agcResetPaused());
  }

  // Recalibration clock: every 30 minutes, from the last calibration of any kind.
  {
    FakeRadio cr;
    RxdcEngine c;
    cr.eng = &c;
    uint32_t ct = 10000;
    const uint32_t base = settle(c, cr, ct);
    ct = base + 1000;
    CHECK(run(c, cr, ct, RXDC_RECAL_EVERY_MS / 1000 - 2) == 0 && cr.tries == 0);   // not a second early (the noise-floor windows keep running)
    CHECK(run(c, cr, ct, 10) == 1 && cr.recals == 1 && cr.gate_shut == 0);   // a few passes late at most: a window may hold the receiver
    CHECK(c.state() != RXDC_S_OFF && c.agcResetPaused());   // and the interval stays paused after it
    // The reset is the new base: the next one is a full interval later, not another straight away.
    CHECK(run(c, cr, ct, 600) == 0);
    CHECK(run(c, cr, ct, RXDC_RECAL_EVERY_MS / 1000 - 600 - 30) == 0);
    CHECK(run(c, cr, ct, 60) == 1 && cr.recals == 2);
  }

  // Temperature: 5 degrees either way from the last calibration, read once a minute at most.
  {
    FakeRadio tr;
    RxdcEngine te;
    tr.eng = &te;
    uint32_t tt = 10000;
    settle(te, tr, tt);
    tr.temp = 24.9f;
    CHECK(run(te, tr, tt, 300) == 0);
    CHECK(tr.temp_reads <= 1 + 300 / 60 + 1);   // one for the base, then once a minute
    tr.temp = 25.0f;
    CHECK(run(te, tr, tt, 61) == 1);
    // The new base is 25: another 4.9 either way is nothing.
    tr.temp = 29.9f;
    CHECK(run(te, tr, tt, 300) == 0);
    tr.temp = 20.1f;
    CHECK(run(te, tr, tt, 300) == 0);
    tr.temp = 19.9f;   // 5.1 below the base: cooling counts too
    CHECK(run(te, tr, tt, 61) == 1);
    tr.temp = -3.0f;   // cold outdoors, far below zero
    CHECK(run(te, tr, tt, 61) == 1 && tr.recals == 3);
    // One recalibration however long the temperature stays away: the base moved with it.
    CHECK(run(te, tr, tt, 600) == 0);
  }

  // A board with no sensor recalibrates on the clock alone; a failed first reading is picked up on the next.
  {
    FakeRadio nr;
    RxdcEngine ne;
    nr.eng = &ne;
    uint32_t nt = 10000;
    nr.temp = NAN;
    const uint32_t base = settle(ne, nr, nt);
    nt = base + 1000;
    CHECK(run(ne, nr, nt, 1700) == 0);
    nr.temp = 90.0f;   // a reading appears: it becomes the base, not a trigger
    CHECK(run(ne, nr, nt, 60) == 0);
    CHECK(run(ne, nr, nt, 100) == 1);   // the clock
    FakeRadio sr;
    RxdcEngine se;
    sr.eng = &se;
    uint32_t st = 10000;
    sr.temp = NAN;
    settle(se, sr, st);
    CHECK(run(se, sr, st, 1790) == 0 && run(se, sr, st, 30) == 1 && sr.temp_reads > 0);   // every reading NAN: the clock only
  }

  // Refused while a packet is in the way: tried again every 50 ms pass at most, never forced, as long as it takes.
  {
    FakeRadio dr;
    RxdcEngine d;
    dr.eng = &d;
    uint32_t dt = 10000;
    settle(d, dr, dt);
    dr.recal_ok = false;
    dr.temp = 40.0f;
    dt += 61000;
    for (int i = 0; i < 200; i++, dt += 10) pass(d, dr, dt);   // 2 s of 10 ms passes
    CHECK(dr.recals == 0 && dr.tries > 0 && dr.tries <= 2000 / (int)RXDC_RECAL_TRY_MS + 2);
    for (int i = 0; i < 300; i++, dt += 1000) pass(d, dr, dt);   // five minutes: far past 60 s, still only trying
    CHECK(dr.recals == 0 && dr.tries > 100 && d.agcResetPaused() && d.armed());
    dr.recal_ok = true;
    for (int i = 0; i < 5; i++, dt += 1000) pass(d, dr, dt);
    CHECK(dr.recals == 1);
    // It never tries while a window or a restart holds the receiver: calibration, pause and re-arm all defer it.
    FakeRadio br;
    RxdcEngine b;
    br.eng = &b;
    uint32_t bt = 10000;
    settle(b, br, bt);
    br.temp = 40.0f;
    bt += 61000;
    b.pauseState(bt);   // a reader asks for a window
    b.loop(br, bt);     // the window opens; the radio is paused
    const int tries = br.tries;
    for (int i = 0; i < 5; i++, bt += 5) b.loop(br, bt);
    CHECK(b.state() == RXDC_S_PAUSED && br.tries == tries && br.recals == 0);
    b.resumeNow(br, bt);
    CHECK(br.tries == tries);   // the restart holds it too
    b.start(br, bt + 1);
    CHECK(run(b, br, bt, 6) == 1);   // armed and clear: now it runs
    // The receiver stopped for a transmit: not duty-cycling, so no attempt.
    br.temp = 60.0f;
    bt += 61000;
    b.stop(br);
    const int t2 = br.tries;
    for (int i = 0; i < 40; i++, bt += 50) b.loop(br, bt);
    CHECK(br.tries == t2 && br.recals == 1);
  }

  // Not engaged: no attempt and no temperature read, however long it runs.
  {
    FakeRadio or_;
    RxdcEngine o;
    or_.eng = &o;
    uint32_t ot = 10000;
    o.setRecal(true);
    for (int i = 0; i < 600; i++, ot += 10000) pass(o, or_, ot);   // power saving off, 100 minutes
    CHECK(or_.tries == 0 && or_.recals == 0 && or_.temp_reads <= 1);
    FakeRadio qr;
    RxdcEngine q;
    qr.eng = &q;
    uint32_t qt = 10000;
    settle(q, qr, qt);
    q.setRecal(false);   // the wiring switched off: the configured interval runs as usual
    qr.temp = 90.0f;
    CHECK(run(q, qr, qt, 4000) == 0 && qr.tries == 0 && !q.agcResetPaused());
    // Engagement ending clears a due recalibration; it does not fire after power saving comes back on stale data.
    FakeRadio pr;
    RxdcEngine p;
    pr.eng = &p;
    uint32_t pt = 10000;
    settle(p, pr, pt);
    pr.temp = 90.0f;
    pr.recal_ok = false;
    pt += 61000;
    pass(p, pr, pt);
    pt += 1000;
    p.setPowerSaving(false);
    for (int i = 0; i < 20; i++, pt += 1000) pass(p, pr, pt);
    const int tp = pr.tries;
    for (int i = 0; i < 20; i++, pt += 1000) pass(p, pr, pt);
    CHECK(pr.tries == tp && !p.agcResetPaused());
  }
  // A recalibration stops the cycle and calibrates again, as any AGC reset does.
  {
    FakeRadio ar;
    RxdcEngine a;
    ar.eng = &a;
    uint32_t at = 10000;
    settle(a, ar, at);
    ar.temp = 40.0f;
    at += 61000;
    int fresh_after = 0;
    for (int i = 0; i < 40; i++, at += 100) {
      const int16_t f = pass(a, ar, at);
      if (ar.recals == 1 && (f & RXDC_FRESH_FLOOR)) fresh_after++;
    }
    CHECK(ar.recals == 1 && fresh_after >= 1 && a.armed());   // calibrated afresh, then armed again
  }
  // A queued send: continuous receive while it waits, so listen-before-talk hears a neighbor start; re-armed once the queue empties, never calibrating.
  {
    FakeRadio sr;
    RxdcEngine s;
    sr.eng = &s;
    uint32_t st = 10000;
    settle(s, sr, st);
    // The queue fills while armed: one restart, no fresh floor, the start passes (wanted() false), the CPU released.
    s.setTxPending(true);
    CHECK(s.state() == RXDC_S_SENDING && s.engaged() && s.agcResetPaused());
    int16_t f = s.loop(sr, st);
    CHECK((f & RXDC_RESTART) && !(f & RXDC_FRESH_FLOOR) && s.busyHold());
    int arms = sr.arms;
    CHECK(s.start(sr, st + 1) == RXDC_PASS && !s.armed() && !s.busyHold() && sr.arms == arms);
    // Still queued: no further restart, receive starts stay continuous, and an overdue calibration waits.
    CHECK(s.loop(sr, st + 2) == 0 && s.start(sr, st + 3) == RXDC_PASS);
    CHECK(s.loop(sr, st + 2 * RXDC_CALIB_EVERY_MS) == 0 && s.state() == RXDC_S_SENDING);
    st += 2 * RXDC_CALIB_EVERY_MS;
    // The send goes out and empties the queue: no restart while on air; the receive start after it arms (wanted() true).
    s.stop(sr);
    sr.tx = true;
    s.setTxPending(false);
    CHECK(s.loop(sr, st + 1) == 0 && !s.busyHold() && s.state() == RXDC_S_ARMED);
    sr.tx = false;
    CHECK(s.start(sr, st + 2) == 0 && s.armed() && sr.arms == arms + 1);
    // The overdue minute calibration runs now; nothing calibrates because of the send itself.
    CHECK(s.loop(sr, st + 3) & RXDC_FRESH_FLOOR);
    s.start(sr, st + 4);
    s.floorDone(st + 5);
    pass(s, sr, st + 6);
    CHECK(s.armed() && s.loop(sr, st + 7) == 0);
    // A second relay queued and dropped without a send: one restart each way, and the second arms again.
    s.setTxPending(true);
    CHECK(s.loop(sr, st + 10) & RXDC_RESTART);
    CHECK(s.start(sr, st + 11) == RXDC_PASS && !s.armed());
    s.setTxPending(false);
    f = s.loop(sr, st + 20);
    CHECK((f & RXDC_RESTART) && !(f & RXDC_FRESH_FLOOR) && s.busyHold());
    CHECK(s.start(sr, st + 21) == 0 && s.armed() && !s.busyHold());
    CHECK(s.loop(sr, st + 22) == 0);
    // Queued while another send is on air (radio stopped): no restart, the start after it stays continuous.
    s.stop(sr);
    sr.tx = true;
    s.setTxPending(true);
    CHECK(s.loop(sr, st + 30) == 0);
    sr.tx = false;
    CHECK(s.start(sr, st + 31) == RXDC_PASS && !s.armed());
    // Power saving ends while queued: off, and back on with the queue empty it arms through the usual calibration.
    s.setPowerSaving(false);
    CHECK((s.loop(sr, st + 40) & RXDC_RESTART) && s.state() == RXDC_S_OFF && !s.agcResetPaused());
    s.setTxPending(false);
    s.start(sr, st + 41);
    CHECK(s.loop(sr, st + 42) == 0);
    s.setPowerSaving(true);
    CHECK(s.loop(sr, st + 50) & RXDC_RESTART);
    CHECK(s.start(sr, st + 51) == 0 && s.armed());
    CHECK(s.loop(sr, st + 52) & RXDC_FRESH_FLOOR);
  }
  // Power saving off: a queued send changes nothing.
  {
    FakeRadio nr;
    RxdcEngine n;
    n.setTxPending(true);
    CHECK(n.loop(nr, 1000) == 0 && n.state() == RXDC_S_OFF && n.start(nr, 1001) == RXDC_PASS);
    n.setTxPending(false);
    CHECK(n.loop(nr, 1002) == 0);
  }
  // The radio's own geometry: an LR11x0 owner's timing reaches arm(); the default is the SX1262's, unchanged.
  {
    struct LrRadio : FakeRadio {
      int geos = 0;
      uint8_t pre_seen = 0;
      uint32_t rx_seen = 0, sleep_seen = 0;
      int16_t arm(uint32_t rx_us, uint32_t sleep_us) override { rx_seen = rx_us; sleep_seen = sleep_us; return FakeRadio::arm(rx_us, sleep_us); }
      bool geometry(uint8_t preamble, RxdcGeometry* out) override { geos++; pre_seen = preamble; return rxdcGeometryLr11x0(sf(), bw(), preamble, transitionUs(), out); }
    };
    LrRadio lr;
    RxdcEngine le;
    le.setPowerSaving(true);
    le.loop(lr, 1000);
    CHECK(le.start(lr, 1001) == 0 && le.armed() && lr.geos == 1 && lr.pre_seen == 32);
    RxdcGeometry want;
    CHECK(rxdcGeometryLr11x0(7, 62.5f, 32, 6000, &want));
    CHECK(lr.rx_seen == want.rx_us && lr.sleep_seen == want.sleep_us);
    CHECK(le.geometry().lr_rx_ticks == want.lr_rx_ticks && le.geometry().lr_sleep_ticks == want.lr_sleep_ticks);
    // Asked once per settings change, not per arm; SF9 and up plan for a 16-symbol preamble.
    le.stop(lr);
    le.start(lr, 1002);
    CHECK(lr.geos == 1);
    lr.sf_ = 9;
    le.params(lr);
    le.start(lr, 1003);
    CHECK(lr.geos == 2 && lr.pre_seen == 16);
    // No LR11x0 pair (SF7 at 500 kHz is not offered here, so a refusing radio stands in): continuous receive, no geometry state.
    struct NoGeo : FakeRadio { bool geometry(uint8_t, RxdcGeometry*) override { return false; } };
    NoGeo ng;
    RxdcEngine ne;
    ne.setPowerSaving(true);
    ne.loop(ng, 1000);
    CHECK(ne.start(ng, 1001) == RXDC_PASS && !ne.armed() && ng.arms == 0 && ne.state() == RXDC_S_NO_GEOMETRY);
    // The default geometry is the SX1262's.
    FakeRadio dr;
    RxdcGeometry d, sx;
    for (uint8_t sf = 7; sf <= 12; sf++) {
      dr.sf_ = sf;
      const bool a = dr.geometry(sf <= 8 ? 32 : 16, &d), b = rxdcGeometry(sf, 62.5f, sf <= 8 ? 32 : 16, 6000, &sx);
      CHECK(a == b && (!a || (d.rx_us == sx.rx_us && d.sleep_us == sx.sleep_us && d.reload_ticks == sx.reload_ticks && d.lr_rx_ticks == 0)));
    }
  }
  DONE();
}
