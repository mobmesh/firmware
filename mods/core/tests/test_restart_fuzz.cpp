// Randomized model of the radio wrapper around the guarded restart and the TX busy check; fixed seeds, each failure prints its seed and step.
#ifndef CORE_RESTART_SRC
#define CORE_RESTART_SRC "../files/src/helpers/CoreRadioRestart.cpp"
#endif
#include CORE_RESTART_SRC

#include <stdio.h>
#include <stdlib.h>
#include <random>

int arduino_irq_off;
bool arduino_irq_masked;
unsigned long fake_millis;
static bool masked, deferred_isr;
static uint8_t wstate;
static bool no_inject, chip, stray, busy, arriving, tx_active, started, injected, cad_on, forcing;
static int ttl, steps_now;
static uint32_t seed_now;
static std::mt19937 rng;
static uint32_t rnd(uint32_t n) { return rng() % n; }
static long long applied_total, refused_total, inj_missed, marks, tx_started, tx_deferred, tx_forced, cad_scans;
static long long tx_busy_since = -1;
static long long reset_runs, recal_ok, recal_no, sched_ok, sched_no;
static bool timeout_wake;   // the chip woke the host on a receive timeout or header error: DIO1 high, no RX done, nothing to read
static long long to_events, to_discarded, to_reclassified, pkt_reads, marks_timeout;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL seed=%u step=%d %s:%d %s\n", seed_now, steps_now, __FILE__, __LINE__, #cond); exit(1); } } while (0)

void fuzz_irq_changed() {
  masked = arduino_irq_masked;
  if (!masked && deferred_isr) { wstate |= MOD_RXS_INT_READY; deferred_isr = false; }
}

static void complete_packet(bool delivered, bool timeout = false) {   // the chip latches RX_DONE (or a timeout) and DIO1 goes high; the edge reaches the wrapper only if delivered
  chip = true; arriving = false; ttl = 0; timeout_wake = timeout; if (timeout) to_events++;
  if (delivered) wstate |= MOD_RXS_INT_READY;
  else inj_missed++;
}
static bool can_complete() { return !chip && !busy && !tx_active && wstate == MOD_RXS_RX; }
static bool unread() { return (wstate & MOD_RXS_INT_READY) || (wstate == MOD_RXS_RX && chip); }
static void to_rx() { wstate = MOD_RXS_RX; chip = stray = timeout_wake = false; }   // startReceive clears the chip's latch and DIO1

uint8_t modRadioRxState() { return wstate; }
int16_t modRxMode(ModRxEvent event, PhysicalLayer*) { return event == MOD_RX_DONE_GATE ? 1 : 0; }
uint16_t modRadioRawIrqFlags() { return timeout_wake ? 0x0200 : 0x0002; }   // timeout, or RX done
void    modRadioRxToIdle() { CHECK(masked); wstate &= MOD_RXS_INT_READY; }
void    modRadioRxMarkReady() {
  CHECK(masked);
  CHECK(wstate == MOD_RXS_RX && chip);   // only a latched packet, only while exactly listening
  wstate |= MOD_RXS_INT_READY; marks++;
  if (timeout_wake) marks_timeout++;
}
bool    modRadioRawPacketWaiting() { return chip || stray; }   // DIO1: RX done latched, or a stale level from a finished transmit or scan
bool    modRadioRxArriving() {
  const bool now = arriving;
  if (!no_inject && !masked && rnd(6) == 0 && can_complete()) { complete_packet(rnd(2), rnd(4) == 0); injected = true; }   // a packet finishes right after the check
  return now;
}
bool coreAgcGuardApply() { return false; }   // core's guard, applied after each reset
// The wrapper's resetAGC as the recalibration reaches it: upstream's guard only, the packet-finishing window closed, so core's own check carries the rest.
void    modRadioResetAgc() {
  if ((wstate & MOD_RXS_INT_READY) || arriving) return;
  reset_runs++;
  CHECK(!unread() && !arriving && !tx_active && wstate == MOD_RXS_RX && !chip && !stray);   // no reset over an unread, arriving or transmitting packet
  modRadioToIdle();
}
void    modRadioRxStart() {
  CHECK(!(wstate & MOD_RXS_INT_READY));   // (a) never over a pending flag
  CHECK(!chip && !arriving && !tx_active && wstate == MOD_RXS_IDLE);
  started = true; to_rx();
}

static const unsigned long PASS_MS = 50;
static int pending_flag;   // MOD_RX_RESTART set for the next loop pass

// recvRaw: the read is gated on the chip saying RX done; either way the flag and the chip latch end, and the receiver restarts.
static void read_packet() {
  if (wstate & MOD_RXS_INT_READY) {
    const bool had_timeout = timeout_wake, claimed = claimed_flag;
    const uint32_t before = missed_edges;
    const bool ok = modRadioRxDone();
    if (had_timeout) {   // a timeout or header-error wake never yields a packet, and never counts as a recovered one
      CHECK(!ok);
      CHECK(missed_edges == before - ((claimed && before) ? 1 : 0));
      to_discarded++;
      if (claimed) to_reclassified++;
    } else {
      CHECK(ok && missed_edges == before);
      pkt_reads++;
    }
  }
  to_rx();
}

// The dispatcher's checkSend: isReceiving() (busy predicate, header check, hardware CAD) retried every 200 ms, forced after 4 s.
static void try_tx() {
  if (tx_active) return;
  bool is_busy = modRadioRxBusy();
  if (!is_busy) is_busy = arriving;
  if (!is_busy && cad_on) {   // upstream's scan restarts receive, which drops an unread packet
    CHECK(!unread());
    cad_scans++;
    to_rx();
    if (rnd(4) == 0) is_busy = true;
  }
  if (is_busy) {
    if (tx_busy_since < 0) tx_busy_since = (long long)fake_millis;
    if ((long long)fake_millis - tx_busy_since <= 4000) { tx_deferred++; return; }
    tx_forced++;
    CHECK(forcing || arriving || (wstate & MOD_RXS_INT_READY) || (wstate == MOD_RXS_RX && chip) || cad_on);   // a forced send only after a real 4 s of busy
  } else {
    CHECK(!unread() && !arriving);   // a send never starts over an unread packet or one arriving
  }
  tx_busy_since = -1;
  tx_started++;
  tx_active = true; wstate = MOD_RXS_TX_WAIT; chip = arriving = timeout_wake = false; ttl = 0;   // startSendRaw: a forced send over a packet drops it
}

// The scheduled reset as the shim guards it: flag, header in progress, then an unread packet; the header read can let a packet finish, so the last check follows it.
static void scheduled_reset() {
  if (tx_active) return;
  if ((wstate & MOD_RXS_INT_READY) || modRadioRxArriving() || modRadioRxBusy()) { sched_no++; return; }
  CHECK(!unread() && !arriving && !tx_active);
  sched_ok++; reset_runs++;
  const bool had = wstate & MOD_RXS_INT_READY;
  modRadioToIdle();
  CHECK(((wstate & MOD_RXS_INT_READY) != 0) == had);
  if (wstate == MOD_RXS_IDLE) to_rx();
}

// One wrapper loop pass: expire stale headers, guarded restart poll, start receive if idle, dispatcher read.
static bool pass() {
  fake_millis += PASS_MS;
  if (ttl > 0 && --ttl == 0 && !forcing) arriving = false;
  const bool req = pending_flag;
  pending_flag = 0;
  const bool prev_pending = restart_pending || req;
  const bool eligible = wstate == MOD_RXS_IDLE || (wstate == MOD_RXS_RX && !arriving && !chip);   // idle: the wrapper starts receive itself, no radio read
  const bool missed = chip && wstate == MOD_RXS_RX;
  injected = false; started = false;
  modRadioRestartPoll(req);
  if (missed) CHECK(wstate & MOD_RXS_INT_READY);   // (c) a latched packet is flagged within the same pass, restart request or not
  if (prev_pending) {
    if (!injected && eligible) CHECK(!restart_pending);   // (d) applied exactly when eligible
    if (!eligible) CHECK(restart_pending);
  } else CHECK(!restart_pending);
  if (prev_pending && !restart_pending && !injected) applied_total++; else if (prev_pending) refused_total++;
  if (wstate == MOD_RXS_IDLE) to_rx();
  if (wstate & MOD_RXS_INT_READY) read_packet();
  if (!injected) CHECK(!timeout_wake || tx_active);   // a timeout wake never leaves the radio deaf past the next pass
  return started;
}

static void step(bool quiet) {
  const uint8_t before = wstate;
  const long long forced_before = tx_forced;
  bool read = false;
  const uint32_t e = rnd(quiet ? 7 : 15);
  switch (e) {
  case 0: if (!quiet && can_complete()) complete_packet(rnd(3) != 0); break;
  case 1: if (!quiet) { arriving = rnd(2); ttl = arriving ? 1 + rnd(5) : 0; } break;
  case 2: if (!quiet) try_tx(); break;
  case 3: if (tx_active) { tx_active = false; wstate = MOD_RXS_IDLE; stray = rnd(2); } break;   // a finished transmit can leave DIO1 high
  case 4: pass(); read = true; break;   // the pass includes the dispatcher read
  case 5: pending_flag = 1; break;
  case 6: {   // a direct try-settings style restart
    const bool retry = rnd(2);
    const bool was = restart_pending;
    const bool eligible = wstate == MOD_RXS_IDLE || (wstate == MOD_RXS_RX && !arriving && !chip);   // idle: the wrapper starts receive itself, no radio read
    injected = false;
    const bool ok = coreRadioRestartRx(retry);
    if (ok) { CHECK(!restart_pending); CHECK(eligible); }
    else { CHECK(restart_pending == (retry ? true : was)); if (eligible) CHECK(injected); }
    break;
  }
  case 7: if (!quiet) scheduled_reset(); break;   // the AGC interval's reset
  case 8: if (!busy) { if (!chip && !tx_active && !(wstate & MOD_RXS_INT_READY)) busy = true; } else busy = false; break;
  case 9: if (!quiet && !tx_active && (wstate & MOD_RXS_INT_READY)) { read_packet(); read = true; } break;
  case 10: if (!quiet && chip && !(wstate & MOD_RXS_INT_READY) && rnd(4) == 0) { /* the late edge arrives */ wstate |= MOD_RXS_INT_READY; } break;
  case 11: cad_on = rnd(2); break;
  case 13: if (!quiet && can_complete()) { complete_packet(rnd(3) != 0, true); } break;   // a timeout or header error wakes the host
  case 12: if (!quiet) {   // a recalibration attempt
    const bool eligible = wstate == MOD_RXS_RX && !arriving && !chip;
    const long long runs = reset_runs;
    injected = false;
    const bool ok = coreRadioRecalRx();
    if (ok) { CHECK(eligible && reset_runs == runs + 1); recal_ok++; }
    else { CHECK(reset_runs == runs); recal_no++; if (eligible) CHECK(injected); }
    break;
  }
  default: break;
  }
  if (!read && tx_forced == forced_before && (before & MOD_RXS_INT_READY)) CHECK(wstate & MOD_RXS_INT_READY);   // (b) only a read or a forced send clears it
  if (tx_active) CHECK(wstate == MOD_RXS_TX_WAIT);
}

static void drain_and_check() {   // traffic stops: a pending restart must apply within a bounded number of passes
  if (tx_active) { tx_active = false; wstate = MOD_RXS_IDLE; }
  busy = false; stray = false;
  ttl = 0; arriving = false; tx_busy_since = -1;
  no_inject = true;
  pending_flag = 1;   // a request after traffic stops must heal any latched missed edge
  for (int i = 0; i < 4; i++) pass();
  CHECK(!restart_pending);
  CHECK(!chip && !(wstate & MOD_RXS_INT_READY) && (wstate == MOD_RXS_RX));
  no_inject = false;
}

static void missed_phase() {   // a packet whose edge was missed, no restart anywhere: only the poll's own GPIO check can recover it
  if (tx_active) { tx_active = false; wstate = MOD_RXS_IDLE; }
  busy = false; arriving = false; ttl = 0; no_inject = true; tx_busy_since = -1;
  for (int i = 0; i < 4; i++) pass();
  if (!can_complete()) { no_inject = false; return; }
  complete_packet(false);
  pass();   // one pass of simulated time is enough
  CHECK(!chip && !restart_pending);
  no_inject = false;
}

static void forced_phase() {   // a header flag that never clears keeps the channel busy: the send waits 4 s, then goes
  if (tx_active) { tx_active = false; wstate = MOD_RXS_IDLE; }
  busy = false; no_inject = true; cad_on = false; stray = false; tx_busy_since = -1;
  for (int i = 0; i < 4; i++) pass();
  forcing = true; arriving = true; ttl = 100000;
  const long long forced_before = tx_forced, deferred_before = tx_deferred;
  long long first = -1;
  for (int i = 0; i < 100 && !tx_active; i++) {
    pass();
    if (i % 4 == 0) {
      const long long t0 = tx_busy_since;
      try_tx();
      if (tx_active && first < 0) { first = (long long)fake_millis - t0; }
    }
  }
  CHECK(tx_active && tx_forced == forced_before + 1 && tx_deferred > deferred_before);
  CHECK(first > 4000 && first <= 4300);   // forced only after the 4 s, within one retry of it
  forcing = false; arriving = false; ttl = 0; tx_active = false; wstate = MOD_RXS_IDLE; tx_busy_since = -1;
  no_inject = false;
}

static void run(uint32_t seed, int steps) {
  seed_now = seed; rng.seed(seed); steps_now = 0; fake_millis = 0;
  wstate = MOD_RXS_RX; chip = stray = busy = arriving = tx_active = cad_on = forcing = false; ttl = 0; restart_pending = false; pending_flag = 0;
  arduino_irq_masked = false; masked = deferred_isr = false; tx_busy_since = -1;
  for (int i = 0; i < steps; i++) {
    steps_now = i;
    step(false);
    if (rnd(400) == 0) missed_phase();
    if (rnd(500) == 0) { for (int q = 0; q < 6; q++) step(true); drain_and_check(); }
    if (rnd(4000) == 0) forced_phase();
    CHECK(!arduino_irq_masked);
  }
  steps_now = steps; drain_and_check();
}

static void edge_cases() {
  seed_now = 0; steps_now = -1;
  auto fresh = [] { to_rx(); busy = arriving = tx_active = false; ttl = 0; restart_pending = false; pending_flag = 0; started = false; injected = false; no_inject = true; };
  // a latched packet with the chip asleep or not: DIO1 shows it, so it is flagged and the restart refused
  fresh(); chip = true; busy = true;
  CHECK(!coreRadioRestartRx(true) && (wstate & MOD_RXS_INT_READY) && restart_pending);
  read_packet(); CHECK(coreRadioRestartRx(true) == true && !restart_pending);
  // a latched packet during a transmit: refused, flag untouched, nothing marked
  fresh(); wstate = MOD_RXS_TX_WAIT; tx_active = true; chip = true;
  started = false; CHECK(!coreRadioRestartRx(true) && !started && wstate == MOD_RXS_TX_WAIT && restart_pending);
  // flag already set while the chip is latched: refused, no change, repeated calls stay stable
  fresh(); chip = true; wstate = MOD_RXS_RX | MOD_RXS_INT_READY;
  for (int i = 0; i < 3; i++) CHECK(!coreRadioRestartRx(false) && wstate == (MOD_RXS_RX | MOD_RXS_INT_READY));
  // a retry request waiting on a packet survives a transmit starting after the read
  fresh(); chip = true; wstate = MOD_RXS_RX | MOD_RXS_INT_READY; started = false;
  modRadioRestartPoll(true); CHECK(restart_pending && !started);
  read_packet(); tx_active = true; wstate = MOD_RXS_TX_WAIT;
  modRadioRestartPoll(false); CHECK(restart_pending && !started && wstate == MOD_RXS_TX_WAIT);
  tx_active = false; wstate = MOD_RXS_IDLE;
  modRadioRestartPoll(false); CHECK(!restart_pending);
  // an AGC reset keeps the flag the interrupt set
  fresh(); wstate = MOD_RXS_RX | MOD_RXS_INT_READY; modRadioToIdle();
  CHECK(wstate == MOD_RXS_INT_READY);
  // the busy predicate and a send: unread packet defers, a clear receiver sends
  fresh(); chip = true; tx_busy_since = -1; try_tx(); CHECK(!tx_active && tx_busy_since >= 0);
  fresh(); wstate = MOD_RXS_RX | MOD_RXS_INT_READY; tx_busy_since = -1; try_tx(); CHECK(!tx_active);
  fresh(); tx_busy_since = -1; try_tx(); CHECK(tx_active); tx_active = false; wstate = MOD_RXS_IDLE;
  no_inject = false; tx_busy_since = -1; arduino_irq_masked = false;
}

int main() {
  edge_cases();
  const uint32_t seeds[] = {1, 2, 3, 7, 42, 1234, 99991, 20261220};
  int total = 0;
  for (uint32_t s : seeds) { run(s, 40000); total += 40000; }
  CHECK(missed_edges == (uint32_t)(marks - to_reclassified));   // the core counter counts the flags it set, less those that were timeouts
  CHECK(to_events > 100 && to_discarded > 50 && pkt_reads > 100 && marks_timeout > 0);
  char health[64];
  CHECK(coreRestartCli((char*)"get radio.health", health) && strstr(health, " rxto=") && strtoull(strstr(health, " rxto=") + 6, nullptr, 10) == (unsigned long long)to_discarded);
  CHECK(marks > 0 && (long long)marks <= inj_missed + 64);
  CHECK(tx_forced >= 8 && tx_deferred > 0 && cad_scans > 0);
  CHECK(recal_ok > 100 && recal_no > 100 && sched_ok > 100 && sched_no > 100);   // both reset paths both ran and refused
  char reply[64];
  CHECK(coreRestartCli((char*)"get radio.health", reply) && strstr(reply, " recal=") && strtoull(strstr(reply, " recal=") + 7, nullptr, 10) == (unsigned long long)recal_ok);
  printf("ok seeds=%zu steps=%d applied=%lld refused=%lld missed_edges=%lld marks=%lld tx=%lld deferred=%lld forced=%lld cad=%lld recal=%lld/%lld sched=%lld/%lld timeouts=%lld discarded=%lld\n",
         sizeof(seeds) / sizeof(*seeds), total, applied_total, refused_total, inj_missed, marks, tx_started, tx_deferred, tx_forced, cad_scans,
         recal_ok, recal_no, sched_ok, sched_no, to_events, to_discarded);
  return 0;
}
