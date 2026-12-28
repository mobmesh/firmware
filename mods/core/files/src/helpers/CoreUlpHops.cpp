#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include <helpers/CoreIntegration.h>

#define ULP_MIN_TICK_US 2300   // each ULP start costs about 1.9 ms
#define ULP_MAX_SLEEP_US 1000000UL

static CoreUlpStats stats;
static bool hops_off;   // `set radio2.ulp off`, until the next boot
static uint8_t ulp_owner;
static CoreUlpWaiter ulp_waiter;
static uint32_t ulp_waiter_max_us = ULP_MAX_SLEEP_US;
void coreUlpSetWaiter(CoreUlpWaiter waiter, uint32_t max_us) { ulp_waiter = waiter; ulp_waiter_max_us = max_us ? max_us : ULP_MAX_SLEEP_US; }
const CoreUlpStats& coreUlpStats() { return stats; }
bool coreUlpHopsOn() { return !hops_off && coreUlpAvailable(); }

bool coreUlpTake(uint8_t owner) {
  if (ulp_owner && ulp_owner != owner) return false;
  ulp_owner = owner;
  return true;
}

void coreUlpGive(uint8_t owner) {
  if (ulp_owner == owner) ulp_owner = 0;
}

#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(MOBMESH_HAS_SX1262) && defined(P_LORA_NSS) && defined(P_LORA_SCLK) \
    && defined(P_LORA_MOSI) && defined(P_LORA_MISO) && defined(P_LORA_BUSY) && defined(P_LORA_DIO_1)
#include <soc/rtc_io_reg.h>
#include <driver/rtc_io.h>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <ulp_common.h>
#include <esp32s3/ulp.h>

// RTC slow memory words: program at 0x400, data at 0x700; rx-duty-cycle's FEM gate keeps 0x780 and up.
#define ULP_PROG 0x400
#define D_BASE   0x700
enum { D_RUN, D_BUSY, D_CH, D_LEFT, D_HOLD, D_SWAPS, D_WOKE, D_VIS0, D_VIS1, D_HOLDMAX, D_RX0, D_RX1, D_CNT, D_PHASE, D_HOLDS, D_TICKS };
#define D_IRQS   (D_BASE + 16)
#define D_S0     (D_BASE + 24)
#define D_S1     (D_BASE + 72)
#define SCRIPT_WORDS 48
#define D_HOLDMAX1 120   // after the second channel's script, below the FEM gate's words
#define D_SB     22      // the swap's script base
#define D_RET    23      // where the per-channel byte loop returns

extern int _rtc_force_slow_end;
static bool loaded;
static uint32_t overhead_us;   // measured: each tick runs this much past the timer period
static const gpio_num_t pins_out[] = {(gpio_num_t)P_LORA_NSS, (gpio_num_t)P_LORA_SCLK, (gpio_num_t)P_LORA_MOSI};
static const gpio_num_t pins_in[] = {(gpio_num_t)P_LORA_MISO, (gpio_num_t)P_LORA_BUSY, (gpio_num_t)P_LORA_DIO_1};

static inline volatile uint32_t* rtcWord(uint32_t w) { return RTC_SLOW_MEM + w; }
static inline uint32_t data(int i) { return *rtcWord(D_BASE + i) & 0xFFFF; }
static inline void setData(int i, uint32_t v) { *rtcWord(D_BASE + i) = v; }
bool coreUlpHopStopped() { return data(D_RUN) == 0; }

bool coreUlpAvailable() {
  for (gpio_num_t p : pins_out) if (!rtc_gpio_is_valid_gpio(p)) return false;
  for (gpio_num_t p : pins_in) if (!rtc_gpio_is_valid_gpio(p)) return false;
  return reinterpret_cast<uintptr_t>(&_rtc_force_slow_end) <= reinterpret_cast<uintptr_t>(rtcWord(ULP_PROG));
}

enum { L_HALT = 1, L_WAKE, L_DONE, L_CMD, L_BUSY, L_BYTE, L_RUNEND, L_AFTERIRQ, L_AFTERSWAP, L_SWAP, L_TO1, L_LEFT0, L_LEFTSET,
       L_HOLDHDR, L_HOLDSET, L_CMDGO, L_RE1, L_BYTEEND, L_WBYTE, L_WEND, L_FAST, L_VAR, L_VARBYTE };

// Retune script layout: [count, bytes...] per command; the per-channel bytes are frequency, modulation and preamble.
static const uint8_t SCRIPT_LAYOUT[] = {2, 5, 5, 3, 7, 4};
static bool scriptVaries(size_t i) { return (i >= 5 && i <= 8) || (i >= 11 && i <= 14) || i == 21 || i == 22; }
static uint8_t baked[33];   // the constant bytes compiled into the swap's straight-line code

// The SDK reserves no RTC memory for the ULP, so its loader refuses any address: labels are resolved and the words copied here.
static int place(const ulp_insn_t* in, size_t count, uint32_t base, size_t* placed) {
  int16_t at[32];
  for (int16_t& a : at) a = -1;
  uint32_t real = 0;
  for (size_t i = 0; i < count; i++) {
    if (in[i].macro.opcode != OPCODE_MACRO) real++;
    else if (in[i].macro.sub_opcode == SUB_OPCODE_MACRO_LABEL && in[i].macro.label < 32) at[in[i].macro.label] = real;
  }
  if (base + real > D_BASE) return 1;
  real = 0;
  int pending = -1;
  for (size_t i = 0; i < count; i++) {
    if (in[i].macro.opcode == OPCODE_MACRO) {
      if (in[i].macro.sub_opcode == SUB_OPCODE_MACRO_BRANCH) pending = in[i].macro.label;
      continue;
    }
    ulp_insn_t x = in[i];
    if (pending >= 0) {
      if (pending >= 32 || at[pending] < 0) return 2;
      int off = at[pending] - (int)real;
      if (x.b.opcode == OPCODE_BRANCH && x.b.sub_opcode == SUB_OPCODE_B) {
        if (off > 127 || off < -127) return 3;
        x.b.offset = off < 0 ? -off : off;
        x.b.sign = off < 0;
      } else if (x.bx.opcode == OPCODE_BRANCH && x.bx.sub_opcode == SUB_OPCODE_BX) {
        x.bx.addr = base + at[pending];
      } else {
        return 4;
      }
      pending = -1;
    }
    memcpy((void*)rtcWord(base + real), &x, sizeof(uint32_t));
    real++;
  }
  *placed = real;
  return 0;
}

// One tick: wake the CPU on a finished packet, else count down the visit; at its end hold while a packet is arriving, then retune.
static bool load(const volatile uint32_t* script) {
  const uint32_t nss = rtc_io_number_get(pins_out[0]), sck = rtc_io_number_get(pins_out[1]), mosi = rtc_io_number_get(pins_out[2]);
  const uint32_t miso = rtc_io_number_get(pins_in[0]), busy = rtc_io_number_get(pins_in[1]), dio1 = rtc_io_number_get(pins_in[2]);
  static ulp_insn_t p[900];
  size_t n = 0;
  bool over = false;   // more entries (macros included) than p holds
#define ADD(i) do { const ulp_insn_t t_ = i; if (n < sizeof(p) / sizeof(p[0])) p[n++] = t_; else over = true; } while (0)
#define SET(x) I_WR_REG(RTC_GPIO_OUT_W1TS_REG, RTC_GPIO_OUT_DATA_W1TS_S + (x), RTC_GPIO_OUT_DATA_W1TS_S + (x), 1)
#define CLR(x) I_WR_REG(RTC_GPIO_OUT_W1TC_REG, RTC_GPIO_OUT_DATA_W1TC_S + (x), RTC_GPIO_OUT_DATA_W1TC_S + (x), 1)
  const ulp_insn_t head[] = {
    I_MOVI(R2, D_BASE),
    I_LD(R0, R2, D_RUN),
    M_BL(L_HALT, 1),
    I_MOVI(R0, 1),
    I_ST(R0, R2, D_BUSY),
    I_LD(R0, R2, D_TICKS),
    I_ADDI(R0, R0, 1),
    I_ST(R0, R2, D_TICKS),
    I_RD_REG(RTC_GPIO_IN_REG, RTC_GPIO_IN_NEXT_S + dio1, RTC_GPIO_IN_NEXT_S + dio1),
    M_BG(L_WAKE, 0),
    I_LD(R0, R2, D_LEFT),
    I_SUBI(R0, R0, 1),
    I_ST(R0, R2, D_LEFT),
    M_BG(L_DONE, 0),
    I_MOVI(R0, 0),
    I_ST(R0, R2, D_PHASE),
    I_MOVI(R1, D_IRQS),
    M_BX(L_CMD),

    M_LABEL(L_AFTERIRQ),
    I_MOVI(R2, D_BASE),
    I_LD(R0, R2, D_RX1),
    I_ANDI(R0, R0, 0x10),   // header valid: stay until RX done wakes the CPU
    M_BG(L_HOLDHDR, 0),
    I_LD(R0, R2, D_RX1),
    I_ANDI(R0, R0, 0x20),   // header error: the detection was noise, so move on as the CPU path does
    M_BG(L_SWAP, 0),
    I_LD(R0, R2, D_RX1),
    I_ANDI(R0, R0, 0x04),   // preamble detected: stay a few ticks for its header
    M_BE(L_SWAP, 0),
    I_LD(R0, R2, D_HOLD),
    M_BE(L_SWAP, 0),
    I_SUBI(R0, R0, 1),
    I_ST(R0, R2, D_HOLD),
    M_LABEL(L_HOLDHDR),
    M_LABEL(L_HOLDSET),
    I_MOVI(R0, 1),
    I_ST(R0, R2, D_LEFT),
    I_LD(R0, R2, D_HOLDS),
    I_ADDI(R0, R0, 1),
    I_ST(R0, R2, D_HOLDS),
    M_BX(L_DONE),

    M_LABEL(L_SWAP),
    I_MOVI(R0, 1),
    I_ST(R0, R2, D_PHASE),
    I_LD(R0, R2, D_CH),
    M_BE(L_TO1, 0),
    I_MOVI(R0, 0),
    I_ST(R0, R2, D_CH),
    I_MOVI(R1, D_S0),
    I_ST(R1, R2, D_SB),
    M_BX(L_FAST),
    M_LABEL(L_TO1),
    I_MOVI(R0, 1),
    I_ST(R0, R2, D_CH),
    I_MOVI(R1, D_S1),
    I_ST(R1, R2, D_SB),
    M_BX(L_FAST),

    M_LABEL(L_AFTERSWAP),
    I_MOVI(R2, D_BASE),
    I_LD(R0, R2, D_CH),
    M_BE(L_LEFT0, 0),
    I_LD(R0, R2, D_VIS1),
    I_ST(R0, R2, D_LEFT),
    I_LD(R0, R2, D_HOLDMAX1),
    M_BX(L_LEFTSET),
    M_LABEL(L_LEFT0),
    I_LD(R0, R2, D_VIS0),
    I_ST(R0, R2, D_LEFT),
    I_LD(R0, R2, D_HOLDMAX),
    M_LABEL(L_LEFTSET),
    I_ST(R0, R2, D_HOLD),
    I_LD(R0, R2, D_SWAPS),
    I_ADDI(R0, R0, 1),
    I_ST(R0, R2, D_SWAPS),

    M_LABEL(L_DONE),
    I_MOVI(R2, D_BASE),
    I_MOVI(R0, 0),
    I_ST(R0, R2, D_BUSY),
    M_LABEL(L_HALT),
    I_HALT(),

    M_LABEL(L_WAKE),
    I_MOVI(R0, 1),
    I_ST(R0, R2, D_WOKE),
    I_MOVI(R0, 0),
    I_ST(R0, R2, D_RUN),
    I_ST(R0, R2, D_BUSY),
    I_HALT(),   // no WAKE: one issued while the CPU is up stays latched and ends every later light sleep at once; DIO1 wakes the CPU instead

    // Runs the command list at R1: [count, bytes...], 0 ends; keeps the last two bytes read.
    M_LABEL(L_CMD),
    I_LD(R0, R1, 0),
    I_ADDI(R1, R1, 1),
    M_BG(L_CMDGO, 0),
    M_BX(L_RUNEND),
    M_LABEL(L_CMDGO),
    I_MOVI(R2, D_BASE + D_CNT),
    I_ST(R0, R2, 0),
    M_LABEL(L_BUSY),
    I_RD_REG(RTC_GPIO_IN_REG, RTC_GPIO_IN_NEXT_S + busy, RTC_GPIO_IN_NEXT_S + busy),
    M_BG(L_BUSY, 0),
    CLR(nss),
    I_MOVI(R2, D_BASE),
    I_LD(R0, R2, D_PHASE),
    M_BL(L_BYTE, 1),   // the IRQ read needs MISO; retune scripts only send
    I_LD(R3, R2, D_CNT),
    M_BX(L_WBYTE),
    M_LABEL(L_BYTE),
    I_LD(R2, R1, 0),
    I_ADDI(R1, R1, 1),
    I_MOVI(R3, 0),
  };
  for (const ulp_insn_t& i : head) ADD(i);
  // SPI mode 0, MSB first: MOSI set while SCK is low, MISO sampled while it is high.
  for (int bit = 0; bit < 8; bit++) {
    ADD(I_ANDI(R0, R2, 0x80));
    ADD(I_BL(3, 1));
    ADD(SET(mosi));
    ADD(I_BG(2, 0));
    ADD(CLR(mosi));
    ADD(SET(sck));
    ADD(I_RD_REG(RTC_GPIO_IN_REG, RTC_GPIO_IN_NEXT_S + miso, RTC_GPIO_IN_NEXT_S + miso));
    ADD(I_LSHI(R3, R3, 1));
    ADD(I_ORR(R3, R3, R0));
    ADD(CLR(sck));
    ADD(I_LSHI(R2, R2, 1));
  }
  const ulp_insn_t tail[] = {
    I_MOVI(R0, D_BASE + D_RX0),
    I_LD(R2, R0, 1),
    I_ST(R2, R0, 0),
    I_ST(R3, R0, 1),
    I_MOVI(R2, D_BASE + D_CNT),
    I_LD(R0, R2, 0),
    I_SUBI(R0, R0, 1),
    I_ST(R0, R2, 0),
    M_BL(L_BYTEEND, 1),
    M_BX(L_BYTE),
    M_LABEL(L_BYTEEND),
    SET(nss),
    M_BX(L_CMD),
    M_LABEL(L_RUNEND),
    I_MOVI(R2, D_BASE),
    I_LD(R0, R2, D_PHASE),
    M_BG(L_RE1, 0),
    M_BX(L_AFTERIRQ),
    M_LABEL(L_RE1),
    M_BX(L_AFTERSWAP),
    M_LABEL(L_WBYTE),
    I_LD(R2, R1, 0),
    I_ADDI(R1, R1, 1),
  };
  for (const ulp_insn_t& i : tail) ADD(i);
  // Send-only: MOSI then an SCK pulse, no MISO sample; the byte count stays in R3.
  for (int bit = 0; bit < 8; bit++) {
    ADD(I_ANDI(R0, R2, 0x80));
    ADD(I_BL(3, 1));
    ADD(SET(mosi));
    ADD(I_BG(2, 0));
    ADD(CLR(mosi));
    ADD(SET(sck));
    ADD(CLR(sck));
    ADD(I_LSHI(R2, R2, 1));
  }
  const ulp_insn_t wtail[] = {
    I_SUBI(R3, R3, 1),
    I_MOVR(R0, R3),
    M_BL(L_WEND, 1),
    M_BX(L_WBYTE),
    M_LABEL(L_WEND),
    SET(nss),
    M_BX(L_CMD),
  };
  for (const ulp_insn_t& i : wtail) ADD(i);
  // The swap as straight-line code: constant bytes become bare pin writes, the per-channel bytes go through one shared loop.
  for (size_t i = 0, at = 0; i < sizeof(SCRIPT_LAYOUT); at += SCRIPT_LAYOUT[i++] + 1) if (script[at] != SCRIPT_LAYOUT[i]) { stats.load_err = 6; return false; }
  for (size_t i = 0; i < sizeof(baked); i++) baked[i] = (uint8_t)script[i];
  auto real = [&]() { size_t r = 0; for (size_t i = 0; i < n; i++) if (p[i].macro.opcode != OPCODE_MACRO) r++; return r; };
  int mosi_now = -1;
  ADD(M_LABEL(L_FAST));
  for (size_t c = 0, at = 0; c < sizeof(SCRIPT_LAYOUT); at += SCRIPT_LAYOUT[c++] + 1) {
    ADD(I_RD_REG(RTC_GPIO_IN_REG, RTC_GPIO_IN_NEXT_S + busy, RTC_GPIO_IN_NEXT_S + busy));
    ADD(I_BG(-1, 0));
    ADD(CLR(nss));
    mosi_now = -1;
    for (size_t i = at + 1; i <= at + SCRIPT_LAYOUT[c]; ) {
      if (scriptVaries(i)) {
        size_t run = 0;
        while (i + run <= at + SCRIPT_LAYOUT[c] && scriptVaries(i + run)) run++;
        ADD(I_MOVI(R2, D_BASE));
        ADD(I_LD(R1, R2, D_SB));
        ADD(I_ADDI(R1, R1, (uint16_t)i));
        ADD(I_MOVI(R3, (uint16_t)run));
        ADD(I_MOVI(R0, (uint16_t)(ULP_PROG + real() + 3)));
        ADD(I_ST(R0, R2, D_RET));
        ADD(M_BRANCH(L_VAR));
        ADD(I_BXI(0));
        mosi_now = -1;
        i += run;
        continue;
      }
      for (int bit = 7; bit >= 0; bit--) {
        int v = (script[i] >> bit) & 1;
        if (v != mosi_now) { if (v) ADD(SET(mosi)); else ADD(CLR(mosi)); mosi_now = v; }
        ADD(SET(sck));
        ADD(CLR(sck));
      }
      i++;
    }
    ADD(SET(nss));
  }
  ADD(M_BRANCH(L_AFTERSWAP));
  ADD(I_BXI(0));
  // Per-channel bytes: R1 points at them, R3 counts them, D_RET holds the way back.
  ADD(M_LABEL(L_VAR));
  ADD(M_LABEL(L_VARBYTE));
  ADD(I_LD(R2, R1, 0));
  ADD(I_ADDI(R1, R1, 1));
  for (int bit = 0; bit < 8; bit++) {
    ADD(I_ANDI(R0, R2, 0x80));
    ADD(I_BL(3, 1));
    ADD(SET(mosi));
    ADD(I_BG(2, 0));
    ADD(CLR(mosi));
    ADD(SET(sck));
    ADD(CLR(sck));
    ADD(I_LSHI(R2, R2, 1));
  }
  ADD(I_SUBI(R3, R3, 1));
  ADD(I_MOVR(R0, R3));
  ADD(I_BL(2, 1));   // done: skip the jump back
  ADD(M_BRANCH(L_VARBYTE));
  ADD(I_BXI(0));
  ADD(I_MOVI(R2, D_BASE));
  ADD(I_LD(R0, R2, D_RET));
  ADD(I_BXR(R0));
#undef SET
#undef ADD
#undef CLR
  if (over) { stats.load_err = 5; return false; }
  size_t size = n;
  int err = place(p, n, ULP_PROG, &size);
  stats.load_err = err;
  stats.prog_size = size;
  if (err != 0) return false;
  const uint32_t irq[] = {4, 0x12, 0, 0, 0, 0};
  for (size_t i = 0; i < sizeof(irq) / sizeof(irq[0]); i++) *rtcWord(D_IRQS + i) = irq[i];
  return true;
}

static bool writeScript(uint8_t channel, uint32_t at) {
  const ModRadioChannel* c = modRadioChannelInfo(channel);
  return c && modRadioRawRxScript(c->freq, c->bw, c->sf, c->cr, c->tx_preamble, (uint32_t*)rtcWord(at), SCRIPT_WORDS) > 0;
}

static void pinsToUlp() {
  rtc_gpio_set_level(pins_out[0], 1);
  rtc_gpio_set_level(pins_out[1], 0);
  rtc_gpio_set_level(pins_out[2], 0);
  for (gpio_num_t p : pins_out) {
    rtc_gpio_init(p);
    rtc_gpio_set_direction(p, RTC_GPIO_MODE_OUTPUT_ONLY);
  }
  for (gpio_num_t p : pins_in) {
    rtc_gpio_init(p);
    rtc_gpio_set_direction(p, RTC_GPIO_MODE_INPUT_ONLY);
  }
}

static void pinsToCpu() {
  for (gpio_num_t p : pins_out) rtc_gpio_deinit(p);
  for (gpio_num_t p : pins_in) rtc_gpio_deinit(p);
}

static bool waitIdle(uint32_t us) {
  uint32_t t0 = micros();
  while (data(D_BUSY) != 0) if (micros() - t0 > us) return false;
  return true;
}

static bool ulpSleep(uint32_t tick_us, uint8_t visit_ticks0, uint8_t visit_ticks1, uint8_t left_ticks, uint8_t hold_ticks0, uint8_t hold_ticks1, uint32_t max_us) {
  if (!coreUlpAvailable()) return false;
  if (!writeScript(0, D_S0) || !writeScript(1, D_S1)) { stats.fail = 2; return false; }
  // The straight-line swap carries constant bytes from the scripts; new ones mean recompiling it.
  for (size_t i = 0; loaded && i < sizeof(baked); i++)
    if (!scriptVaries(i) && (baked[i] != (uint8_t)*rtcWord(D_S0 + i) || baked[i] != (uint8_t)*rtcWord(D_S1 + i))) loaded = false;
  if (!loaded && !(loaded = load(rtcWord(D_S0)))) { stats.fail = 1; return false; }
  if (gpio_get_level(pins_in[2])) { stats.fail = 3; return false; }
  if (!coreUlpTake(CORE_ULP_HOPS)) { stats.fail = 5; return false; }
  if (!modRadioRawUlpMask()) { coreUlpGive(CORE_ULP_HOPS); stats.fail = 6; return false; }   // the scripts leave the IRQ map alone, so it is set here once
  if (coreAgcGuardApply()) stats.guard++;   // the selected guard: nothing else restores it before the next AGC reset, and without it a loud signal can freeze the gain
  setData(D_BUSY, 0);
  const uint8_t ch = modRadioChannelNow();
  setData(D_CH, ch);
  setData(D_LEFT, left_ticks ? left_ticks : 1);
  setData(D_HOLD, ch ? hold_ticks1 : hold_ticks0);
  setData(D_HOLDMAX, hold_ticks0);
  setData(D_HOLDMAX1, hold_ticks1);
  setData(D_SWAPS, 0);
  setData(D_HOLDS, 0);
  setData(D_TICKS, 0);
  setData(D_WOKE, 0);
  setData(D_VIS0, visit_ticks0);
  setData(D_VIS1, visit_ticks1);
  setData(D_RUN, 1);
  pinsToUlp();
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_SLOW_MEM, ESP_PD_OPTION_ON);
  if (!ulp_waiter) {
    esp_sleep_enable_ext1_wakeup(1ULL << pins_in[2], ESP_EXT1_WAKEUP_ANY_HIGH);   // a finished packet wakes the CPU
    esp_sleep_enable_timer_wakeup(max_us);
  }
  uint32_t period = tick_us > overhead_us + 200 ? tick_us - overhead_us : 200;
  ulp_set_wakeup_period(0, period);
  uint32_t slept_from = micros();
  bool measure = stats.swap_us == 0;
  if (measure) setData(D_LEFT, 1);   // first run swaps at once, so its length can be timed
  if (ulp_run(ULP_PROG) != ESP_OK) {
    stats.fail = 4;
  } else {
    if (measure) {
      uint32_t t0 = micros(), started = 0;
      while (data(D_BUSY) == 0 && micros() - t0 < 20000) {}
      started = micros();
      while (data(D_BUSY) != 0 && micros() - started < 20000) {}
      if (data(D_SWAPS) == 1) stats.swap_us = micros() - started;
    }
    if (ulp_waiter) ulp_waiter(max_us);
    else esp_light_sleep_start();
  }

  setData(D_RUN, 0);
  if (!waitIdle(5000)) stats.late++;
  ulp_timer_stop();
  waitIdle(2000);
  pinsToCpu();
  coreUlpGive(CORE_ULP_HOPS);
  if (!ulp_waiter) esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT1);
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_AUTO);
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_SLOW_MEM, ESP_PD_OPTION_AUTO);
  uint32_t slept = micros() - slept_from, ticks = data(D_TICKS);
  if (ticks >= 20) {
    uint32_t actual = slept / ticks;
    stats.tick_us = actual;
    int32_t err = (int32_t)actual - (int32_t)tick_us;   // positive: ticks still run long
    int32_t next = (int32_t)overhead_us + err / 2, cap = (int32_t)tick_us - 200;
    overhead_us = next < 0 ? 0 : (uint32_t)(next > cap ? cap : next);
  }
  stats.overhead_us = overhead_us;
  stats.sleeps++;
  stats.swaps += data(D_SWAPS);
  stats.holds += data(D_HOLDS);
  if (data(D_WOKE)) stats.wakes++;
  modRadioChannelsAdopt(data(D_CH) & 1);
  // The finished packet's rising edge passed while DIO1 was on the RTC side, so the driver's interrupt fires from the level.
  // Inside a critical section the level interrupt latches once; outside it, a high DIO1 re-fires it without end.
  static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
  portENTER_CRITICAL(&mux);
  if (gpio_get_level(pins_in[2])) {
    gpio_set_intr_type(pins_in[2], GPIO_INTR_HIGH_LEVEL);
    gpio_set_intr_type(pins_in[2], GPIO_INTR_POSEDGE);
  }
  portEXIT_CRITICAL(&mux);
  return true;
}

bool coreUlpHopSleep(const uint32_t visit_us[2], uint32_t left_us) {
  if (!coreUlpHopsOn()) return false;
  const uint32_t hold_ms[2] = {modRadioChannelHoldMs(0), modRadioChannelHoldMs(1)};
  const CoreUlpPlan p = coreUlpPlan(visit_us, stats.swap_us ? stats.swap_us : 1500, hold_ms, left_us, ULP_MIN_TICK_US);
  return ulpSleep(p.tick_us, p.ticks[0], p.ticks[1], p.left, p.hold[0], p.hold[1], ulp_waiter ? ulp_waiter_max_us : ULP_MAX_SLEEP_US);
}

static int resetReason() { return (int)esp_reset_reason(); }
#else
bool coreUlpHopStopped() { return true; }
bool coreUlpAvailable() { return false; }
bool coreUlpHopSleep(const uint32_t*, uint32_t) { return false; }
static int resetReason() { return 0; }
#endif

bool coreUlpCli(char* command, char* reply) {
  if (strcmp(command, "set radio2.ulp on") == 0 || strcmp(command, "set radio2.ulp off") == 0) {
    hops_off = command[16] == 'f';
    sprintf(reply, "OK ulp %s", coreUlpHopsOn() ? "on" : "off");
    return true;
  }
  if (strcmp(command, "get radio2.ulp") == 0) {
    const CoreUlpStats& u = stats;
    sprintf(reply, "> %s; sleeps=%lu swaps=%lu holds=%lu wakes=%lu late=%lu fail=%lu err=0x%lx size=%lu rst=%d up=%lus tick=%luus corr=%luus swap=%luus guard=%lu", coreUlpHopsOn() ? "on" : "off",
            (unsigned long)u.sleeps, (unsigned long)u.swaps, (unsigned long)u.holds, (unsigned long)u.wakes, (unsigned long)u.late,
            (unsigned long)u.fail, (unsigned long)u.load_err, (unsigned long)u.prog_size, resetReason(), (unsigned long)(millis() / 1000),
            (unsigned long)u.tick_us, (unsigned long)u.overhead_us, (unsigned long)u.swap_us, (unsigned long)u.guard);
    return true;
  }
  return false;
}
