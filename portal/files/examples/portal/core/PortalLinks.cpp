#include "PortalLinks.h"
#include "PortalProtocol.h"
#include <string.h>

namespace portal {

LinkTable::LinkTable() { memset(_e, 0, sizeof(_e)); }

void LinkTable::observe(int slot, uint8_t kind, uint8_t transport, uint32_t now_ms) {
  if (slot < 0 || slot >= MAX) return;
  Entry& e = _e[slot];
  if (kind == 0) { memset(&e, 0, sizeof(e)); return; }
  if (e.kind == 0) { e.since_ms = now_ms; e.last_ms = now_ms; e.name_len = 0; }
  e.kind = kind;
  e.transport = transport;
}

void LinkTable::heard(int slot, uint32_t now_ms) {
  if (connected(slot)) _e[slot].last_ms = now_ms;
}

void LinkTable::address(int slot, const uint8_t addr[4]) {
  if (connected(slot)) memcpy(_e[slot].addr, addr, 4);
}

uint8_t LinkTable::hello(int slot, const uint8_t* data, uint16_t len) {
  if (len > LINK_NAME_MAX) return ERR_INVALID_LENGTH;
  if (slot < 0 || slot >= MAX) return ERR_INVALID_PARAM;
  Entry& e = _e[slot];
  if (len) memcpy(e.name, data, len);
  e.name_len = (uint8_t)len;
  return 0;
}

static void putU32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

void LinkTable::name(int slot, char* out) const {
  out[0] = 0;
  if (!connected(slot)) return;
  memcpy(out, _e[slot].name, _e[slot].name_len);
  out[_e[slot].name_len] = 0;
}

size_t LinkTable::encode(int self, uint32_t now_ms, uint8_t ble_slots, const char* const* companion_names, uint8_t* out, size_t cap) const {
  if (cap < 2) return 0;
  out[1] = ble_slots;
  size_t n = 2;
  uint8_t count = 0;
  for (int i = 0; i < MAX; i++) {
    const Entry& e = _e[i];
    if (!e.kind) continue;
    // A link with no Hello name and a running companion session goes by the identity copied at its start.
    const char* comp = companion_names ? companion_names[i] : nullptr;
    bool use_comp = e.name_len == 0 && (e.kind & LINK_KIND_COMPANION) && comp;
    const char* name = use_comp ? comp : e.name;
    size_t name_len = use_comp ? strlen(comp) : e.name_len;
    if (name_len > LINK_NAME_MAX) name_len = LINK_NAME_MAX;
    if (n + 17 + name_len > cap) break;
    out[n] = (uint8_t)i;
    out[n + 1] = e.transport;
    out[n + 2] = e.kind;
    out[n + 3] = i == self ? LINK_FLAG_SELF : 0;
    putU32(out + n + 4, (now_ms - e.since_ms) / 1000);
    putU32(out + n + 8, (now_ms - e.last_ms) / 1000);
    memcpy(out + n + 12, e.addr, 4);
    out[n + 16] = (uint8_t)name_len;
    if (name_len) memcpy(out + n + 17, name, name_len);
    n += 17 + name_len;
    count++;
  }
  out[0] = count;
  return n;
}

uint8_t dropLinkCheck(const uint8_t* data, uint16_t len, int self, bool claimed, bool unlocked, const LinkTable& links) {
  if (claimed && !unlocked) return ERR_LOCKED;
  if (len != 1) return ERR_INVALID_LENGTH;
  int slot = data[0];
  if (slot == self || !links.connected(slot)) return ERR_INVALID_PARAM;
  return 0;
}

}  // namespace portal
