#include <helpers/CoreIntegration.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int arduino_irq_off;
bool arduino_irq_masked;
unsigned long fake_millis;
static uint8_t state = MOD_RXS_RX;
static bool arriving, dio1, started;
static int arriving_reads, dio1_reads;

uint8_t modRadioRxState() { return state; }
void    modRadioRxToIdle() { state &= MOD_RXS_INT_READY; }
void    modRadioRxStart() { started = true; state = MOD_RXS_RX; }
bool    modRadioRxArriving() { arriving_reads++; return arriving; }
void    modRadioRxMarkReady() { state |= MOD_RXS_INT_READY; }
bool    modRadioRawPacketWaiting() { dio1_reads++; return dio1; }
static bool gate_on;
static uint16_t irq_flags;
static int irq_reads;
static bool rxdc_armed;
static int rxdc_stops;
int16_t modRxMode(ModRxEvent event, PhysicalLayer*) {
  if (event == MOD_RX_ARMED) return rxdc_armed ? 1 : 0;
  if (event == MOD_RX_STOP) { rxdc_stops++; rxdc_armed = false; return 0; }
  return event == MOD_RX_DONE_GATE && gate_on ? 1 : 0;
}
uint16_t modRadioRawIrqFlags() { irq_reads++; return irq_flags; }
static int resets, guard_applies, guard_applies_masked;
bool coreAgcGuardApply() { guard_applies++; if (arduino_irq_masked) guard_applies_masked++; return false; }   // core's guard: SPI, so never inside the critical section
static bool wrapper_refuses;
void    modRadioResetAgc() { if (wrapper_refuses) return; resets++; modRadioToIdle(); }   // the wrapper's resetAGC: its guard, then the reset

static void reset() { state = MOD_RXS_RX; arriving = dio1 = started = wrapper_refuses = gate_on = false; irq_flags = 0; arriving_reads = dio1_reads = resets = irq_reads = 0; }
static unsigned long health(const char* key) {
  char reply[160] = {};
  CHECK(coreRestartCli((char*)"get radio.health", reply));
  CHECK(strncmp(reply, "> missed=", 9) == 0);
  const char* at = strstr(reply, key);
  CHECK(at != nullptr);
  return at ? strtoul(at + strlen(key), nullptr, 10) : 0;
}
static unsigned long rxto() { return health(" rxto="); }
enum { IRQ_RX_DONE = 0x0002, IRQ_HEADER_ERR = 0x0020, IRQ_CRC_ERR = 0x0040, IRQ_TIMEOUT = 0x0200 };
static unsigned long recals() { return health(" recal="); }
static unsigned long missed() { return health("> missed="); }

int main() {
  CHECK(missed() == 0);

  // Listening and clear: restarts, one critical section.
  CHECK(coreRadioRestartRx(false) && started && arduino_irq_off == 1 && !arduino_irq_masked);

  // A packet flagged in the wrapper: refused, nothing changed, and no radio read at all.
  reset(); state = MOD_RXS_RX | MOD_RXS_INT_READY;
  CHECK(!coreRadioRestartRx(false) && !started && state == (MOD_RXS_RX | MOD_RXS_INT_READY) && arriving_reads == 0 && dio1_reads == 0);
  // A packet arriving: refused, nothing changed.
  reset(); arriving = true;
  CHECK(!coreRadioRestartRx(false) && !started && state == MOD_RXS_RX);

  // A missed edge: DIO1 high in RX sets the flag once and refuses, never asks the chip; once read, the retry applies.
  reset(); dio1 = true;
  CHECK(!coreRadioRestartRx(false) && !started && state == (MOD_RXS_RX | MOD_RXS_INT_READY) && arriving_reads == 0 && missed() == 1);
  for (int i = 0; i < 3; i++) { CHECK(!coreRadioRestartRx(false)); modRadioRestartPoll(false); }
  CHECK(missed() == 1 && state == (MOD_RXS_RX | MOD_RXS_INT_READY));   // idempotent: the flag is not claimed again
  state = MOD_RXS_RX; dio1 = false;
  CHECK(coreRadioRestartRx(false) && started);

  // A transmit or idle receiver with DIO1 high (TX done, stale latch): no read of the chip, nothing marked.
  reset(); state = MOD_RXS_TX_WAIT; dio1 = true;
  CHECK(!coreRadioRestartRx(false) && !started && state == MOD_RXS_TX_WAIT && arriving_reads == 0 && dio1_reads == 0);
  reset(); state = MOD_RXS_IDLE; dio1 = true;
  CHECK(coreRadioRestartRx(false) && !started && state == MOD_RXS_IDLE && arriving_reads == 0 && missed() == 1);

  // A refused loop request is retried on later passes until applied, and only then dropped.
  reset(); state = MOD_RXS_RX | MOD_RXS_INT_READY;
  modRadioRestartPoll(true);
  CHECK(!started);
  modRadioRestartPoll(false);
  CHECK(!started);
  state = MOD_RXS_RX;
  modRadioRestartPoll(false);
  CHECK(started);
  started = false;
  modRadioRestartPoll(false);
  CHECK(!started);

  // A refused try without retry leaves nothing queued.
  reset(); state = MOD_RXS_RX | MOD_RXS_INT_READY;
  CHECK(!coreRadioRestartRx(false));
  state = MOD_RXS_RX;
  modRadioRestartPoll(false);
  CHECK(!started);

  // resetAGC's idle keeps a flag the interrupt just set.
  state = MOD_RXS_RX | MOD_RXS_INT_READY;
  modRadioToIdle();
  CHECK(state == MOD_RXS_INT_READY);
  state = MOD_RXS_RX;
  modRadioToIdle();
  CHECK(state == MOD_RXS_IDLE);
  // Every reset re-applies the selected AGC guard (the reset slept the chip), outside the critical section.
  CHECK(guard_applies == 2 && guard_applies_masked == 0);

  // The pre-filter flags a latched packet on the very first pass, with no restart pending, no time window and no chip read.
  const unsigned long before = missed();
  reset(); dio1 = true; modRadioRestartPoll(false);
  CHECK(state == (MOD_RXS_RX | MOD_RXS_INT_READY) && !started && arriving_reads == 0 && missed() == before + 1);
  // It stands aside for a transmit, an idle receiver and a flag already set; DIO1 is not even read unless the state is exactly RX.
  const uint8_t others[] = {MOD_RXS_TX_WAIT, MOD_RXS_IDLE, MOD_RXS_RX | MOD_RXS_INT_READY, MOD_RXS_INT_READY, MOD_RXS_TX_WAIT | MOD_RXS_INT_READY};
  for (uint8_t s : others) {
    reset(); state = s; dio1 = true;
    for (int i = 0; i < 20; i++) modRadioRestartPoll(false);
    CHECK(state == s && dio1_reads == 0 && arriving_reads == 0 && !started);
  }
  // A clear DIO1 leaves everything alone, pass after pass.
  reset();
  for (int i = 0; i < 100; i++) modRadioRestartPoll(false);
  CHECK(state == MOD_RXS_RX && !started && arriving_reads == 0 && missed() == before + 1);

  // Busy predicate: an unread packet is the flag, or listening with DIO1 high; nothing else.
  const uint8_t states[] = {MOD_RXS_IDLE, MOD_RXS_RX, MOD_RXS_TX_WAIT, MOD_RXS_INT_READY, MOD_RXS_RX | MOD_RXS_INT_READY, MOD_RXS_TX_WAIT | MOD_RXS_INT_READY};
  for (uint8_t s : states) {
    for (int d = 0; d < 2; d++) {
      reset(); state = s; dio1 = d;
      const bool expect = (s & MOD_RXS_INT_READY) || (s == MOD_RXS_RX && d);
      CHECK(modRadioRxBusy() == expect);
      CHECK(arriving_reads == 0 && state == s);   // never touches the chip, never changes state
      if (s & MOD_RXS_INT_READY) CHECK(dio1_reads == 0);   // already flagged: no further read
      if (s != MOD_RXS_RX) CHECK(dio1_reads == 0);
    }
  }
  CHECK(missed() == before + 1);   // asking never counts

  // A recalibration needs a receiver exactly listening and idle: a packet unread, arriving or latched on DIO1, a transmit and an idle receiver all refuse it.
  CHECK(recals() == 0);
  reset();
  CHECK(coreRadioRecalRx() && resets == 1 && state == MOD_RXS_IDLE && recals() == 1);
  reset(); state = MOD_RXS_RX | MOD_RXS_INT_READY;
  CHECK(!coreRadioRecalRx() && resets == 0 && state == (MOD_RXS_RX | MOD_RXS_INT_READY) && arriving_reads == 0 && dio1_reads == 0);
  reset(); arriving = true;
  CHECK(!coreRadioRecalRx() && resets == 0 && state == MOD_RXS_RX);
  reset(); dio1 = true;
  CHECK(!coreRadioRecalRx() && resets == 0 && state == MOD_RXS_RX);   // the edge was missed: still an unread packet
  const uint8_t not_listening[] = {MOD_RXS_IDLE, MOD_RXS_TX_WAIT, MOD_RXS_INT_READY, MOD_RXS_TX_WAIT | MOD_RXS_INT_READY};
  for (uint8_t st : not_listening) {
    reset(); state = st;
    CHECK(!coreRadioRecalRx() && resets == 0 && state == st && arriving_reads == 0);   // no radio read unless exactly listening
  }
  // The wrapper's own guard can still refuse as the reset begins: not counted, receiver untouched.
  reset(); wrapper_refuses = true;
  CHECK(!coreRadioRecalRx() && resets == 0 && state == MOD_RXS_RX && recals() == 1);
  // Refusals never count; the next clear one does.
  reset();
  CHECK(coreRadioRecalRx() && recals() == 2);

  // The read gate: only a wake with RX done has a packet; a timeout or header error is counted and read as nothing.
  CHECK(rxto() == 0);
  reset(); irq_flags = IRQ_TIMEOUT;
  CHECK(modRadioRxDone() && irq_reads == 1 && rxto() == 0);   // no owner for the gate: one read for the error split, nothing counted
  reset(); gate_on = true; irq_flags = IRQ_RX_DONE;
  CHECK(modRadioRxDone() && irq_reads == 1 && rxto() == 0);
  reset(); gate_on = true; irq_flags = IRQ_RX_DONE | IRQ_CRC_ERR;
  CHECK(modRadioRxDone() && rxto() == 0);   // CRC error always comes with RX done: the read reports it as damaged
  const uint16_t no_packet[] = {IRQ_TIMEOUT, IRQ_HEADER_ERR, IRQ_TIMEOUT | IRQ_HEADER_ERR, IRQ_CRC_ERR, 0};
  unsigned long counted = 0;
  for (uint16_t f : no_packet) {
    reset(); gate_on = true; irq_flags = f;
    CHECK(!modRadioRxDone());
    CHECK(rxto() == ++counted);
  }
  // A missed edge that turns out to be a timeout is not a recovered packet; one with RX done is.
  const unsigned long m0 = missed();
  reset(); gate_on = true; dio1 = true; irq_flags = IRQ_TIMEOUT;
  modRadioRestartPoll(false);
  CHECK(missed() == m0 + 1 && (state & MOD_RXS_INT_READY));
  CHECK(!modRadioRxDone() && missed() == m0 && rxto() == counted + 1);
  reset(); gate_on = true; dio1 = true; irq_flags = IRQ_RX_DONE;
  modRadioRestartPoll(false);
  CHECK(modRadioRxDone() && missed() == m0 + 1 && rxto() == counted + 1);
  // The interrupt's own flag is no recovery: a timeout it flagged leaves the missed count alone.
  reset(); gate_on = true; state = MOD_RXS_RX | MOD_RXS_INT_READY; irq_flags = IRQ_TIMEOUT;
  CHECK(!modRadioRxDone() && missed() == m0 + 1 && rxto() == counted + 2);
  // A claim whose flag was dropped before any read does not leak into the next packet's count.
  reset(); gate_on = true; dio1 = true; irq_flags = IRQ_TIMEOUT;
  modRadioRestartPoll(false);
  CHECK(missed() == m0 + 2);
  state = MOD_RXS_RX; dio1 = false;   // a forced send dropped the flag
  modRadioRestartPoll(false);
  state = MOD_RXS_RX | MOD_RXS_INT_READY;
  CHECK(!modRadioRxDone() && missed() == m0 + 2);

  // The receive-error split: the wake's flags, read before readData, name the cause; only crc and nocrc count in recv_errors.
  struct ErrCase { int err; uint16_t irq; const char* key; bool counts; };
  const ErrCase err_cases[] = {
    {MOD_ERR_CRC_MISMATCH, IRQ_RX_DONE | IRQ_CRC_ERR, " crc=", true},                       // payload CRC failed
    {MOD_ERR_CRC_MISMATCH, IRQ_RX_DONE | 0x0010 | IRQ_CRC_ERR, " crc=", true},              // header valid, payload CRC failed
    {MOD_ERR_CRC_MISMATCH, IRQ_CRC_ERR | IRQ_HEADER_ERR, " crc=", true},                    // CRC error wins over a header error
    {MOD_ERR_CRC_MISMATCH, IRQ_HEADER_ERR, " hdr=", false},                                 // header error, no valid header: noise
    {MOD_ERR_CRC_MISMATCH, IRQ_RX_DONE | IRQ_HEADER_ERR, " hdr=", false},
    {MOD_ERR_CRC_MISMATCH, 0, " crc=", true},                                               // no flags read (other radios): conservative
    {MOD_ERR_CRC_MISMATCH, IRQ_RX_DONE, " crc=", true},                                     // flags lack both bits: conservative
    {MOD_ERR_HEADER_DAMAGED, IRQ_RX_DONE, " nocrc=", true},                                 // header says no payload CRC
    {MOD_ERR_HEADER_DAMAGED, IRQ_HEADER_ERR, " nocrc=", true},
    {-705, IRQ_RX_DONE, " spi=", false},                                                    // SPI command timeout
    {-6, IRQ_RX_DONE | IRQ_CRC_ERR, " spi=", false},                                        // RX timeout, whatever the flags
    {-1, 0, " spi=", false},
  };
  const char* const err_keys[] = {" crc=", " hdr=", " nocrc=", " spi="};
  unsigned long recv_errors = 0;
  for (const ErrCase& c : err_cases) {
    unsigned long before[4];
    for (int k = 0; k < 4; k++) before[k] = health(err_keys[k]);
    reset(); gate_on = (c.irq & IRQ_RX_DONE) != 0; irq_flags = c.irq;
    modRadioRxDone();
    irq_flags = 0;   // readData clears the flags: the split must use the snapshot
    const bool counts = modRecvErrorCounts(c.err);
    if (counts) recv_errors++;
    CHECK(counts == c.counts);
    for (int k = 0; k < 4; k++) CHECK(health(err_keys[k]) == before[k] + (strcmp(err_keys[k], c.key) == 0 ? 1 : 0));
  }
  CHECK(recv_errors == 7 && health(" crc=") == 5 && health(" hdr=") == 2 && health(" nocrc=") == 2 && health(" spi=") == 3);
  CoreRecvErrors got;
  coreRecvErrorsGet(&got);   // diag reads the same counts
  CHECK(got.crc == 5 && got.hdr == 2 && got.nocrc == 2 && got.spi == 3);
  // The snapshot is used once: a second failure with no new wake has no flags, so it falls back to crc.
  reset(); irq_flags = IRQ_HEADER_ERR;
  modRadioRxDone();
  CHECK(!modRecvErrorCounts(MOD_ERR_CRC_MISMATCH) && modRecvErrorCounts(MOD_ERR_CRC_MISMATCH) && health(" hdr=") == 3 && health(" crc=") == 6);
  // The longest reply fits the 160-byte CLI reply with room to spare, every field in order.
  {
    reset(); irq_flags = IRQ_CRC_ERR;
    modRadioRxDone();
    modRecvErrorCounts(MOD_ERR_CRC_MISMATCH);
    char big[200];
    memset(big, 'x', sizeof(big));
    CHECK(coreRestartCli((char*)"get radio.health", big));
    CHECK(strlen(big) < 160 && big[159] == 'x');   // the write stops at the terminator, never past 160
    const char* order[] = {"> missed=", " recal=", " rxto=", " crc=", " hdr=", " nocrc=", " spi="};
    const char* at = big;
    for (const char* key : order) { const char* f = strstr(at, key); CHECK(f != nullptr); if (f) at = f; }
    CHECK(strlen("> missed=4294967295 recal=4294967295 rxto=4294967295 crc=4294967295 hdr=4294967295 nocrc=4294967295 spi=4294967295") < 160);
  }

  // A send is on air in TX_WAIT, with or without its done flag; nothing else counts.
  for (uint8_t s : states) {
    reset(); state = s;
    CHECK(modRadioTransmitting() == ((s & ~MOD_RXS_INT_READY) == MOD_RXS_TX_WAIT));
  }

  // The critical section nests: the inner exit leaves the outer one held.
  reset(); arduino_irq_masked = false;
  {
    CoreIrqLock outer;
    CHECK(arduino_irq_masked);
    {
      CoreIrqLock inner;
      CHECK(arduino_irq_masked);
    }
    CHECK(arduino_irq_masked);
    modRadioToIdle();   // uses it too
    CHECK(arduino_irq_masked);
  }
  CHECK(!arduino_irq_masked);

  // The counters' CLI: one labeled key, no setting words, and no other command.
  char reply[64] = {};
  CHECK(!coreRestartCli((char*)"get radio.rxdc", reply) && !coreRestartCli((char*)"get radio2.ulp", reply) && !coreRestartCli((char*)"stats-radio", reply));
  CHECK(!coreRestartCli((char*)"get radio.missed", reply) && !coreRestartCli((char*)"get radio.recal", reply) && !coreRestartCli((char*)"get radio.rxto", reply));
  CHECK(coreRestartCli((char*)"get radio.health", reply) && strstr(reply, " recal=") && strstr(reply, " rxto="));
  CHECK(!strstr(reply, "on") && !strstr(reply, "off") && !strstr(reply, "auto") && !strstr(reply, "enabled") && !strstr(reply, "disabled"));
  CHECK(missed() + recals() + rxto() > 0);   // earlier cases counted something, so the clear below is seen
  CHECK(!coreRestartCli((char*)"clear stats", reply));   // falls through so upstream clears its own
  CHECK(missed() == 0 && recals() == 0 && rxto() == 0);
  CHECK(health(" crc=") == 0 && health(" hdr=") == 0 && health(" nocrc=") == 0 && health(" spi=") == 0);
  coreRecvErrorsGet(&got);
  CHECK(got.crc == 0 && got.hdr == 0 && got.nocrc == 0 && got.spi == 0);

  // Quiesce: an armed cycle is stopped once and reported; with none armed nothing is sent.
  rxdc_armed = false; rxdc_stops = 0;
  CHECK(!modRxQuiesce(nullptr));
  CHECK(rxdc_stops == 0);
  rxdc_armed = true;
  CHECK(modRxQuiesce(nullptr));
  CHECK(rxdc_stops == 1 && !rxdc_armed);
  CHECK(!modRxQuiesce(nullptr));
  CHECK(rxdc_stops == 1);

  if (failures) { printf("%d failed\n", failures); return 1; }
  printf("ok\n");
  return 0;
}
