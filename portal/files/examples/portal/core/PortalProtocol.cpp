#include "PortalProtocol.h"
#include "PortalLinks.h"
#include <string.h>

namespace portal {

Policy commandPolicy(uint8_t sub, bool claimed, bool unlocked) {
  switch (sub) {
    // Identity and crypto live in the app.
    case 0x01: case 0x03: case 0x04: case 0x05: case 0x06: case 0x07: case 0x08:
      return POLICY_UNSUPPORTED;
    // Configuration: radio, TX power, reboot, FEM, boosted gain; 0x1C/0x1D (former AGC interval) fall through to UnknownCmd.
    case 0x09: case 0x0A: case 0x18: case 0x1E: case 0x20:
      return (claimed && !unlocked) ? POLICY_LOCKED : POLICY_UPSTREAM;
    case CMD_SET_NETWORKS: case CMD_SET_WIFI: case CMD_SET_POWER_MODE: case CMD_START_SCAN: case CMD_SET_LIGHT: case CMD_DROP_LINK: case CMD_SET_RXDC:
    case CMD_SET_LOCATION: case CMD_SET_AGC_GUARD:
      return (claimed && !unlocked) ? POLICY_LOCKED : POLICY_PORTAL;
    case CMD_GET_NETWORKS: case CMD_GET_NETWORK_STATS: case CMD_GET_WIFI:
    case CMD_GET_CHALLENGE: case CMD_UNLOCK: case CMD_SET_OWNER:
    case CMD_GET_POWER_MODE: case CMD_GET_PORTAL_INFO: case 0x6E:
    case CMD_GET_BUFFER_INFO: case CMD_READ_BUFFER: case CMD_SET_TIME: case CMD_FACTORY_RESET: case CMD_STOP_SCAN: case CMD_GET_COMPANION_ID: case CMD_SET_COMPANION_ID:
    case CMD_USB_CLAIM: case CMD_BEEP: case CMD_GET_LIGHT: case CMD_GET_LINKS: case CMD_HELLO: case CMD_END_COMPANION: case CMD_GET_RXDC:
    case CMD_GET_LOCATION: case CMD_SET_RX_SEQ: case CMD_GET_AGC_GUARD:
      return POLICY_PORTAL;
    default:
      return POLICY_UPSTREAM;
  }
}

int beepSeconds(const uint8_t* data, uint16_t len) {
  if (len == 0) return 10;
  if (len != 1 || data[0] > 30) return -1;
  return data[0];
}

static int32_t readI32(const uint8_t* p) {
  return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static void writeI32(int32_t v, uint8_t* p) {
  uint32_t u = (uint32_t)v;
  p[0] = (uint8_t)u; p[1] = (uint8_t)(u >> 8); p[2] = (uint8_t)(u >> 16); p[3] = (uint8_t)(u >> 24);
}

uint8_t agcGuardSetParse(const uint8_t* data, uint16_t len, uint8_t* value) {
  if (len != 1) return ERR_INVALID_LENGTH;
  if (data[0] > 2) return ERR_INVALID_PARAM;
  *value = data[0];
  return 0;
}

uint8_t locationSetParse(const uint8_t* data, uint16_t len, bool& clear, int32_t& lat_e6, int32_t& lon_e6) {
  if (len == 0) { clear = true; return 0; }
  if (len != 8) return ERR_INVALID_LENGTH;
  int32_t lat = readI32(data), lon = readI32(data + 4);
  if (lat < -90000000 || lat > 90000000 || lon < -180000000 || lon > 180000000) return ERR_INVALID_PARAM;
  clear = false;
  lat_e6 = lat;
  lon_e6 = lon;
  return 0;
}

uint16_t locationEncode(bool set, int32_t lat_e6, int32_t lon_e6, uint8_t* out) {
  out[0] = set ? 1 : 0;
  if (!set) return 1;
  writeI32(lat_e6, out + 1);
  writeI32(lon_e6, out + 5);
  return 9;
}

bool wifiWanted(bool has_network, bool mains, bool on_battery) {
  return has_network && (mains || on_battery);
}

WifiAction wifiAction(const uint8_t* data, uint16_t len, size_t& ssid_len, size_t& pass_len) {
  ssid_len = pass_len = 0;
  if (len == 0) return WIFI_FORGET;
  if (len == 1 && data[0] == 1) return WIFI_OFF_KEEP;
  if (len == 1 && data[0] == 2) return WIFI_ON_SAVED;
  const uint8_t* sep = (const uint8_t*)memchr(data, 0, len);
  ssid_len = sep ? (size_t)(sep - data) : len;
  pass_len = sep ? len - ssid_len - 1 : 0;
  if (ssid_len == 0 || ssid_len > 32 || pass_len > 64) return WIFI_BAD;
  return WIFI_JOIN;
}

uint8_t wifiState(bool has_network, bool user_off, bool wanted, bool joined) {
  if (!has_network) return 0;
  if (user_off) return 4;
  if (!wanted) return 3;
  return joined ? 2 : 1;
}

bool setOwnerAllowed(bool claimed, bool unlocked, bool usb) {
  return !claimed || unlocked || usb;
}

uint8_t usbClaimSet(const uint8_t* data, uint16_t len, bool usb, bool& claimed) {
  if (!usb) return ERR_USB_ONLY;
  if (len != 1) return ERR_INVALID_LENGTH;
  if (data[0] > 1) return ERR_INVALID_PARAM;
  claimed = data[0] == 1;
  return 0;
}

bool bleQuiet(bool claimed, bool usb_in_use, bool mains) {
  return claimed && usb_in_use && !mains;
}

bool factoryResetAllowed(bool usb) {
  return usb;
}

bool sameBytes(const uint8_t* a, const uint8_t* b, size_t n) {
  uint8_t d = 0;
  for (size_t i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]);
  return d == 0;
}

OwnerAuth::OwnerAuth(HmacFn hmac) : _hmac(hmac) { resetAll(); }

void OwnerAuth::reset(int link) {
  if (link < 0 || link >= MAX_LINKS) return;
  memset(&_links[link], 0, sizeof(LinkState));
}

void OwnerAuth::resetAll() {
  for (int i = 0; i < MAX_LINKS; i++) reset(i);
}

bool OwnerAuth::unlocked(int link) const {
  return link >= 0 && link < MAX_LINKS && _links[link].unlocked;
}

void OwnerAuth::setNonce(int link, const uint8_t nonce[NONCE_LEN]) {
  if (link < 0 || link >= MAX_LINKS) return;
  memcpy(_links[link].nonce, nonce, NONCE_LEN);
  _links[link].has_nonce = true;
}

uint8_t OwnerAuth::unlock(int link, const uint8_t* key, const uint8_t* proof, uint16_t proof_len, uint32_t now_ms) {
  if (link < 0 || link >= MAX_LINKS) return ERR_INVALID_PARAM;
  LinkState& s = _links[link];
  if (proof_len != PROOF_LEN) return ERR_INVALID_LENGTH;
  if (s.failures && (int32_t)(now_ms - s.next_try_ms) < 0) return ERR_RETRY_LATER;
  if (!s.has_nonce) return ERR_INVALID_PARAM;
  uint8_t mac[32];
  _hmac(key, OWNER_KEY_LEN, s.nonce, NONCE_LEN, mac);
  s.has_nonce = false;   // one proof per challenge
  if (sameBytes(mac, proof, PROOF_LEN)) {
    s.unlocked = true;
    s.failures = 0;
    return 0;
  }
  if (s.failures < 15) s.failures++;
  uint32_t delay = 500UL << (s.failures > 6 ? 6 : s.failures - 1);   // 0.5 s doubling
  if (delay > UNLOCK_DELAY_MAX_MS) delay = UNLOCK_DELAY_MAX_MS;
  s.next_try_ms = now_ms + delay;
  return ERR_LOCKED;
}

}  // namespace portal
