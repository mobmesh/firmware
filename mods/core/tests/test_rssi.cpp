// Floor readings against the real rx-duty-cycle engine: never during a send, never spinning over a packet, never blocking while a window settles.
#include <helpers/CoreIntegration.h>
#include <helpers/rx_duty_cycle/RxdcEngine.h>

#include <stdio.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int arduino_irq_off;
bool arduino_irq_masked;
unsigned long fake_millis;
static uint8_t wstate = MOD_RXS_RX;
static bool dio1, arriving;
static uint8_t channel;
static int rssi_reads, idles, starts;

static RxdcEngine engine;

// The engine's radio: an accepted restart runs the wrapper's receive start, which arms or passes as the engine decides.
class FakeRadio : public RxdcRadio {
public:
  int16_t arm(uint32_t, uint32_t) override { return 0; }
  int16_t continuous() override { return 0; }
  void stop() override {}
  bool busy() override { return false; }
  bool restart(bool retry) override { return coreRadioRestartRx(retry); }
  uint8_t sf() override { return 7; }
  float bw() override { return 62.5f; }
  uint32_t transitionUs() override { return 6000; }
};
static FakeRadio radio_io;

uint8_t modRadioRxState() { return wstate; }
void    modRadioRxToIdle() { wstate &= MOD_RXS_INT_READY; }
void    modRadioRxStart() { starts++; engine.start(radio_io, fake_millis); wstate = MOD_RXS_RX; }
bool    modRadioRxArriving() { return arriving; }
void    modRadioRxMarkReady() { wstate |= MOD_RXS_INT_READY; }
bool    modRadioRawPacketWaiting() { return dio1; }
uint16_t modRadioRawIrqFlags() { return 0x0002; }
void    modRadioResetAgc() {}
bool    coreAgcGuardApply() { return false; }
// rx-duty-cycle's event mapping as the loop task, which is also the radio task, sees it.
int16_t modRxMode(ModRxEvent e, PhysicalLayer*) {
  switch (e) {
    case MOD_RX_PAUSE: engine.pauseNow(radio_io, fake_millis); return engine.pauseState(fake_millis);
    case MOD_RX_RESUME: engine.resumeNow(radio_io, fake_millis); return 0;
    default: return 0;
  }
}
uint8_t modRadioChannelNow() { return channel; }
float   modRadioCurrentRssi() { rssi_reads++; return -110.0f; }
bool    modRadioIsReceiving() { return arriving; }
void coreRadioChannelsHold(uint8_t, bool) {}
void modRadioIdle() { idles++; }
void modRadioSetScanBandwidth(float) {} void modRadioRawStandby() {} void modRadioRawTune(float) {}
bool modRadioRawStartReceive() { return true; } float modRadioRawRssi() { return 0; }
void modRadioSetParams(float, float, uint8_t, uint8_t) {}

static void reset(bool armed) {
  wstate = MOD_RXS_RX; dio1 = arriving = false; channel = 0; rssi_reads = idles = starts = 0;
  engine = RxdcEngine();
  engine.setMode(armed ? RXDC_MODE_AUTO : RXDC_MODE_OFF);
  engine.setPowerSaving(true);
  engine.loop(radio_io, fake_millis);
  engine.start(radio_io, fake_millis);
  CHECK(engine.armed() == armed);
}

int main() {
  float v = 0;
  fake_millis = 1000;

  // A send on air: no reading and no scan start, armed or not.
  const uint8_t not_listening[] = {MOD_RXS_TX_WAIT, MOD_RXS_TX_WAIT | MOD_RXS_INT_READY, MOD_RXS_IDLE, MOD_RXS_RX | MOD_RXS_INT_READY};
  for (int armed = 0; armed < 2; armed++) {
    for (uint8_t s : not_listening) {
      reset(armed); wstate = s;
      CHECK(coreRadioRssiTry(&v) == CORE_RSSI_BUSY && rssi_reads == 0);
      CHECK(!coreRadioRssiNow(&v) && rssi_reads == 0);
      CHECK(coreRadioOnAir());
    }
  }

  // Continuous receive, clear: read at once.
  reset(false);
  CHECK(!coreRadioOnAir());
  CHECK(coreRadioRssiTry(&v) == CORE_RSSI_OK && rssi_reads == 1 && v == -110.0f);

  // Armed with a packet waiting: busy at once, no spin, no window, the packet left for the reader.
  reset(true); dio1 = true;
  unsigned long t0 = fake_millis;
  CHECK(!coreRadioRssiNow(&v) && fake_millis == t0 && rssi_reads == 0);
  CHECK(engine.state() == RXDC_S_ARMED && !engine.busyHold());
  reset(true); arriving = true;
  CHECK(coreRadioRssiTry(&v) == CORE_RSSI_BUSY && starts == 0 && !engine.busyHold());

  // Armed and clear: the window opens and settles across later calls without blocking; the reading closes it.
  reset(true); t0 = fake_millis;
  CHECK(coreRadioRssiTry(&v) == CORE_RSSI_WAIT && fake_millis == t0 && starts == 1 && engine.state() == RXDC_S_PAUSED);
  fake_millis += 10;
  CHECK(coreRadioRssiTry(&v) == CORE_RSSI_WAIT && rssi_reads == 0);
  fake_millis += RXDC_CALIB_SETTLE_MS;
  CHECK(coreRadioRssiTry(&v) == CORE_RSSI_OK && rssi_reads == 1);
  CHECK(engine.state() == RXDC_S_ARMED && engine.armed());   // closed and re-armed by the guarded restart

  // A packet arriving while the window settles: busy, and the window is dropped for it.
  reset(true);
  CHECK(coreRadioRssiTry(&v) == CORE_RSSI_WAIT);
  fake_millis += 5; arriving = true;
  CHECK(coreRadioRssiTry(&v) == CORE_RSSI_BUSY && rssi_reads == 0);
  arriving = false; dio1 = true;   // it finished: the restart that closes the window waits for the read
  CHECK(coreRadioRssiTry(&v) == CORE_RSSI_BUSY && rssi_reads == 0);

  // The one-off reading waits out the settle only.
  reset(true); t0 = fake_millis;
  CHECK(coreRadioRssiNow(&v) && rssi_reads == 1 && fake_millis - t0 >= RXDC_CALIB_SETTLE_MS && fake_millis - t0 < RXDC_CALIB_SETTLE_MS + 5);

  // A second channel: no reading of this channel's floor.
  reset(false); channel = 1;
  CHECK(coreRadioRssiTry(&v) == CORE_RSSI_BUSY && rssi_reads == 0);

  if (failures) { printf("%d failed\n", failures); return 1; }
  printf("ok\n");
  return 0;
}
