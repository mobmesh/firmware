#pragma once
// MobMesh portal: the host link list for GetLinks (0x58), Hello (0x59) and DropLink (0x5A); portable and host-tested, layouts in portal/docs/protocol.md.
#include <stdint.h>
#include <stddef.h>

namespace portal {

enum : uint8_t { CMD_GET_LINKS = 0x58, CMD_HELLO = 0x59, CMD_DROP_LINK = 0x5A };

// How a host reaches the portal.
enum LinkTransport : uint8_t { TRANSPORT_USB = 0, TRANSPORT_BLE = 1, TRANSPORT_WIFI = 2 };
// What runs on a link: the MobMesh app on the KISS service, a companion client on NUS, or both on one Bluetooth connection.
enum : uint8_t { LINK_KIND_APP = 1, LINK_KIND_COMPANION = 2 };
static const uint8_t LINK_NAME_MAX = 31;
static const uint8_t LINK_FLAG_SELF = 1;

class LinkTable {
public:
  static const int MAX = 6;
private:
  struct Entry {
    uint8_t kind;          // 0 = nothing connected
    uint8_t transport;
    uint32_t since_ms;     // connected at
    uint32_t last_ms;      // last frame from this host
    uint8_t addr[4];       // Wi-Fi client's IPv4, zero otherwise
    uint8_t name_len;
    char name[LINK_NAME_MAX];
  };
  Entry _e[MAX];
public:
  LinkTable();
  // Called every pass with what is connected on slot; kind 0 means gone, which clears its name.
  void observe(int slot, uint8_t kind, uint8_t transport, uint32_t now_ms);
  // A frame arrived from slot's host.
  void heard(int slot, uint32_t now_ms);
  // A Wi-Fi client's IPv4 in network order (a.b.c.d as addr[0..3]).
  void address(int slot, const uint8_t addr[4]);
  // Hello payload: the app's profile name, 0-31 bytes, kept in RAM until the link goes. Returns 0 or an error code.
  uint8_t hello(int slot, const uint8_t* data, uint16_t len);
  bool connected(int slot) const { return slot >= 0 && slot < MAX && _e[slot].kind != 0; }
  uint8_t kind(int slot) const { return connected(slot) ? _e[slot].kind : 0; }
  // GetLinks answer: count u8, Bluetooth phones at once u8, then per link slot u8, transport u8, kind u8, flags u8, connected s u32, idle s u32, IPv4 (4 bytes, Wi-Fi only), name length u8, name.
  // A link with a companion session and no Hello name carries the session's name, companion_names[slot]; the array or an entry may be null.
  size_t encode(int self, uint32_t now_ms, uint8_t ble_slots, const char* const* companion_names, uint8_t* out, size_t cap) const;
  // The Hello name as a C string in out (LINK_NAME_MAX + 1 bytes); empty when none.
  void name(int slot, char* out) const;
  // Worst case for encode: every slot with a full name.
  static const size_t ENCODED_MAX = 2 + MAX * (17 + LINK_NAME_MAX);
};

// DropLink [slot]: 0 when the drop may go ahead, else an error code. claimed/unlocked as for SetRadio.
uint8_t dropLinkCheck(const uint8_t* data, uint16_t len, int self, bool claimed, bool unlocked, const LinkTable& links);

}  // namespace portal
