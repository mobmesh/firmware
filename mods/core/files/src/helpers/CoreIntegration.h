#pragma once

// Fast math folds isnan()/isfinite() to constants; on nRF52 scripts/pio_mobmesh_os.py builds MobMesh sources without it.
#if defined(__FAST_MATH__)
#error "MobMesh sources must not build with -ffast-math (-Ofast): NaN and infinity checks would be compiled out"
#endif

#include <helpers/ModHooks.h>

// Runs after every other mod: answers `q` and `qr`, names the build in `ver`, serves stats-* over the remote CLI and refuses a poweroff no mod can wake from.
bool coreHandleCli(const ModCliContext& context, char* command, char* reply);

// `q` batched read-only queries and `qr` to resend the last reply; claims only those two.
bool coreQueryCli(const ModCliContext& context, char* command, char* reply);

// ping and trace: CLI, plus the loop and receive hooks that time out and match the one TRACE in flight.
bool coreProbeCli(const ModCliContext& context, char* command, char* reply);
void coreLoop();
uint32_t coreSleepDeadlineMs();
struct ProbeResult;
const ProbeResult* coreProbeLast(uint32_t* age_ms);
bool coreProbeQuiet(const char* target, char* reply);
void coreRecv(const mesh::Packet* packet, bool accepted, const uint8_t scope_key[16]);

// get/set tz and its diag.tz alias.
bool coreTzCli(char* command, char* reply);

// ESP32 light-sleep clock: re-times each sleep with a calibration taken at wake and holds time-of-day across it.
#if defined(ESP32) && defined(MOBMESH_SLEEP_CLOCK_CAL_CYCLES) && MOBMESH_SLEEP_CLOCK_CAL_CYCLES > 0
void coreSleepClockObserve(ModRxEvent event);
#else
inline void coreSleepClockObserve(ModRxEvent) {}
#endif

const ModBindings* modBindings();
bool modOutboundPending();   // the dispatcher's send queue holds a packet, due or not
uint32_t modCliStamp(uint32_t sender_timestamp);

// Floor readings: Try never blocks (WAIT while a duty-cycled window settles, ask again within 300 ms; BUSY while sending, not listening or a packet is unread or arriving); Now waits out the settle only.
enum CoreRssiResult : uint8_t { CORE_RSSI_OK, CORE_RSSI_BUSY, CORE_RSSI_WAIT };
CoreRssiResult coreRadioRssiTry(float* out);
bool coreRadioRssiNow(float* out);
bool coreRadioOnAir();
// Nest-safe critical section: ESP32 spinlock (both cores), nRF52 PRIMASK; hand the saved value back to restore.
uint32_t coreIrqSave();
void coreIrqRestore(uint32_t saved);
struct CoreIrqLock {
  uint32_t saved;
  CoreIrqLock() : saved(coreIrqSave()) {}
  ~CoreIrqLock() { coreIrqRestore(saved); }
};
bool coreSleepStatsCli(char* command, char* reply);   // get sleep.stats: idle light sleeps by what ended them; zeroed on clear stats
bool coreRestartCli(char* command, char* reply);   // get radio.health; zeroes its counts on clear stats
struct CoreRecvErrors { uint32_t crc, hdr, nocrc, spi; };   // failed packet reads by cause, since boot or clear stats
void coreRecvErrorsGet(CoreRecvErrors* out);
bool coreRadioRecalRx();   // one AGC reset, only on a listening, idle receiver; false = refused, nothing changed
bool coreRadioRestartRx(bool retry);   // guarded receive restart; false = refused, nothing changed; retry keeps it queued for the loop
void coreRadioScanEnter(float bw);
float coreRadioScanRead(float mhz);
void coreRadioScanLeave(float freq, float bw, uint8_t sf, uint8_t cr);

// One radio time-sharing two channels. Off until a mod sets them; elsewhere available() is false and channel 0 is all there is.
struct ModRadioChannel {
  float freq;
  float bw;
  uint8_t sf;
  uint8_t cr;
  uint16_t tx_preamble;
  uint16_t rx_hold_preamble;   // 0 = the stock preamble hold
};
bool     modRadioChannelsAvailable();
void     modRadioChannelsSet(const ModRadioChannel& main, const ModRadioChannel& second, bool on, bool tx);
void     modRadioChannelsClear();              // back on the main channel, second channel off
bool     modRadioChannelsOn();                 // the second channel is set, held or not
bool     modRadioChannelsActive();             // the second channel is on and not held: the duty-cycled receiver stands aside
bool     modRadioCanRetune();                  // false while a packet is arriving, waiting or being sent, or a receive owner is armed
void     coreLoraHoldMs(float bw, uint8_t sf, uint8_t cr, uint16_t preamble, uint32_t* preamble_ms, uint32_t* payload_ms);   // receive holds from the channel's own settings
bool     modRadioTune(uint8_t channel);
bool     modRadioTuneWasFull();   // the last tune ran the full receive setup (after a send or settings change), not the short restart
uint8_t  modRadioChannelNow();
const ModRadioChannel* modRadioChannelInfo(uint8_t channel);
uint32_t modRadioChannelHoldMs(uint8_t channel);   // how long a preamble seen on this channel holds it: preamble, sync word and header
void     modRadioChannelsAdopt(uint8_t channel);   // the ULP left the chip listening on this channel
uint32_t modRadioChannelRecv(uint8_t channel);
uint32_t modRadioChannelSent(uint8_t channel);
uint32_t modRadioSettingsGen();                // changes whenever something outside the channel code sets radio parameters

// Reasons the radio stays on the main channel; hotspot and OTA hold through the sleep inhibit.
enum {
  CORE_HOLD_SCAN    = 0x01,
  CORE_HOLD_STUDY   = 0x02,
  CORE_HOLD_OVERLAP = 0x04,
  CORE_HOLD_OTA     = 0x08,
};
void     coreRadioChannelsHold(uint8_t reason, bool on);
uint8_t  coreRadioChannelsHeld();
const char* coreRadioHoldText(uint8_t held);   // the first reason, as `get radio2.status` shows it

// ULP hops: on an ESP32-S3 whose SX126x lines are all RTC GPIO, the ULP retunes between the two channels while the CPU light-sleeps.
struct CoreUlpPlan {
  uint32_t tick_us;
  uint8_t ticks[2];   // ticks per visit, the swap included
  uint8_t left;       // ticks left of the visit under way
  uint8_t hold[2];    // ticks a preamble seen on each channel holds it
};
// Ticks no shorter than min_tick_us, chosen so each visit plus its swap rounds up as little as possible.
CoreUlpPlan coreUlpPlan(const uint32_t visit_us[2], uint32_t swap_us, const uint32_t hold_ms[2], uint32_t left_us, uint32_t min_tick_us);
struct CoreUlpStats {
  uint32_t sleeps, swaps, holds, wakes, late;
  uint32_t fail, load_err, prog_size;   // last refusal: 1 load, 2 script, 3 packet waiting, 4 start, 5 ULP in use
  uint32_t tick_us, overhead_us;        // measured tick length and the correction applied to the timer period
  uint32_t swap_us;                     // one tick that swaps: interrupt read plus retune, timed once
  uint32_t guard;                       // sleeps that found the AGC lock-up guard cleared and set it again
};
bool coreUlpAvailable();
bool coreUlpHopsOn();                  // available and not turned off with `set radio2.ulp off`
// Sleeps until a finished packet, the timer or 1 s, the ULP hopping meanwhile; false when the ULP could not take over.
bool coreUlpHopSleep(const uint32_t visit_us[2], uint32_t left_us);
// Replaces the forced light sleep with a caller's wait (portal: the power manager sleeps, BLE stays up); null restores it.
typedef void (*CoreUlpWaiter)(uint32_t max_us);
void coreUlpSetWaiter(CoreUlpWaiter waiter, uint32_t max_us);   // max_us: longest session (0: 1 s)
bool coreUlpHopStopped();              // the ULP halted on a finished packet, so the waiter should return
const CoreUlpStats& coreUlpStats();
bool coreUlpCli(char* command, char* reply);
// One ULP: its user for the coming sleep takes it and gives it back on waking.
enum { CORE_ULP_HOPS = 1, CORE_ULP_FEM = 2 };
bool coreUlpTake(uint8_t owner);
void coreUlpGive(uint8_t owner);

void coreAgcReset();
void coreBeforeDeepSleep();
// Boards flagged MOBMESH_NRF52_DCDC switch the nRF52840's REG1 regulator to DC-DC; no-op elsewhere.
void coreBeforeRadioInit();

// SX1262 AGC lock-up guard: b5 sets 0x08B5 bit 0 (upstream's), a3 keeps only bit 0 of 0x08A3 (ST's); never both on.
enum CoreAgcGuard : uint8_t { CORE_AGC_GUARD_B5 = 1, CORE_AGC_GUARD_A3 = 2 };
#ifndef CORE_AGC_GUARD_DEFAULT
#define CORE_AGC_GUARD_DEFAULT CORE_AGC_GUARD_A3   // what a node that never ran `set radio.agc.guard` follows; flip here
#endif
#define CORE_AGC_REG_B5   0x08B5
#define CORE_AGC_REG_A3   0x08A3
#define CORE_AGC_A3_RESET 0x20   // 0x08A3 unpatched, as reset and every sleep leave it
#define CORE_AGC_A3_KEEP  0x01   // a3: 0x08A3 &= 0x01
struct CoreAgcGuardRegs { uint8_t b5, a3; };
bool coreAgcGuardAvailable();   // an SX1262 whose build uses the guard
bool coreAgcGuardIsOn(CoreAgcGuard guard, CoreAgcGuardRegs regs);   // a3: 0x08A3 masked and 0x08B5 bit 0 clear; b5: bit 0 set and 0x08A3 unpatched
CoreAgcGuardRegs coreAgcGuardFixed(CoreAgcGuard guard, CoreAgcGuardRegs regs);   // the register values the guard needs
const char* coreAgcGuardName(CoreAgcGuard guard);
uint8_t coreAgcGuardStored();   // 0 = following CORE_AGC_GUARD_DEFAULT, else the explicit choice
CoreAgcGuard coreAgcGuardSelected();   // b5 wherever coreAgcGuardAvailable() is false
void coreAgcGuardSelect(uint8_t stored);   // 0 follows the default; the radio gets it at the next apply or poll
uint16_t coreAgcGuardRegister();   // the selected guard's register, kept through a warm sleep
bool coreAgcGuardRead(CoreAgcGuardRegs* regs, uint8_t state[2]);   // both guard registers and 0x08BF (08 12 = receiver locked); false off SX126x
bool coreAgcGuardApply();   // only with the radio awake (standby or continuous receive); true when the selected guard was found off
void coreAgcGuardPoll();    // applies a switch on the first pass with the radio awake and idle
bool coreAgcGuardCli(char* command, char* reply);   // get/set radio.agc.guard
