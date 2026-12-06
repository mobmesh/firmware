#pragma once
/*
 * MobMesh tether: decides which host link gets each frame upstream's KissModem writes.
 *
 * KissModem talks to one Stream. The tether has several host links (USB, BLE, Wi-Fi),
 * so every reply must go back to the link that asked, and radio traffic to all of them.
 * KissModem answers requests in arrival order, so two FIFOs of requester links are enough:
 *  - commands: every SetHardware frame gets exactly one reply
 *  - transmits: every valid DATA frame gets exactly one TX_DONE or ERROR(TX_BUSY)
 * Portable: no Arduino headers, host-tested in tether/tests.
 */
#include <stdint.h>

namespace tether {

static const int ROUTE_BROADCAST = -1;
static const int ROUTE_DROP = -2;   // the asking link has gone: the reply goes nowhere
static const int ROUTE_FIFO_DEPTH = 16;

static const uint8_t KISS_TYPE_DATA = 0x00;
static const uint8_t KISS_TYPE_SETHW = 0x06;
static const uint8_t KISS_TYPE_RETURN = 0xFF;
static const uint8_t HW_SUB_ERROR = 0xF1;
static const uint8_t HW_SUB_TX_DONE = 0xF8;
static const uint8_t HW_SUB_RX_META = 0xF9;
static const uint8_t HW_ERROR_TX_BUSY = 0x07;

class LinkFifo {
  int8_t _q[ROUTE_FIFO_DEPTH];
  uint8_t _head, _count;
public:
  LinkFifo() : _head(0), _count(0) {}
  void push(int link);
  // Oldest link, or ROUTE_BROADCAST when empty.
  int pop();
  uint8_t count() const { return _count; }
  void clear() { _head = 0; _count = 0; }
  // Entries of link answer ROUTE_DROP from now on; order is kept.
  void forget(int link);
};

class ReplyRouter {
  LinkFifo _cmd, _tx;
  uint16_t _data_ports;   // bit per KISS port whose DATA frames KissModem accepts
public:
  ReplyRouter() : _data_ports(1) {}
  // Port 0 only until a second network is wired in.
  void setDataPorts(uint16_t mask) { _data_ports = mask; }
  // A whole decoded frame arrived from a link (type byte first). Records who expects a reply.
  void onInput(int link, const uint8_t* frame, uint16_t len);
  // True for a DATA frame KissModem will send and answer with TX_DONE (the TX queue holds these).
  bool isTransmit(const uint8_t* frame, uint16_t len) const;
  // A whole decoded frame KissModem wrote. Returns the link, ROUTE_BROADCAST or ROUTE_DROP.
  int route(const uint8_t* frame, uint16_t len);
  // A link went away: its pending replies have nowhere to go.
  void clear() { _cmd.clear(); _tx.clear(); }
  // One link went away: its pending replies are dropped, so a host that connects later on it gets none.
  void forgetLink(int link) { _cmd.forget(link); _tx.forget(link); }
  uint8_t pendingCommands() const { return _cmd.count(); }
  uint8_t pendingTransmits() const { return _tx.count(); }
};

}  // namespace tether
