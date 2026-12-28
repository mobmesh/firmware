#include <helpers/CoreIntegration.h>

#include <stdio.h>
#include <string.h>
#include <helpers/ModFS.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

FakeFS ModFS;

// A fake SX1262: the two guard registers, the lock state, and a receiver that can be busy or duty-cycled.
static uint8_t b5, a3, lock_state[2];
static int writes, reads, resumes;
static bool on_air, regs_fail;
static int pause_answer;   // 1 while a duty-cycled radio's window opens
bool modRadioRegRead(uint16_t addr, uint8_t* out, size_t len) {
  reads++;
  if (regs_fail) return false;
  if (addr == CORE_AGC_REG_B5 && len == 1) *out = b5;
  else if (addr == CORE_AGC_REG_A3 && len == 1) *out = a3;
  else if (addr == 0x08BF && len == 2) memcpy(out, lock_state, 2);
  else return false;
  return true;
}
bool modRadioRegWrite(uint16_t addr, uint8_t value) {
  writes++;
  if (addr == CORE_AGC_REG_B5) b5 = value;
  else if (addr == CORE_AGC_REG_A3) a3 = value;
  else return false;
  if ((b5 & 0x01) && (a3 & ~CORE_AGC_A3_KEEP) == 0) printf("both guards on at once\n"), failures++;
  return true;
}
int16_t modRxMode(ModRxEvent event, PhysicalLayer*) {
  if (event == MOD_RX_PAUSE) return pause_answer;
  if (event == MOD_RX_RESUME) resumes++;
  return 0;
}
bool coreRadioOnAir() { return on_air; }
void modAgcGuardInit();

// Power-on: upstream's init has set 0x08B5 bit 0, and 0x08A3 holds its reset value.
static void chipReset() { b5 = 0x01; a3 = CORE_AGC_A3_RESET; writes = reads = resumes = 0; on_air = regs_fail = false; pause_answer = 0; }
[[maybe_unused]] static void warmSleep() { b5 = 0x00; a3 = CORE_AGC_A3_RESET; }   // sleep resets both

static const char* cli(const char* text) {
  static char reply[96];
  char command[64];
  snprintf(command, sizeof(command), "%s", text);
  reply[0] = 0;
  CHECK(coreAgcGuardCli(command, reply));
  return reply;
}

int main() {
#if defined(MOBMESH_HAS_SX1262)
  const CoreAgcGuard other = CORE_AGC_GUARD_DEFAULT == CORE_AGC_GUARD_B5 ? CORE_AGC_GUARD_A3 : CORE_AGC_GUARD_B5;

  // The predicates: a3 wants 0x08A3 masked and 0x08B5 bit 0 clear; b5 wants bit 0 set and 0x08A3 unpatched.
  CHECK(coreAgcGuardIsOn(CORE_AGC_GUARD_B5, {0x01, 0x20}) && !coreAgcGuardIsOn(CORE_AGC_GUARD_B5, {0x00, 0x20}));
  CHECK(!coreAgcGuardIsOn(CORE_AGC_GUARD_B5, {0x01, 0x00}));   // 0x08A3 still patched: not back at its unpatched value
  CHECK(coreAgcGuardIsOn(CORE_AGC_GUARD_A3, {0x00, 0x00}) && coreAgcGuardIsOn(CORE_AGC_GUARD_A3, {0x00, 0x01}));
  CHECK(!coreAgcGuardIsOn(CORE_AGC_GUARD_A3, {0x00, 0x20}));   // reverted after a sleep
  CHECK(!coreAgcGuardIsOn(CORE_AGC_GUARD_A3, {0x01, 0x00}));   // both on is not a3
  const CoreAgcGuardRegs fa3 = coreAgcGuardFixed(CORE_AGC_GUARD_A3, {0x81, 0x21});
  CHECK(fa3.b5 == 0x80 && fa3.a3 == 0x01);   // other bits of 0x08B5 kept, only bit 0 of 0x08A3 kept
  const CoreAgcGuardRegs fb5 = coreAgcGuardFixed(CORE_AGC_GUARD_B5, {0x80, 0x01});
  CHECK(fb5.b5 == 0x81 && fb5.a3 == 0x20);

  // A node that never ran set: nothing stored, follows the compiled default, says so, and boot writes no file.
  chipReset();
  modAgcGuardInit();
  CHECK(ModFS.files.empty());
  CHECK(coreAgcGuardStored() == 0 && coreAgcGuardSelected() == CORE_AGC_GUARD_DEFAULT);
  char want[32];
  snprintf(want, sizeof(want), "> %s (default)", coreAgcGuardName(CORE_AGC_GUARD_DEFAULT));
  CHECK(strcmp(cli("get radio.agc.guard"), want) == 0);
  // A default of b5 changes nothing at boot: upstream's init already set it, so only reads.
  if (CORE_AGC_GUARD_DEFAULT == CORE_AGC_GUARD_B5) CHECK(writes == 0 && b5 == 0x01 && a3 == 0x20);

  // A stored "unset" from an older build (0) also follows the default.
  ModFS.files["/core_agc.json"] = "agc_guard=0;";
  chipReset();
  modAgcGuardInit();
  CHECK(coreAgcGuardStored() == 0 && coreAgcGuardSelected() == CORE_AGC_GUARD_DEFAULT);
  ModFS.files.clear();

  // set a3 with the radio awake: stored, applied at once, 0x08B5 cleared before 0x08A3 is masked.
  chipReset();
  modAgcGuardInit();
  CHECK(strcmp(cli("set radio.agc.guard a3"), "OK") == 0);
  CHECK(ModFS.files["/core_agc.json"] == "agc_guard=2;");
  CHECK(b5 == 0x00 && a3 == 0x00 && coreAgcGuardRegister() == CORE_AGC_REG_A3);
  CHECK(strcmp(cli("get radio.agc.guard"), "> a3") == 0);

  // a3 selected, 0x08A3 reverted by a sleep: found off and restored as a3, never as b5.
  warmSleep();
  CHECK(coreAgcGuardApply());
  CHECK(b5 == 0x00 && a3 == 0x00);
  CHECK(!coreAgcGuardApply());   // on: nothing to do
  // an AGC reset: upstream sets 0x08B5 bit 0 after its warm sleep; the post-reset apply makes it a3 again
  warmSleep(); b5 |= 0x01;
  CHECK(coreAgcGuardApply() && b5 == 0x00 && a3 == 0x00);

  // Reboot keeps the explicit choice.
  chipReset();
  modAgcGuardInit();
  CHECK(coreAgcGuardSelected() == CORE_AGC_GUARD_A3 && b5 == 0x00 && a3 == 0x00);

  // set b5: 0x08A3 restored first, then bit 0 set; b5 selected with bit 0 off is restored as b5.
  CHECK(strcmp(cli("set radio.agc.guard b5"), "OK") == 0);
  CHECK(b5 == 0x01 && a3 == 0x20 && coreAgcGuardRegister() == CORE_AGC_REG_B5);
  CHECK(strcmp(cli("get radio.agc.guard"), "> b5") == 0 && ModFS.files["/core_agc.json"] == "agc_guard=1;");
  b5 = 0x00;
  CHECK(coreAgcGuardApply() && b5 == 0x01 && a3 == 0x20);

  // set default: the file goes, the default rules again, and a later default flip would reach this node.
  CHECK(strcmp(cli("set radio.agc.guard default"), "OK") == 0);
  CHECK(ModFS.files.empty() && coreAgcGuardStored() == 0 && coreAgcGuardSelected() == CORE_AGC_GUARD_DEFAULT);
  CHECK(strcmp(cli("get radio.agc.guard"), want) == 0);
  CHECK(coreAgcGuardIsOn(CORE_AGC_GUARD_DEFAULT, {b5, a3}));

  // A switch while the radio is busy waits for a pass where it is awake and idle; a duty-cycled radio opens a window first.
  chipReset();
  modAgcGuardInit();
  on_air = true;
  CHECK(strcmp(cli(other == CORE_AGC_GUARD_A3 ? "set radio.agc.guard a3" : "set radio.agc.guard b5"), "OK") == 0);
  const uint8_t b5_then = b5, a3_then = a3;
  coreAgcGuardPoll();
  CHECK(b5 == b5_then && a3 == a3_then && resumes == 0);   // nothing written while busy
  on_air = false; pause_answer = 1;
  coreAgcGuardPoll();
  CHECK(b5 == b5_then && a3 == a3_then);   // window still opening
  pause_answer = 0;
  coreAgcGuardPoll();
  CHECK(coreAgcGuardIsOn(other, {b5, a3}) && resumes == 1);
  const int writes_then = writes;
  coreAgcGuardPoll();
  CHECK(writes == writes_then);   // applied once, then idle

  // A switch mid-study: a check before the radio has it sees the new guard off, the next apply makes it on.
  CHECK(strcmp(cli("set radio.agc.guard a3"), "OK") == 0);
  CHECK(strcmp(cli("set radio.agc.guard b5"), "OK") == 0);
  CoreAgcGuardRegs regs;
  uint8_t state[2];
  on_air = true;   // the switch cannot land yet
  CHECK(strcmp(cli("set radio.agc.guard a3"), "OK") == 0);
  CHECK(coreAgcGuardRead(&regs, state) && !coreAgcGuardIsOn(coreAgcGuardSelected(), regs));   // judged as a3 at once
  CHECK(coreAgcGuardApply() && coreAgcGuardRead(&regs, state) && coreAgcGuardIsOn(CORE_AGC_GUARD_A3, regs));
  on_air = false;

  // Lock state read is the same for either guard.
  lock_state[0] = 0x08; lock_state[1] = 0x12;
  CHECK(coreAgcGuardRead(&regs, state) && state[0] == 0x08 && state[1] == 0x12);

  // Bad value and a failed save: nothing changes.
  CHECK(strcmp(cli("set radio.agc.guard c7"), "ERR: usage: set radio.agc.guard b5|a3|default") == 0);
  CHECK(coreAgcGuardSelected() == CORE_AGC_GUARD_A3);
  ModFS.fail_writes = true;
  CHECK(strcmp(cli("set radio.agc.guard b5"), "ERR: could not save") == 0 && coreAgcGuardSelected() == CORE_AGC_GUARD_A3);
  ModFS.fail_writes = false;

  // A register read that fails writes nothing.
  regs_fail = true; writes = 0;
  CHECK(!coreAgcGuardApply() && writes == 0);
  regs_fail = false;

  // Commands for other mods pass through.
  char other_cmd[] = "get radio.agc.guardx", reply[32] = {};
  CHECK(!coreAgcGuardCli(other_cmd, reply));
#else
  // Off SX1262: the setting answers as other SX1262-only settings do, and the guard is never written.
  chipReset();
  modAgcGuardInit();
  CHECK(writes == 0 && coreAgcGuardSelected() == CORE_AGC_GUARD_B5);
  CHECK(strcmp(cli("get radio.agc.guard"), "ERR: radio.agc.guard needs an SX1262") == 0);
  CHECK(strcmp(cli("set radio.agc.guard a3"), "ERR: radio.agc.guard needs an SX1262") == 0);
  CHECK(!coreAgcGuardApply() && writes == 0 && ModFS.files.empty());
#endif
  if (failures) printf("%d failures\n", failures);
  return failures ? 1 : 0;
}
