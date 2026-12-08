#include "ReplyRouter.h"

namespace portal {

void LinkFifo::push(int link) {
  if (_count == ROUTE_FIFO_DEPTH) {   // overflow: forget the oldest, its reply falls back to broadcast
    _head = (uint8_t)((_head + 1) % ROUTE_FIFO_DEPTH);
    _count--;
  }
  _q[(_head + _count) % ROUTE_FIFO_DEPTH] = (int8_t)link;
  _count++;
}

int LinkFifo::pop() {
  if (_count == 0) return ROUTE_BROADCAST;
  int link = _q[_head];
  _head = (uint8_t)((_head + 1) % ROUTE_FIFO_DEPTH);
  _count--;
  return link;
}

void LinkFifo::forget(int link) {
  for (uint8_t i = 0; i < _count; i++) {
    uint8_t at = (uint8_t)((_head + i) % ROUTE_FIFO_DEPTH);
    if (_q[at] == link) _q[at] = (int8_t)ROUTE_DROP;
  }
}

bool ReplyRouter::isTransmit(const uint8_t* frame, uint16_t len) const {
  if (len < 2 || len - 1 > 255 || frame[0] == KISS_TYPE_RETURN) return false;
  uint8_t port = (uint8_t)(frame[0] >> 4), cmd = (uint8_t)(frame[0] & 0x0F);
  // KissModem ignores empty, oversized and disabled-port DATA without a reply.
  return cmd == KISS_TYPE_DATA && (_data_ports & (1u << port));
}

void ReplyRouter::onInput(int link, const uint8_t* frame, uint16_t len) {
  if (len < 1 || frame[0] == KISS_TYPE_RETURN) return;
  uint8_t port = (uint8_t)(frame[0] >> 4), cmd = (uint8_t)(frame[0] & 0x0F);
  if (cmd == KISS_TYPE_DATA) {
    if (isTransmit(frame, len)) _tx.push(link);
  } else if (cmd == KISS_TYPE_SETHW && port == 0 && len >= 2) {
    _cmd.push(link);
  }
}

int ReplyRouter::route(const uint8_t* frame, uint16_t len) {
  if (len < 1) return ROUTE_BROADCAST;
  uint8_t cmd = (uint8_t)(frame[0] & 0x0F);
  if (cmd != KISS_TYPE_SETHW || len < 2) return ROUTE_BROADCAST;   // received radio data
  uint8_t sub = frame[1];
  if (sub == HW_SUB_TX_DONE) return _tx.pop();
  if (sub == HW_SUB_ERROR) {
    if (len >= 3 && frame[2] == HW_ERROR_TX_BUSY && _tx.count()) return _tx.pop();
    return _cmd.pop();
  }
  if (sub >= 0xF2) return ROUTE_BROADCAST;   // unsolicited (RX_META and later notices)
  return _cmd.pop();
}

}  // namespace portal
