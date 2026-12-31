// Portal copy of rx-duty-cycle's integration: SX1262 and LR1110 duty cycle, ESP32-S3 ULP and nRF52 PPI FEM gates; any change here gets a review of mods/rx-duty-cycle, and the reverse.
#include "PortalRxdc.h"
#include "core/RxSettle.h"

#include <Arduino.h>
#include <stdio.h>
#include <string.h>

// Portal: every receive start, armed or not, holds noise-floor sampling until the receiver settles, so the floor cannot ratchet to -120.
static portal::RxSettle rx_settle;

#if defined(PORTAL_RXDC) && (defined(MOBMESH_HAS_SX1262) || defined(USE_LR1110))
#define PRXDC 1
#include <RadioLib.h>
#include <Mesh.h>
#include <helpers/CoreIntegration.h>
#include "core/rxdc/RxdcEngine.h"
#if defined(MOBMESH_HAS_SX1262)
#include <helpers/radiolib/SX126xReset.h>
#else
#include <helpers/CoreLrFields.h>
#endif
#if defined(ESP32)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#else
#include <FreeRTOS.h>
#include <task.h>
#endif

#if defined(P_LORA_BUSY)
#define RXDC_BUSY_PIN P_LORA_BUSY
#elif defined(SX126X_BUSY)
#define RXDC_BUSY_PIN SX126X_BUSY
#else
#error "portal rxdc needs the radio's BUSY pin (P_LORA_BUSY or SX126X_BUSY)"
#endif

// The task the radio wrapper runs on (the loop task); other tasks ask it for windows rather than touching the radio.
static TaskHandle_t radio_task;
static bool onRadioTask() { return radio_task != nullptr && xTaskGetCurrentTaskHandle() == radio_task; }

#define RXDC_WAKE_TRIES 3
#define RXDC_WAKE_WAIT_US 10000   // per pulse; a warm wake restores well inside this

// The last receive start used the duty-cycle interrupt mask, so a wake can be a timeout; a plain receive start clears it.
static bool mask_dirty;

#if defined(MOBMESH_HAS_SX1262)
class Sx1262Radio : public RxdcRadio {
public:
  SX126x* r = nullptr;
  bool timeout_enabled = false;
  int16_t arm(uint32_t rx_us, uint32_t sleep_us) override {
    // Awake and in standby first: the register reads below wait on BUSY and would never wake a sleeping chip themselves.
    wake();
    int16_t err = r->standby();
    if (err != RADIOLIB_ERR_NONE) return err;
    const uint8_t symbols = timeout_enabled ? rxdcSymbolTimeout(rx_us, sf(), bw(), sf() <= 8 ? 32 : 16) : 0;
    if (symbols != 0) {
      timeout_set = true;
      err = setSymbolTimeout(symbols);
      if (err != RADIOLIB_ERR_NONE) return err;
    }
    keepThroughSleep();
    // The preamble flag is reported as upstream's continuous receive does, so listen-before-talk sees a packet starting.
    // DIO1 also reports a receive timeout and a header error, so the driver restarts receive instead of leaving the radio idle; continuous receive keeps RX done alone.
    mask_dirty = true;
    // startReceiveDutyCycle never drives an RXEN/TXEN RF switch, which standby() leaves idle.
    r->getMod()->setRfSwitchState(Module::MODE_RX);
    return r->startReceiveDutyCycle(rx_us, sleep_us, RADIOLIB_IRQ_RX_DEFAULT_FLAGS | (1UL << RADIOLIB_IRQ_PREAMBLE_DETECTED),
                                    RADIOLIB_IRQ_RX_DEFAULT_MASK | (1UL << RADIOLIB_IRQ_TIMEOUT) | (1UL << RADIOLIB_IRQ_HEADER_ERR));
  }
  int16_t continuous() override {
    mask_dirty = false;
    return ((PhysicalLayer*)r)->startReceive();
  }
  bool restart(bool retry) override { return coreRadioRestartRx(retry); }

  // Every duty-cycle sleep is a warm sleep: the selected AGC lock-up guard's register (0x08B5 or 0x08A3) joins the RX gain register (0x08AC) on the retention list.
  void keepThroughSleep() {
#if defined(SX126X_REGISTER_PATCH) && SX126X_REGISTER_PATCH
    coreAgcGuardApply();
    const uint16_t reg = coreAgcGuardRegister();
    const uint8_t keep[] = {0x02, 0x08, 0xAC, (uint8_t)(reg >> 8), (uint8_t)reg};
    r->writeRegister(RADIOLIB_SX126X_REG_RX_GAIN_RETENTION_0, keep, sizeof(keep));
#endif
  }
  void stop() override {
    wake();
    r->standby();
    if (timeout_set) {
      const int16_t err = setSymbolTimeout(0);
      timeout_set = err != RADIOLIB_ERR_NONE;
    }
    // The sleep timer is stopped and its event cleared, or it can wake the chip into receive later.
    uint8_t zero = 0, ev = 0;
    r->writeRegister(RADIOLIB_SX126X_REG_RTC_CTRL, &zero, 1);
    r->readRegister(RADIOLIB_SX126X_REG_EVENT_MASK, &ev, 1);
    ev |= 0x02;
    r->writeRegister(RADIOLIB_SX126X_REG_EVENT_MASK, &ev, 1);
  }
  bool busy() override { return digitalRead(RXDC_BUSY_PIN) == HIGH; }
  // NSS pulses until BUSY drops: a chip asleep with no cycle timer left never wakes for commands that wait on BUSY first.
  bool wake() {
    for (uint8_t i = 0; i < RXDC_WAKE_TRIES && busy(); i++) {
      if (i == 1) wake_retries++;   // a healthy sleep wakes on the first pulse
      r->getMod()->SPIwriteStream((uint16_t)RADIOLIB_SX126X_CMD_NOP, NULL, 0, false, false);
      const uint32_t t0 = micros();
      while (busy() && micros() - t0 < RXDC_WAKE_WAIT_US) {}
    }
    if (busy()) wake_failed++;
    return !busy();
  }
  uint32_t wake_retries = 0, wake_failed = 0;
  uint8_t sf() override { return r->spreadingFactor; }
  float bw() override { return r->bandwidthKhz; }
  uint32_t transitionUs() override { return r->tcxoDelay + 1000; }

private:
  bool timeout_set = false;

  // Zero clears the symbol count and puts back the chip's reset sync timeout (0xFF; 0x00 leaves continuous receive deaf); otherwise the 96-symbol sync timeout (mantissa 12, exponent 1) rides with it; the first error wins, so a failed clear is retried.
  int16_t setSymbolTimeout(uint8_t symbols) {
    const int16_t err = r->getMod()->SPIwriteStream(RADIOLIB_SX126X_CMD_SET_LORA_SYMB_NUM_TIMEOUT, &symbols, 1);
    const uint8_t sync_timeout = symbols == 0 ? 0xFF : 0x61;
    const int16_t err2 = r->writeRegister(RADIOLIB_SX126X_REG_LORA_SYNC_TIMEOUT, &sync_timeout, 1);
    return err != RADIOLIB_ERR_NONE ? err : err2;
  }
};

static Sx1262Radio radio_io;
#else
#define RXDC_STUCK_MS 1000   // BUSY high this long with the cycle stopped: the chip is reset

// LR1110 on its own 32.768 kHz RTC; ticks come from the geometry in 64-bit math, so periods past 131 ms program correctly.
class Lr1110Radio : public RxdcRadio {
public:
  LR11x0* r = nullptr;
  bool timeout_enabled = false;   // never set: SetRxDutyCycle refuses the false-preamble timeout on LR11x0
  int16_t arm(uint32_t rx_us, uint32_t sleep_us) override {
    // Awake and in standby first: every LR11x0 command waits on BUSY, up to a second.
    if (!wake()) return RADIOLIB_ERR_SPI_CMD_TIMEOUT;
    int16_t err = r->standby(RADIOLIB_LR11X0_STANDBY_RC, false);
    if (err != RADIOLIB_ERR_NONE) return err;
    // The cycle's timer on the internal 32.768 kHz RC with ConfigLfClock's busy-release bit set; stop() puts the reset value back.
    err = r->configLfClock(RADIOLIB_LR11X0_LF_CLK_RC | RADIOLIB_LR11X0_LF_BUSY_RELEASE_ENABLED);
    if (err != RADIOLIB_ERR_NONE) return err;
    lf_changed = true;
    const uint32_t tr = transitionUs();
    const uint32_t rx_ticks = rxdcLrTicks(rx_us), sleep_ticks = sleep_us > tr ? rxdcLrTicks(sleep_us - tr) : 0;
    if (rx_ticks == 0 || rx_ticks > RXDC_LR_MAX_TICKS) return RADIOLIB_ERR_INVALID_RX_PERIOD;
    if (sleep_ticks == 0 || sleep_ticks > RXDC_LR_MAX_TICKS) return RADIOLIB_ERR_INVALID_SLEEP_PERIOD;
    // Preamble reported as upstream's continuous receive does; DIO9 also rises on a timeout and a header error, so the driver restarts receive.
    RadioModeConfig_t cfg = {};
    cfg.receive.timeout = RADIOLIB_LR11X0_RX_TIMEOUT_INF;
    cfg.receive.irqFlags = RADIOLIB_IRQ_RX_DEFAULT_FLAGS | (1UL << RADIOLIB_IRQ_PREAMBLE_DETECTED);
    cfg.receive.irqMask = RADIOLIB_IRQ_RX_DEFAULT_MASK | (1UL << RADIOLIB_IRQ_TIMEOUT) | (1UL << RADIOLIB_IRQ_HEADER_ERR);
    cfg.receive.len = 0;
    err = r->stageMode(RADIOLIB_RADIO_MODE_RX, &cfg);
    if (err != RADIOLIB_ERR_NONE) return err;
    r->getMod()->setRfSwitchState(Module::MODE_RX);   // MCU-driven switch pins only; the T1000-E's LR1110 drives its own DIO5-8
    mask_dirty = true;
    return r->setRxDutyCycle(rx_ticks, sleep_ticks, RADIOLIB_LR11X0_RX_DUTY_CYCLE_MODE_RX);
  }
  int16_t continuous() override {
    mask_dirty = false;
    return ((PhysicalLayer*)r)->startReceive();
  }
  // IRQ flags stay set: the RX-done gate still reads them.
  void stop() override {
    if (!wake()) return;   // no SPI to a chip that never woke; the loop's stuck-BUSY watch takes over
    r->standby(RADIOLIB_LR11X0_STANDBY_RC, false);
    if (lf_changed && r->configLfClock(RADIOLIB_LR11X0_LF_CLK_RC | RADIOLIB_LR11X0_LF_BUSY_RELEASE_DISABLED) == RADIOLIB_ERR_NONE) lf_changed = false;
  }
  bool busy() override { return digitalRead(RXDC_BUSY_PIN) == HIGH; }
  // NOP pulses, no BUSY wait, until BUSY drops: a NOP sent while the chip enters sleep is ignored.
  bool wake() {
    for (uint8_t i = 0; i < RXDC_WAKE_TRIES && busy(); i++) {
      if (i == 1) wake_retries++;   // a healthy sleep wakes on the first pulse
      r->getMod()->SPIwriteStream((uint16_t)RADIOLIB_LR11X0_CMD_NOP, NULL, 0, false, false);
      const uint32_t t0 = micros();
      while (busy() && micros() - t0 < RXDC_WAKE_WAIT_US) {}
    }
    if (busy()) wake_failed++;
    return !busy();
  }
  uint32_t wake_retries = 0, wake_failed = 0;
  bool restart(bool retry) override { return coreRadioRestartRx(retry); }
  uint8_t sf() override { return CoreLr::sf(*r); }
  float bw() override { return CoreLr::khz(*r); }
  uint32_t transitionUs() override { return CoreLr::tcxo(*r) + 1000; }
  bool geometry(uint8_t preamble, RxdcGeometry* out) override { return rxdcGeometryLr11x0(sf(), bw(), preamble, transitionUs(), out); }
  bool transmitting() override { return modRadioTransmitting(); }

private:
  bool lf_changed = false;
};

static Lr1110Radio radio_io;
#endif
static RxdcEngine engine;
static uint8_t cfg_mode = portal::RXDC_AUTO, cfg_flags = 0, holds = 0;

#if !defined(MOBMESH_HAS_SX1262)
static uint32_t busy_since = 0, radio_resets = 0;
static bool reset_due = false;

// BUSY high a second with the cycle stopped and nothing sending: one more round of wake pulses, then the loop resets the chip.
static void watchBusy(uint32_t now) {
  if (engine.armed() || modRadioTransmitting() || !radio_io.busy()) { busy_since = 0; return; }
  if (busy_since == 0) { busy_since = now | 1; return; }
  if (now - busy_since < RXDC_STUCK_MS) return;
  busy_since = 0;
  if (!radio_io.wake()) reset_due = true;
}
#endif
static bool fem_gate = true;

// FEM gate only where the board declares a switchable LNA (MOBMESH_HAS_FEM_LNA); FEM power is never switched.
#if defined(MOBMESH_HAS_FEM_LNA) && defined(P_LORA_KCT8103L_PA_CTX) && defined(CONFIG_IDF_TARGET_ESP32S3)
#define RXDC_FEM_GATE 1
#define RXDC_FEM_ULP 1
#include <soc/rtc_io_reg.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>
#include <ulp_common.h>
#include <esp32s3/ulp.h>
#include <soc/rtc.h>
#include <soc/rtc_cntl_reg.h>
#include <soc/rtc_io_periph.h>
#include <soc/gpio_reg.h>
#include <soc/gpio_periph.h>
#include <driver/gpio.h>
#include <esp_private/esp_clk.h>
#elif defined(MOBMESH_HAS_FEM_LNA) && defined(P_LORA_KCT8103L_PA_CTX) && defined(NRF52_PLATFORM)
#define RXDC_FEM_GATE 1
#define RXDC_FEM_PPI 1
#include <nrf.h>
#include <nrf_soc.h>
#include <nrf_sdm.h>
#endif

#if defined(RXDC_FEM_GATE)
static bool fem_active = false;
static uint32_t fem_bypasses = 0, fem_late = 0;
static uint8_t femState();
// The repeater's name for "not acting now", so the PPI block below stays a verbatim copy.
static const char* femInactive() { return femState() == portal::RXDC_FEM_ACTING ? nullptr : "inactive"; }
#endif

#if defined(RXDC_FEM_ULP)

// The ULP owns CTX only while the loop task blocks, so never while anything can transmit.
#define FEM_ULP_PROG_W 0x780
#define FEM_ULP_FLAG_W 0x7F0   // words below
#define FEM_W_ARMED   0
#define FEM_W_RUNNING 1
#define FEM_W_BYPASS  2         // set when the ULP bypassed the LNA in this wait
#define FEM_W_LOOPS   3
#define FEM_W_LISTENS 4
#define FEM_W_TWAKE   5         // RTC slow-clock time (low 16 bits) the radio last entered its listen window
#define FEM_W_HAVE    6         // FEM_W_TWAKE is current
#define FEM_W_PREV    7         // BUSY was high on the previous pass
#define FEM_W_PERIOD  8         // listen + sleep, slow-clock ticks
#define FEM_W_RESTORE 9         // ticks after a listen start at which the LNA comes back on; 0 = at BUSY low only
#define FEM_W_EARLY   10        // passes that restored the LNA ahead of the radio's wake
#ifndef PORTAL_FEM_LEAD_US
#define PORTAL_FEM_LEAD_US 4000   // the LNA is back on this long before the radio wakes into its next listen window
#endif
extern int _rtc_force_slow_end;
static bool fem_loaded = false, fem_booted = false;
static uint32_t fem_since_us = 0;   // when the ULP was last started
static uint32_t fem_waits = 0, fem_wait_ms = 0, fem_loops = 0, fem_listens = 0, fem_stalled = 0, fem_rx_waits = 0, fem_early = 0;
static uint32_t fem_wake_us = 0;   // CPU time FEM_W_TWAKE was last known current
static uint32_t fem_arms_seen = 0;
static inline volatile uint32_t* femWord(uint32_t w) { return RTC_SLOW_MEM + w; }

static bool femRtcFree() {
  return reinterpret_cast<uintptr_t>(&_rtc_force_slow_end) <= reinterpret_cast<uintptr_t>(femWord(FEM_ULP_PROG_W));
}

// Slow-clock ticks for a span in microseconds, from the clock's measured period.
static uint32_t femTicks(uint32_t us) {
  const uint32_t cal = esp_clk_slowclk_cal_get();   // microseconds per tick, Q13.19
  return cal ? (uint32_t)(((uint64_t)us << 19) / cal) : 0;
}

// The radio's cycle and the lead point within it, for the ULP's early LNA restore.
static void femCycle() {
  const RxdcGeometry& g = engine.geometry();
  const uint32_t period = g.rx_us + g.sleep_us;
  const bool lead = PORTAL_FEM_LEAD_US > 0 && g.sleep_us > PORTAL_FEM_LEAD_US + 1000;
  const uint32_t pt = femTicks(period), rt = lead ? femTicks(period - PORTAL_FEM_LEAD_US) : 0;
  *femWord(FEM_ULP_FLAG_W + FEM_W_PERIOD) = pt > 0 && pt < 0xFFFF ? pt : 0;
  *femWord(FEM_ULP_FLAG_W + FEM_W_RESTORE) = pt > 0 && pt < 0xFFFF ? rt : 0;
}

// Called with the loop running and the ULP halted: the duty cycle just armed and its first listen window starts now.
static void femArmed() {
  if (!femRtcFree()) return;
  *femWord(FEM_ULP_FLAG_W + FEM_W_TWAKE) = (uint32_t)(rtc_time_get() & 0xFFFF);
  *femWord(FEM_ULP_FLAG_W + FEM_W_HAVE) = 1;
  fem_wake_us = micros();
}

static void femLoad() {
  const uint32_t busy = rtc_io_number_get((gpio_num_t)RXDC_BUSY_PIN);
  const uint32_t ctx = rtc_io_number_get((gpio_num_t)P_LORA_KCT8103L_PA_CTX);
  const uint32_t rd_time_lo = RTC_CNTL_TIME_LOW0_REG;
  const ulp_insn_t prog[] = {
    I_MOVI(R2, FEM_ULP_FLAG_W),
    I_LD(R1, R2, FEM_W_LOOPS),  // 1: loop count, read by the CPU to tell a running ULP from a stalled one
    I_ADDI(R1, R1, 1),
    I_ST(R1, R2, FEM_W_LOOPS),
    I_LD(R0, R2, FEM_W_ARMED),
    I_BL(46, 1),  // 5: disarmed? Jump to 51.
    I_RD_REG(RTC_GPIO_IN_REG, RTC_GPIO_IN_NEXT_S + busy, RTC_GPIO_IN_NEXT_S + busy),
    I_BL(29, 1),  // 7: BUSY low? Jump to 36.
    I_MOVI(R0, 1),  // 8: radio asleep
    I_ST(R0, R2, FEM_W_PREV),
    I_LD(R0, R2, FEM_W_HAVE),
    I_BL(21, 1),  // 11: no known listen start? Jump to 32 and bypass.
    I_LD(R0, R2, FEM_W_RESTORE),
    I_BL(19, 1),  // 13: no lead set? Jump to 32 and bypass.
    I_WR_REG(RTC_CNTL_TIME_UPDATE_REG, RTC_CNTL_TIME_UPDATE_S, RTC_CNTL_TIME_UPDATE_S, 1),
    I_DELAY(400),  // 15: the time latch needs two slow-clock cycles
    I_RD_REG(rd_time_lo, 0, 15),
    I_LD(R1, R2, FEM_W_TWAKE),
    I_SUBR(R3, R0, R1),  // 18: ticks since the last listen start
    I_LD(R1, R2, FEM_W_PERIOD),
    I_SUBR(R0, R3, R1),  // 20: whole cycles drop out
    I_BXFI(FEM_ULP_PROG_W + 24),
    I_MOVR(R3, R0),
    I_BXI(FEM_ULP_PROG_W + 20),
    I_LD(R1, R2, FEM_W_RESTORE),  // 24: within this cycle
    I_SUBR(R0, R3, R1),
    I_BXFI(FEM_ULP_PROG_W + 32),  // 26: before the lead point: bypass
    I_WR_REG(RTC_GPIO_OUT_W1TC_REG, RTC_GPIO_OUT_DATA_W1TC_S + ctx, RTC_GPIO_OUT_DATA_W1TC_S + ctx, 1),  // 27: LNA on ahead of the wake
    I_LD(R1, R2, FEM_W_EARLY),
    I_ADDI(R1, R1, 1),
    I_ST(R1, R2, FEM_W_EARLY),
    I_BXI(FEM_ULP_PROG_W + 1),
    I_WR_REG(RTC_GPIO_OUT_W1TS_REG, RTC_GPIO_OUT_DATA_W1TS_S + ctx, RTC_GPIO_OUT_DATA_W1TS_S + ctx, 1),  // 32: bypass
    I_MOVI(R0, 1),
    I_ST(R0, R2, FEM_W_BYPASS),
    I_BXI(FEM_ULP_PROG_W + 1),
    I_WR_REG(RTC_GPIO_OUT_W1TC_REG, RTC_GPIO_OUT_DATA_W1TC_S + ctx, RTC_GPIO_OUT_DATA_W1TC_S + ctx, 1),  // 36: listening, LNA on
    I_LD(R1, R2, FEM_W_LISTENS),
    I_ADDI(R1, R1, 1),
    I_ST(R1, R2, FEM_W_LISTENS),
    I_LD(R0, R2, FEM_W_PREV),
    I_BL(9, 1),  // 41: already listening? Jump to 50.
    I_WR_REG(RTC_CNTL_TIME_UPDATE_REG, RTC_CNTL_TIME_UPDATE_S, RTC_CNTL_TIME_UPDATE_S, 1),  // 42: a listen window just started
    I_DELAY(400),
    I_RD_REG(rd_time_lo, 0, 15),
    I_ST(R0, R2, FEM_W_TWAKE),
    I_MOVI(R0, 1),
    I_ST(R0, R2, FEM_W_HAVE),
    I_MOVI(R0, 0),
    I_ST(R0, R2, FEM_W_PREV),
    I_BXI(FEM_ULP_PROG_W + 1),  // 50
    I_MOVI(R0, 0),  // 51: disarmed, halt
    I_ST(R0, R2, FEM_W_RUNNING),
    I_HALT(),
  };
  static_assert(sizeof(prog) <= (FEM_ULP_FLAG_W - FEM_ULP_PROG_W) * sizeof(uint32_t), "ULP program overlaps flags");
  memcpy((void*)femWord(FEM_ULP_PROG_W), prog, sizeof(prog));
  fem_loaded = true;
}

// Pins back to digital GPIO with the LNA on, the ULP halted: the state every running moment of the loop needs.
static void femRelease(bool observe_bypass) {
  *femWord(FEM_ULP_FLAG_W + FEM_W_ARMED) = 0;
  ulp_timer_stop();
  // A ULP that has not started yet halts on the disarmed flag before touching CTX; only a running one is waited for.
  if ((*femWord(FEM_ULP_FLAG_W + FEM_W_LOOPS) & 0xFFFF) != 0) {
    uint32_t t0 = micros();
    while ((*femWord(FEM_ULP_FLAG_W + FEM_W_RUNNING) & 0xFFFF) != 0 && micros() - t0 < 2000) {}
    if ((*femWord(FEM_ULP_FLAG_W + FEM_W_RUNNING) & 0xFFFF) != 0) fem_late++;
  }
  if (observe_bypass && (*femWord(FEM_ULP_FLAG_W + FEM_W_BYPASS) & 0xFFFF) != 0) fem_bypasses++;
  if (observe_bypass) {
    const uint32_t us = micros() - fem_since_us, loops = *femWord(FEM_ULP_FLAG_W + FEM_W_LOOPS) & 0xFFFF;
    const uint32_t listens = *femWord(FEM_ULP_FLAG_W + FEM_W_LISTENS) & 0xFFFF;
    fem_waits++;
    fem_wait_ms += us / 1000;
    fem_loops += loops;
    fem_listens += listens;
    fem_early += *femWord(FEM_ULP_FLAG_W + FEM_W_EARLY) & 0xFFFF;
    if (listens != 0 && (*femWord(FEM_ULP_FLAG_W + FEM_W_HAVE) & 0xFFFF) != 0) fem_wake_us = micros();   // the ULP saw a listen window this wait
    if (us >= 5000 && us < 600000 && loops < (us - 2500) / 100) fem_stalled++;   // about 10 us a loop, 2.5 ms for the ULP start; the 16-bit count wraps past 0.65 s
#if defined(P_LORA_DIO_1)
    if (digitalRead(P_LORA_DIO_1) == HIGH) fem_rx_waits++;   // a packet finished while the gate owned CTX
#endif
  }
  rtc_gpio_deinit((gpio_num_t)P_LORA_KCT8103L_PA_CTX);
  digitalWrite(P_LORA_KCT8103L_PA_CTX, LOW);
  rtc_gpio_deinit((gpio_num_t)RXDC_BUSY_PIN);
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_AUTO);
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_SLOW_MEM, ESP_PD_OPTION_AUTO);
#if !defined(PORTAL_FEM_CLOCK_AUTO)
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC8M, ESP_PD_OPTION_AUTO);
#endif
  fem_active = false;
  coreUlpGive(CORE_ULP_FEM);
}

// A soft reset keeps the RTC domain: a ULP left running would still own CTX. Halted and released before anything sends.
static void femBoot() {
  fem_booted = true;
  ulp_timer_stop();
  if (femRtcFree()) {
    *femWord(FEM_ULP_FLAG_W + FEM_W_ARMED) = 0;
    *femWord(FEM_ULP_FLAG_W + FEM_W_HAVE) = 0;
  }
  rtc_gpio_deinit((gpio_num_t)P_LORA_KCT8103L_PA_CTX);
  rtc_gpio_deinit((gpio_num_t)RXDC_BUSY_PIN);
}

static void femSleep() {
  if (!fem_booted) femBoot();
  if (fem_active || femState() != portal::RXDC_FEM_ACTING) return;
  if (!coreUlpTake(CORE_ULP_FEM)) return;   // core's ULP hops have it
  if (!fem_loaded) femLoad();
  femCycle();
  // The 16-bit slow-clock stamp wraps in about half a second; an older one says nothing about the radio's phase.
  if (micros() - fem_wake_us > 350000UL) *femWord(FEM_ULP_FLAG_W + FEM_W_HAVE) = 0;
  *femWord(FEM_ULP_FLAG_W + FEM_W_PREV) = digitalRead(RXDC_BUSY_PIN) == HIGH ? 1 : 0;
  rtc_gpio_init((gpio_num_t)RXDC_BUSY_PIN);
  rtc_gpio_set_direction((gpio_num_t)RXDC_BUSY_PIN, RTC_GPIO_MODE_INPUT_ONLY);
  rtc_gpio_set_level((gpio_num_t)P_LORA_KCT8103L_PA_CTX, 0);
  rtc_gpio_init((gpio_num_t)P_LORA_KCT8103L_PA_CTX);
  rtc_gpio_set_direction((gpio_num_t)P_LORA_KCT8103L_PA_CTX, RTC_GPIO_MODE_OUTPUT_ONLY);
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_SLOW_MEM, ESP_PD_OPTION_ON);
#if !defined(PORTAL_FEM_CLOCK_AUTO)
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC8M, ESP_PD_OPTION_ON);   // the ULP loop runs on the fast RC clock; light sleep would stop it with CTX latched
#endif
  *femWord(FEM_ULP_FLAG_W + FEM_W_ARMED) = 1;
  *femWord(FEM_ULP_FLAG_W + FEM_W_RUNNING) = 1;
  *femWord(FEM_ULP_FLAG_W + FEM_W_BYPASS) = 0;
  *femWord(FEM_ULP_FLAG_W + FEM_W_LOOPS) = 0;
  *femWord(FEM_ULP_FLAG_W + FEM_W_LISTENS) = 0;
  *femWord(FEM_ULP_FLAG_W + FEM_W_EARLY) = 0;
  fem_since_us = micros();
  ulp_set_wakeup_period(0, 100);   // the timer starts the ULP loop once
  fem_active = true;
  if (ulp_run(FEM_ULP_PROG_W) != ESP_OK) femRelease(false);
}

static void femWake() {
  if (fem_active) femRelease(true);
}
#endif

#if defined(RXDC_FEM_PPI)
// GPIOTE and PPI copy BUSY onto CTX in hardware, owned only while the CPU sleeps; channels sit above attachInterrupt's.
#define FEM_TE_BUSY 7
#define FEM_TE_CTX 6
#define FEM_PPI_CH 15

static uint32_t femPsel(uint32_t pin) {
  const uint32_t p = g_ADigitalPinMap[pin];
  return ((p & 31) << GPIOTE_CONFIG_PSEL_Pos) | ((p >> 5) << GPIOTE_CONFIG_PORT_Pos);
}

static bool femSoftDevice() {
  uint8_t on = 0;
  sd_softdevice_is_enabled(&on);
  return on != 0;
}

// PPI is restricted while the SoftDevice runs, so it goes through the SoftDevice's calls then.
static bool femPpi(bool on) {
  if (femSoftDevice()) {
    if (!on) return sd_ppi_channel_enable_clr(1UL << FEM_PPI_CH) == NRF_SUCCESS;
    if (sd_ppi_channel_assign(FEM_PPI_CH, &NRF_GPIOTE->EVENTS_IN[FEM_TE_BUSY], &NRF_GPIOTE->TASKS_OUT[FEM_TE_CTX]) != NRF_SUCCESS) return false;
    return sd_ppi_channel_enable_set(1UL << FEM_PPI_CH) == NRF_SUCCESS;
  }
  if (!on) {
    NRF_PPI->CHENCLR = 1UL << FEM_PPI_CH;
    return true;
  }
  NRF_PPI->CH[FEM_PPI_CH].EEP = (uint32_t)&NRF_GPIOTE->EVENTS_IN[FEM_TE_BUSY];
  NRF_PPI->CH[FEM_PPI_CH].TEP = (uint32_t)&NRF_GPIOTE->TASKS_OUT[FEM_TE_CTX];
  NRF_PPI->CHENSET = 1UL << FEM_PPI_CH;
  return true;
}

static bool femChannelsFree() {
  return (NRF_GPIOTE->CONFIG[FEM_TE_BUSY] & GPIOTE_CONFIG_MODE_Msk) == 0
      && (NRF_GPIOTE->CONFIG[FEM_TE_CTX] & GPIOTE_CONFIG_MODE_Msk) == 0
      && (NRF_PPI->CHEN & (1UL << FEM_PPI_CH)) == 0;
}

// CTX back to GPIO with the LNA on, the latch set first so the pad never passes through bypass.
static void femRelease(bool observe_bypass) {
  femPpi(false);
  if (observe_bypass && NRF_GPIOTE->EVENTS_IN[FEM_TE_BUSY]) fem_bypasses++;
  digitalWrite(P_LORA_KCT8103L_PA_CTX, LOW);
  NRF_GPIOTE->CONFIG[FEM_TE_CTX] = 0;
  NRF_GPIOTE->CONFIG[FEM_TE_BUSY] = 0;
  NRF_GPIOTE->EVENTS_IN[FEM_TE_BUSY] = 0;
  fem_active = false;
}

static void femSleep() {
  if (!fem_gate || fem_active || femInactive() != nullptr) return;
  if (!femChannelsFree()) {
    fem_late++;
    return;
  }
  NRF_GPIOTE->EVENTS_IN[FEM_TE_BUSY] = 0;
  NRF_GPIOTE->CONFIG[FEM_TE_BUSY] = (GPIOTE_CONFIG_MODE_Event << GPIOTE_CONFIG_MODE_Pos) | femPsel(RXDC_BUSY_PIN)
                                  | (GPIOTE_CONFIG_POLARITY_Toggle << GPIOTE_CONFIG_POLARITY_Pos);
  // CTX starts at BUSY's level; an edge in the microsecond before PPI is live inverts it until the next wake.
  const uint32_t level = digitalRead(RXDC_BUSY_PIN) ? GPIOTE_CONFIG_OUTINIT_High : GPIOTE_CONFIG_OUTINIT_Low;
  NRF_GPIOTE->CONFIG[FEM_TE_CTX] = (GPIOTE_CONFIG_MODE_Task << GPIOTE_CONFIG_MODE_Pos) | femPsel(P_LORA_KCT8103L_PA_CTX)
                                 | (GPIOTE_CONFIG_POLARITY_Toggle << GPIOTE_CONFIG_POLARITY_Pos) | (level << GPIOTE_CONFIG_OUTINIT_Pos);
  fem_active = true;
  if (!femPpi(true)) femRelease(false);
}

static void femWake() {
  if (fem_active) femRelease(true);
}

static void femBoot() {}
#endif

#if defined(RXDC_FEM_GATE)
// Why the gate is not acting, as a GetRxDutyCycle FEM code, or RXDC_FEM_ACTING when it would act on the next block.
static uint8_t femState() {
  if (!fem_gate) return portal::RXDC_FEM_GATE_OFF;
#if defined(RXDC_FEM_ULP)
  if (!femRtcFree()) return portal::RXDC_FEM_RTC_IN_USE;
#endif
  if (!modFemLnaAvailable()) return portal::RXDC_FEM_NO_LNA;
  if (!modFemLnaGet()) return portal::RXDC_FEM_LNA_OFF;
  // The radio itself, not the reported state: between STOP and the next arm it may be transmitting, and CTX must select the PA.
  if (engine.state() != RXDC_S_ARMED || !engine.armed()) return portal::RXDC_FEM_NOT_ARMED;
  return portal::RXDC_FEM_ACTING;
}

#endif

// Semtech's reference stops the cycle timer on every RX done; left running, it can put the chip to sleep with no wake while the packet waits.
static uint32_t rx_caught = 0, rx_asleep = 0, rx_count = 0, rx_last_ms = 0;
void portalRxdcPacketWaiting() {
  if (radio_io.r == nullptr || !engine.armed()) return;
  rx_caught++;
  if (radio_io.busy()) rx_asleep++;
  engine.stop(radio_io);
}

static void notePackets(uint32_t now) {
  uint32_t recv = 0, errors = 0;
  modRadioRawCounters(&recv, &errors);
  if (recv != rx_count) { rx_count = recv; rx_last_ms = now | 1; }
}

static void applyPower() {
  engine.setPowerSaving(portal::rxdcPowerWanted(cfg_mode, holds));
  engine.setChannels(modRadioChannelsActive());
}

int16_t portalRxdcRxMode(ModRxEvent event, PhysicalLayer* radio) {
  if (radio != nullptr) radio_io.r = (decltype(radio_io.r))radio;
  if (radio_io.r == nullptr) return event == MOD_RX_START ? MOD_RX_PASS : event == MOD_RX_SAMPLE_OK ? 1 : 0;
  uint32_t now = millis();
  switch (event) {
    case MOD_RX_START: {
      rx_settle.start(now);
      const int16_t r = engine.start(radio_io, now);
      if (r == MOD_RX_PASS) mask_dirty = false;   // the wrapper's startReceive follows with the default mask
#if defined(RXDC_FEM_ULP)
      if (engine.armed() && engine.arms() != fem_arms_seen) { fem_arms_seen = engine.arms(); femArmed(); }
#endif
      return r;
    }
    case MOD_RX_STOP:
#if defined(RXDC_FEM_GATE)
      femWake();   // never expected held; the radio only stops with the loop running
#endif
      engine.stop(radio_io);
      return 0;
    case MOD_RX_ASLEEP:     return engine.asleep(radio_io) ? 1 : 0;
    case MOD_RX_SAMPLE_OK:  return engine.sampleOk(now) && rx_settle.ok(now) ? 1 : 0;
    case MOD_RX_LOOP:
      radio_task = xTaskGetCurrentTaskHandle();
      notePackets(now);
      applyPower();
#if !defined(MOBMESH_HAS_SX1262)
      watchBusy(now);
#endif
      return engine.loop(radio_io, now);
    case MOD_RX_PARAMS:     engine.params(radio_io); return 0;
    case MOD_RX_PAUSE:
      if (onRadioTask()) engine.pauseNow(radio_io, now);
      return engine.pauseState(now);
    case MOD_RX_RESUME:
      if (onRadioTask()) engine.resumeNow(radio_io, now);
      else engine.resume();
#if defined(RXDC_FEM_ULP)
      if (engine.armed() && engine.arms() != fem_arms_seen) { fem_arms_seen = engine.arms(); femArmed(); }
#endif
      return 0;
    case MOD_RX_FLOOR_DONE: engine.floorDone(now); return 0;
    case MOD_RX_BUSY:       return engine.busyHold() ? 1 : 0;
    case MOD_RX_ARMED:      return engine.armed() ? 1 : 0;
    case MOD_RX_DONE_GATE:  return mask_dirty ? 1 : 0;
    case MOD_RX_TIMEOUT_ON: return radio_io.timeout_enabled ? 1 : 0;
    case MOD_RX_AGC_PAUSED: return 0;   // no reset schedule to pause: the portal resets only after a scan or a confirmed lock
    case MOD_RX_SLEEP:      portalRxdcSleep(); return 0;
    case MOD_RX_WAKE:       portalRxdcWake(); return 0;
  }
  return 0;
}

void portalRxdcAgcReset() {
  if (radio_io.r != nullptr) engine.agcReset(radio_io);
}

bool portalRxdcAvailable() { return true; }

bool portalRxdcFemAvailable() {
#if defined(RXDC_FEM_GATE)
  return true;
#else
  return false;
#endif
}

uint8_t portalRxdcFlagsKnown() {
#if defined(MOBMESH_HAS_SX1262)
  return portal::RXDC_FLAGS_KNOWN;
#else
  return portal::RXDC_FLAGS_KNOWN_LR11X0;
#endif
}

void portalRxdcConfigure(uint8_t mode, uint8_t flags) {
#if defined(RXDC_FEM_PPI)
  femBoot();
#endif
  cfg_mode = portal::rxdcModeFromPrefs(mode);
  cfg_flags = flags & portalRxdcFlagsKnown();
  fem_gate = !(cfg_flags & portal::RXDC_FLAG_FEM_OFF);
  const bool timeout = (cfg_flags & portal::RXDC_FLAG_TIMEOUT_ON) != 0;
  if (radio_io.timeout_enabled != timeout) {
    radio_io.timeout_enabled = timeout;
    engine.requestRearm();
  }
}

void portalRxdcSetHolds(uint8_t h) { holds = h; }

bool portalRxdcArmed() { return radio_io.r != nullptr && engine.armed(); }

bool portalRxdcTakeReset() {
#if defined(MOBMESH_HAS_SX1262)
  return false;
#else
  if (!reset_due) return false;
  reset_due = false;
  radio_resets++;
  return true;
#endif
}

bool portalRxdcAsleep() { return radio_io.r != nullptr && engine.asleep(radio_io); }

uint32_t portalRxdcMsUntilDue(uint32_t now_ms) { return radio_io.r != nullptr ? engine.msUntilDue(now_ms) : 0xFFFFFFFFu; }

void portalRxdcSleep() {
#if defined(RXDC_FEM_GATE)
  femSleep();
#endif
}

void portalRxdcWake() {
#if defined(RXDC_FEM_GATE)
  femWake();
#endif
}

void portalRxdcFemDebug(char* out, size_t cap) {
#if defined(RXDC_FEM_ULP)
  // The CTX pad as the CPU leaves it while awake: input level, output latch, output enable, RTC mux and hold.
  const int ctx = P_LORA_KCT8103L_PA_CTX, rtc = rtc_io_number_get((gpio_num_t)ctx);
  PIN_INPUT_ENABLE(GPIO_PIN_MUX_REG[ctx]);
  const int in = gpio_get_level((gpio_num_t)ctx);
  const int lat = (REG_READ(GPIO_OUT_REG) >> ctx) & 1, oe = (REG_READ(GPIO_ENABLE_REG) >> ctx) & 1;
  const int mux = rtc >= 0 ? (REG_READ(rtc_io_desc[rtc].reg) & rtc_io_desc[rtc].mux) != 0 : -1;
  const int hold = rtc >= 0 ? (REG_READ(RTC_CNTL_PAD_HOLD_REG) & rtc_io_desc[rtc].hold_force) != 0 : -1;
  const int csd = gpio_get_level((gpio_num_t)P_LORA_KCT8103L_PA_CSD);
  snprintf(out, cap, " fem_waits=%lu fem_wait_ms=%lu fem_loops=%lu fem_listens=%lu fem_stalled=%lu fem_rx_waits=%lu fem_late=%lu fem_early=%lu"
           " ctx_in=%d ctx_out=%d ctx_oe=%d ctx_rtc=%d ctx_hold=%d csd_in=%d",
           (unsigned long)fem_waits, (unsigned long)fem_wait_ms, (unsigned long)fem_loops, (unsigned long)fem_listens,
           (unsigned long)fem_stalled, (unsigned long)fem_rx_waits, (unsigned long)fem_late, (unsigned long)fem_early,
           in, lat, oe, mux, hold, csd);
#else
  if (cap) out[0] = 0;
#endif
}

void portalRxdcStatus(portal::RxdcStatus* out) {
  memset(out, 0, sizeof(*out));
  out->mode = cfg_mode;
  out->flags = cfg_flags;
  out->holds = holds | (modRadioChannelsActive() ? portal::RXDC_HOLD_RADIO2 : 0);
  out->state = portal::rxdcStateCode(cfg_mode, out->holds, (uint8_t)engine.state());
  const RxdcGeometry& g = engine.geometry();
  out->rx_us = g.rx_us;
  out->sleep_us = g.sleep_us;
  out->arms = engine.arms();
  out->fails = engine.armFailures();
  out->last_error = engine.lastError();
  const uint32_t age = (millis() - engine.lastCalibMs()) / 1000;
  out->calib_age_s = engine.lastCalibMs() == 0 ? 0xFFFF : (uint16_t)(age > 0xFFFE ? 0xFFFE : age);
#if defined(RXDC_FEM_GATE)
  out->fem_state = femState();
  out->fem_bypasses = fem_bypasses;
#else
  out->fem_state = portal::RXDC_FEM_UNSUPPORTED;
#endif
  out->rx_caught = rx_caught;
  out->rx_asleep = rx_asleep;
  out->wake_retries = radio_io.wake_retries;
  out->wake_failed = radio_io.wake_failed;
  const uint32_t rx_age = (millis() - rx_last_ms) / 1000;
  out->rx_age_s = rx_last_ms == 0 ? 0xFFFF : (uint16_t)(rx_age > 0xFFFE ? 0xFFFE : rx_age);
#if defined(MOBMESH_HAS_SX1262)
  out->agc_max_us = sx126xAgcMaxUs();
  sx126xAgcMaxUs() = 0;
  out->agc_wake_retries = sx126xAgcWakeRetries();
#else
  out->radio_resets = radio_resets;   // no AGC reset on the T1000-E portal: its two fields stay 0
#endif
}

#else

int16_t portalRxdcRxMode(ModRxEvent event, PhysicalLayer* radio) {
  (void)radio;
  if (event == MOD_RX_START) {
    rx_settle.start(millis());
    return MOD_RX_PASS;
  }
  return event == MOD_RX_SAMPLE_OK && rx_settle.ok(millis()) ? 1 : 0;
}
void portalRxdcAgcReset() {}
void portalRxdcPacketWaiting() {}
bool portalRxdcAvailable() { return false; }
bool portalRxdcFemAvailable() { return false; }
uint8_t portalRxdcFlagsKnown() { return portal::RXDC_FLAGS_KNOWN; }
void portalRxdcConfigure(uint8_t mode, uint8_t flags) { (void)mode; (void)flags; }
void portalRxdcSetHolds(uint8_t h) { (void)h; }
bool portalRxdcArmed() { return false; }
bool portalRxdcTakeReset() { return false; }
bool portalRxdcAsleep() { return false; }
uint32_t portalRxdcMsUntilDue(uint32_t now_ms) { (void)now_ms; return 0xFFFFFFFFu; }
void portalRxdcSleep() {}
void portalRxdcWake() {}
void portalRxdcFemDebug(char* out, size_t cap) {
  if (cap) out[0] = 0;
}
void portalRxdcStatus(portal::RxdcStatus* out) {
  memset(out, 0, sizeof(*out));
  out->mode = portal::RXDC_OFF;
  out->calib_age_s = 0xFFFF;
  out->rx_age_s = 0xFFFF;
  out->fem_state = portal::RXDC_FEM_UNSUPPORTED;
}

#endif
