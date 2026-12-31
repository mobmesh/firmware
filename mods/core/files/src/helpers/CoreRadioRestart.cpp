#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include <helpers/CoreIntegration.h>
#if __has_include(<RadioLib.h>)
#include <RadioLib.h>
static_assert(MOD_ERR_CRC_MISMATCH == RADIOLIB_ERR_CRC_MISMATCH && MOD_ERR_HEADER_DAMAGED == RADIOLIB_ERR_LORA_HEADER_DAMAGED, "RadioLib error codes moved");
#endif

#if defined(ESP32)
static portMUX_TYPE irq_mux = portMUX_INITIALIZER_UNLOCKED;
uint32_t coreIrqSave() { portENTER_CRITICAL(&irq_mux); return 0; }   // the spinlock nests on its own core and excludes the other core
void coreIrqRestore(uint32_t) { portEXIT_CRITICAL(&irq_mux); }
#elif defined(NRF52_PLATFORM) && defined(__ARM_ARCH)
uint32_t coreIrqSave() { const uint32_t primask = __get_PRIMASK(); __disable_irq(); return primask; }
void coreIrqRestore(uint32_t primask) { __set_PRIMASK(primask); }
#else
static uint32_t irq_depth;   // host builds: one thread, so a depth count nests the plain mask
uint32_t coreIrqSave() { noInterrupts(); return irq_depth++; }
void coreIrqRestore(uint32_t saved) { irq_depth = saved; if (saved == 0) interrupts(); }
#endif

// One rule for every receive restart: never over a pending or arriving packet, never during a transmit.
// Known window: a packet finishing between the claim and the restart's startReceive is lost, as upstream's own restart loses it, never relayed damaged.
static bool restart_pending;
static uint32_t missed_edges, recals, rx_timeouts;
static bool claimed_flag;   // the packet flag now pending came from a missed edge, not the interrupt
static uint16_t wake_irq;   // the wake's IRQ flags, read before readData clears them
static uint32_t err_crc, err_hdr, err_nocrc, err_spi;

// RX done latches DIO1 while the wrapper never saw the edge: flag it so the next read takes it; false when the receiver is not exactly listening.
static bool claimMissedEdge() {
  CoreIrqLock lock;
  if (modRadioRxState() != MOD_RXS_RX || !modRadioRawPacketWaiting()) return false;   // exactly receiving, flag clear, re-checked with the interrupt masked
  modRadioRxMarkReady();
  missed_edges++;
  claimed_flag = true;
  return true;
}

bool coreRadioRestartRx(bool retry) {
  bool ok = false, start = false;
  const uint8_t state = modRadioRxState();   // state first: only a plain receive reads the radio
  if (state == MOD_RXS_IDLE) {
    ok = true;   // the wrapper starts receive on its next pass
  } else if (state == MOD_RXS_RX) {
    if (modRadioRawPacketWaiting()) {
      claimMissedEdge();
    } else if (!modRadioRxArriving()) {   // SPI read before the critical section: the bus driver may lock or yield
      CoreIrqLock lock;   // the interrupt sets the packet flag; check and claim without it in between
      const uint8_t now = modRadioRxState();
      if (now == MOD_RXS_IDLE) {
        ok = true;
      } else if (now == MOD_RXS_RX && !modRadioRawPacketWaiting()) {
        modRadioRxToIdle();
        ok = start = true;
      }
    }
  }
  if (start) modRadioRxStart();
  if (ok) restart_pending = false;
  else if (retry) restart_pending = true;
  return ok;
}

// A reset on request: never over an unread, arriving or transmitting packet; the wrapper's own guard re-checks as the reset begins.
bool coreRadioRecalRx() {
  if (modRadioRxState() != MOD_RXS_RX || modRadioRxArriving()) return false;   // exactly listening; the SPI read stays outside the critical section
  {
    CoreIrqLock lock;
    if (modRadioRxState() != MOD_RXS_RX || modRadioRxBusy()) return false;
  }
  modRadioResetAgc();
  if ((modRadioRxState() & ~MOD_RXS_INT_READY) != MOD_RXS_IDLE) return false;   // the wrapper's guard refused: still listening
  recals++;
  return true;
}

// True while a received packet is unread: the flag is set, or the receiver is listening with DIO1 already high.
bool modRadioRxBusy() {
  const uint8_t state = modRadioRxState();
  if (state & MOD_RXS_INT_READY) return true;
  return state == MOD_RXS_RX && modRadioRawPacketWaiting();
}

// The wrapper's read gate. A timeout or header-error wake is not a packet and leaves the last one in the chip's buffer, so it reads nothing; a missed edge that was one is not a recovery.
bool modRadioRxDone() {
  const bool claimed = claimed_flag;
  claimed_flag = false;
  wake_irq = modRadioRawIrqFlags();   // one read per wake: the gate and the receive-error split share it
  if (modRxMode(MOD_RX_DONE_GATE, nullptr) && !(wake_irq & MOD_IRQ_RX_DONE)) {
    rx_timeouts++;
    if (claimed && missed_edges) missed_edges--;
    return false;
  }
  return true;
}

// A failed read by cause; only a real lost packet (payload CRC, or a damaged header saying no CRC) counts in recv_errors.
bool modRecvErrorCounts(int err) {
  const uint16_t irq = wake_irq;
  wake_irq = 0;
  if (err == MOD_ERR_HEADER_DAMAGED) { err_nocrc++; return true; }
  if (err != MOD_ERR_CRC_MISMATCH) { err_spi++; return false; }
  if (!(irq & MOD_IRQ_CRC_ERR) && (irq & MOD_IRQ_HEADER_ERR)) { err_hdr++; return false; }   // RadioLib's header-error mapping; no flags read counts as crc
  err_crc++;
  return true;
}

void coreRecvErrorsGet(CoreRecvErrors* out) {
  CoreIrqLock lock;
  *out = {err_crc, err_hdr, err_nocrc, err_spi};
}

// Before SPI that would reach a duty-cycling chip: the cycle stops with the chip awake in standby; true when one was armed.
bool modRxQuiesce(PhysicalLayer* radio) {
  if (!modRxMode(MOD_RX_ARMED, radio)) return false;
  modRxMode(MOD_RX_STOP, radio);
  return true;
}

// A send is on air from startSendRaw until the dispatcher sees it finish; the FEM and the receiver stay off it.
bool modRadioTransmitting() {
  return (modRadioRxState() & ~MOD_RXS_INT_READY) == MOD_RXS_TX_WAIT;
}

void modRadioRestartPoll(bool requested) {
  if (requested) restart_pending = true;
  if (!(modRadioRxState() & MOD_RXS_INT_READY)) claimed_flag = false;   // the flag a claim set is gone: a forced send dropped it
  if (modRadioRxState() == MOD_RXS_RX && modRadioRawPacketWaiting()) claimMissedEdge();   // GPIO only: catches the edge a light sleep or the ULP swallowed
  if (restart_pending) coreRadioRestartRx(true);
}

void modRadioToIdle() {
  coreAgcGuardApply();   // the reset slept the chip: the selected guard again, SPI outside the critical section
  CoreIrqLock lock;
  modRadioRxToIdle();
}

bool coreRestartCli(char* command, char* reply) {
  if (memcmp(command, "clear stats", 11) == 0) {   // same match as upstream; false so upstream still clears its own
    CoreIrqLock lock;
    missed_edges = recals = rx_timeouts = 0;
    err_crc = err_hdr = err_nocrc = err_spi = 0;
    return false;
  }
  if (strcmp(command, "get radio.health") != 0) return false;
  snprintf(reply, 160, "> missed=%lu recal=%lu rxto=%lu crc=%lu hdr=%lu nocrc=%lu spi=%lu", (unsigned long)missed_edges, (unsigned long)recals,
           (unsigned long)rx_timeouts, (unsigned long)err_crc, (unsigned long)err_hdr, (unsigned long)err_nocrc, (unsigned long)err_spi);
  return true;
}
