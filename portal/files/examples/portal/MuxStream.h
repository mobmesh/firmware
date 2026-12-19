#pragma once
/*
 * MobMesh portal: one Stream for upstream's KissModem over every host link.
 *
 * Input: whole frames from HostMux (each link has its own decoder), re-encoded one at a
 * time for KissModem to read; the ReplyRouter notes who expects a reply. Transmits wait in
 * the shared TxQueue and reach KissModem one at a time, each after the previous TX_DONE, so
 * links take turns and KissModem never answers TX_BUSY itself.
 * Output: KissModem's bytes are decoded back into frames and routed: replies to the link
 * that asked, received radio data (DATA + RX_META) to every ready link.
 */
#include <Arduino.h>
#include "core/KissCore.h"
#include "core/ReplyRouter.h"
#include "core/TxQueue.h"
#include "core/RxSeqMap.h"

class MuxStream : public Stream {
  rbm::HostMux& _mux;
  portal::ReplyRouter _router;
  portal::TxQueue _txq;
  portal::TxQueue::Entry _next_tx;
  uint8_t _in[rbm::MAX_ENCODED];
  uint16_t _in_len = 0, _in_pos = 0;
  rbm::KissDecoder _out_dec;
  uint8_t _pending[rbm::MAX_FRAME];   // DATA frame waiting for its RX_META
  uint16_t _pending_len = 0;
  int _current_link = -1;             // link of the frame KissModem is reading now
  portal::RxSeqMap _seqs;              // buffer seq of recently heard packets, for RX_SEQ

  uint32_t pendingSeq() { return _seqs.take((uint8_t)(_pending[0] >> 4), _pending + 1, (uint16_t)(_pending_len - 1)); }

  void feed(int li, const uint8_t* f, uint16_t n) {
    _current_link = li;
    _router.onInput(li, f, n);
    _in_len = rbm::kissEncode(f[0], f + 1, (uint16_t)(n - 1), _in, sizeof(_in));
  }

  // The next queued transmit, once KissModem has answered the previous one.
  bool feedQueued() {
    if (_router.pendingTransmits() != 0 || !_txq.pop(_next_tx)) return false;
    feed(_next_tx.link, _next_tx.frame, _next_tx.len);
    return _in_len > 0;
  }

  bool fillInput() {
    if (_in_pos < _in_len) return true;
    _in_len = _in_pos = 0;
    if (feedQueued()) return true;
    for (;;) {
      int li = _mux.pollFrame();
      if (li < 0) return false;
      const uint8_t* f = _mux.frame(li);
      uint16_t n = _mux.frameLen(li);
      if (n < 1) continue;
      if (_router.isTransmit(f, n)) {
        static const uint8_t busy = portal::HW_ERROR_TX_BUSY;
        if (!_txq.push(li, f, n)) _mux.sendHwTo(li, portal::HW_SUB_ERROR, &busy, 1);   // queue or this link's share full
        if (feedQueued()) return true;
        continue;
      }
      feed(li, f, n);
      return _in_len > 0;
    }
  }

  void sendFrame(int target, const uint8_t* f, uint16_t n) {
    if (target == portal::ROUTE_DROP) return;
    if (target == portal::ROUTE_BROADCAST) {
      for (int li = 0; li < _mux.count(); li++) _mux.sendTo(li, f[0], f + 1, (uint16_t)(n - 1));
    } else {
      _mux.sendTo(target, f[0], f + 1, (uint16_t)(n - 1));
    }
  }

  void onOutputFrame(const uint8_t* f, uint16_t n) {
    uint8_t cmd = (uint8_t)(f[0] & 0x0F);
    if (cmd == portal::KISS_TYPE_DATA) {
      flushPending();
      if (n <= sizeof(_pending)) { memcpy(_pending, f, n); _pending_len = n; }
      return;
    }
    if (cmd == portal::KISS_TYPE_SETHW && n == 4 && f[1] == portal::HW_SUB_RX_META && _pending_len) {
      _mux.broadcastRx(_pending + 1, (uint16_t)(_pending_len - 1), f + 2, _pending[0], pendingSeq());
      _pending_len = 0;
      return;
    }
    flushPending();
    sendFrame(_router.route(f, n), f, n);
  }

public:
  explicit MuxStream(rbm::HostMux& mux) : _mux(mux) {}
  portal::ReplyRouter& router() { return _router; }
  // A host went away: its queued transmits are dropped unsent and its pending replies go nowhere.
  void linkGone(int li) {
    _txq.dropLink(li);
    _router.forgetLink(li);
  }
  // Valid while KissModem handles a frame (inside the hardware hook).
  int currentLink() const { return _current_link; }

  // A received packet sent without RX_META (signal reports off) goes out here.
  void flushPending() {
    if (!_pending_len) return;
    _mux.broadcastRx(_pending + 1, (uint16_t)(_pending_len - 1), nullptr, _pending[0], pendingSeq());
    _pending_len = 0;
  }

  // A heard packet was buffered as seq; its live push carries it to links with SetRxSeq on.
  void noteBuffered(uint8_t port, const uint8_t* pkt, uint16_t len, uint32_t seq) { _seqs.note(port, pkt, len, seq); }

  int available() override { return fillInput() ? (int)(_in_len - _in_pos) : 0; }
  int read() override { return fillInput() ? _in[_in_pos++] : -1; }
  int peek() override { return fillInput() ? _in[_in_pos] : -1; }

  size_t write(uint8_t b) override {
    if (_out_dec.feed(b)) onOutputFrame(_out_dec.frame(), _out_dec.length());
    return 1;
  }
  size_t write(const uint8_t* buf, size_t n) override {
    for (size_t i = 0; i < n; i++) write(buf[i]);
    return n;
  }
  // KissModem holds its queue (and the main loop stops reading the radio) while a link is full.
  int availableForWrite() override { return _mux.backedUp() ? 0 : 512; }
  void flush() override { _mux.flush(millis()); }
};
