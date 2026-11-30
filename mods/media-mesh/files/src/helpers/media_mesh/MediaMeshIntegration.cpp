#include <helpers/media_mesh/MediaMeshIntegration.h>

#include <Arduino.h>
#include <helpers/ModFS.h>
#include <helpers/CoreIntegration.h>
#include <helpers/ConfigSerializer.h>
#include <helpers/media_mesh/MediaMeshProfile.h>
#include <helpers/media_mesh/MediaMeshUlp.h>

#define PROFILE_PATH     "/rmedia.json"
#define REGION_NAME      "mediamesh"
#define SWITCH_START_US  5000UL
#define SWITCH_SAMPLES   16
#define DISCOVER_WANTS_TRAILER 0x02
#define WAKE_MARGIN_START_US 500UL
#define SLEEP_MIN_US     1000UL
#define STATUS_REPLY_MAX 160
#define IDLE_REST_MARGIN_US 1500UL
#define WAKE_SETTLE_US   300
#define SECOND_HOLD_SYM  128            // covers the longer preambles other dual-channel senders use

// Named keys: a file from an older build still loads, and any field it lacks keeps its default.
class ProfileFile : public ConfigSerializer {
  MmProfile& _p;
  uint8_t& _owned;
public:
  ProfileFile(MmProfile& p, uint8_t& owned) : _p(p), _owned(owned) { }
protected:
  void structure() override {
    def("mode", _p.mode);
    def("freq", _p.channel.freq);
    def("bw", _p.channel.bw);
    def("sf", _p.channel.sf);
    def("cr", _p.channel.cr);
    def("preamble", _p.preamble);
    def("region_owned", _owned);
  }
};

static MmProfile profile;
static uint8_t region_owned;            // this mod added the region, so only it may remove it
static MmTiming timing;
static MmChannel main_channel;
static bool booted;
static bool mounted;
static uint8_t visit_channel;
static uint32_t visit_at_us;
static uint32_t seen_gen;
static uint32_t switch_us = SWITCH_START_US;
static uint32_t switch_max_us;
static uint32_t switch_budget_max_us;
static uint64_t switch_total_us;
static uint32_t switch_count;
static uint32_t switch_errors;
static uint32_t wake_margin_us = WAKE_MARGIN_START_US;
static uint32_t sleep_count;
static uint32_t sleep_late_max_us;
static bool slept_since_hop;

static bool ensureMounted() {
  if (!mounted) mounted = ModFS.begin(true);
  return mounted;
}

static bool saveProfile() {
  if (!ensureMounted()) return false;
  File f = ModFS.open(PROFILE_PATH, "w", true);
  if (!f) return false;
  ProfileFile file(profile, region_owned);
  bool ok = file.saveSerial(f);
  f.close();
  return ok;
}

static void loadProfile() {
  memset(&profile, 0, sizeof(profile));
  region_owned = 0;
  if (!ensureMounted() || !ModFS.exists(PROFILE_PATH)) return;
  File f = ModFS.open(PROFILE_PATH, "r");
  if (!f) return;
  ProfileFile file(profile, region_owned);
  bool ok = file.loadSerial(f);
  f.close();
  if (!ok || !mmValid(profile)) {
    memset(&profile, 0, sizeof(profile));
    region_owned = 0;
  }
}

// The channel the node is on now: a live tempradio trial, else the saved radio settings.
static bool readMainChannel(MmChannel* out) {
  ModRadioValues v;
  if (modTempRadioGet(&v.freq, &v.bw, &v.sf, &v.cr) || modRadioPrefsGet(&v)) {
    out->freq = v.freq;
    out->bw = v.bw;
    out->sf = v.sf;
    out->cr = v.cr;
    return true;
  }
  return false;
}

#define ULP_MIN_TICK_US 2300
static bool ulp_hops;   // bench: `set radio2.ulp on` hands hopping to the ULP while the CPU sleeps

static void publish() {
  timing = mmTiming(main_channel, profile, switch_us);
  ModRadioChannel c0 = {main_channel.freq, main_channel.bw, main_channel.sf, main_channel.cr, timing.tx_preamble[0], 0};
  ModRadioChannel c1 = {profile.channel.freq, profile.channel.bw, profile.channel.sf, profile.channel.cr,
                        timing.tx_preamble[1], SECOND_HOLD_SYM};
  modRadioChannelsSet(c0, c1, profile.mode != MM_MODE_OFF, profile.mode == MM_MODE_RXTX);
}

// A main channel too close to the second one keeps the radio on main until it moves away.
static void holdIfOverlapping() {
  coreRadioChannelsHold(CORE_HOLD_OVERLAP, profile.mode != MM_MODE_OFF && mmOverlaps(main_channel, profile.channel));
}

static void boot() {
  booted = true;
  loadProfile();
  if (profile.mode == MM_MODE_OFF || !modRadioChannelsAvailable() || !readMainChannel(&main_channel)) {
    profile.mode = MM_MODE_OFF;
    return;
  }
  seen_gen = modRadioSettingsGen();
  holdIfOverlapping();
  publish();
  visit_at_us = micros();
}

// Radio parameters changed outside this mod (tempradio, try-settings, a scan's return): the radio is on main, so republish before any hop or send.
static void refresh() {
  uint32_t gen = modRadioSettingsGen();
  if (gen == seen_gen) return;
  seen_gen = gen;
  MmChannel live;
  if (readMainChannel(&live)) main_channel = live;
  holdIfOverlapping();
  publish();
}

// A hop straight after waking loses packets; the wait measurably prevents it, for reasons not yet understood.
static bool clearToHop() {
  if (slept_since_hop) {
    delayMicroseconds(WAKE_SETTLE_US);
    slept_since_hop = false;
  }
  return modRadioCanRetune();
}

// Runs every pass only while the second channel is on: a visit is a few milliseconds.
void mediaMeshLoop() {
  if (!booted) boot();
  if (profile.mode == MM_MODE_OFF) return;
  refresh();
  uint32_t now = micros();
  uint8_t channel = modRadioChannelNow();
  if (channel != visit_channel) {
    visit_channel = channel;
    visit_at_us = now;
  }
  if (coreRadioChannelsHeld()) {
    if (channel != 0 && modRadioCanRetune() && modRadioTune(0)) {
      visit_channel = 0;
      visit_at_us = micros();
    }
    return;
  }
  if (now - visit_at_us < timing.visit_us[channel] || !clearToHop()) return;

  // Timed from here: the radio is still listening during the check above.
  uint32_t tune_started = micros();
  bool ok = modRadioTune(channel ^ 1);
  uint32_t done = micros(), took = done - tune_started;
  if (!ok) switch_errors++;
  if (took > switch_max_us) switch_max_us = took;
  switch_total_us += took;
  // The first hop after setup takes the full receive path, so it does not set the budget.
  if (switch_count > 0 && took > switch_budget_max_us) switch_budget_max_us = took;
  visit_channel = modRadioChannelNow();
  visit_at_us = done;
  // The first hops measure this board's switch time, with the same 10% guard the published timing model uses.
  if (++switch_count == SWITCH_SAMPLES) {
    switch_us = switch_budget_max_us + switch_budget_max_us / 10;
    publish();
  }
}

// With power saving on: sleep through the visit, since the radio keeps listening; a packet found on waking holds the hop.
bool mediaMeshIdleSleep() {
  if (profile.mode == MM_MODE_OFF) return false;
  if (modBoardSleepInhibited()) {
    delay(1);
    return true;
  }
  // Held on main: no hops are due, so the board's own sleep applies.
  if (coreRadioChannelsHeld()) return visit_channel != 0;
  uint32_t visit = timing.visit_us[visit_channel], elapsed = micros() - visit_at_us;
  if (elapsed + wake_margin_us + SLEEP_MIN_US >= visit || !modRadioCanRetune()) return true;
  if (ulp_hops) {
    // The swapping tick stops listening while it runs, so each visit gets its cost added and rounds up: the radio listens at least the designed time.
    uint32_t swap = mmUlpStats().swap_us ? mmUlpStats().swap_us : 1500;
    uint32_t need0 = timing.visit_us[0] + swap, need1 = timing.visit_us[1] + swap;
    uint32_t tick = ULP_MIN_TICK_US, best_extra = UINT32_MAX;
    for (uint32_t t = ULP_MIN_TICK_US; t <= need0; t += 50) {
      uint32_t k0 = (need0 + t - 1) / t, k1 = (need1 + t - 1) / t;
      uint32_t extra = (k0 * t - need0) + (k1 * t - need1);
      if (extra < best_extra) { best_extra = extra; tick = t; }
    }
    uint32_t ticks0 = (need0 + tick - 1) / tick, ticks1 = (need1 + tick - 1) / tick, left_us = visit - elapsed;
    uint8_t left = (uint8_t)((left_us + tick - 1) / tick);
    // A preamble holds each channel as long as the CPU path does, through the sync word and header: 70 ms on main lost packets whose preamble was seen early.
    uint32_t hold0 = (modRadioChannelHoldMs(0) * 1000 + tick - 1) / tick, hold1 = (modRadioChannelHoldMs(1) * 1000 + tick - 1) / tick;
    if (mmUlpSleep(tick, (uint8_t)ticks0, ticks1 > 255 ? 255 : ticks1, left, hold0 > 255 ? 255 : hold0, hold1 > 255 ? 255 : hold1, 1000000UL)) {
      sleep_count++;
      slept_since_hop = true;
      visit_channel = modRadioChannelNow();
      visit_at_us = micros();
      return true;
    }
  }
  uint32_t want = visit - elapsed - wake_margin_us, started = micros();
  modBoardLightSleep(want);
  uint32_t slept = micros() - started;
  sleep_count++;
  slept_since_hop = true;
  if (slept > want) {
    uint32_t late = slept - want;
    if (late > sleep_late_max_us) sleep_late_max_us = late;
    if (late + late / 10 > wake_margin_us) wake_margin_us = late + late / 10;
  }
  return true;
}

// The rest can run past 1 ms, so it stops short of the end of a visit and never stretches it.
bool mediaMeshIdleRestAllowed() {
  if (profile.mode == MM_MODE_OFF || coreRadioChannelsHeld()) return true;
  return micros() - visit_at_us + IDLE_REST_MARGIN_US < timing.visit_us[visit_channel];
}

static void regionCommand(const char* command, char* rep) {
  char cmd[32];
  snprintf(cmd, sizeof(cmd), "%s", command);
  rep[0] = 0;
  modCliDispatch(0, cmd, rep);
}

// Adds the region only when it is missing, so an operator's own entry and its rules are never touched.
static bool claimRegion() {
  char rep[80];
  if (region_owned) return true;
  regionCommand("region get " REGION_NAME, rep);
  if (mmRegionReplyNames(rep, REGION_NAME)) return true;
  regionCommand("region put " REGION_NAME, rep);
  if (strncmp(rep, "OK", 2) != 0) return false;
  regionCommand("region save", rep);
  region_owned = 1;
  return true;
}

static void releaseRegion() {
  char rep[80];
  if (!region_owned) return;
  regionCommand("region remove " REGION_NAME, rep);
  regionCommand("region save", rep);
  region_owned = 0;
}

static void applySet(const char* text, char* reply) {
  MmProfile next;
  if (!modRadioChannelsAvailable()) {
    strcpy(reply, "ERR: radio2 needs an SX126x radio");
    return;
  }
  if (!mmParse(text, &next)) {
    strcpy(reply, "Error: use set radio2 off|mediamesh|mediamesh-range|f,bw,sf,cr,rx|rxtx[,preamble|auto]");
    return;
  }
  MmChannel live;
  if (next.mode != MM_MODE_OFF) {
    if (!readMainChannel(&live)) {
      strcpy(reply, "ERR: radio settings unavailable");
      return;
    }
    if (mmOverlaps(live, next.channel)) {
      strcpy(reply, "Error: overlaps the main channel");
      return;
    }
  }
  MmProfile previous = profile;
  uint8_t previous_owned = region_owned;
  bool region_ok = true;
  if (mmIsMediaMesh(next)) region_ok = claimRegion();
  else releaseRegion();
  profile = next;
  if (!saveProfile()) {
    profile = previous;
    region_owned = previous_owned;
    strcpy(reply, "ERR: could not save");
    return;
  }
  if (profile.mode == MM_MODE_OFF) {
    coreRadioChannelsHold(CORE_HOLD_OVERLAP, false);
    modRadioChannelsClear();
  } else {
    main_channel = live;
    seen_gen = modRadioSettingsGen();
    coreRadioChannelsHold(CORE_HOLD_OVERLAP, false);
    switch_count = 0;
    switch_max_us = 0;
    switch_budget_max_us = 0;
    switch_total_us = 0;
    switch_us = SWITCH_START_US;
    publish();
    visit_at_us = micros();
  }
  strcpy(reply, region_ok ? "OK" : "OK - " REGION_NAME " region not added");
}

static void formatStatus(char* reply) {
  if (profile.mode == MM_MODE_OFF) {
    strcpy(reply, "> off");
    return;
  }
  uint8_t held = coreRadioChannelsHeld();
  char state[24] = "";
  if (held) snprintf(state, sizeof(state), " held (%s)", coreRadioHoldText(held));
  // Open TAK reads the switch time from `budget=` and treats it as measured when ` ready` is present; the extras are last, so a long reply only loses those.
  snprintf(reply, STATUS_REPLY_MAX, "> %s%s; RX=%lu,%lu TX=%lu,%lu switches=%lu errors=%lu avg=%luus max=%luus preamble=%u,%u; test %s budget=%luus; visit=%lu,%luus sleeps=%lu late=%luus",
          profile.mode == MM_MODE_RX ? "rx" : "rxtx", state, (unsigned long)modRadioChannelRecv(0),
          (unsigned long)modRadioChannelRecv(1), (unsigned long)modRadioChannelSent(0),
          (unsigned long)modRadioChannelSent(1), (unsigned long)switch_count, (unsigned long)switch_errors,
          (unsigned long)(switch_count ? switch_total_us / switch_count : 0), (unsigned long)switch_max_us, timing.tx_preamble[0], timing.tx_preamble[1],
          switch_count >= SWITCH_SAMPLES ? "ready" : "pending", (unsigned long)switch_us,
          (unsigned long)timing.visit_us[0], (unsigned long)timing.visit_us[1], (unsigned long)sleep_count,
          (unsigned long)sleep_late_max_us);
}

bool mediaMeshHandleCli(const ModCliContext& context, char* command, char* reply) {
  (void)context;
  if (!booted) boot();
  if (strcmp(command, "set radio2.ulp on") == 0 || strcmp(command, "set radio2.ulp off") == 0) {
    ulp_hops = command[15] == 'o' && command[16] == 'n' && mmUlpAvailable();
    sprintf(reply, "OK ulp %s", ulp_hops ? "on" : "off");
    return true;
  }
  if (strcmp(command, "get radio2.ulp") == 0) {
    const MmUlpStats& u = mmUlpStats();
    sprintf(reply, "> %s; sleeps=%lu swaps=%lu holds=%lu wakes=%lu late=%lu fail=%lu err=0x%lx size=%lu rst=%d up=%lus tick=%luus corr=%luus swap=%luus guard=%lu", ulp_hops ? "on" : "off",
            (unsigned long)u.sleeps, (unsigned long)u.swaps, (unsigned long)u.holds, (unsigned long)u.wakes, (unsigned long)u.late,
            (unsigned long)u.fail, (unsigned long)u.load_err, (unsigned long)u.prog_size, (int)esp_reset_reason(), (unsigned long)(millis() / 1000),
            (unsigned long)u.tick_us, (unsigned long)u.overhead_us, (unsigned long)u.swap_us, (unsigned long)u.guard);
    return true;
  }
  if (strcmp(command, "get radio2") == 0) {
    mmFormat(profile, timing, reply, 160);
    return true;
  }
  if (strcmp(command, "get radio2.status") == 0) {
    formatStatus(reply);
    return true;
  }
  if (strcmp(command, "get radio2.cross") == 0 || strcmp(command, "get tempradio2") == 0) {
    strcpy(reply, "> off");
    return true;
  }
  if (strcmp(command, "get tx.reply") == 0) {
    strcpy(reply, "> auto");
    return true;
  }
  if (strcmp(command, "set radio2.cross off") == 0 || strcmp(command, "set tempradio2 off") == 0
      || strcmp(command, "set tx.reply auto") == 0) {
    strcpy(reply, "OK");
    return true;
  }
  if (strncmp(command, "set radio2.cross ", 17) == 0 || strncmp(command, "set tempradio2 ", 15) == 0
      || strncmp(command, "set tx.reply ", 13) == 0) {
    strcpy(reply, "Error: not supported");
    return true;
  }
  if (strncmp(command, "set radio2 ", 11) == 0) {
    applySet(command + 11, reply);
    return true;
  }
  return false;
}

size_t mediaMeshDiscoverTrailer(uint8_t request_flags, uint8_t* out) {
  if (!booted) boot();
  if (!(request_flags & DISCOVER_WANTS_TRAILER) || profile.mode == MM_MODE_OFF) return 0;
  mmTrailer(profile, out);
  return MM_TRAILER_LEN;
}
