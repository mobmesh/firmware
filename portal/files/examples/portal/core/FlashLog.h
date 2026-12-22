#pragma once
/*
 * MobMesh portal: about a day of packet history in flash, behind the RAM ring (portable, host-tested).
 *
 * Records are stored exactly as in the RAM ring (16-byte header, then the packet) and appended in
 * chunks to numbered segment files; the oldest segment is deleted when the budget is reached.
 * The index (first and last seq per segment) lives in RAM and is rebuilt from the files at boot.
 * ReadBuffer serves from here the seqs older than the RAM ring holds, in the same seq space.
 */
#include <stdint.h>
#include "RollingBuffer.h"

namespace portal {

// Segment files, one per number; the platform implements it on SPIFFS, the host tests in memory.
class LogStore {
public:
  virtual ~LogStore() {}
  virtual uint32_t list(uint32_t* numbers, uint32_t cap) = 0;   // segment numbers present, any order
  virtual uint32_t size(uint32_t number) = 0;
  virtual uint32_t read(uint32_t number, uint32_t offset, uint8_t* out, uint32_t len) = 0;   // bytes read
  virtual bool append(uint32_t number, const uint8_t* data, uint32_t len) = 0;              // false unless all written
  virtual void remove(uint32_t number) = 0;
};

static const uint32_t FLASH_LOG_MAX_SEGMENTS = 48;

class FlashLog {
public:
  struct Segment { uint32_t number, first, last, bytes, records; };

  // Rebuilds the index from the files: a segment is kept up to its last whole record below the next segment's first seq;
  // empty or unreadable ones are deleted, and the oldest go while more than max_segments remain (all of them for zero).
  void begin(LogStore* store, uint32_t segment_bytes, uint32_t max_segments);

  bool enabled() const { return _store != nullptr && _max > 0; }
  uint32_t oldestSeq() const { return _n ? _segs[0].first : 0; }   // 0 when empty
  uint32_t lastSeq() const { return _n ? _segs[_n - 1].last : 0; }
  uint32_t count() const { return _records; }
  uint32_t dropped() const { return _dropped; }
  uint32_t segments() const { return _n; }

  // Appends whole raw records (as RollingBuffer::unsaved gives them); a new segment starts when this one is full.
  // False when the write failed: that segment takes no more, and nothing is retried here.
  bool append(const uint8_t* records, uint32_t len);

  // Records with since <= seq < stop_before, as RollingBuffer::read writes them; rx_ms counts for seqs from boot_seq on.
  // *next is the seq to ask for next; returns how many records.
  uint16_t read(uint32_t since, uint32_t stop_before, uint8_t* out, uint16_t max_bytes, uint16_t* out_len, uint32_t* next,
                uint32_t now_ms, uint32_t now_epoch, uint32_t boot_seq);

private:
  LogStore* _store = nullptr;
  uint32_t _seg_bytes = 0, _max = 0;
  Segment _segs[FLASH_LOG_MAX_SEGMENTS];
  uint32_t _n = 0;
  uint32_t _records = 0, _dropped = 0;
  bool _sealed = false;            // the newest segment failed a write: the next append opens a new one
  // Where the last read stopped, so a catch-up reads on without scanning the segment again.
  uint32_t _cur_number = 0, _cur_offset = 0, _cur_seq = 0;
  bool _cur_valid = false;

  bool scan(uint32_t number, Segment* seg, uint32_t limit);   // limit: stop at this seq, 0 for none
  void dropOldest();
};

}  // namespace portal
