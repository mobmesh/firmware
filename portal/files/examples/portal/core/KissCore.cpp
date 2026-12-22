#include "KissCore.h"

namespace rbm {

/* ---------------------------------------------------------------- decoder */

bool KissDecoder::feed(uint8_t b) {
  if (b == FEND) {
    bool complete = _active && _len > 0;
    if (complete) _done_len = _len;
    _len = 0;
    _escaped = false;
    _active = true;
    return complete;
  }
  if (!_active) return false;

  if (b == FESC) {
    _escaped = true;
    return false;
  }
  if (_escaped) {
    _escaped = false;
    if (b == TFEND) b = FEND;
    else if (b == TFESC) b = FESC;
    else return false;
  }
  if (_len < MAX_FRAME) {
    _buf[_len++] = b;
  } else {
    // Over-long frame without FEND: drop it and wait for the next FEND.
    _len = 0;
    _escaped = false;
    _active = false;
  }
  return false;
}

/* ---------------------------------------------------------------- encoder */

static uint16_t putEsc(uint8_t* dest, uint16_t idx, uint16_t max_len, uint8_t b) {
  if (b == FEND || b == FESC) {
    if (idx + 2 > max_len) return 0;
    dest[idx++] = FESC;
    dest[idx++] = (b == FEND) ? TFEND : TFESC;
    return idx;
  }
  if (idx + 1 > max_len) return 0;
  dest[idx++] = b;
  return idx;
}

static uint16_t encodeParts(const uint8_t* head, uint16_t head_len, const uint8_t* data, uint16_t len,
                            uint8_t* dest, uint16_t max_len) {
  if (max_len < 2) return 0;
  uint16_t idx = 0;
  dest[idx++] = FEND;
  for (uint16_t i = 0; i < head_len; i++) {
    idx = putEsc(dest, idx, max_len, head[i]);
    if (idx == 0) return 0;
  }
  for (uint16_t i = 0; i < len; i++) {
    idx = putEsc(dest, idx, max_len, data[i]);
    if (idx == 0) return 0;
  }
  if (idx + 1 > max_len) return 0;
  dest[idx++] = FEND;
  return idx;
}

uint16_t kissEncode(uint8_t type, const uint8_t* data, uint16_t len, uint8_t* dest, uint16_t max_len) {
  return encodeParts(&type, 1, data, len, dest, max_len);
}

uint16_t kissEncodeHw(uint8_t sub, const uint8_t* data, uint16_t len, uint8_t* dest, uint16_t max_len) {
  uint8_t head[2] = { 0x06, sub };
  return encodeParts(head, 2, data, len, dest, max_len);
}

uint16_t kissEncodedLen(uint8_t type, const uint8_t* data, uint16_t len) {
  uint16_t n = 2 + ((type == FEND || type == FESC) ? 2 : 1);
  for (uint16_t i = 0; i < len; i++) n += (data[i] == FEND || data[i] == FESC) ? 2 : 1;
  return n;
}

/* -------------------------------------------------------------- host mux */

int HostMux::addLink(HostPort* port) {
  if (_count >= RBM_MAX_LINKS || port == nullptr) return -1;
  Link& l = _links[_count];
  l.port = port;
  l.dec.reset();
  l.out.clear();
  l.last_progress_ms = 0;
  l.stalled = false;
  l.slow = false;
  l.full_since_ms = 0;
  l.busy_error_pending = false;
  l.was_ready = false;
  l.rx_seq = false;
  memset(&l.stats, 0, sizeof(l.stats));
  return _count++;
}

int HostMux::pollFrame() {
  for (int k = 0; k < _count; k++) {
    int li = (_poll_next + k) % _count;
    Link& l = _links[li];
    uint8_t b;
    int budget = RBM_READ_BUDGET;
    while (budget-- > 0 && l.port->readSome(&b, 1) == 1) {
      if (l.dec.feed(b)) {
        l.stats.frames_in++;
        _poll_next = (li + 1) % _count;  // let the other link go first next time
        return li;
      }
    }
  }
  return -1;
}

bool HostMux::pushEncoded(int li, uint16_t len) {
  if (len == 0) return false;
  Link& l = _links[li];
  if (!l.out.push(_scratch, len)) return false;
  l.stats.frames_out++;
  return true;
}

bool HostMux::sendTo(int li, uint8_t type, const uint8_t* data, uint16_t len) {
  if (li < 0 || li >= _count || !_links[li].port->isReady()) return false;
  return pushEncoded(li, kissEncode(type, data, len, _scratch, sizeof(_scratch)));
}

bool HostMux::sendHwTo(int li, uint8_t sub, const uint8_t* data, uint16_t len) {
  if (li < 0 || li >= _count || !_links[li].port->isReady()) return false;
  return pushEncoded(li, kissEncodeHw(sub, data, len, _scratch, sizeof(_scratch)));
}

int HostMux::broadcastRx(const uint8_t* pkt, uint16_t len, const uint8_t* meta2, uint8_t type, uint32_t seq) {
  uint16_t dlen = kissEncode(type, pkt, len, _scratch, sizeof(_scratch));
  if (dlen == 0) return 0;
  uint16_t mlen = 0;
  if (meta2) {
    mlen = kissEncodeHw(0xF9, meta2, 2, _scratch + dlen, (uint16_t)(sizeof(_scratch) - dlen));
    if (mlen == 0) return 0;
  }
  uint16_t slen = 0;
  if (seq) {
    uint8_t s[4] = { (uint8_t)seq, (uint8_t)(seq >> 8), (uint8_t)(seq >> 16), (uint8_t)(seq >> 24) };
    slen = kissEncodeHw(0xFA, s, 4, _scratch + dlen + mlen, (uint16_t)(sizeof(_scratch) - dlen - mlen));
  }
  int delivered = 0;
  for (int li = 0; li < _count; li++) {
    Link& l = _links[li];
    bool tagged = l.rx_seq && slen;
    uint16_t total = (uint16_t)(dlen + mlen + (tagged ? slen : 0));
    if (!l.port->isReady() || l.out.freeSpace() < total) {
      l.stats.rx_skipped++;
      continue;
    }
    l.out.push(_scratch, total);   // cannot fail: room checked
    l.stats.frames_out += (meta2 ? 2 : 1) + (tagged ? 1 : 0);
    delivered++;
  }
  return delivered;
}

void HostMux::flush(uint32_t now_ms) {
  for (int li = 0; li < _count; li++) {
    Link& l = _links[li];
    bool ready = l.port->isReady();
    if (!ready) {
      // Host gone: drop its output and its half-received frame.
      if (l.was_ready) {
        l.out.clear();
        l.dec.reset();
        l.busy_error_pending = false;
        l.stalled = false;
        l.slow = false;
        l.full_since_ms = 0;
        l.rx_seq = false;
      }
      l.was_ready = false;
      continue;
    }
    if (!l.was_ready) {
      l.was_ready = true;
      l.last_progress_ms = now_ms;
    }
    // Slow: nearly full for RBM_STALL_MS; it counts again once it drains to half.
    if (l.out.freeSpace() < worstRxPair()) {
      if (!l.full_since_ms) l.full_since_ms = now_ms ? now_ms : 1;
      else if ((uint32_t)(now_ms - l.full_since_ms) >= RBM_STALL_MS) l.slow = true;
    } else if (l.out.used() <= RBM_LINK_OUT_SIZE / 2) {
      l.full_since_ms = 0;
      l.slow = false;
    }
    if (l.out.empty()) {
      l.last_progress_ms = now_ms;
      continue;
    }
    // One write per link per pass: the port takes what it can now, the rest goes next pass.
    bool progressed = false;
    {
      uint16_t n;
      const uint8_t* p = l.out.peek(&n);
      int w = l.port->writeSome(p, n);
      if (w > 0) {
        if (w > n) w = n;
        l.out.consume((uint16_t)w);
        progressed = true;
      }
    }
    if (progressed) {
      l.last_progress_ms = now_ms;
      l.stalled = false;
    } else if (!l.out.empty() && (uint32_t)(now_ms - l.last_progress_ms) >= RBM_STALL_MS) {
      l.out.clear();
      l.stalled = true;
      l.stats.stalls++;
      l.last_progress_ms = now_ms;
    }
  }
}

bool HostMux::backedUp() const {
  for (int li = 0; li < _count; li++) {
    const Link& l = _links[li];
    if (!l.was_ready || l.stalled || l.slow) continue;
    if (l.out.freeSpace() < worstRxPair()) return true;
  }
  return false;
}

bool HostMux::anyOutputPending() const {
  for (int li = 0; li < _count; li++) {
    if (!_links[li].out.empty()) return true;
  }
  return false;
}

/* ------------------------------------------------------------ rx store */

static void putLe32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

void RxStore::dropOldest() {
  uint32_t rec = RX_STORE_HDR + at(0);
  _head = (_head + rec) % _size;
  _used -= rec;
  _count--;
  _dropped++;
}

bool RxStore::push(uint8_t port, int8_t snr, int8_t rssi, const uint8_t* pkt, uint16_t len, uint32_t now_ms) {
  uint32_t need = RX_STORE_HDR + len;
  if (len == 0 || len > 255 || need > _size) return false;
  while (_size - _used < need) dropOldest();
  uint8_t hdr[RX_STORE_HDR] = { (uint8_t)len, port, (uint8_t)snr, (uint8_t)rssi, 0, 0, 0, 0 };
  putLe32(hdr + 4, now_ms);
  uint32_t t = (_head + _used) % _size;
  for (uint32_t i = 0; i < RX_STORE_HDR; i++) { _buf[t] = hdr[i]; t = (t + 1) % _size; }
  for (uint32_t i = 0; i < len; i++) { _buf[t] = pkt[i]; t = (t + 1) % _size; }
  _used += need;
  _count++;
  return true;
}

uint16_t RxStore::pop(uint32_t now_ms, uint8_t* out) {
  if (_count == 0) return 0;
  uint8_t len = at(0);
  uint32_t rx_ms = (uint32_t)at(4) | ((uint32_t)at(5) << 8) | ((uint32_t)at(6) << 16) | ((uint32_t)at(7) << 24);
  out[0] = at(1);                                   // port
  putLe32(out + 1, (uint32_t)(now_ms - rx_ms) / 1000);
  out[5] = at(2);                                   // snr*4
  out[6] = at(3);                                   // rssi
  for (uint32_t i = 0; i < len; i++) out[RX_STORE_OUT_HDR + i] = at(RX_STORE_HDR + i);
  uint32_t rec = RX_STORE_HDR + len;
  _head = (_head + rec) % _size;
  _used -= rec;
  _count--;
  return (uint16_t)(RX_STORE_OUT_HDR + len);
}

void RxStore::endPayload(uint32_t delivered, uint32_t dropped, uint8_t* out) {
  putLe32(out, delivered);
  putLe32(out + 4, dropped);
}

/* ----------------------------------------------------------- BLE helpers */

uint16_t notifyChunk(uint16_t mtu, uint16_t avail) {
  uint16_t max = (mtu > 23) ? (uint16_t)(mtu - 3) : 20;
  return avail < max ? avail : max;
}

int classMark(uint8_t board, int8_t max_dbm, uint8_t* out, int out_size, int power_mode) {
  if (out == nullptr || out_size < 5) return 0;
  out[0] = 0xFF; out[1] = 0xFF;            // company id 0xFFFF, little-endian
  out[2] = 'P';                            // MobMesh portal (Ratatosk uses 'R')
  out[3] = (uint8_t)(0x10 | (board & 0x0F));
  // With a power mode: bit 7 says it is there, bit 6 is mains, bits 0-5 keep the dBm (0-63).
  out[4] = power_mode < 0 ? (uint8_t)max_dbm
                          : (uint8_t)(0x80 | (power_mode ? 0x40 : 0) | ((uint8_t)max_dbm & 0x3F));
  return 5;
}

int bleName(const uint8_t* chip_id, int id_len, char* out, int out_size) {
  static const char hex[] = "0123456789ABCDEF";
  static const char prefix[] = "MobMesh ";
  static const char suffix[] = " \xF0\x9F\x93\xA1";   // " 📡" in UTF-8
  const int p = (int)sizeof(prefix) - 1, q = (int)sizeof(suffix) - 1;
  if (out_size < p + 4 + q + 1 || chip_id == nullptr || id_len < 2) return 0;
  uint8_t hi = chip_id[id_len - 2], lo = chip_id[id_len - 1];
  memcpy(out, prefix, p);
  out[p]     = hex[hi >> 4];
  out[p + 1] = hex[hi & 0x0F];
  out[p + 2] = hex[lo >> 4];
  out[p + 3] = hex[lo & 0x0F];
  memcpy(out + p + 4, suffix, q);
  out[p + 4 + q] = 0;
  return p + 4 + q;
}

}  // namespace rbm
