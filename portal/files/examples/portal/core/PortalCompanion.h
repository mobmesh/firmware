#pragma once
/*
 * MobMesh portal: the MeshCore companion commands a read-only client (MeshMapper) needs, answered by the portal itself.
 * No identity keys: channel slots are stored; channel sends are encrypted with the slot's channel key. Layouts follow upstream examples/companion_radio.
 */
#include <stdint.h>
#include <stddef.h>

namespace portal {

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
  CE_UNSUPPORTED = 1, CE_NOT_FOUND = 2, CE_TABLE_FULL = 3, CE_BAD_STATE = 4, CE_ILLEGAL_ARG = 6,
};

// What the portal reports about itself; filled by the firmware on each command.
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

// Crypto the firmware supplies, so this file stays host-testable.
struct CompanionCrypto {
  void (*sha256)(uint8_t out[32], const uint8_t* data, size_t len);
  int (*encrypt_then_mac)(const uint8_t key[16], uint8_t* dest, const uint8_t* src, int len);   // upstream Utils::encryptThenMAC output
};

// A channel message a companion client asked the portal to send, as raw packet bytes.
static const uint8_t COMPANION_MAX_TEXT = 160;   // upstream MAX_TEXT_LEN
struct CompanionTx {
  uint16_t len;                 // 0 = nothing to send
  uint8_t pkt[255];
};

// One companion session's channel slots and clock.
struct CompanionState {
  CompanionChannel channels[COMPANION_CHANNELS];
  uint32_t epoch_base;          // epoch seconds at millis_base; 0 = never set
  uint32_t millis_base;
};

// The public key and name a MobMesh link asks its phone's companion session to use (SetCompanionId); RAM only, kept until the link goes.
static const uint32_t COMPANION_ID_FOREVER = 0xFFFFFFFFUL;
struct CompanionIdentity {
  bool set;
  uint8_t key[32];
  uint8_t path_hash_mode;
  char name[32];
  uint32_t written_ms;
};

// SetCompanionId payload: [key 32][path hash mode 0-2][name 0-31 bytes], or empty to clear. Returns 0 or an error code.
uint8_t companionIdSet(const uint8_t* data, uint16_t len, uint32_t now_ms, CompanionIdentity& id);

// True while the identity is set.
bool companionIdLive(const CompanionIdentity& id);

// GetCompanionId answer: [COMPANION_ID_FOREVER u32][key 32][path hash mode][name], or [0,0,0,0] when none. Returns its length.
uint16_t companionIdGet(const CompanionIdentity& id, uint8_t* out);

// One Bluetooth slot's companion session: started by APP_START, which copies the identity of the MobMesh link on the same connection; ended by the connection ending or EndCompanion.
struct CompanionSession {
  bool active;
  CompanionIdentity id;         // copied at APP_START; later SetCompanionId writes never touch it
  CompanionState st;            // this session's own channel slots and clock
};

// One companion command on a slot: APP_START copies link_id (named fallback_name if unnamed) into a fresh session or fails CE_BAD_STATE without one; other commands but DEVICE_QUERY need a session.
uint16_t companionSessionHandle(const uint8_t* cmd, uint16_t len, CompanionInfo info, CompanionSession& s, const CompanionIdentity& link_id,
                                const char* fallback_name, uint32_t now_ms, uint8_t* out, const CompanionCrypto* crypto = nullptr, CompanionTx* tx = nullptr);

// EndCompanion [slot]: 0 when the session may end, else an error code. Any link may end its own slot's session; another slot's needs the owner (claimed and unlocked as for SetRadio).
uint8_t endCompanionCheck(const uint8_t* data, uint16_t len, int self, bool claimed, bool unlocked, bool has_session);

// Answers one command frame into out (COMPANION_MAX_FRAME bytes). Returns the reply length.
// A channel send fills tx when crypto and tx are given; without them sends stay unsupported.
uint16_t companionHandle(const uint8_t* cmd, uint16_t len, const CompanionInfo& info, CompanionState& st,
                         uint32_t now_ms, uint8_t* out, const CompanionCrypto* crypto = nullptr, CompanionTx* tx = nullptr);

// The key a channel slot sends with: derived from the name for '#' channels, the stored secret otherwise.
void companionChannelKey(const CompanionChannel& c, const CompanionCrypto& crypto, uint8_t key[16]);

// PUSH_CODE_LOG_RX_DATA for one received packet; 0 when it does not fit a frame.
uint16_t companionLogRx(int8_t snr4, int8_t rssi, const uint8_t* raw, uint16_t len, uint8_t* out);

}  // namespace portal
