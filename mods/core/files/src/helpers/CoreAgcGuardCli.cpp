#include <stdio.h>
#include <string.h>
#include <helpers/ConfigSerializer.h>
#include <helpers/CoreIntegration.h>
#include <helpers/ModFS.h>

#define AGC_GUARD_PATH "/core_agc.json"

// Only an explicit `set` is stored, so a node that never chose follows CORE_AGC_GUARD_DEFAULT across upgrades; 0 = follow it.
class AgcGuardConfig : public ConfigSerializer {
public:
  uint8_t agc_guard = 0;
protected:
  void structure() override { def("agc_guard", agc_guard); }
};

#if !defined(MOBMESH_PORTAL)
static bool load(uint8_t* out) {
  *out = 0;
  if (!ModFS.begin(true) || !ModFS.exists(AGC_GUARD_PATH)) return false;
  File f = ModFS.open(AGC_GUARD_PATH, "r");
  if (!f) return false;
  AgcGuardConfig c;
  c.loadSerial(f);
  f.close();
  *out = c.agc_guard;
  return true;
}

static bool save(uint8_t value) {
  if (!ModFS.begin(true)) return false;
  if (value == 0) return !ModFS.exists(AGC_GUARD_PATH) || ModFS.remove(AGC_GUARD_PATH);   // back to the default: nothing stored
  AgcGuardConfig c;
  c.agc_guard = value;
  File f = ModFS.open(AGC_GUARD_PATH, "w", true);
  if (!f) return false;
  const bool ok = c.saveSerial(f);
  f.close();
  return ok;
}
#endif

// After radio init, with the radio in standby: the stored choice (the portal sets its own from its prefs).
void modAgcGuardInit() {
  uint8_t value = 0;
#if !defined(MOBMESH_PORTAL)
  load(&value);
#endif
  coreAgcGuardSelect(value);
  coreAgcGuardApply();
}

bool coreAgcGuardCli(char* command, char* reply) {
  const bool is_get = strcmp(command, "get radio.agc.guard") == 0;
  const bool is_set = strncmp(command, "set radio.agc.guard", 19) == 0 && (command[19] == ' ' || command[19] == 0);
  if (!is_get && !is_set) return false;
  if (!coreAgcGuardAvailable()) {
    strcpy(reply, "ERR: radio.agc.guard needs an SX1262");
    return true;
  }
  if (is_get) {
    sprintf(reply, "> %s%s", coreAgcGuardName(coreAgcGuardSelected()), coreAgcGuardStored() ? "" : " (default)");
    return true;
  }
  const char* arg = command + 19;
  while (*arg == ' ') arg++;
  uint8_t value;
  if (strcmp(arg, "b5") == 0) value = CORE_AGC_GUARD_B5;
  else if (strcmp(arg, "a3") == 0) value = CORE_AGC_GUARD_A3;
  else if (strcmp(arg, "default") == 0) value = 0;
  else {
    strcpy(reply, "ERR: usage: set radio.agc.guard b5|a3|default");
    return true;
  }
#if !defined(MOBMESH_PORTAL)
  if (!save(value)) {
    strcpy(reply, "ERR: could not save");
    return true;
  }
#endif
  coreAgcGuardSelect(value);
  coreAgcGuardPoll();   // at once when the radio is awake and idle, else on a later pass
  strcpy(reply, "OK");
  return true;
}
