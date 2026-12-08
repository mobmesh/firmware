#pragma once
/*
 * MobMesh tether: the MeshCore companion commands a read-only client (MeshMapper) needs, answered by the tether itself.
 * No keys: channel slots are stored, nothing is decrypted or sent. Layouts follow upstream examples/companion_radio.
 */
#include <stdint.h>
#include <stddef.h>

namespace tether {

static const uint8_t COMPANION_CHANNELS = 8;
static const uint16_t COMPANION_MAX_FRAME = 172;   // upstream MAX_FRAME_SIZE

// Companion command and reply codes used here (upstream companion_radio numbering).
enum : uint8_t {
  CC_APP_START = 1, CC_SEND_CHANNEL_TXT = 3, CC_GET_TIME = 5, CC_SET_TIME = 6,
  CC_SYNC_NEXT = 10, CC_GET_BATTERY = 20, CC_DEVICE_QUERY = 22, CC_GET_CHANNEL = 31, CC_SET_CHANNEL = 32,
  CC_GET_STATS = 56,
  CR_OK = 0, CR_ERR = 1, CR_SELF_INFO = 5, CR_CURR_TIME = 9,
  CR_NO_MORE_MSGS = 10, CR_BATTERY = 12, CR_DEVICE_INFO = 13, CR_CHANNEL_INFO = 18, CR_STATS = 24,
  CP_LOG_RX_DATA = 0x88,
  CE_UNSUPPORTED = 1, CE_NOT_FOUND = 2, CE_ILLEGAL_ARG = 6,
};

// What the tether reports about itself; filled by the firmware on each command.
struct CompanionInfo {
  uint8_t pub_key[32];          // stable id, not a key: nothing is signed with it
  const char* name;
  int8_t tx_power;
  int8_t max_tx_power;
  uint32_t freq_khz;
  uint32_t bw_hz;
  uint8_t sf, cr;
  const char* build_date;       // up to 11 chars
  const char* manufacturer;     // board name as upstream reports it (MeshMapper matches it)
  const char* version;          // "v1.19.0"-style, so MeshMapper reads the noise floor
  int16_t noise_floor;
  int8_t last_rssi, last_snr4;  // snr x4
  uint16_t battery_mv;
  uint8_t path_hash_mode;       // 0 = 1-byte hops, 1 = 2-byte, 2 = 3-byte
};

struct CompanionChannel {
  char name[32];
  uint8_t secret[16];
};

// Per-tether state shared by every companion link.
struct CompanionState {
  CompanionChannel channels[COMPANION_CHANNELS];
  uint32_t epoch_base;          // epoch seconds at millis_base; 0 = never set
  uint32_t millis_base;
};

// The public key and name companion clients are shown, written by the owner's app; RAM only, gone after 2 hours.
static const uint32_t COMPANION_ID_TTL_MS = 2UL * 60UL * 60UL * 1000UL;
struct CompanionIdentity {
  bool set;
  uint8_t key[32];
  uint8_t path_hash_mode;
  char name[32];
  uint32_t written_ms;
};

// SetCompanionId payload: [key 32][path hash mode 0-2][name 0-31 bytes], or empty to clear. Returns 0 or an error code.
uint8_t companionIdSet(const uint8_t* data, uint16_t len, uint32_t now_ms, CompanionIdentity& id);

// True while the identity is set and younger than COMPANION_ID_TTL_MS; clears it once expired.
bool companionIdLive(CompanionIdentity& id, uint32_t now_ms);

// GetCompanionId answer: [seconds left u32][key 32][path hash mode][name], or [0,0,0,0] when none. Returns its length.
uint16_t companionIdGet(CompanionIdentity& id, uint32_t now_ms, uint8_t* out);

// Tracks whether a byte stream is inside a KISS frame (FEND 0xC0 opens; the next FEND after content closes).
struct KissEdge {
  bool open = false;
  bool content = false;
  void reset() { open = false; content = false; }
  void feed(const uint8_t* d, uint16_t len) {
    for (uint16_t i = 0; i < len; i++) {
      if (d[i] == 0xC0) {
        if (open && content) open = false;
        else open = true;
        content = false;
      } else if (open) {
        content = true;
      }
    }
  }
};

// One BLE write is a companion command when no KISS frame is half-received and it does not start with FEND.
inline bool companionWrite(const KissEdge& in, const uint8_t* d, uint16_t len) {
  return len > 0 && !in.open && d[0] != 0xC0;
}

// Answers one command frame into out (COMPANION_MAX_FRAME bytes). Returns the reply length.
uint16_t companionHandle(const uint8_t* cmd, uint16_t len, const CompanionInfo& info, CompanionState& st,
                         uint32_t now_ms, uint8_t* out);

// PUSH_CODE_LOG_RX_DATA for one received packet; 0 when it does not fit a frame.
uint16_t companionLogRx(int8_t snr4, int8_t rssi, const uint8_t* raw, uint16_t len, uint8_t* out);

}  // namespace tether
