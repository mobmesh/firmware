#pragma once
/*
 * MobMesh portal protocol additions and command policy (portable, host-tested).
 * Byte layouts: portal/docs/protocol.md.
 */
#include <stdint.h>
#include <stddef.h>

namespace portal {

// MobMesh SetHardware blocks 0x40-0x4F and 0x50-0x6F; answers are code | 0x80. 0x58-0x5A are in PortalLinks.h.
enum : uint8_t {
  CMD_SET_RX_SEQ       = 0x40,
  CMD_SET_AGC_GUARD    = 0x41,
  CMD_GET_AGC_GUARD    = 0x42,
  CMD_START_SCAN       = 0x50,
  CMD_STOP_SCAN        = 0x51,
  CMD_SET_COMPANION_ID = 0x52,
  CMD_GET_COMPANION_ID = 0x53,
  CMD_USB_CLAIM        = 0x54,
  CMD_BEEP             = 0x55,
  CMD_SET_LIGHT        = 0x56,
  CMD_GET_LIGHT        = 0x57,
  CMD_END_COMPANION    = 0x5B,
  CMD_SET_RXDC         = 0x5C,
  CMD_GET_RXDC         = 0x5D,
  CMD_SET_LOCATION     = 0x5E,
  CMD_GET_LOCATION     = 0x5F,
  CMD_SET_NETWORKS     = 0x60,
  CMD_GET_NETWORKS     = 0x61,
  CMD_GET_NETWORK_STATS = 0x62,
  CMD_SET_WIFI         = 0x63,
  CMD_GET_WIFI         = 0x64,
  CMD_GET_BUFFER_INFO  = 0x65,
  CMD_READ_BUFFER      = 0x66,
  CMD_SET_TIME         = 0x67,
  CMD_GET_CHALLENGE    = 0x68,
  CMD_UNLOCK           = 0x69,
  CMD_SET_OWNER        = 0x6A,
  CMD_SET_POWER_MODE   = 0x6B,
  CMD_GET_POWER_MODE   = 0x6C,
  CMD_GET_PORTAL_INFO  = 0x6D,
  CMD_FACTORY_RESET    = 0x6F,
};

// Upstream error codes are 0x01-0x08.
enum : uint8_t { ERR_INVALID_LENGTH = 0x01, ERR_INVALID_PARAM = 0x02, ERR_UNKNOWN_CMD = 0x05,
                 ERR_UNSUPPORTED = 0x08, ERR_LOCKED = 0x09, ERR_USB_ONLY = 0x0A, ERR_RETRY_LATER = 0x0B };

// GetCapabilities (0x1B) bits added by the portal; upstream uses bits 0-3.
enum : uint32_t {
  CAP_PORTAL    = 1UL << 16,
  CAP_BLE       = 1UL << 17,
  CAP_WIFI      = 1UL << 18,
  CAP_MEDIAMESH = 1UL << 19,
  CAP_ULP       = 1UL << 20,
  CAP_SCANNER   = 1UL << 21,
  CAP_BUZZER    = 1UL << 24,   // bits 22-23 are reserved for Ratatosk
  CAP_LIGHT     = 1UL << 25,
  CAP_LINKS     = 1UL << 26,   // GetLinks, Hello and DropLink (0.2.20+)
  CAP_COMPANION_SLOTS = 1UL << 27,   // one companion session per Bluetooth slot, per-link SetCompanionId, EndCompanion (0.2.22+)
  CAP_RXDC      = 1UL << 28,   // RX duty cycle: SetRxDutyCycle and GetRxDutyCycle (0.2.23+)
  CAP_FEM_GATE  = 1UL << 29,   // LNA bypassed while the duty-cycled radio sleeps (0.2.23+)
  CAP_LOCATION  = 1UL << 30,   // SetLocation and GetLocation (0.2.32+)
  CAP_RX_SEQ    = 1UL << 31,   // SetRxSeq: received packets carry their buffer seq (0.2.34+)
};

static const uint8_t PORTAL_PROTOCOL_VERSION = 1;
static const uint8_t NONCE_LEN = 16;
static const uint8_t PROOF_LEN = 16;
static const uint8_t OWNER_KEY_LEN = 32;
static const uint32_t UNLOCK_DELAY_MAX_MS = 30000;

enum Policy : uint8_t {
  POLICY_UPSTREAM,      // let KissModem handle it
  POLICY_PORTAL,        // handled by the portal
  POLICY_UNSUPPORTED,   // identity and crypto: never on a portal
  POLICY_LOCKED,        // configuration while claimed and not unlocked
};

// Which way a SetHardware sub-command goes. claimed: owner key set; unlocked: this link proved it.
Policy commandPolicy(uint8_t sub, bool claimed, bool unlocked);

// SetLocation payload: empty clears; else latitude and longitude, each i32 little-endian in degrees x 1e6. 0 on success, else an error code.
uint8_t locationSetParse(const uint8_t* data, uint16_t len, bool& clear, int32_t& lat_e6, int32_t& lon_e6);

// SetAgcGuard: one byte, 0 follow the firmware default, 1 b5, 2 a3; 0 or an error code.
uint8_t agcGuardSetParse(const uint8_t* data, uint16_t len, uint8_t* value);

// GetLocation answer: [0] when unset, else [1, latitude i32 LE, longitude i32 LE]; returns the length written (at most 9).
uint16_t locationEncode(bool set, int32_t lat_e6, int32_t lon_e6, uint8_t* out);

// Wi-Fi runs only with a saved network, and in battery mode only when the owner allowed it.
bool wifiWanted(bool has_network, bool mains, bool on_battery);

// SetWifi payload forms: empty forgets the network; [1] turns Wi-Fi off and keeps it; [2] rejoins it; else SSID, 0x00, password.
enum WifiAction : uint8_t { WIFI_FORGET, WIFI_OFF_KEEP, WIFI_ON_SAVED, WIFI_JOIN, WIFI_BAD };
WifiAction wifiAction(const uint8_t* data, uint16_t len, size_t& ssid_len, size_t& pass_len);

// GetWifi state: 0 no network, 1 joining, 2 joined, 3 saved but off in battery mode, 4 saved but turned off.
uint8_t wifiState(bool has_network, bool user_off, bool wanted, bool joined);

// SetOwner: any link while unclaimed or unlocked; USB also while claimed (holding the portal proves ownership).
bool setOwnerAllowed(bool claimed, bool unlocked, bool usb);

// Status light modes: quiet blinks only while no host is connected; off stays dark.
enum LightMode : uint8_t { LIGHT_QUIET = 0, LIGHT_NORMAL = 1, LIGHT_OFF = 2 };

// Beep payload: empty = 10 s, [0] = stop, [n] = n seconds (at most 30). Returns seconds, or -1 when invalid.
int beepSeconds(const uint8_t* data, uint16_t len);

// UsbClaim payload: [1] = the phone app holds USB and wants Bluetooth off, [0] = release. Returns 0 or an error code.
uint8_t usbClaimSet(const uint8_t* data, uint16_t len, bool usb, bool& claimed);

// Bluetooth goes quiet only while a claiming app is on USB, and never in mains mode.
bool bleQuiet(bool claimed, bool usb_in_use, bool mains);

// FactoryReset: USB only, claimed or not (the device flasher holds the board).
bool factoryResetAllowed(bool usb);

// HMAC-SHA256 provider: out receives 32 bytes.
typedef void (*HmacFn)(const uint8_t* key, size_t key_len, const uint8_t* msg, size_t msg_len, uint8_t out[32]);

// Owner-token state for up to MAX links: challenge, proof check, back-off. One instance per portal.
class OwnerAuth {
public:
  static const int MAX_LINKS = 6;
private:
  struct LinkState {
    uint8_t nonce[NONCE_LEN];
    bool has_nonce;
    bool unlocked;
    uint8_t failures;
    uint32_t next_try_ms;
  };
  LinkState _links[MAX_LINKS];
  HmacFn _hmac;
public:
  explicit OwnerAuth(HmacFn hmac);
  void reset(int link);                     // link connected or went away
  void resetAll();
  bool unlocked(int link) const;
  // Stores a fresh nonce (filled by the caller from the RNG) for this link.
  void setNonce(int link, const uint8_t nonce[NONCE_LEN]);
  // Checks proof = first 16 bytes of HMAC(key, nonce). Returns 0 on success or an error code.
  uint8_t unlock(int link, const uint8_t* key, const uint8_t* proof, uint16_t proof_len, uint32_t now_ms);
};

// Constant-time compare.
bool sameBytes(const uint8_t* a, const uint8_t* b, size_t n);

}  // namespace portal
