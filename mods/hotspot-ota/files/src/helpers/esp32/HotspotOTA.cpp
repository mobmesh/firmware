#include "HotspotOTA.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <Update.h>
#include <SPIFFS.h>
#include <mbedtls/sha256.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_sntp.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <time.h>
#include <helpers/TxtDataHelpers.h>   // StrHelper lives here, no standalone StrHelper.h
#include <helpers/ModHooks.h>          // modClockSet()
#include <helpers/ModLateReply.h>      // results sent once the job ends
#include "RollbackGuard.h"             // probation state -- see start()
#include "OtaAutoPolicy.h"
#include "ProbationPolicy.h"
#include "OtaProgressPolicy.h"

// The OTA_WIFI_*, OTA_HTTP_*, OTA_WAN_* and PIN_HOTSPOT_PWR values are injected as build flags
// from variants/<board>/overrides.yaml, which carries each board's values and rationale.
#define OTA_WAN_CHECK_HOST       "google.com"   // 3rd-party host, distinct from the firmware host

// Level that powers the hotspot rail; a board with an active-low switch sets PIN_HOTSPOT_PWR_ON: 0.
#ifndef PIN_HOTSPOT_PWR_ON
#define PIN_HOTSPOT_PWR_ON HIGH
#endif
#define PIN_HOTSPOT_PWR_OFF (PIN_HOTSPOT_PWR_ON == HIGH ? LOW : HIGH)

// Neither target board has a battery-backed RTC, so the clock is always wrong after a reboot.
// Piggybacked on WiFi join to reuse the radio-on window OTA already paid for.
#define OTA_NTP_SERVER            "us.pool.ntp.org"   // regional zone -- lower latency on a blocking call
#define OTA_NTP_SERVER_FALLBACK   "pool.ntp.org"      // only tried if the regional zone doesn't answer
#define OTA_NTP_SYNC_TIMEOUT_MS   5000
#define OTA_NTP_SANITY_FLOOR      1700000000   // ~Nov 2023 -- rules out an unset/failed sync
#define OTA_WAN_VERIFY_ATTEMPTS   2
#define OTA_NTP_VERIFY_ATTEMPTS   2
#define OTA_WAN_RESTORE_ATTEMPTS  2
#define OTA_SURVEY_MODE_SETTLE_MS 150
#define OTA_SURVEY_TIMEOUT_MS     20000
#define OTA_SURVEY_EXPIRY_MS      120000

// Four UTF-8 bytes, not one, and it leads each row; two spaces hold the column for an open network.
#define OTA_SURVEY_LOCK           "\xf0\x9f\x94\x92"

// Each WPA2 session leaks ~158 B in the core's WiFi library; OTA_WPA2_SESSION_LIMIT comes per board from overrides.yaml.

// Keep referenced: --gc-sections drops an unreferenced build marker.
static const char OTA_MOD_MARKER[] = "H0TSP0T";   // must never change

// Layout 1 metadata is found by its trailing magic within the app descriptor's reserved tail.
#define OTA_META_OFFSET        208
#define OTA_META_LEN           80
#define OTA_META_MIN_BYTES     (OTA_META_OFFSET + OTA_META_LEN)   // decided in the first packet
#define OTA_IMAGE_DIGEST_LEN   32

static const char OTA_META_MAGIC[] = "MOBMESH";   // must never change -- 7 chars + its NUL
#define OTA_META_MAGIC_LEN   sizeof(OTA_META_MAGIC)   // includes the NUL: the field is 8 wide

// Numbering is permanent -- mods/bit-registry.md.
#define MOD_BIT_HOTSPOT_OTA   (1u << 1)

struct OtaMetadata {
  char upstream_version[13];
  char repo_sha[9];
  uint16_t board_id;
  uint8_t role_id;
  uint32_t mods;
};

// The 28 bytes before the magic are the layout 1 record. A relocated record is readable.
static bool parseMetadata(const uint8_t* block, OtaMetadata& out) {
  for (size_t offset = 0; offset + OTA_META_MAGIC_LEN <= OTA_META_LEN; ++offset) {
    if (memcmp(block + offset, OTA_META_MAGIC, OTA_META_MAGIC_LEN) != 0) continue;
    if (offset < 28 || block[offset - 1] != 1) continue;
    const uint8_t* record = block + offset - 28;
    memcpy(out.upstream_version, record, 12); out.upstream_version[12] = 0;
    memcpy(out.repo_sha, record + 12, 8); out.repo_sha[8] = 0;
    out.mods = (uint32_t)record[20] | ((uint32_t)record[21] << 8)
             | ((uint32_t)record[22] << 16) | ((uint32_t)record[23] << 24);
    out.board_id = (uint16_t)record[24] | ((uint16_t)record[25] << 8);
    out.role_id = record[26];
    if (out.board_id && out.role_id) return true;
  }
  return false;
}

// The same block from the partition this node booted, to compare against an incoming image.
static bool runningMetadata(OtaMetadata& out) {
  const esp_partition_t* running = esp_ota_get_running_partition();
  if (running == NULL) return false;
  uint8_t block[OTA_META_LEN];
  if (esp_partition_read(running, OTA_META_OFFSET, block, sizeof(block)) != ESP_OK) return false;
  return parseMetadata(block, out);
}

bool HotspotOTA::runningMetadata(char* version, char* sha, char* role) {
  OtaMetadata meta;
  if (!runningMetadata(meta)) return false;
  strcpy(version, meta.upstream_version);
  strcpy(sha, meta.repo_sha);
  snprintf(role, 25, "board %u / role %u", meta.board_id, meta.role_id);
  return true;
}

static bool marker_bypass = false;   // RAM-only, one-time

enum class OtaServiceState : uint8_t {
  Idle,
  Queued,
  PoweringOn,
  Joining,
  CheckingWan,
  Opening,
  Downloading,
  Verifying,
  Committing,
  Succeeded,
  Failed,
  Canceled,
  Done,
  WanComplete
};

enum class ServiceKind : uint8_t { None, Ota, WanVerify };
enum class WanResult : uint8_t { Unknown, WanFailed, NtpFailed, Verified, RestoreFault };

static const char* WAN_PATHS[] = {"/ota_wan0", "/ota_wan1"};
static const uint8_t WAN_RECORD_VERSION = 1;

struct __attribute__((packed)) WanRecord {
  char magic[4];
  uint8_t version;
  uint8_t result;
  uint8_t proven;
  uint8_t reserved;
  uint32_t sequence;
  uint8_t credentials[32];
  uint8_t digest[32];
};

struct WanRuntimeState {
  wifi_mode_t wifi_mode;
  bool power;
  bool connected;
  char ssid[32];
};

static_assert(sizeof(WanRecord) == 76, "WAN record layout changed");

static portMUX_TYPE service_mux = portMUX_INITIALIZER_UNLOCKED;
static OtaServiceState service_state = OtaServiceState::Idle;
static HotspotOtaConfig service_config;
static char service_result[MAX_TEXT_LEN] = {0};
static size_t service_written = 0;
static int service_total = -1;
static bool service_bypass_marker = false;
static bool service_cancel_requested = false;
static bool service_sleep_inhibited = false;
static bool survey_sleep_inhibited = false;
static void updateSleepInhibit() {
  portENTER_CRITICAL(&service_mux);
  modBoardInhibitSleep(service_sleep_inhibited || survey_sleep_inhibited);
  portEXIT_CRITICAL(&service_mux);
}

static void surveyInhibitSleep(bool inhibit) {
  portENTER_CRITICAL(&service_mux);
  survey_sleep_inhibited = inhibit;
  portEXIT_CRITICAL(&service_mux);
  updateSleepInhibit();
}

static uint32_t service_clock_epoch = 0;
static ServiceKind service_kind = ServiceKind::None;
static uint32_t service_run = 0;
static uint32_t wan_run_seq = 0;
static uint32_t wan_done_run = 0;
static WanResult service_wan_result = WanResult::Unknown;
static WanResult wan_done_result = WanResult::Unknown;
static uint32_t wan_done_ms = 0;
// Who started a verify or a survey, to hear its result when the job ends.
static ModReplyTarget verify_target, survey_target;
static bool verify_late = false, survey_late = false;
static char wan_done_text[MAX_TEXT_LEN] = {0};
// Who started an update from the CLI, to hear its start, progress tiers and end.
static ModReplyTarget update_target;
static bool update_follow = false, update_started_sent = false;
static uint8_t update_next_tier = 0;
static uint32_t update_last_ms = 0;
static bool reboot_armed = false;   // set once by a successful install
static uint32_t reboot_at_ms = 0;
#define OTA_PROGRESS_MIN_GAP_MS 15000UL
#define OTA_REBOOT_DELAY_MS     5000UL
#define OTA_VERIFY_RESULT_FRESH_MS 120000
static WanRuntimeState service_wan_initial;

// What an automatic run decided about the image it found; applied to the auto record by poll().
struct AutoOutcome {
  uint8_t result;
  uint8_t count;
  char version[13];
  char sha[9];
};
struct AutoSnapshot {
  uint8_t confirm;
  uint8_t candidate_count;
  char candidate_version[13];
  char candidate_sha[9];
  char rejected_version[13];
  char rejected_sha[9];
};
static bool service_automatic = false;
static bool service_nothing_to_do = false;   // the server's image was declined, which is not a failure
static bool service_auto_pending = false;
static AutoSnapshot service_auto_snapshot;
static AutoOutcome service_auto_outcome;

static void sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  mbedtls_sha256_update(&ctx, data, len);
  mbedtls_sha256_finish(&ctx, out);
  mbedtls_sha256_free(&ctx);
}

static void credentialDigest(const HotspotOtaConfig& cfg, uint8_t out[32]) {
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  mbedtls_sha256_update(&ctx, (const uint8_t*)cfg.ssid, strnlen(cfg.ssid, sizeof(cfg.ssid)));
  const uint8_t separator = 0;
  mbedtls_sha256_update(&ctx, &separator, 1);
  mbedtls_sha256_update(&ctx, (const uint8_t*)cfg.password,
                        strnlen(cfg.password, sizeof(cfg.password)));
  mbedtls_sha256_finish(&ctx, out);
  mbedtls_sha256_free(&ctx);
}

static bool wanRecordValid(const WanRecord& record) {
  if (memcmp(record.magic, "OWAN", 4) != 0 || record.version != WAN_RECORD_VERSION) return false;
  if (record.result > (uint8_t)WanResult::RestoreFault || record.proven > 1
      || record.reserved != 0) return false;
  uint8_t digest[32];
  sha256((const uint8_t*)&record, offsetof(WanRecord, digest), digest);
  return memcmp(digest, record.digest, sizeof(digest)) == 0;
}

static bool readWanSlot(uint8_t slot, WanRecord& record) {
  if (!SPIFFS.exists(WAN_PATHS[slot])) return false;
  File file = SPIFFS.open(WAN_PATHS[slot], "r");
  if (!file) return false;
  size_t read = file.read((uint8_t*)&record, sizeof(record));
  bool exact = read == sizeof(record) && !file.available();
  file.close();
  return exact && wanRecordValid(record);
}

static bool newerSequence(uint32_t left, uint32_t right) {
  return (int32_t)(left - right) > 0;
}

static bool loadWanRecord(WanRecord& record, int* selected = NULL) {
  WanRecord slots[2];
  bool valid0 = readWanSlot(0, slots[0]);
  bool valid1 = readWanSlot(1, slots[1]);
  if (!valid0 && !valid1) return false;
  int slot = !valid0 ? 1 : (!valid1 || newerSequence(slots[0].sequence, slots[1].sequence) ? 0 : 1);
  record = slots[slot];
  if (selected != NULL) *selected = slot;
  return true;
}

static WanRecord newWanRecord() {
  WanRecord record = {};
  memcpy(record.magic, "OWAN", 4);
  record.version = WAN_RECORD_VERSION;
  record.result = (uint8_t)WanResult::Unknown;
  return record;
}

static bool saveWanRecord(WanRecord record) {
  WanRecord current;
  int current_slot = -1;
  if (loadWanRecord(current, &current_slot)) record.sequence = current.sequence + 1;
  else record.sequence = 1;
  sha256((const uint8_t*)&record, offsetof(WanRecord, digest), record.digest);
  uint8_t target = current_slot < 0 ? 0 : 1 - current_slot;
  File file = SPIFFS.open(WAN_PATHS[target], "w");
  if (!file) return false;
  size_t written = file.write((const uint8_t*)&record, sizeof(record));
  file.close();
  WanRecord check;
  return written == sizeof(record) && readWanSlot(target, check)
         && check.sequence == record.sequence;
}

static const char* AUTO_PATHS[] = {"/ota_auto0", "/ota_auto1"};
static const uint8_t AUTO_RECORD_VERSION = 1;

struct __attribute__((packed)) AutoRecord {
  char magic[4];
  uint8_t version;
  uint8_t enabled;
  uint8_t interval_days;
  uint8_t confirm;
  uint32_t anchor;
  uint32_t last_check;
  uint8_t last_result;
  char candidate_version[13];
  char candidate_sha[9];
  uint8_t candidate_count;
  char rejected_version[13];
  char rejected_sha[9];
  char boot_version[13];
  char boot_sha[9];
  uint32_t sequence;
  uint8_t digest[32];
};

static_assert(sizeof(AutoRecord) == 120, "auto record layout changed");

static bool autoRecordValid(const AutoRecord& record) {
  if (memcmp(record.magic, "OAUT", 4) != 0 || record.version != AUTO_RECORD_VERSION) return false;
  uint8_t digest[32];
  sha256((const uint8_t*)&record, offsetof(AutoRecord, digest), digest);
  return memcmp(digest, record.digest, sizeof(digest)) == 0;
}

static bool readAutoSlot(uint8_t slot, AutoRecord& record) {
  if (!SPIFFS.exists(AUTO_PATHS[slot])) return false;
  File file = SPIFFS.open(AUTO_PATHS[slot], "r");
  if (!file) return false;
  size_t read = file.read((uint8_t*)&record, sizeof(record));
  bool exact = read == sizeof(record) && !file.available();
  file.close();
  return exact && autoRecordValid(record);
}

static bool loadAutoRecord(AutoRecord& record, int* selected = NULL) {
  AutoRecord slots[2];
  bool valid0 = readAutoSlot(0, slots[0]);
  bool valid1 = readAutoSlot(1, slots[1]);
  if (!valid0 && !valid1) return false;
  int slot = !valid0 ? 1 : (!valid1 || newerSequence(slots[0].sequence, slots[1].sequence) ? 0 : 1);
  record = slots[slot];
  if (selected != NULL) *selected = slot;
  return true;
}

static bool saveAutoRecord(AutoRecord& record) {
  AutoRecord current;
  int current_slot = -1;
  record.sequence = loadAutoRecord(current, &current_slot) ? current.sequence + 1 : 1;
  sha256((const uint8_t*)&record, offsetof(AutoRecord, digest), record.digest);
  uint8_t target = current_slot < 0 ? 0 : 1 - current_slot;
  File file = SPIFFS.open(AUTO_PATHS[target], "w");
  if (!file) return false;
  size_t written = file.write((const uint8_t*)&record, sizeof(record));
  file.close();
  AutoRecord check;
  return written == sizeof(record) && readAutoSlot(target, check)
         && check.sequence == record.sequence;
}

static bool recordMatches(const WanRecord& record, const HotspotOtaConfig& cfg) {
  uint8_t digest[32];
  credentialDigest(cfg, digest);
  return memcmp(digest, record.credentials, sizeof(digest)) == 0;
}

static bool serviceIsActive(OtaServiceState state) {
  return state >= OtaServiceState::Queued && state <= OtaServiceState::Committing;
}

static const char* serviceStateName(OtaServiceState state) {
  switch (state) {
    case OtaServiceState::Idle: return "idle";
    case OtaServiceState::Queued: return "queued";
    case OtaServiceState::PoweringOn: return "powering-on";
    case OtaServiceState::Joining: return "joining";
    case OtaServiceState::CheckingWan: return "checking-wan";
    case OtaServiceState::Opening: return "opening";
    case OtaServiceState::Downloading: return "downloading";
    case OtaServiceState::Verifying: return "verifying";
    case OtaServiceState::Committing: return "committing";
    case OtaServiceState::Succeeded: return "succeeded";
    case OtaServiceState::Failed: return "failed";
    case OtaServiceState::Canceled: return "canceled";
    case OtaServiceState::Done: return "done";
    case OtaServiceState::WanComplete: return "wan-complete";
  }
  return "unknown";
}

static void setServiceState(OtaServiceState state) {
  portENTER_CRITICAL(&service_mux);
  service_state = state;
  portEXIT_CRITICAL(&service_mux);
}

static void setServiceProgress(size_t written, int total) {
  portENTER_CRITICAL(&service_mux);
  service_written = written;
  service_total = total;
  portEXIT_CRITICAL(&service_mux);
}

static bool serviceCancelRequested() {
  portENTER_CRITICAL(&service_mux);
  bool requested = service_cancel_requested;
  portEXIT_CRITICAL(&service_mux);
  return requested;
}

static bool advanceServiceState(OtaServiceState state) {
  portENTER_CRITICAL(&service_mux);
  bool canceled = service_cancel_requested;
  if (!canceled) service_state = state;
  portEXIT_CRITICAL(&service_mux);
  return !canceled;
}

void HotspotOTA::setMarkerBypass(bool on) {
  marker_bypass = on;
}

// Collects just enough of the stream to read the metadata block, then stops caring.
struct HeaderInspector {
  uint8_t head[OTA_META_MIN_BYTES];
  size_t have = 0;

  void feed(const uint8_t* data, size_t n) {
    if (have >= sizeof(head)) return;
    size_t take = min(n, sizeof(head) - have);
    memcpy(head + have, data, take);
    have += take;
  }
  bool complete() const { return have >= sizeof(head); }
  bool read(OtaMetadata& out) const {
    return complete() && parseMetadata(head + OTA_META_OFFSET, out);
  }
};

// The image's own SHA-256 is its last 32 bytes, so hash with a 32-byte delay: at EOF the
// held bytes are the expected digest. Padding and the checksum byte are hashed like the rest.
struct TrailingDigest {
  mbedtls_sha256_context ctx;
  uint8_t hold[OTA_IMAGE_DIGEST_LEN];
  size_t held = 0;

  void begin() { mbedtls_sha256_init(&ctx); mbedtls_sha256_starts(&ctx, 0); }
  void release() { mbedtls_sha256_free(&ctx); }

  void feed(const uint8_t* data, size_t n) {
    size_t total = held + n;
    if (total <= sizeof(hold)) {           // still short of a full tail -- hash nothing yet
      memcpy(hold + held, data, n);
      held = total;
      return;
    }
    size_t flush = total - sizeof(hold);   // everything older than the last 32 bytes
    size_t from_hold = min(flush, held);
    if (from_hold > 0) {
      mbedtls_sha256_update(&ctx, hold, from_hold);
      memmove(hold, hold + from_hold, held - from_hold);
      held -= from_hold;
    }
    size_t from_data = flush - from_hold;
    if (from_data > 0) mbedtls_sha256_update(&ctx, data, from_data);
    memcpy(hold + held, data + from_data, n - from_data);
    held += n - from_data;
  }

  bool matches() {
    if (held != sizeof(hold)) return false;
    uint8_t digest[OTA_IMAGE_DIGEST_LEN];
    mbedtls_sha256_finish(&ctx, digest);
    return memcmp(digest, hold, sizeof(hold)) == 0;
  }
};

// Best-effort, never gates the caller; offsets are 0 because RTCClock's epoch is UTC. Bypasses
// the "time" command's cannot-go-backwards guard -- with no RTC there is nothing to go back from.
static bool syncNtpTime() {
  // Every SNTP call runs on the lwIP thread; configTime() stops and starts SNTP from this task.
  esp_sntp_stop();
  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  esp_sntp_setservername(0, OTA_NTP_SERVER);   // blocks until the queued calls above have run
  esp_sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
  esp_sntp_setservername(1, OTA_NTP_SERVER_FALLBACK);
  esp_sntp_init();
  uint32_t start = millis();
  bool synced = false;
  while (millis() - start < OTA_NTP_SYNC_TIMEOUT_MS) {
    if (esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
      synced = true;
      break;
    }
    delay(100);
  }
  esp_sntp_stop();   // no client outlives the call, so the next join has nothing to race
  time_t now;
  time(&now);
  if (synced && now > OTA_NTP_SANITY_FLOOR) {
    portENTER_CRITICAL(&service_mux);
    service_clock_epoch = (uint32_t)now;
    portEXIT_CRITICAL(&service_mux);
    return true;
  }
  return false;
}

static uint16_t wpa2_sessions = 0;   // WPA2 associations this boot; open networks do not leak
static bool session_ended = false;  // set when WiFi is switched off, read by poll()

// Last disconnect reason from the WiFi driver, so a failed join can say why.
static volatile uint8_t join_reason = 0;
static volatile int8_t join_rssi = 0;   // AP signal at that disconnect; tells weak signal from a wrong password
static void onStaDisconnected(arduino_event_t* event) {
  join_reason = event->event_info.wifi_sta_disconnected.reason;
  join_rssi = event->event_info.wifi_sta_disconnected.rssi;
}

// Folds driver reasons into five short words; the reference docs explain each.
static const char* joinFailure(bool start_failed, uint8_t reason, wl_status_t status) {
  if (start_failed) return "start failed";
  switch (reason) {
    case WIFI_REASON_NO_AP_FOUND: return "not found";
    case WIFI_REASON_AUTH_FAIL: case WIFI_REASON_AUTH_EXPIRE: case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT: case WIFI_REASON_802_1X_AUTH_FAILED: return "bad password";
    case WIFI_REASON_ASSOC_FAIL: case WIFI_REASON_CONNECTION_FAIL: return "refused";
  }
  return status == WL_NO_SSID_AVAIL ? "not found" : "timeout";
}

// The service is unattended and can be patient; wifiConnect() runs inline and must fail fast.
static bool joinWifiStation(const char* ssid, const char* pwd, char reply[], int max_attempts,
                            bool cancellable, bool sync_clock) {
  static bool reason_hooked = false;
  if (!reason_hooked) reason_hooked = WiFi.onEvent(onStaDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED) != 0;
  WiFi.mode(WIFI_STA);
  bool start_failed = false;
  wl_status_t last_status = WL_IDLE_STATUS;
  uint8_t last_reason = 0;
  int8_t last_rssi = 0;
  for (int attempt = 0; attempt < max_attempts; attempt++) {
    join_reason = 0;
    join_rssi = 0;
    start_failed = WiFi.begin(ssid, pwd) == WL_CONNECT_FAILED;
    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < OTA_WIFI_JOIN_ATTEMPT_TIMEOUT_MS) {
      if (cancellable && serviceCancelRequested()) {
        strcpy(reply, "ERR: canceled");
        WiFi.disconnect(true);
        return false;
      }
      delay(250);
    }
    if (WiFi.status() == WL_CONNECTED) {
      if (pwd[0] != 0 && wpa2_sessions < UINT16_MAX) wpa2_sessions++;
      if (sync_clock) syncNtpTime();
      return true;
    }
    last_status = WiFi.status();
    last_reason = join_reason;   // read before the disconnect below reports its own reason
    last_rssi = join_rssi;
    WiFi.disconnect(true);
    if (attempt < max_attempts - 1) {
      uint32_t retry_start = millis();
      while (millis() - retry_start < OTA_WIFI_JOIN_RETRY_DELAY_MS) {
        if (cancellable && serviceCancelRequested()) {
          strcpy(reply, "ERR: canceled");
          return false;
        }
        delay(100);
      }
    }
  }
  const char* why = joinFailure(start_failed, last_reason, last_status);
  if (start_failed || last_reason == 0) sprintf(reply, "ERR: WiFi %s", why);
  else if (last_rssi == 0) sprintf(reply, "ERR: WiFi %s (%u)", why, last_reason);
  else sprintf(reply, "ERR: WiFi %s (%u, %d dBm)", why, last_reason, last_rssi);
  return false;
}

// Checks the actual connected SSID, not just WL_CONNECTED -- a stale connection from an earlier
// `ota wan join` against different credentials must not be silently reused.
static bool alreadyConnectedTo(const HotspotOtaConfig& cfg) {
  return WiFi.status() == WL_CONNECTED && WiFi.SSID() == cfg.ssid;
}

// Advisory only; used to give a more specific error if a later step fails too.
static bool checkWanConnectivity(int max_attempts = OTA_WAN_CHECK_ATTEMPTS,
                                 bool cancellable = false) {
  IPAddress ip;
  for (int attempt = 0; attempt < max_attempts; attempt++) {
    if (cancellable && serviceCancelRequested()) return false;
    if (WiFi.hostByName(OTA_WAN_CHECK_HOST, ip)) return true;
    if (attempt < max_attempts - 1) {
      uint32_t retry_start = millis();
      while (millis() - retry_start < OTA_WAN_CHECK_RETRY_DELAY_MS) {
        if (cancellable && serviceCancelRequested()) return false;
        delay(100);
      }
    }
  }
  return false;
}

// Drops the transfer rather than draining it: this fires ~288 bytes in with the whole image
// outstanding, and draining costs the bandwidth the early check exists to save.
static void closeNow(HTTPClient& http) {
  WiFiClient* stream = http.getStreamPtr();
  if (stream != NULL) stream->stop();
  http.end();
}

// Drains then closes, BEFORE Update.abort() at every abort site -- hardware testing showed the
// order matters. Bounded by OTA_HTTP_TIMEOUT_MS, so a server that stops sending cannot hang it.
static void drainAndClose(HTTPClient& http) {
  WiFiClient* stream = http.getStreamPtr();
  uint8_t discard[512];
  uint32_t start = millis();
  while (http.connected() && millis() - start < OTA_HTTP_TIMEOUT_MS) {
    size_t avail = stream->available();
    if (!avail) { delay(1); continue; }
    int n = stream->readBytes(discard, min(avail, sizeof(discard)));
    if (n <= 0) break;
  }
  http.end();
}

static bool sameRelease(const OtaMetadata& meta, const char* version, const char* sha) {
  return version[0] != 0 && strcmp(meta.upstream_version, version) == 0 && strcmp(meta.repo_sha, sha) == 0;
}

static void noteAutoImage(const OtaMetadata& incoming, uint8_t result, uint8_t count) {
  service_auto_outcome.result = result;
  service_auto_outcome.count = count;
  StrHelper::strncpy(service_auto_outcome.version, incoming.upstream_version,
                     sizeof(service_auto_outcome.version));
  StrHelper::strncpy(service_auto_outcome.sha, incoming.repo_sha, sizeof(service_auto_outcome.sha));
}

// An automatic run installs only a release it has now seen `confirm` checks in a row.
static const char* autoRefusal(const OtaMetadata& incoming, char reply[]) {
  const AutoSnapshot& snap = service_auto_snapshot;
  if (sameRelease(incoming, snap.rejected_version, snap.rejected_sha)) {
    noteAutoImage(incoming, OTA_AUTO_REJECTED, 0);
    service_nothing_to_do = true;
    sprintf(reply, "skipped %s (%s) -- rolled back on this node", incoming.upstream_version,
            incoming.repo_sha);
    return reply;
  }
  bool same = sameRelease(incoming, snap.candidate_version, snap.candidate_sha);
  uint8_t count = otaAutoSighting(same, snap.candidate_count);
  if (count < snap.confirm) {
    noteAutoImage(incoming, OTA_AUTO_COUNTED, count);
    service_nothing_to_do = true;
    sprintf(reply, "counted %s (%s) %u of %u", incoming.upstream_version, incoming.repo_sha,
            (unsigned)count, (unsigned)snap.confirm);
    return reply;
  }
  noteAutoImage(incoming, OTA_AUTO_NONE, count);
  return NULL;
}

static bool runService(const HotspotOtaConfig& cfg, bool bypass_marker_check, bool automatic,
                       char reply[]) {
  if (cfg.ssid[0] == 0 || cfg.url[0] == 0) {
    strcpy(reply, "ERR: ota.wan.wifi not configured");
    return false;
  }

  setServiceState(OtaServiceState::PoweringOn);
  pinMode(PIN_HOTSPOT_PWR, OUTPUT);
  digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_ON);   // must stay on throughout -- load switch, not a latch

  if (!alreadyConnectedTo(cfg)) {
    setServiceState(OtaServiceState::Joining);
    if (!joinWifiStation(cfg.ssid, cfg.password, reply, OTA_WIFI_JOIN_MAX_ATTEMPTS, true, true)) {
      digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
      return false;
    }
  }

  setServiceState(OtaServiceState::CheckingWan);
  bool wan_ok = checkWanConnectivity(OTA_WAN_CHECK_ATTEMPTS, true);
  if (serviceCancelRequested()) {
    strcpy(reply, "ERR: canceled");
    digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
    WiFi.disconnect(true);
    return false;
  }

  setServiceState(OtaServiceState::Opening);
  HTTPClient http;
  http.setReuse(false);   // end() must close the socket: a kept-alive one closed by the destructor after WiFi is down crashes in lwip
  http.setTimeout(OTA_HTTP_TIMEOUT_MS);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);   // GitHub release URLs 302 to a presigned link
  if (!http.begin(cfg.url)) {
    strcpy(reply, "ERR: could not open URL");
    digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
    WiFi.disconnect(true);
    return false;
  }

  int code = http.GET();
  if (serviceCancelRequested()) {
    strcpy(reply, "ERR: canceled");
    closeNow(http);
    digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
    WiFi.disconnect(true);
    return false;
  }
  if (code != HTTP_CODE_OK) {
    if (!wan_ok) {
      strcpy(reply, "ERR: WiFi joined but no WAN connectivity");
    } else {
      sprintf(reply, "ERR: HTTP GET failed (%d)", code);
    }
    closeNow(http);
    digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
    WiFi.disconnect(true);
    return false;
  }

  int len = http.getSize();   // -1 if no Content-Length
  if (!Update.begin(len > 0 ? (size_t)len : UPDATE_SIZE_UNKNOWN, U_FLASH)) {
    strcpy(reply, "ERR: Update.begin failed");
    closeNow(http);
    digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
    WiFi.disconnect(true);
    return false;
  }

  TrailingDigest trailing;
  trailing.begin();
  HeaderInspector header;
  bool header_judged = false;

  setServiceProgress(0, len);
  setServiceState(OtaServiceState::Downloading);
  WiFiClient* stream = http.getStreamPtr();
  uint8_t buf[1024];
  int written = 0;
  uint32_t last_progress = millis();
  while (http.connected() && (len < 0 || written < len)) {
    if (serviceCancelRequested()) {
      strcpy(reply, "ERR: canceled");
      closeNow(http);
      Update.abort();
      trailing.release();
      digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
      WiFi.disconnect(true);
      return false;
    }
    size_t avail = stream->available();
    if (!avail) {
      if (millis() - last_progress >= OTA_HTTP_TIMEOUT_MS) {
        strcpy(reply, "ERR: download stalled");
        closeNow(http);
        Update.abort();
        trailing.release();
        digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
        WiFi.disconnect(true);
        return false;
      }
      delay(1);
      continue;
    }
    int n = stream->readBytes(buf, min(avail, sizeof(buf)));
    if (n <= 0) break;
    last_progress = millis();
    if (Update.write(buf, n) != (size_t)n) {
      strcpy(reply, "ERR: flash write failed");
      drainAndClose(http);   // network torn down before touching Update state -- see drainAndClose()
      Update.abort();
      trailing.release();
      digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
      WiFi.disconnect(true);
      return false;
    }
    trailing.feed(buf, n);
    header.feed(buf, n);
    written += n;
    setServiceProgress(written, len);

    // Decided in the first packet: a foreign stream costs ~288 bytes, not 64 KB.
    if (!header_judged && header.complete()) {
      header_judged = true;
      OtaMetadata incoming;
      OtaMetadata running;
      const char* refusal = NULL;

      if (!header.read(incoming)) {
        if (!bypass_marker_check) {
          sprintf(reply, "ERR: no %s metadata -- not a build of this project", OTA_MOD_MARKER);
          refusal = reply;
        }
      } else if (!(incoming.mods & MOD_BIT_HOTSPOT_OTA) && !bypass_marker_check) {
        // A build of this project, but without the OTA mod -- flashing it strands this node.
        refusal = "ERR: image has no OTA support, would lose remote-update ability -- aborting";
      } else if (runningMetadata(running)) {
        if (running.board_id != incoming.board_id || running.role_id != incoming.role_id) {
          sprintf(reply, "ERR: image is for board %u/role %u, this node is board %u/role %u",
                  incoming.board_id, incoming.role_id, running.board_id, running.role_id);
          refusal = reply;
        } else if (!bypass_marker_check
                   && strcmp(running.upstream_version, incoming.upstream_version) == 0
                   && strcmp(running.repo_sha, incoming.repo_sha) == 0) {
          // `set ota.fw.marker` forces it through, for a re-flash over a corrupt partition.
          sprintf(reply, "already running %s (%s) -- nothing to do",
                  incoming.upstream_version, incoming.repo_sha);
          refusal = reply;
          service_nothing_to_do = true;
          if (automatic) noteAutoImage(incoming, OTA_AUTO_CURRENT, 0);
        }
      }
      if (refusal == NULL && automatic) refusal = autoRefusal(incoming, reply);

      if (refusal != NULL) {
        if (refusal != reply) strcpy(reply, refusal);
        closeNow(http);   // network torn down before touching Update state -- see drainAndClose()
        Update.abort();
        trailing.release();
        digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
        WiFi.disconnect(true);
        return false;
      }
    }
  }
  closeNow(http);

  if (!advanceServiceState(OtaServiceState::Verifying)) {
    strcpy(reply, "ERR: canceled");
    Update.abort();
    trailing.release();
    digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
    WiFi.disconnect(true);
    return false;
  }

  if (len > 0 && written != len) {
    strcpy(reply, "ERR: download incomplete");
    Update.abort();
    trailing.release();
    digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
    WiFi.disconnect(true);
    return false;
  }

  // An image shorter than the metadata block never reached the check inside the loop.
  if (!bypass_marker_check && !header_judged) {
    strcpy(reply, "ERR: not a hotspot ota build (truncated), would lose remote-update ability -- aborting");
    Update.abort();
    trailing.release();
    digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
    WiFi.disconnect(true);
    return false;
  }

  bool hash_ok = trailing.matches();
  trailing.release();
  if (!hash_ok) {
    strcpy(reply, "ERR: SHA-256 mismatch");
    Update.abort();
    digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
    WiFi.disconnect(true);
    return false;
  }

  // Hash verified and bytes are already in the inactive partition -- network dependency ends here.
  digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
  WiFi.disconnect(true);

  setServiceState(OtaServiceState::Committing);
  if (!Update.end(true)) {   // flips boot partition pointer
    strcpy(reply, "ERR: Update.end failed");
    return false;
  }

  HotspotOTA::noteInstall();
  strcpy(reply, "OK - update installed");
  return true;
}

static bool stopWifiRadio() {
  if (WiFi.getMode() & WIFI_MODE_STA) {
    WiFi.disconnect(false);
    delay(50);
  }
  bool stopped = WiFi.mode(WIFI_OFF);
  wifi_mode_t idf_mode;
  return stopped && WiFi.getMode() == WIFI_OFF &&
         esp_wifi_get_mode(&idf_mode) == ESP_ERR_WIFI_NOT_INIT;
}

static bool wanStateMatches(const WanRuntimeState& initial) {
  if (WiFi.getMode() != initial.wifi_mode) return false;
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected != initial.connected) return false;
  if (connected && WiFi.SSID() != initial.ssid) return false;
  return HotspotOTA::getPower() == initial.power;
}

static bool restoreWanState(const WanRuntimeState& initial, const HotspotOtaConfig& cfg) {
  bool wifi_ok = true;
  if (initial.connected) {
    if (strcmp(initial.ssid, cfg.ssid) != 0) {
      wifi_ok = false;
    } else if (!alreadyConnectedTo(cfg)) {
      char ignored[MAX_TEXT_LEN] = {0};
      wifi_ok = joinWifiStation(cfg.ssid, cfg.password, ignored,
                                OTA_WAN_RESTORE_ATTEMPTS, false, false);
    }
    if (wifi_ok) WiFi.mode(initial.wifi_mode);
  } else {
    if (initial.wifi_mode == WIFI_OFF) wifi_ok = stopWifiRadio();
    else {
      WiFi.disconnect(false);
      wifi_ok = WiFi.mode(initial.wifi_mode);
    }
  }

  pinMode(PIN_HOTSPOT_PWR, OUTPUT);
  digitalWrite(PIN_HOTSPOT_PWR, initial.power ? PIN_HOTSPOT_PWR_ON : PIN_HOTSPOT_PWR_OFF);
  delay(20);
  return wifi_ok && wanStateMatches(initial);
}

static bool runWanVerify(const HotspotOtaConfig& cfg, const WanRuntimeState& initial,
                         char reply[]) {
  WanRecord record;
  if (!loadWanRecord(record)) record = newWanRecord();
  if (!recordMatches(record, cfg)) {
    record.result = (uint8_t)WanResult::Unknown;
    record.proven = 0;
  }
  credentialDigest(cfg, record.credentials);

  pinMode(PIN_HOTSPOT_PWR, OUTPUT);
  digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_ON);

  bool joined = alreadyConnectedTo(cfg);
  char join_error[MAX_TEXT_LEN] = {0};
  if (!joined) {
    setServiceState(OtaServiceState::Joining);
    joined = joinWifiStation(cfg.ssid, cfg.password, join_error,
                             OTA_WIFI_JOIN_MAX_ATTEMPTS, false, false);
  }

  setServiceState(OtaServiceState::CheckingWan);
  bool wan_ok = joined && checkWanConnectivity(OTA_WAN_VERIFY_ATTEMPTS);
  bool ntp_ok = false;
  if (wan_ok) {
    setServiceState(OtaServiceState::Verifying);
    for (int attempt = 0; attempt < OTA_NTP_VERIFY_ATTEMPTS && !ntp_ok; attempt++) {
      ntp_ok = syncNtpTime();
    }
  }

  bool restored = restoreWanState(initial, cfg);
  if (!restored) {
    record.result = (uint8_t)WanResult::RestoreFault;
    portENTER_CRITICAL(&service_mux);
    service_wan_result = WanResult::RestoreFault;
    portEXIT_CRITICAL(&service_mux);
    saveWanRecord(record);
    strcpy(reply, "ERR: WAN state restore failed");
    return false;
  }

  record.result = (uint8_t)(!wan_ok ? WanResult::WanFailed
                                    : (!ntp_ok ? WanResult::NtpFailed : WanResult::Verified));
  if (wan_ok && ntp_ok) record.proven = 1;
  portENTER_CRITICAL(&service_mux);
  service_wan_result = (WanResult)record.result;
  portEXIT_CRITICAL(&service_mux);
  if (!saveWanRecord(record)) {
    strcpy(reply, "ERR: WAN health not saved");
    return false;
  }

  if (!joined) snprintf(reply, MAX_TEXT_LEN, "WAN failed: %s; NTP skipped; state restored",
                        join_error + 5);   // drops the "ERR: " prefix
  else if (!wan_ok) strcpy(reply, "WAN failed; NTP skipped; state restored");
  else if (!ntp_ok) strcpy(reply, "WAN OK; NTP failed; state restored");
  else strcpy(reply, "WAN OK; NTP OK; state restored");
  return wan_ok && ntp_ok;
}

static void serviceTaskMain(void*) {
  HotspotOtaConfig cfg;
  WanRuntimeState initial;
  bool bypass_marker_check;
  bool automatic;
  ServiceKind kind;

  portENTER_CRITICAL(&service_mux);
  cfg = service_config;
  initial = service_wan_initial;
  bypass_marker_check = service_bypass_marker;
  automatic = service_automatic;
  kind = service_kind;
  portEXIT_CRITICAL(&service_mux);

  char result[MAX_TEXT_LEN] = {0};
  bool ok;
  if (kind == ServiceKind::Ota) {
    ok = runService(cfg, bypass_marker_check, automatic, result);
    digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
    if (!stopWifiRadio() && !ok) strcpy(result, "ERR: WiFi shutdown failed; reboot to clear");
  } else if (kind == ServiceKind::WanVerify) {
    ok = runWanVerify(cfg, initial, result);
  } else {
    ok = false;
    strcpy(result, "ERR: invalid service");
  }

  portENTER_CRITICAL(&service_mux);
  StrHelper::strncpy(service_result, result, sizeof(service_result));
  if (kind == ServiceKind::Ota) {
    service_state = ok ? OtaServiceState::Succeeded
                       : service_cancel_requested ? OtaServiceState::Canceled
                       : service_nothing_to_do ? OtaServiceState::Done
                                               : OtaServiceState::Failed;
  } else {
    service_state = OtaServiceState::WanComplete;
  }
  portEXIT_CRITICAL(&service_mux);
  vTaskDelete(NULL);
}

static bool startService(const HotspotOtaConfig& cfg, const AutoSnapshot* automatic, char reply[]) {
  if (cfg.ssid[0] == 0 || cfg.url[0] == 0) {
    strcpy(reply, "ERR: ota.wan.wifi not configured");
    return false;
  }
  if (!modLoadAllowed()) {
    strcpy(reply, "ERR: battery low; hotspot not powered");
    return false;
  }
  // On probation the other slot holds the only known-good firmware; overwriting it trades a
  // recoverable bad update for a brick. The reply names the retry time, so it reads as a wait.
  RollbackGuard::ProbationState probation = RollbackGuard::probation();
  if (!probation.known) {
    strcpy(reply, "ERR: rollback state unavailable; OTA refused");
    return false;
  }
  if (probation.pending) {
    sprintf(reply, "ERR: firmware on probation; retry in %us", (unsigned)probation.remaining_secs);
    return false;
  }

  // An upstream `start ota` upload owns the same flash writer and the same inactive slot, and it
  // starts without this mod seeing it. Checked before claiming the service for ourselves.
  if (Update.isRunning()) {
    strcpy(reply, "ERR: an upload is already writing flash");
    return false;
  }

  portENTER_CRITICAL(&service_mux);
  bool busy = serviceIsActive(service_state) || service_state == OtaServiceState::Succeeded;
  if (!busy) {
    service_config = cfg;
    service_kind = ServiceKind::Ota;
    service_automatic = automatic != NULL;
    service_auto_pending = automatic != NULL;
    service_auto_outcome = {};
    service_nothing_to_do = false;
    if (automatic != NULL) service_auto_snapshot = *automatic;
    service_bypass_marker = automatic != NULL ? false : marker_bypass;
    if (automatic == NULL) marker_bypass = false;
    service_cancel_requested = false;
    service_written = 0;
    service_total = -1;
    service_result[0] = 0;
    service_state = OtaServiceState::Queued;
    service_sleep_inhibited = true;
  }
  portEXIT_CRITICAL(&service_mux);

  if (busy) {
    strcpy(reply, "ERR: OTA already active");
    return false;
  }

  updateSleepInhibit();
  BaseType_t created = xTaskCreate(serviceTaskMain, "wan-ota", 8192, NULL, 1, NULL);
  if (created != pdPASS) {
    portENTER_CRITICAL(&service_mux);
    service_state = OtaServiceState::Failed;
    service_kind = ServiceKind::None;
    service_auto_pending = false;
    strcpy(service_result, "ERR: could not start OTA task");
    service_sleep_inhibited = false;
    portEXIT_CRITICAL(&service_mux);
    updateSleepInhibit();
    strcpy(reply, "ERR: could not start OTA task");
    return false;
  }

  strcpy(reply, "OK - OTA queued");
  return true;
}

bool HotspotOTA::start(const HotspotOtaConfig& cfg, char reply[]) {
  return startService(cfg, NULL, reply);
}

bool HotspotOTA::cancel(char reply[]) {
  portENTER_CRITICAL(&service_mux);
  bool cancellable = service_kind == ServiceKind::Ota
                     && service_state >= OtaServiceState::Queued
                     && service_state <= OtaServiceState::Downloading;
  if (cancellable) service_cancel_requested = true;
  portEXIT_CRITICAL(&service_mux);

  strcpy(reply, cancellable ? "OK - cancel requested" : "ERR: OTA is not cancellable");
  return cancellable;
}

bool HotspotOTA::flashWriteInProgress() {
  return Update.isRunning();
}

bool HotspotOTA::isActive() {
  portENTER_CRITICAL(&service_mux);
  bool active = serviceIsActive(service_state) || service_state == OtaServiceState::Succeeded;
  portEXIT_CRITICAL(&service_mux);
  return active;
}

bool HotspotOTA::refuseWhileActive(char reply[]) {
  portENTER_CRITICAL(&service_mux);
  OtaServiceState state = service_state;
  ServiceKind kind = service_kind;
  portEXIT_CRITICAL(&service_mux);

  if (!serviceIsActive(state) && state != OtaServiceState::Succeeded) return false;

  // Verifying and Committing are not cancellable by design, and Succeeded is past the commit.
  bool cancellable = state >= OtaServiceState::Queued && state <= OtaServiceState::Downloading;
  if (kind != ServiceKind::Ota) {
    strcpy(reply, "ERR: WAN verification active; wait for it to finish");
  } else if (cancellable) {
    strcpy(reply, "ERR: OTA active; ota cancel first");
  } else {
    sprintf(reply, "ERR: OTA %s; wait for it to finish", serviceStateName(state));
  }
  return true;
}

void HotspotOTA::status(char reply[]) {
  OtaServiceState state;
  size_t written;
  int total;
  char result[MAX_TEXT_LEN];

  portENTER_CRITICAL(&service_mux);
  state = service_state;
  written = service_written;
  total = service_total;
  memcpy(result, service_result, sizeof(result));
  portEXIT_CRITICAL(&service_mux);

  if (state == OtaServiceState::Downloading) {
    if (total > 0) {
      snprintf(reply, MAX_TEXT_LEN, "> %s %u/%u", serviceStateName(state),
               (unsigned)written, (unsigned)total);
    } else {
      snprintf(reply, MAX_TEXT_LEN, "> %s %u bytes", serviceStateName(state), (unsigned)written);
    }
  } else if (result[0] != 0) {
    snprintf(reply, MAX_TEXT_LEN, "> %s: %s", serviceStateName(state), result);
  } else {
    snprintf(reply, MAX_TEXT_LEN, "> %s", serviceStateName(state));
  }
}

// One scan's worth of state. RAM only: rows are read straight from the scan API's result set, so
// nothing here survives a reboot and there is no second buffer to keep in step.
enum class SurveyState : uint8_t { Idle, Scanning, Ready, Failed };
static SurveyState survey_state = SurveyState::Idle;
static uint32_t survey_started_ms = 0;
static uint32_t survey_ready_ms = 0;
static int16_t survey_count = 0;
static bool survey_launch = false;   // scan accepted, started on the next loop pass

static void surveyForget() {
  survey_launch = false;
  WiFi.scanDelete();
  surveyInhibitSleep(false);
  survey_count = 0;
  survey_state = SurveyState::Idle;
}

static void surveyRelease() {
  surveyForget();
  WiFi.mode(WIFI_OFF);
}

static bool surveyStart(char reply[]) {
  wifi_mode_t mode = WiFi.getMode();
  if (mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA) {
    strcpy(reply, "ERR: WiFi access point active");
    return false;
  }
  if (WiFi.status() == WL_CONNECTED) {
    strcpy(reply, "ERR: station connected; ota wan leave first");
    return false;
  }
  if (HotspotOTA::isActive() || HotspotOTA::flashWriteInProgress()) {
    strcpy(reply, "ERR: OTA/WAN operation active");
    return false;
  }
  surveyInhibitSleep(true);
  WiFi.scanDelete();
  survey_state = SurveyState::Scanning;
  survey_launch = true;
  survey_count = 0;
  strcpy(reply, "OK - scanning");
  return true;
}

// Started from the loop, never inside a mesh command handler: a scan started there overran the WiFi scan timeout.
static bool surveyLaunch() {
  survey_launch = false;
  if (WiFi.getMode() != WIFI_STA) {
    WiFi.mode(WIFI_STA);
    delay(OTA_SURVEY_MODE_SETTLE_MS);
  }
  survey_started_ms = millis();
  return WiFi.scanNetworks(true) != WIFI_SCAN_FAILED;
}

// Rows are fitted by byte, never by character: the protected marker is four UTF-8 bytes and a split
// sequence would be dropped silently by every client checked.
static size_t surveyRow(int index, char* out, size_t capacity) {
  String ssid = WiFi.SSID(index);
  bool open_network = WiFi.encryptionType(index) == WIFI_AUTH_OPEN;
  char name[33] = {0};
  size_t at = 0;
  for (size_t i = 0; i < ssid.length() && at < sizeof(name) - 1; ++i) {
    // Unsigned, so a UTF-8 continuation byte is not read as negative and replaced.
    uint8_t c = (uint8_t)ssid[i];
    name[at++] = (c >= 0x20 && c != 0x7f) ? (char)c : '?';
  }
  // Storable length comes from the config field, not this display buffer: ssid[32] holds 31 plus a NUL.
  bool unstorable = ssid.length() > sizeof(HotspotOtaConfig::ssid) - 1;
  int written = snprintf(out, capacity, "%s %d %s %d dBm%s",
                         open_network ? "  " : OTA_SURVEY_LOCK, index, name, WiFi.RSSI(index),
                         unstorable ? " too long for set" : "");
  if (written < 0 || (size_t)written >= capacity) return 0;
  return (size_t)written;
}

static int surveyNext(int offset) {
  for (int index = offset; index < survey_count; ++index) {
    String ssid = WiFi.SSID(index);
    bool open = WiFi.encryptionType(index) == WIFI_AUTH_OPEN;
    bool duplicate = false;
    for (int other = 0; other < survey_count; ++other) {
      if (other == index || WiFi.SSID(other) != ssid ||
          (WiFi.encryptionType(other) == WIFI_AUTH_OPEN) != open) continue;
      if (WiFi.RSSI(other) > WiFi.RSSI(index) ||
          (WiFi.RSSI(other) == WiFi.RSSI(index) && other < index)) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) return index;
  }
  return survey_count;
}

static void surveyPage(uint8_t offset, char reply[], size_t capacity = MAX_TEXT_LEN) {
  if (surveyNext(offset) >= survey_count) {
    strcpy(reply, "ERR: page range");
    return;
  }
  size_t used = 0;
  reply[0] = 0;
  int index = surveyNext(offset);
  for (; index < survey_count; index = surveyNext(index + 1)) {
    char row[MAX_TEXT_LEN];
    size_t length = surveyRow(index, row, sizeof(row));
    if (length == 0) continue;
    size_t reserve = surveyNext(index + 1) < survey_count ? 10 : 1;
    if (used + 1 + length + reserve > capacity) break;
    reply[used++] = '\n';
    memcpy(reply + used, row, length + 1);
    used += length;
  }
  if (index < survey_count) snprintf(reply + used, capacity - used, "\nnext %d", index);
  else if (used == 0) strcpy(reply, "ERR: row too long to show");
}

// The first page, or the failure, to whoever started the scan; a late row holds at most 155 characters.
static void surveyLate() {
  if (!survey_late) return;
  survey_late = false;
  char text[156];
  if (survey_state == SurveyState::Failed) {
    strcpy(text, "ERR: scan failed");
    survey_state = SurveyState::Idle;
  } else if (survey_count == 0) {
    strcpy(text, "No networks found");
  } else {
    surveyPage(0, text, sizeof(text));
  }
  modReplyLate(survey_target, text, sizeof(text), 1);
}

void HotspotOTA::surveyPoll() {
  if (survey_state == SurveyState::Scanning && survey_launch) {
    if (!surveyLaunch()) {
      surveyRelease();
      survey_state = SurveyState::Failed;
      surveyLate();
    }
    return;
  }
  if (survey_state == SurveyState::Scanning) {
    int16_t result = WiFi.scanComplete();
    if (result == WIFI_SCAN_RUNNING) {
      if (millis() - survey_started_ms >= OTA_SURVEY_TIMEOUT_MS) {
        surveyRelease();
        survey_state = SurveyState::Failed;
        surveyLate();
      }
      return;
    }
    if (result == WIFI_SCAN_FAILED) {
      surveyRelease();
      survey_state = SurveyState::Failed;
      surveyLate();
      return;
    }
    survey_count = result;
    survey_ready_ms = millis();
    survey_state = SurveyState::Ready;
    WiFi.mode(WIFI_OFF);
    surveyInhibitSleep(false);
    surveyLate();
    return;
  }
  if (survey_state == SurveyState::Ready &&
      millis() - survey_ready_ms >= OTA_SURVEY_EXPIRY_MS) {
    surveyRelease();
  }
}

// A new scan answers at once and sends its first page when it ends.
static void surveyBegin(uint32_t sender_timestamp, char reply[]) {
  if (!surveyStart(reply)) return;
  survey_late = modReplyCapture(sender_timestamp, &survey_target);
  if (survey_late) strcpy(reply, "ok, scanning ~5s");
}

void HotspotOTA::survey(const char* argument, uint32_t sender_timestamp, char reply[]) {
  bool refresh = argument != nullptr && strcmp(argument, "refresh") == 0;
  if (refresh) {
    surveyForget();
    surveyBegin(sender_timestamp, reply);
    return;
  }
  uint8_t offset = 0;
  if (argument != nullptr && *argument != 0) {
    char* end;
    unsigned long value = strtoul(argument, &end, 10);
    while (*end == ' ') ++end;
    if (end == argument || *end != 0 || value > 255) {
      strcpy(reply, "ERR: syntax: ota wan survey [offset|refresh]");
      return;
    }
    offset = (uint8_t)value;
  }
  switch (survey_state) {
    case SurveyState::Scanning:
      strcpy(reply, "OK - scanning");
      return;
    case SurveyState::Failed:
      survey_state = SurveyState::Idle;
      strcpy(reply, "ERR: scan failed");
      return;
    case SurveyState::Ready:
      if (survey_count == 0) strcpy(reply, "No networks found");
      else surveyPage(offset, reply);
      return;
    case SurveyState::Idle:
      surveyBegin(sender_timestamp, reply);
      return;
  }
}

static void autoFinish(bool installed, const AutoOutcome& outcome);

bool HotspotOTA::followUpdate(uint32_t sender_timestamp) {
  update_follow = modReplyCapture(sender_timestamp, &update_target);
  update_started_sent = false;
  update_next_tier = 0;
  update_last_ms = millis();
  return update_follow;
}

// Sends the followed update's start, tier crossings and end, each in `get ota.status` wording.
static void updateFollowPoll(OtaServiceState state) {
  if (!update_follow) return;
  size_t written;
  int total;
  portENTER_CRITICAL(&service_mux);
  written = service_written;
  total = service_total;
  portEXIT_CRITICAL(&service_mux);
  bool ended = state == OtaServiceState::Succeeded || state == OtaServiceState::Failed
               || state == OtaServiceState::Canceled || state == OtaServiceState::Done;
  bool send = false;
  if (ended) {
    send = true;
    update_follow = false;
  } else if (state == OtaServiceState::Downloading && !update_started_sent) {
    send = update_started_sent = true;
  } else if (state == OtaServiceState::Downloading) {
    OtaProgressStep step = otaProgressStep((uint32_t)written, (int32_t)total, update_next_tier,
                                           millis() - update_last_ms, OTA_PROGRESS_MIN_GAP_MS);
    update_next_tier = step.next_tier;
    send = step.send;
  }
  if (!send) return;
  char text[MAX_TEXT_LEN + 24];
  HotspotOTA::status(text);
  if (state == OtaServiceState::Succeeded) strncat(text, "; rebooting in 5 s", sizeof(text) - strlen(text) - 1);
  modReplyLate(update_target, text, sizeof(text), 1);
  update_last_ms = millis();
}

void HotspotOTA::poll() {
  HotspotOTA::surveyPoll();
  OtaServiceState state;
  bool release_sleep = false;
  uint32_t clock_epoch;
  ServiceKind kind;
  bool auto_finished = false;
  AutoOutcome auto_outcome;

  portENTER_CRITICAL(&service_mux);
  state = service_state;
  kind = service_kind;
  clock_epoch = service_clock_epoch;
  service_clock_epoch = 0;
  if (service_auto_pending && (state == OtaServiceState::Succeeded || state == OtaServiceState::Failed
                               || state == OtaServiceState::Canceled || state == OtaServiceState::Done)) {
    service_auto_pending = false;
    auto_finished = true;
    auto_outcome = service_auto_outcome;
  }
  if (service_sleep_inhibited
      && (state == OtaServiceState::Failed || state == OtaServiceState::Canceled
          || state == OtaServiceState::Done || state == OtaServiceState::WanComplete)) {
    service_sleep_inhibited = false;
    service_kind = ServiceKind::None;
    release_sleep = true;
  }
  portEXIT_CRITICAL(&service_mux);

  if (clock_epoch != 0) modClockSet(clock_epoch);
  if (auto_finished) autoFinish(state == OtaServiceState::Succeeded, auto_outcome);
  if (release_sleep) updateSleepInhibit();
  if (release_sleep && kind == ServiceKind::WanVerify) {
    portENTER_CRITICAL(&service_mux);
    wan_done_run = service_run;
    wan_done_result = service_wan_result;
    memcpy(wan_done_text, service_result, sizeof(wan_done_text));
    portEXIT_CRITICAL(&service_mux);
    wan_done_ms = millis();
    if (verify_late) {
      verify_late = false;
      char text[156];
      snprintf(text, sizeof(text), "%s%s", wan_done_text, HotspotOTA::wanProven() ? " (proven)" : "");
      modReplyLate(verify_target, text, sizeof(text), 1);
    }
  }
  if (kind == ServiceKind::Ota) updateFollowPoll(state);
  if (release_sleep) session_ended = true;
  bool session_limit = false;
  if (session_ended && !HotspotOTA::isActive()) {
    session_ended = false;
    session_limit = WiFi.getMode() == WIFI_OFF && wpa2_sessions >= OTA_WPA2_SESSION_LIMIT;
  }
  // A fixed delay lets the admin's last message leave; nothing it waits on can hold the reboot back.
  if (state == OtaServiceState::Succeeded && !reboot_armed) {
    reboot_at_ms = millis();
    reboot_armed = true;
  }
  bool reboot_due = otaRebootDue(reboot_armed, reboot_at_ms, millis(), OTA_REBOOT_DELAY_MS);
  if (reboot_due || session_limit) {
    HotspotOTA::setPower(false);
    modBoardReboot();
  }
}

bool HotspotOTA::loadConfig(HotspotOtaConfig& cfg) {
  memset(&cfg, 0, sizeof(cfg));
  File f = SPIFFS.open("/ota_hotspot", "r");
  if (!f) return false;
  f.read((uint8_t*)&cfg, sizeof(cfg));
  f.close();
  return true;
}

bool HotspotOTA::saveConfig(const HotspotOtaConfig& cfg) {
  File f = SPIFFS.open("/ota_hotspot", "w");
  if (!f) return false;
  f.write((const uint8_t*)&cfg, sizeof(cfg));
  f.close();
  return true;
}

void HotspotOTA::setPower(bool on) {
  pinMode(PIN_HOTSPOT_PWR, OUTPUT);
  digitalWrite(PIN_HOTSPOT_PWR, on ? PIN_HOTSPOT_PWR_ON : PIN_HOTSPOT_PWR_OFF);
}

bool HotspotOTA::getPower() {
  // No pinMode() here -- reading shouldn't have side effects; digitalRead() works regardless.
  return digitalRead(PIN_HOTSPOT_PWR) == PIN_HOTSPOT_PWR_ON;
}

bool HotspotOTA::wifiConnect(char reply[]) {
  if (HotspotOTA::isActive()) {
    strcpy(reply, "ERR: OTA active");
    return false;
  }
  HotspotOtaConfig cfg;
  HotspotOTA::loadConfig(cfg);
  if (cfg.ssid[0] == 0) {
    strcpy(reply, "ERR: ota.wan.wifi not configured");
    return false;
  }
  if (!modLoadAllowed()) {
    strcpy(reply, "ERR: battery low; hotspot not powered");
    return false;
  }

  pinMode(PIN_HOTSPOT_PWR, OUTPUT);
  digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_ON);   // hotspot needs power before its AP exists to join

  if (!joinWifiStation(cfg.ssid, cfg.password, reply, OTA_DIAG_WIFI_JOIN_ATTEMPTS, false, true)) {
    bool stopped = stopWifiRadio();
    digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
    if (!stopped) strcpy(reply, "ERR: WiFi shutdown failed; reboot to clear");
    return false;
  }

  strcpy(reply, "OK - joined");
  return true;
}

bool HotspotOTA::wifiDisconnect() {
  if (HotspotOTA::isActive()) return false;
  bool stopped = stopWifiRadio();
  digitalWrite(PIN_HOTSPOT_PWR, PIN_HOTSPOT_PWR_OFF);
  session_ended = true;   // poll() acts after this command's reply has gone out
  return stopped;
}

void HotspotOTA::radioStatus(char reply[]) {
  wifi_mode_t mode = WiFi.getMode();
  wifi_mode_t idf_mode;
  esp_err_t idf = esp_wifi_get_mode(&idf_mode);
  const char* driver = idf == ESP_OK ? "yes" :
                       idf == ESP_ERR_WIFI_NOT_INIT ? "no" : "error";
  snprintf(reply, MAX_TEXT_LEN, "> wifi:%s driver:%s link:%s pwr:%s",
           mode == WIFI_OFF ? "off" : "on", driver,
           WiFi.status() == WL_CONNECTED ? "up" : "down",
           HotspotOTA::getPower() ? "on" : "off");
}

bool HotspotOTA::checkWan(char reply[]) {
  if (HotspotOTA::isActive()) {
    strcpy(reply, "ERR: OTA active");
    return false;
  }
  bool ok = checkWanConnectivity();
  strcpy(reply, ok ? "WAN OK" : "WAN ERR");
  return ok;
}

bool HotspotOTA::verifyWan(char reply[]) {
  if (Update.isRunning()) {
    strcpy(reply, "ERR: OTA upload in progress");
    return false;
  }

  HotspotOtaConfig cfg;
  HotspotOTA::loadConfig(cfg);
  if (cfg.ssid[0] == 0) {
    strcpy(reply, "ERR: ota.wan.wifi not configured");
    return false;
  }
  if (!modLoadAllowed()) {
    strcpy(reply, "ERR: battery low; hotspot not powered");
    return false;
  }

  wifi_mode_t mode = WiFi.getMode();
  if (mode == WIFI_MODE_AP || mode == WIFI_MODE_APSTA) {
    strcpy(reply, "ERR: WiFi access point active");
    return false;
  }
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected && WiFi.SSID() != cfg.ssid) {
    strcpy(reply, "ERR: connected WiFi cannot be restored");
    return false;
  }

  portENTER_CRITICAL(&service_mux);
  bool busy = serviceIsActive(service_state) || service_state == OtaServiceState::Succeeded;
  if (!busy) service_state = OtaServiceState::Queued;
  portEXIT_CRITICAL(&service_mux);
  if (busy) {
    strcpy(reply, "ERR: OTA/WAN operation active");
    return false;
  }

  WanRuntimeState initial = {mode, HotspotOTA::getPower(), connected, {0}};
  if (connected) StrHelper::strncpy(initial.ssid, WiFi.SSID().c_str(), sizeof(initial.ssid));

  portENTER_CRITICAL(&service_mux);
  service_config = cfg;
  service_wan_initial = initial;
  service_kind = ServiceKind::WanVerify;
  service_wan_result = WanResult::Unknown;
  if (++wan_run_seq == 0) wan_run_seq = 1;
  service_run = wan_run_seq;
  service_result[0] = 0;
  service_sleep_inhibited = true;
  portEXIT_CRITICAL(&service_mux);
  updateSleepInhibit();
  if (xTaskCreate(serviceTaskMain, "wan-verify", 8192, NULL, 1, NULL) != pdPASS) {
    portENTER_CRITICAL(&service_mux);
    service_state = OtaServiceState::Failed;
    service_kind = ServiceKind::None;
    service_sleep_inhibited = false;
    portEXIT_CRITICAL(&service_mux);
    updateSleepInhibit();
    strcpy(reply, "ERR: could not start WAN verification");
    return false;
  }

  strcpy(reply, "OK - WAN verification queued");
  return true;
}

// `ota wan verify [refresh]`: starts a check, or shows a result under two minutes old, as survey does.
void HotspotOTA::verifyCommand(bool refresh, uint32_t sender_timestamp, char reply[]) {
  portENTER_CRITICAL(&service_mux);
  bool running = service_kind == ServiceKind::WanVerify && serviceIsActive(service_state);
  portEXIT_CRITICAL(&service_mux);
  if (running) {
    strcpy(reply, "OK - verifying");
    return;
  }
  if (!refresh && wan_done_ms != 0 && millis() - wan_done_ms < OTA_VERIFY_RESULT_FRESH_MS
      && wan_done_text[0] != 0) {
    snprintf(reply, MAX_TEXT_LEN, "%s%s", wan_done_text, HotspotOTA::wanProven() ? " (proven)" : "");
    return;
  }
  if (!HotspotOTA::verifyWan(reply)) return;
  // The result follows as a late reply; a caller that cannot be found reads it with a second run instead.
  verify_late = modReplyCapture(sender_timestamp, &verify_target);
  strcpy(reply, verify_late ? "ok, verifying ~30s" : "OK - verifying");
}

static const char* wanResultName(WanResult result) {
  switch (result) {
    case WanResult::Unknown: return "UNKNOWN";
    case WanResult::WanFailed: return "WAN_0|NTP_0";
    case WanResult::NtpFailed: return "WAN_1|NTP_0";
    case WanResult::Verified: return "WAN_1|NTP_1";
    case WanResult::RestoreFault: return "RESTORE_FAULT";
  }
  return "UNKNOWN";
}

void HotspotOTA::wanHealth(char reply[]) {
  ServiceKind kind;
  OtaServiceState state;
  portENTER_CRITICAL(&service_mux);
  kind = service_kind;
  state = service_state;
  portEXIT_CRITICAL(&service_mux);
  if (kind == ServiceKind::WanVerify && serviceIsActive(state)) {
    strcpy(reply, "> checking");
    return;
  }

  HotspotOtaConfig cfg;
  HotspotOTA::loadConfig(cfg);
  WanRecord record;
  if (!loadWanRecord(record) || !recordMatches(record, cfg)) {
    strcpy(reply, "> latest=UNKNOWN proven=no");
    return;
  }
  snprintf(reply, MAX_TEXT_LEN, "> latest=%s proven=%s",
           wanResultName((WanResult)record.result), record.proven ? "yes" : "no");
}

bool HotspotOTA::wanProven() {
  HotspotOtaConfig cfg;
  HotspotOTA::loadConfig(cfg);
  WanRecord record;
  return loadWanRecord(record) && record.proven && recordMatches(record, cfg);
}

bool HotspotOTA::resetWanHealth() {
  if (HotspotOTA::isActive()) return false;
  HotspotOtaConfig cfg;
  HotspotOTA::loadConfig(cfg);
  WanRecord record = newWanRecord();
  credentialDigest(cfg, record.credentials);
  return saveWanRecord(record);
}

bool HotspotOTA::startWanVerify(uint32_t& run) {
  char reply[MAX_TEXT_LEN];
  if (!HotspotOTA::verifyWan(reply)) return false;
  portENTER_CRITICAL(&service_mux);
  run = service_run;
  portEXIT_CRITICAL(&service_mux);
  return true;
}

HotspotOTA::WanRun HotspotOTA::wanVerifyResult(uint32_t run) {
  portENTER_CRITICAL(&service_mux);
  uint32_t current = service_run;
  uint32_t done = wan_done_run;
  WanResult result = wan_done_result;
  portEXIT_CRITICAL(&service_mux);
  if (run == 0) return WanRun::Unknown;
  if (run == done) {
    switch (result) {
      case WanResult::WanFailed: return WanRun::WanFailed;
      case WanResult::NtpFailed: return WanRun::NtpFailed;
      case WanResult::Verified: return WanRun::Verified;
      case WanResult::RestoreFault: return WanRun::RestoreFault;
      default: return WanRun::Unknown;
    }
  }
  return run == current ? WanRun::Pending : WanRun::Unknown;
}

// --- Timed automatic updates (ota.wan.auto). Loop task only, so no locking. ---

#ifdef MOBMESH_BUILD_EPOCH
#define OTA_AUTO_BUILD_EPOCH ((uint32_t)MOBMESH_BUILD_EPOCH)
#else
#define OTA_AUTO_BUILD_EPOCH 0u
#endif
#define OTA_AUTO_TICK_MS 1000

static AutoRecord auto_record;
static bool auto_loaded = false;
static bool auto_blocked = false;
static uint32_t auto_tick_ms = 0;

static AutoRecord& autoRecord() {
  if (!auto_loaded) {
    if (!loadAutoRecord(auto_record)) {
      auto_record = {};
      memcpy(auto_record.magic, "OAUT", 4);
      auto_record.version = AUTO_RECORD_VERSION;
      auto_record.interval_days = OTA_AUTO_INTERVAL_DEF;
      auto_record.confirm = OTA_AUTO_CONFIRM_DEF;
    }
    auto_loaded = true;
  }
  return auto_record;
}

static void clearCandidate(AutoRecord& record) {
  record.candidate_version[0] = 0;
  record.candidate_sha[0] = 0;
  record.candidate_count = 0;
}

static void setRelease(char* version, char* sha, const char* new_version, const char* new_sha) {
  StrHelper::strncpy(version, new_version, 13);
  StrHelper::strncpy(sha, new_sha, 9);
}

static bool autoClockOk(uint32_t now) {
  return otaAutoClockBelievable(now, OTA_AUTO_BUILD_EPOCH);
}

static void autoRecordCheck(AutoRecord& record, uint8_t result, uint32_t now) {
  record.last_result = result;
  record.last_check = now;
  saveAutoRecord(record);
}

static void autoFinish(bool installed, const AutoOutcome& outcome) {
  AutoRecord& record = autoRecord();
  uint8_t result = outcome.result != OTA_AUTO_NONE ? outcome.result
                                                   : (installed ? OTA_AUTO_INSTALLED : OTA_AUTO_FAILED);
  if (result == OTA_AUTO_COUNTED || result == OTA_AUTO_INSTALLED) {
    setRelease(record.candidate_version, record.candidate_sha, outcome.version, outcome.sha);
    record.candidate_count = outcome.count;
  } else if (result == OTA_AUTO_CURRENT || result == OTA_AUTO_REJECTED) {
    clearCandidate(record);
  }
  record.last_result = result;
  saveAutoRecord(record);
}

void HotspotOTA::setAutoBlocked(bool blocked) {
  auto_blocked = blocked;
}

void HotspotOTA::autoTick(bool ap_busy) {
  if (millis() - auto_tick_ms < OTA_AUTO_TICK_MS) return;
  auto_tick_ms = millis();
  AutoRecord& record = autoRecord();
  if (!record.enabled) return;
  uint32_t now = modClockGet();
  if (!autoClockOk(now)) return;

  if (record.anchor == 0) {
    uint8_t key[32];
    if (!modPublisherKey(key)) return;
    record.anchor = now + otaAutoNodeOffset(key);
    saveAutoRecord(record);
    return;
  }
  if (now < otaAutoNextDue(record.anchor, record.interval_days, record.last_check, now)) return;

  if (auto_blocked) {
    autoRecordCheck(record, OTA_AUTO_SKIP_LOCK, now);
    return;
  }
  RollbackGuard::ProbationState probation = RollbackGuard::probation();
  if (ap_busy || HotspotOTA::isActive() || Update.isRunning() || survey_state != SurveyState::Idle
      || !probation.known || probation.pending) {
    autoRecordCheck(record, OTA_AUTO_SKIP_BUSY, now);
    return;
  }

  HotspotOtaConfig cfg;
  HotspotOTA::loadConfig(cfg);
  AutoSnapshot snap = {};
  snap.confirm = record.confirm;
  snap.candidate_count = record.candidate_count;
  setRelease(snap.candidate_version, snap.candidate_sha, record.candidate_version, record.candidate_sha);
  setRelease(snap.rejected_version, snap.rejected_sha, record.rejected_version, record.rejected_sha);
  char reply[MAX_TEXT_LEN];
  // Saved before the run, so a crash mid-download cannot fire it again straight after the reboot.
  autoRecordCheck(record, OTA_AUTO_FAILED, now);
  startService(cfg, &snap, reply);
}

// A release that rolled back for anything but a crash gets one retry: armed when an install commits.
#define SOFT_REJECT_PATH "/ota_soft_reject"
struct __attribute__((packed)) SoftReject {
  char version[13];
  char sha[9];
  uint8_t armed;
};

static bool readSoftReject(SoftReject& out) {
  if (!SPIFFS.exists(SOFT_REJECT_PATH)) return false;
  File f = SPIFFS.open(SOFT_REJECT_PATH, "r");
  if (!f) return false;
  bool ok = f.read((uint8_t*)&out, sizeof(out)) == sizeof(out);
  f.close();
  out.version[12] = 0;
  out.sha[8] = 0;
  return ok;
}

static void writeSoftReject(const SoftReject& value) {
  File f = SPIFFS.open(SOFT_REJECT_PATH, "w");
  if (!f) return;
  f.write((const uint8_t*)&value, sizeof(value));
  f.close();
}

static const char* goodPath() {
  const esp_partition_t* running = esp_ota_get_running_partition();
  return running != NULL && running->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1 ? "/ota_good_b" : "/ota_good_a";
}

bool HotspotOTA::runningIsKnownGood() {
  OtaMetadata running;
  if (!::runningMetadata(running) || !SPIFFS.exists(goodPath())) return false;
  File f = SPIFFS.open(goodPath(), "r");
  if (!f) return false;
  char good[22] = {0};
  bool ok = f.read((uint8_t*)good, sizeof(good)) == sizeof(good);
  f.close();
  good[12] = 0;
  good[21] = 0;
  return ok && sameRelease(running, good, good + 13);
}

void HotspotOTA::noteInstall() {
  RollbackGuard::noteInstall();
  SoftReject soft;
  if (readSoftReject(soft) && !soft.armed) {
    soft.armed = 1;
    writeSoftReject(soft);
  }
}

void HotspotOTA::onImageConfirmed() {
  OtaMetadata running;
  if (!::runningMetadata(running)) return;
  if (!HotspotOTA::runningIsKnownGood()) {
    char good[22] = {0};
    StrHelper::strncpy(good, running.upstream_version, 13);
    StrHelper::strncpy(good + 13, running.repo_sha, 9);
    File f = SPIFFS.open(goodPath(), "w");
    if (f) {
      f.write((const uint8_t*)good, sizeof(good));
      f.close();
    }
  }
  SoftReject soft;
  if (readSoftReject(soft) && sameRelease(running, soft.version, soft.sha)) SPIFFS.remove(SOFT_REJECT_PATH);
  AutoRecord& record = autoRecord();
  if (sameRelease(running, record.boot_version, record.boot_sha)) return;
  clearCandidate(record);
  if (sameRelease(running, record.rejected_version, record.rejected_sha)) {
    record.rejected_version[0] = 0;
    record.rejected_sha[0] = 0;
  }
  setRelease(record.boot_version, record.boot_sha, running.upstream_version, running.repo_sha);
  saveAutoRecord(record);
}

void HotspotOTA::onImageRejected(bool crash) {
  const esp_partition_t* other = esp_ota_get_next_update_partition(NULL);
  if (other == NULL) return;
  uint8_t block[OTA_META_LEN];
  OtaMetadata meta;
  if (esp_partition_read(other, OTA_META_OFFSET, block, sizeof(block)) != ESP_OK
      || !parseMetadata(block, meta)) return;
  AutoRecord& record = autoRecord();
  if (sameRelease(meta, record.rejected_version, record.rejected_sha)) return;
  SoftReject soft = {};
  bool known = readSoftReject(soft) && sameRelease(meta, soft.version, soft.sha);
  // The slot stays invalid across later boots; an unarmed record means this rollback was already counted.
  if (known && !soft.armed) return;
  RejectOutcome outcome = probationRejectOutcome(crash, known);
  if (outcome.reject) {
    setRelease(record.rejected_version, record.rejected_sha, meta.upstream_version, meta.repo_sha);
    if (SPIFFS.exists(SOFT_REJECT_PATH)) SPIFFS.remove(SOFT_REJECT_PATH);
  } else {
    soft = {};
    setRelease(soft.version, soft.sha, meta.upstream_version, meta.repo_sha);
    writeSoftReject(soft);
  }
  clearCandidate(record);
  saveAutoRecord(record);
}

static void formatUtc(uint32_t epoch, bool with_time, char* out, size_t len) {
  time_t t = (time_t)epoch;
  struct tm tm;
  gmtime_r(&t, &tm);
  strftime(out, len, with_time ? "%m-%d %H:%M UTC" : "%m-%d", &tm);
}

static void autoStatus(char reply[]) {
  AutoRecord& record = autoRecord();
  if (!record.enabled) {
    strcpy(reply, "> off");
    return;
  }
  if (record.anchor == 0 || !autoClockOk(modClockGet())) {
    strcpy(reply, "> on; waiting for clock");
    return;
  }
  portENTER_CRITICAL(&service_mux);
  bool checking = service_auto_pending;
  portEXIT_CRITICAL(&service_mux);
  if (checking) {
    strcpy(reply, "> on; checking");
    return;
  }
  char next[24];
  formatUtc(otaAutoNextDue(record.anchor, record.interval_days, record.last_check, modClockGet()), true, next,
            sizeof(next));
  if (record.candidate_count > 0 && record.last_result == OTA_AUTO_COUNTED) {
    snprintf(reply, MAX_TEXT_LEN, "> on; next %s; %s (%s) %u of %u", next,
             record.candidate_version, record.candidate_sha, (unsigned)record.candidate_count,
             (unsigned)record.confirm);
  } else if (record.last_result != OTA_AUTO_NONE) {
    char last[8];
    formatUtc(record.last_check, false, last, sizeof(last));
    snprintf(reply, MAX_TEXT_LEN, "> on; next %s; last %s %s", next, last,
             otaAutoResultName(record.last_result));
  } else {
    snprintf(reply, MAX_TEXT_LEN, "> on; next %s", next);
  }
}

static const char* ordinal(uint8_t n) {
  static char text[6];
  const char* suffix = (n % 100 >= 11 && n % 100 <= 13) ? "th"
                     : n % 10 == 1 ? "st" : n % 10 == 2 ? "nd" : n % 10 == 3 ? "rd" : "th";
  snprintf(text, sizeof(text), "%u%s", (unsigned)n, suffix);
  return text;
}

static void autoPlan(const AutoRecord& record, char reply[]) {
  if (record.anchor == 0) {
    snprintf(reply, MAX_TEXT_LEN,
             "OK - checks every %ud once the clock is set; installs on the %s check that finds a new release",
             (unsigned)record.interval_days, ordinal(record.confirm));
    return;
  }
  char at[8], first[8];
  uint32_t due = otaAutoNextDue(record.anchor, record.interval_days, record.last_check, modClockGet());
  time_t t = (time_t)due;
  struct tm tm;
  gmtime_r(&t, &tm);
  strftime(at, sizeof(at), "%H:%M", &tm);
  strftime(first, sizeof(first), "%m-%d", &tm);
  snprintf(reply, MAX_TEXT_LEN,
           "OK - checks every %ud at %s UTC, next %s; installs on the %s check that finds a new release",
           (unsigned)record.interval_days, at, first, ordinal(record.confirm));
}

bool HotspotOTA::autoSet(const char* key, const char* value, char reply[]) {
  AutoRecord& record = autoRecord();
  if (strcmp(key, "ota.wan.auto") == 0) {
    bool on = strcmp(value, "on") == 0;
    if (!on && strcmp(value, "off") != 0) {
      strcpy(reply, "ERR: expected on|off");
      return true;
    }
    if (on && !record.enabled && !HotspotOTA::wanProven()) {
      strcpy(reply, "ERR: WAN not proven; run ota wan verify first");
      return true;
    }
    if (on && !record.enabled) {
      uint32_t now = modClockGet();
      record.anchor = autoClockOk(now) ? now : 0;
      record.last_check = 0;
      record.last_result = OTA_AUTO_NONE;
    }
    record.enabled = on ? 1 : 0;
  } else if (strcmp(key, "ota.wan.auto.interval") == 0) {
    if (!otaAutoParseInterval(value, record.interval_days)) {
      sprintf(reply, "ERR: expected <%u-%u>d", OTA_AUTO_INTERVAL_MIN, OTA_AUTO_INTERVAL_MAX);
      return true;
    }
  } else if (strcmp(key, "ota.wan.auto.confirm") == 0) {
    if (!otaAutoParseConfirm(value, record.confirm)) {
      sprintf(reply, "ERR: expected %u-%u", OTA_AUTO_CONFIRM_MIN, OTA_AUTO_CONFIRM_MAX);
      return true;
    }
  } else {
    return false;
  }
  if (!saveAutoRecord(record)) {
    strcpy(reply, "ERR: could not save");
  } else if (record.enabled) {
    autoPlan(record, reply);
  } else {
    strcpy(reply, "OK");
  }
  return true;
}

bool HotspotOTA::autoGet(const char* key, char reply[]) {
  AutoRecord& record = autoRecord();
  if (strcmp(key, "ota.wan.auto") == 0) {
    sprintf(reply, "> %s", record.enabled ? "on" : "off");
  } else if (strcmp(key, "ota.wan.auto.interval") == 0) {
    sprintf(reply, "> %ud", (unsigned)record.interval_days);
  } else if (strcmp(key, "ota.wan.auto.confirm") == 0) {
    sprintf(reply, "> %u", (unsigned)record.confirm);
  } else if (strcmp(key, "ota.wan.auto.status") == 0) {
    autoStatus(reply);
  } else {
    return false;
  }
  return true;
}
