#include "RollingBuffer.h"
#include <string.h>

namespace portal {

static void putU32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t getU32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint16_t formatBufferRecord(const uint8_t* hdr, const uint8_t* pkt, uint8_t* out, uint32_t now_ms, uint32_t now_epoch, bool rx_ms_valid) {
  const uint32_t seq = getU32(hdr), epoch = getU32(hdr + 4), rx_ms = getU32(hdr + 8);
  const uint8_t len = hdr[15];
  uint32_t age;
  if (epoch && now_epoch) age = now_epoch >= epoch ? now_epoch - epoch : 0;
  else if (rx_ms_valid && rx_ms != 0xFFFFFFFFu) age = (now_ms - rx_ms) / 1000;   // this boot only
  else age = AGE_UNKNOWN;
  uint16_t w = 0;
  out[w++] = len;
  putU32(out + w, seq); w += 4;
  putU32(out + w, epoch); w += 4;
  putU32(out + w, age); w += 4;
  out[w++] = hdr[12]; out[w++] = hdr[13]; out[w++] = hdr[14];
  memcpy(out + w, pkt, len); w += len;
  return w;
}

uint32_t RollingBuffer::u32At(uint32_t off) const {
  return (uint32_t)at(off) | ((uint32_t)at(off + 1) << 8) | ((uint32_t)at(off + 2) << 16) | ((uint32_t)at(off + 3) << 24);
}

void RollingBuffer::clear(uint32_t next_seq) {
  _head = 0; _used = 0; _count = 0; _dropped = 0; _lost = 0;
  _next_seq = next_seq ? next_seq : 1;
  _saved_seq = _next_seq;
}

void RollingBuffer::dropOldest() {
  if (_count == 0) return;
  uint32_t rec = BUF_REC_HDR + at(15);
  if (u32At(0) >= _saved_seq) _lost++;
  _head = (_head + rec) % _size;
  _used -= rec;
  _count--;
  _dropped++;
}

uint32_t RollingBuffer::push(uint8_t port, int8_t snr, int8_t rssi, const uint8_t* pkt, uint16_t len,
                             uint32_t now_ms, uint32_t now_epoch) {
  if (len < 1 || len > 255 || (uint32_t)BUF_REC_HDR + len > _size) return 0;
  uint32_t rec = BUF_REC_HDR + len;
  while (_size - _used < rec) dropOldest();
  uint8_t hdr[BUF_REC_HDR];
  uint32_t seq = _next_seq++;
  if (_next_seq == 0) _next_seq = 1;   // 0 means "none": a wrap skips it
  putU32(hdr, seq);
  putU32(hdr + 4, now_epoch);
  putU32(hdr + 8, now_ms);
  hdr[12] = port; hdr[13] = (uint8_t)snr; hdr[14] = (uint8_t)rssi; hdr[15] = (uint8_t)len;
  uint32_t tail = (_head + _used) % _size;
  for (uint32_t i = 0; i < BUF_REC_HDR; i++) _buf[(tail + i) % _size] = hdr[i];
  for (uint32_t i = 0; i < len; i++) _buf[(tail + BUF_REC_HDR + i) % _size] = pkt[i];
  _used += rec;
  _count++;
  return seq;
}

BufferInfo RollingBuffer::info() const {
  BufferInfo b;
  b.oldest_seq = _count ? u32At(0) : 0;
  b.next_seq = _next_seq;
  b.count = _count;
  b.bytes_used = _used;
  b.capacity = _size;
  b.dropped = _dropped;
  return b;
}

uint32_t RollingBuffer::find(uint32_t seq, uint32_t* index) const {
  uint32_t off = 0, i = 0;
  while (off < _used && u32At(off) < seq) {
    off += BUF_REC_HDR + at(off + 15);
    i++;
  }
  if (index) *index = i;
  return off;
}

uint16_t RollingBuffer::read(uint32_t since, uint8_t* out, uint16_t max_bytes, uint16_t* out_len, uint32_t* next,
                             uint32_t now_ms, uint32_t now_epoch) const {
  uint32_t off = find(since, nullptr);
  uint16_t n = 0, w = 0;
  *next = since < (_count ? u32At(0) : _next_seq) ? (_count ? u32At(0) : _next_seq) : since;
  while (off < _used) {
    uint8_t len = at(off + 15);
    uint16_t need = (uint16_t)(1 + BUF_OUT_HDR + len);
    if (w + need > max_bytes) break;
    uint8_t hdr[BUF_REC_HDR], pkt[255];
    for (uint16_t i = 0; i < BUF_REC_HDR; i++) hdr[i] = at(off + i);
    for (uint16_t i = 0; i < len; i++) pkt[i] = at(off + BUF_REC_HDR + i);
    const uint32_t seq = getU32(hdr);
    w += formatBufferRecord(hdr, pkt, out + w, now_ms, now_epoch, true);
    n++;
    *next = seq + 1;
    off += BUF_REC_HDR + len;
  }
  *out_len = w;
  return n;
}

uint32_t RollingBuffer::unsaved(uint8_t* out, uint32_t max_bytes, uint32_t* last_seq) const {
  uint32_t off = find(_saved_seq, nullptr), w = 0;
  *last_seq = 0;
  while (off < _used) {
    uint32_t rec = BUF_REC_HDR + at(off + 15);
    if (w + rec > max_bytes) break;
    for (uint32_t i = 0; i < rec; i++) out[w + i] = at(off + i);
    *last_seq = u32At(off);
    w += rec;
    off += rec;
  }
  return w;
}

bool RollingBuffer::restore(const uint8_t* rec, uint32_t len) {
  if (len < BUF_REC_HDR || len != (uint32_t)BUF_REC_HDR + rec[15] || rec[15] == 0) return false;
  uint32_t seq = (uint32_t)rec[0] | ((uint32_t)rec[1] << 8) | ((uint32_t)rec[2] << 16) | ((uint32_t)rec[3] << 24);
  if (seq < _next_seq && _count) return false;   // out of order
  while (_size - _used < len) dropOldest();
  uint32_t tail = (_head + _used) % _size;
  for (uint32_t i = 0; i < len; i++) _buf[(tail + i) % _size] = rec[i];
  // rx_ms from an earlier boot means nothing now.
  for (uint32_t i = 8; i < 12; i++) _buf[(tail + i) % _size] = 0xFF;
  _used += len;
  _count++;
  _next_seq = seq + 1;
  _saved_seq = _next_seq;
  return true;
}

}  // namespace portal
