#pragma once
/*
 * MobMesh portal: rolling buffer of everything heard (portable, host-tested).
 *
 * A byte ring of records, oldest dropped first. Every record has a sequence number that
 * only goes up, so a client reads "everything after N" and the portal keeps no per-client
 * state; nothing is removed on delivery. Records not yet saved to flash are handed out in
 * batches (unsaved()) and loaded back after a reboot (restore()).
 *
 * Record in the ring: seq u32, rx_epoch u32 (0 = clock unknown), rx_ms u32, port u8, snr i8,
 * rssi i8, len u8, packet.
 */
#include <stdint.h>
#include <stddef.h>

namespace portal {

static const uint16_t BUF_REC_HDR = 16;
static const uint16_t BUF_OUT_HDR = 15;          // seq u32, rx_epoch u32, age_s u32, port, snr, rssi (then len, packet)
static const uint32_t AGE_UNKNOWN = 0xFFFFFFFFu;

// Writes one stored record (16-byte header, then packet) in the ReadBuffer layout; rx_ms counts only when rx_ms_valid (same boot). Returns bytes written.
uint16_t formatBufferRecord(const uint8_t* hdr, const uint8_t* pkt, uint8_t* out, uint32_t now_ms, uint32_t now_epoch, bool rx_ms_valid);

struct BufferInfo {
  uint32_t oldest_seq;   // 0 when empty
  uint32_t next_seq;
  uint32_t count;
  uint32_t bytes_used;
  uint32_t capacity;
  uint32_t dropped;
};

class RollingBuffer {
  uint8_t* _buf;
  uint32_t _size;
  uint32_t _head;       // offset of the oldest record
  uint32_t _used;
  uint32_t _count;
  uint32_t _next_seq;
  uint32_t _dropped;
  uint32_t _saved_seq;  // records below this are in flash
  uint32_t _lost;       // dropped before they reached flash
  uint8_t at(uint32_t off) const { return _buf[(_head + off) % _size]; }
  uint32_t u32At(uint32_t off) const;
  void dropOldest();
  // Offset (from _head) of the first record with seq >= seq, or _used when none.
  uint32_t find(uint32_t seq, uint32_t* index) const;
public:
  RollingBuffer(uint8_t* buf, uint32_t size) : _buf(buf), _size(size) { clear(1); }
  void clear(uint32_t next_seq);
  // Keeps one packet (1..255 bytes). Returns its sequence number, 0 for a bad length.
  uint32_t push(uint8_t port, int8_t snr, int8_t rssi, const uint8_t* pkt, uint16_t len,
                uint32_t now_ms, uint32_t now_epoch);
  BufferInfo info() const;
  // Whole records with seq >= since, written as [len u8, seq u32, rx_epoch u32, age_s u32, port, snr, rssi, packet]
  // until max_bytes. Returns how many; *next is the seq to ask for next time.
  uint16_t read(uint32_t since, uint8_t* out, uint16_t max_bytes, uint16_t* out_len, uint32_t* next,
                uint32_t now_ms, uint32_t now_epoch) const;
  // Raw ring records not yet saved, as stored, up to max_bytes; mark them with markSaved(next_seq).
  uint32_t unsaved(uint8_t* out, uint32_t max_bytes, uint32_t* last_seq) const;
  void markSaved(uint32_t seq_after) { _saved_seq = seq_after; }
  // A raw record from flash (after a reboot): kept with its seq; rx_ms is meaningless now.
  bool restore(const uint8_t* rec, uint32_t len);
  uint32_t savedSeq() const { return _saved_seq; }
  // Records dropped from the ring that never reached flash (all drops where nothing is saved).
  uint32_t lost() const { return _lost; }
};

}  // namespace portal
