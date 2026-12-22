#include "FlashLog.h"
#include <string.h>

namespace portal {

static uint32_t getU32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool FlashLog::scan(uint32_t number, Segment* seg, uint32_t limit) {
  const uint32_t size = _store->size(number);
  uint32_t off = 0, records = 0, first = 0, last = 0;
  uint8_t hdr[BUF_REC_HDR];
  while (off + BUF_REC_HDR <= size) {
    if (_store->read(number, off, hdr, BUF_REC_HDR) != BUF_REC_HDR) break;
    const uint32_t seq = getU32(hdr);
    const uint8_t len = hdr[15];
    if (len == 0 || seq == 0 || off + BUF_REC_HDR + len > size) break;
    if (records && seq <= last) break;   // seqs only go up within a segment
    if (limit && seq >= limit) break;     // a failed write's tail, written again in the next segment
    if (!records) first = seq;
    last = seq;
    records++;
    off += BUF_REC_HDR + len;
  }
  *seg = Segment{ number, first, last, off, records };
  return records > 0;
}

void FlashLog::begin(LogStore* store, uint32_t segment_bytes, uint32_t max_segments) {
  _store = store;
  _seg_bytes = segment_bytes;
  _max = max_segments > FLASH_LOG_MAX_SEGMENTS ? FLASH_LOG_MAX_SEGMENTS : max_segments;
  _n = 0; _records = 0; _dropped = 0; _sealed = false; _cur_valid = false;
  if (!store) return;
  static uint32_t numbers[FLASH_LOG_MAX_SEGMENTS * 2];
  uint32_t found = store->list(numbers, FLASH_LOG_MAX_SEGMENTS * 2);
  // Oldest number first.
  for (uint32_t i = 1; i < found; i++)
    for (uint32_t j = i; j > 0 && numbers[j - 1] > numbers[j]; j--) { uint32_t t = numbers[j]; numbers[j] = numbers[j - 1]; numbers[j - 1] = t; }
  // From the newest back: each older segment keeps only seqs below the next one's first; only the newest max stay.
  static Segment kept[FLASH_LOG_MAX_SEGMENTS];
  uint32_t k = 0, limit = 0;
  for (uint32_t i = found; i-- > 0;) {
    Segment s;
    if (k < _max && scan(numbers[i], &s, limit)) {
      kept[k++] = s;
      limit = s.first;
    } else {
      store->remove(numbers[i]);
    }
  }
  for (uint32_t i = k; i-- > 0;) {
    _segs[_n++] = kept[i];
    _records += kept[i].records;
  }
  // A newest segment cut short by a failed write takes no more appends.
  if (_n && _segs[_n - 1].bytes < store->size(_segs[_n - 1].number)) _sealed = true;
}

void FlashLog::dropOldest() {
  if (!_n) return;
  _store->remove(_segs[0].number);
  if (_cur_valid && _cur_number == _segs[0].number) _cur_valid = false;
  _records -= _segs[0].records;
  _dropped += _segs[0].records;
  memmove(&_segs[0], &_segs[1], (_n - 1) * sizeof(Segment));
  _n--;
}

bool FlashLog::append(const uint8_t* records, uint32_t len) {
  if (!enabled() || len == 0) return true;
  // What the chunk holds; it must be whole records.
  uint32_t first = 0, last = 0, count = 0, off = 0;
  while (off + BUF_REC_HDR <= len) {
    const uint32_t seq = getU32(records + off);
    if (!count) first = seq;
    last = seq;
    count++;
    off += BUF_REC_HDR + records[off + 15];
  }
  if (off != len || count == 0) return false;
  if (_n && first <= _segs[_n - 1].last) return false;   // out of order: never stored
  const bool fresh = _n == 0 || _sealed || _segs[_n - 1].bytes + len > _seg_bytes;
  if (fresh) {
    while (_n >= _max) dropOldest();
    const uint32_t number = _n ? _segs[_n - 1].number + 1 : 1;
    if (!_store->append(number, records, len)) {
      _store->remove(number);   // a partial new file goes
      return false;
    }
    _segs[_n++] = Segment{ number, first, last, len, count };
    _sealed = false;
  } else {
    Segment& s = _segs[_n - 1];
    if (!_store->append(s.number, records, len)) {
      _sealed = true;   // its tail may be partial: the index keeps the whole records and the next chunk opens a new segment
      return false;
    }
    s.last = last;
    s.bytes += len;
    s.records += count;
  }
  _records += count;
  return true;
}

uint16_t FlashLog::read(uint32_t since, uint32_t stop_before, uint8_t* out, uint16_t max_bytes, uint16_t* out_len, uint32_t* next,
                        uint32_t now_ms, uint32_t now_epoch, uint32_t boot_seq) {
  *out_len = 0;
  *next = since;
  if (!enabled() || !_n) return 0;
  if (since < _segs[0].first) since = _segs[0].first;
  *next = since;
  uint32_t i = 0;
  while (i < _n && _segs[i].last < since) i++;
  if (i == _n) return 0;
  uint32_t off = 0;
  if (_cur_valid && _cur_number == _segs[i].number && _cur_seq <= since) off = _cur_offset;
  uint16_t n = 0, w = 0;
  uint8_t hdr[BUF_REC_HDR], pkt[255];
  while (i < _n) {
    const Segment& s = _segs[i];
    while (off + BUF_REC_HDR <= s.bytes) {
      if (_store->read(s.number, off, hdr, BUF_REC_HDR) != BUF_REC_HDR) { *out_len = w; return n; }
      const uint32_t seq = getU32(hdr);
      const uint8_t len = hdr[15];
      if (seq >= stop_before) { *out_len = w; *next = stop_before > *next ? stop_before : *next; return n; }
      if (seq < since) { off += BUF_REC_HDR + len; continue; }
      if (w + 1 + BUF_OUT_HDR + len > max_bytes) {
        _cur_number = s.number; _cur_offset = off; _cur_seq = seq; _cur_valid = true;
        *out_len = w;
        return n;
      }
      if (_store->read(s.number, off + BUF_REC_HDR, pkt, len) != len) { *out_len = w; return n; }
      w += formatBufferRecord(hdr, pkt, out + w, now_ms, now_epoch, seq >= boot_seq);
      n++;
      *next = seq + 1;
      off += BUF_REC_HDR + len;
    }
    i++;
    off = 0;
  }
  *out_len = w;
  return n;
}

}  // namespace portal
