#include "PortalCompanion.h"
#include <string.h>
#include "PortalProtocol.h"

namespace portal {

static void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

// Copies s into a zero-padded field of n bytes, always leaving a terminator.
static void field(uint8_t* p, const char* s, size_t n) {
  memset(p, 0, n);
  if (!s) return;
  size_t l = strlen(s);
  if (l > n - 1) l = n - 1;
  memcpy(p, s, l);
}

static uint16_t err(uint8_t* out, uint8_t code) { out[0] = CR_ERR; out[1] = code; return 2; }
static uint16_t ok(uint8_t* out) { out[0] = CR_OK; return 1; }

void companionChannelKey(const CompanionChannel& c, const CompanionCrypto& crypto, uint8_t key[16]) {
  if (c.name[0] == '#') {
    uint8_t h[32];
    crypto.sha256(h, (const uint8_t*)c.name, strnlen(c.name, sizeof(c.name)));
    memcpy(key, h, 16);
  } else {
    memcpy(key, c.secret, 16);
  }
}

static bool slotEmpty(const CompanionChannel& c) {
  if (c.name[0]) return false;
  for (uint8_t b : c.secret) if (b) return false;
  return true;
}

// Builds a flood GRP_TXT packet the way upstream BaseChatMesh::sendGroupMessage does.
static uint16_t buildChannelText(const uint8_t* cmd, uint16_t len, const CompanionInfo& info, const CompanionChannel& c,
                                 const CompanionCrypto& crypto, CompanionTx& tx) {
  uint8_t key[16], h[32], plain[5 + COMPANION_MAX_TEXT + 1];
  companionChannelKey(c, crypto, key);
  crypto.sha256(h, key, 16);
  memcpy(plain, cmd + 3, 4);                       // sender timestamp, as given
  plain[4] = 0;                                    // TXT_TYPE_PLAIN
  const char* name = info.name ? info.name : "";
  size_t prefix = strnlen(name, 31);
  memcpy(plain + 5, name, prefix);
  plain[5 + prefix] = ':'; plain[6 + prefix] = ' ';
  prefix += 2;
  size_t text = len - 7;
  if (text + prefix > COMPANION_MAX_TEXT) text = COMPANION_MAX_TEXT - prefix;
  memcpy(plain + 5 + prefix, cmd + 7, text);
  uint8_t sz = (uint8_t)(info.path_hash_mode + 1);
  tx.pkt[0] = (0x05 << 2) | 0x01;                  // PAYLOAD_TYPE_GRP_TXT, ROUTE_TYPE_FLOOD
  tx.pkt[1] = (uint8_t)((sz - 1) << 6);            // no hops yet, owner's hash width
  tx.pkt[2] = h[0];                                // channel hash
  int n = crypto.encrypt_then_mac(key, tx.pkt + 3, plain, (int)(5 + prefix + text));
  tx.len = (uint16_t)(3 + n);
  return tx.len;
}

uint16_t companionHandle(const uint8_t* cmd, uint16_t len, const CompanionInfo& info, CompanionState& st,
                         uint32_t now_ms, uint8_t* out, const CompanionCrypto* crypto, CompanionTx* tx) {
  if (len == 0) return err(out, CE_ILLEGAL_ARG);
  uint16_t i = 0;
  switch (cmd[0]) {
    case CC_DEVICE_QUERY: {
      if (len < 2) return err(out, CE_ILLEGAL_ARG);
      out[i++] = CR_DEVICE_INFO;
      out[i++] = 14;                     // upstream FIRMWARE_VER_CODE this layout matches
      out[i++] = 0;                      // max contacts / 2: none kept
      out[i++] = COMPANION_CHANNELS;
      put32(out + i, 0); i += 4;         // BLE PIN: none
      field(out + i, info.build_date, 12); i += 12;
      field(out + i, info.manufacturer, 40); i += 40;
      field(out + i, info.version, 20); i += 20;
      out[i++] = 0;                      // client repeat off
      out[i++] = info.path_hash_mode;    // hop hash width the owner's app uses
      return i;
    }
    case CC_APP_START: {
      if (len < 8) return err(out, CE_ILLEGAL_ARG);
      out[i++] = CR_SELF_INFO;
      out[i++] = 1;                      // ADV_TYPE_CHAT
      out[i++] = (uint8_t)info.tx_power;
      out[i++] = (uint8_t)info.max_tx_power;
      memcpy(out + i, info.pub_key, 32); i += 32;
      put32(out + i, 0); i += 4;         // lat
      put32(out + i, 0); i += 4;         // lon
      out[i++] = 0; out[i++] = 0; out[i++] = 0;   // multi acks, location policy, telemetry modes
      out[i++] = 1;                      // manual add contacts
      put32(out + i, info.freq_khz); i += 4;
      put32(out + i, info.bw_hz); i += 4;
      out[i++] = info.sf;
      out[i++] = info.cr;
      size_t n = info.name ? strlen(info.name) : 0;
      if (n > (size_t)(COMPANION_MAX_FRAME - i)) n = (size_t)(COMPANION_MAX_FRAME - i);
      memcpy(out + i, info.name, n); i += (uint16_t)n;
      return i;
    }
    case CC_SET_TIME: {
      if (len < 5) return err(out, CE_ILLEGAL_ARG);
      st.epoch_base = le32(cmd + 1);
      st.millis_base = now_ms;
      return ok(out);
    }
    case CC_GET_TIME: {
      uint32_t t = st.epoch_base ? st.epoch_base + (now_ms - st.millis_base) / 1000 : 0;
      out[i++] = CR_CURR_TIME;
      put32(out + i, t); i += 4;
      return i;
    }
    case CC_GET_BATTERY: {
      out[i++] = CR_BATTERY;
      put16(out + i, info.battery_mv); i += 2;
      return i;
    }
    case CC_GET_STATS: {
      if (len < 2) return err(out, CE_ILLEGAL_ARG);
      if (cmd[1] != 1) return err(out, CE_UNSUPPORTED);   // radio stats only
      out[i++] = CR_STATS;
      out[i++] = 1;
      put16(out + i, (uint16_t)info.noise_floor); i += 2;
      out[i++] = (uint8_t)info.last_rssi;
      out[i++] = (uint8_t)info.last_snr4;
      put32(out + i, 0); i += 4;         // tx air seconds: the companion side never transmits
      put32(out + i, 0); i += 4;         // rx air seconds: not tracked
      return i;
    }
    case CC_GET_CHANNEL: {
      if (len < 2) return err(out, CE_ILLEGAL_ARG);
      if (cmd[1] >= COMPANION_CHANNELS) return err(out, CE_NOT_FOUND);
      const CompanionChannel& c = st.channels[cmd[1]];
      out[i++] = CR_CHANNEL_INFO;
      out[i++] = cmd[1];
      field(out + i, c.name, 32); i += 32;
      memcpy(out + i, c.secret, 16); i += 16;
      return i;
    }
    case CC_SET_CHANNEL: {
      if (len >= 2 + 32 + 32) return err(out, CE_UNSUPPORTED);   // 256-bit secrets, as upstream
      if (len < 2 + 32 + 16) return err(out, CE_ILLEGAL_ARG);
      if (cmd[1] >= COMPANION_CHANNELS) return err(out, CE_NOT_FOUND);
      CompanionChannel& c = st.channels[cmd[1]];
      memcpy(c.name, cmd + 2, 32);
      c.name[31] = 0;
      memcpy(c.secret, cmd + 2 + 32, 16);
      return ok(out);
    }
    case CC_SEND_CHANNEL_TXT: {
      if (!crypto || !tx) return err(out, CE_UNSUPPORTED);
      if (len < 7) return err(out, CE_ILLEGAL_ARG);
      if (cmd[1] != 0) return err(out, CE_UNSUPPORTED);   // plain text only, as upstream
      if (cmd[2] >= COMPANION_CHANNELS || slotEmpty(st.channels[cmd[2]])) return err(out, CE_NOT_FOUND);
      if (buildChannelText(cmd, len, info, st.channels[cmd[2]], *crypto, *tx) == 0) return err(out, CE_ILLEGAL_ARG);
      return ok(out);
    }
    case CC_SYNC_NEXT:
      out[i++] = CR_NO_MORE_MSGS;
      return i;
    default:
      return err(out, CE_UNSUPPORTED);
  }
}

uint16_t companionLogRx(int8_t snr4, int8_t rssi, const uint8_t* raw, uint16_t len, uint8_t* out) {
  if (len + 3 > COMPANION_MAX_FRAME) return 0;
  out[0] = CP_LOG_RX_DATA;
  out[1] = (uint8_t)snr4;
  out[2] = (uint8_t)rssi;
  memcpy(out + 3, raw, len);
  return (uint16_t)(len + 3);
}

uint8_t companionIdSet(const uint8_t* data, uint16_t len, uint32_t now_ms, CompanionIdentity& id) {
  if (len == 0) { memset(&id, 0, sizeof(id)); return 0; }
  if (len < 33 || len > 33 + 31) return ERR_INVALID_LENGTH;
  if (data[32] > 2) return ERR_INVALID_PARAM;
  memset(&id, 0, sizeof(id));
  memcpy(id.key, data, 32);
  id.path_hash_mode = data[32];
  memcpy(id.name, data + 33, len - 33);
  id.set = true;
  id.written_ms = now_ms;
  return 0;
}

bool companionIdLive(const CompanionIdentity& id) { return id.set; }

uint16_t companionIdGet(const CompanionIdentity& id, uint8_t* out) {
  if (!id.set) { put32(out, 0); return 4; }
  put32(out, COMPANION_ID_FOREVER);
  memcpy(out + 4, id.key, 32);
  out[36] = id.path_hash_mode;
  size_t n = strlen(id.name);
  memcpy(out + 37, id.name, n);
  return (uint16_t)(37 + n);
}

uint16_t companionSessionHandle(const uint8_t* cmd, uint16_t len, CompanionInfo info, CompanionSession& s, const CompanionIdentity& link_id,
                                const char* fallback_name, uint32_t now_ms, uint8_t* out, const CompanionCrypto* crypto, CompanionTx* tx) {
  if (len == 0) return err(out, CE_ILLEGAL_ARG);
  if (cmd[0] == CC_APP_START) {
    if (len < 8) return err(out, CE_ILLEGAL_ARG);
    if (!link_id.set) return err(out, CE_BAD_STATE);   // open MobMesh first
    memset(&s, 0, sizeof(s));                           // a new start replaces the session: the app now in use wins
    s.id = link_id;
    if (!s.id.name[0] && fallback_name) { strncpy(s.id.name, fallback_name, sizeof(s.id.name) - 1); }
    s.active = true;
  } else if (!s.active && cmd[0] != CC_DEVICE_QUERY) {
    return err(out, CE_BAD_STATE);
  }
  const CompanionIdentity& id = s.active ? s.id : link_id;
  memcpy(info.pub_key, id.key, 32);
  info.name = id.name;
  info.path_hash_mode = id.set ? id.path_hash_mode : 0;
  return companionHandle(cmd, len, info, s.st, now_ms, out, crypto, tx);
}

uint8_t endCompanionCheck(const uint8_t* data, uint16_t len, int self, bool claimed, bool unlocked, bool has_session) {
  if (len != 1) return ERR_INVALID_LENGTH;
  if (data[0] != self && claimed && !unlocked) return ERR_LOCKED;
  if (!has_session) return ERR_INVALID_PARAM;
  return 0;
}

}  // namespace portal
