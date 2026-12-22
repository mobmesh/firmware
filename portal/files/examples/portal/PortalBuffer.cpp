#include "PortalBuffer.h"
#include "core/FlashLog.h"
#include <Arduino.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The RAM ring is the live history everywhere. An ESP32 without PSRAM also keeps about a day in a flash log on SPIFFS;
// PSRAM boards hold that much in RAM, and nRF52 flash is too small and wears too fast.
#if defined(NRF52_PLATFORM)
  #include <InternalFileSystem.h>
  #define BUF_FS InternalFS
  using namespace Adafruit_LittleFS_Namespace;
  #define RAM_BYTES      (32u * 1024u)
#elif defined(ESP32)
  #include <SPIFFS.h>
  #include <esp_heap_caps.h>
  #define BUF_FS SPIFFS
  #define RAM_BYTES      (16u * 1024u)   // the flash log holds the history: the ring only buffers a few chunks
  #define HEAP_RESERVE   (48u * 1024u)   // left free for Wi-Fi, BLE and mDNS after the ring is taken
  #define PSRAM_BYTES    (1024u * 1024u)
  #define HAS_FLASH_LOG  1
#endif

#define LOG_SEGMENT_BYTES (32u * 1024u)
#define LOG_TARGET_BYTES  (700u * 1024u)     // about 24 h at 5 packets a minute
#define LOG_CHUNK_BYTES   4096u              // one flash sector per write
#define LOG_CHECK_MS      1000UL             // how often the loop looks at the unsaved records
#define LOG_FAIL_WAIT_MS  60000UL            // after a failed write: no retry before this
#define BOOT_SEQ_GAP      8192u              // above any ring's unsaved records, so a seq lost in a reboot is never reused

namespace portal {

static uint8_t* ring_mem = nullptr;
static RollingBuffer* ring = nullptr;
static uint32_t epoch_base = 0, epoch_set_ms = 0;
static FlashLog flash_log;
static uint32_t boot_seq = 1;   // the first seq of this boot: rx_ms means something from here on

#define MAX_LEFTOVERS 40u

// Earlier builds saved the history as "b<number>.bin" segments: they are removed once, freeing the space.
static void removeLeftoverSegments() {
  static char names[MAX_LEFTOVERS][16];
  uint32_t n = 0;
  File root = BUF_FS.open("/");
  if (!root) return;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    const char* name = f.name();
    const char* base = strrchr(name, '/');
    base = base ? base + 1 : name;
    unsigned long num;
    if (sscanf(base, "b%06lu.bin", &num) == 1 && n < MAX_LEFTOVERS) snprintf(names[n++], sizeof(names[0]), "/b%06lu.bin", num);
    f.close();
  }
  root.close();
  // Removed after the listing: deleting while the directory is open is unsafe on LittleFS.
  for (uint32_t i = 0; i < n; i++) BUF_FS.remove(names[i]);
}

#if HAS_FLASH_LOG
// The flash log's segments as "/h<number>.bin" on SPIFFS; one read handle is kept open between reads.
class SpiffsLogStore : public LogStore {
  File _rf;
  uint32_t _rf_number = 0;
  static void name(uint32_t n, char* out) { snprintf(out, 16, "/h%06lu.bin", (unsigned long)n); }
  void closeRead() { if (_rf) _rf.close(); _rf_number = 0; }
public:
  uint32_t list(uint32_t* numbers, uint32_t cap) override {
    uint32_t n = 0;
    File root = SPIFFS.open("/");
    if (!root) return 0;
    for (File f = root.openNextFile(); f; f = root.openNextFile()) {
      const char* nm = f.name();
      const char* base = strrchr(nm, '/');
      base = base ? base + 1 : nm;
      unsigned long num;
      if (sscanf(base, "h%06lu.bin", &num) == 1 && n < cap) numbers[n++] = (uint32_t)num;
      f.close();
    }
    root.close();
    return n;
  }
  uint32_t size(uint32_t number) override {
    char nm[16];
    name(number, nm);
    File f = SPIFFS.open(nm, "r");
    if (!f) return 0;
    uint32_t s = f.size();
    f.close();
    return s;
  }
  uint32_t read(uint32_t number, uint32_t offset, uint8_t* out, uint32_t len) override {
    if (!_rf || _rf_number != number) {
      closeRead();
      char nm[16];
      name(number, nm);
      _rf = SPIFFS.open(nm, "r");
      if (!_rf) return 0;
      _rf_number = number;
    }
    if (!_rf.seek(offset)) return 0;
    return _rf.read(out, len);
  }
  bool append(uint32_t number, const uint8_t* data, uint32_t len) override {
    if (_rf_number == number) closeRead();
    char nm[16];
    name(number, nm);
    File f = SPIFFS.open(nm, FILE_APPEND);
    if (!f) return false;
    size_t w = f.write(data, len);
    f.close();
    return w == len;
  }
  void remove(uint32_t number) override {
    if (_rf_number == number) closeRead();
    char nm[16];
    name(number, nm);
    SPIFFS.remove(nm);
  }
};

static SpiffsLogStore spiffs_store;
static uint8_t chunk[LOG_CHUNK_BYTES];
static uint32_t next_check_ms = 0, hold_until_ms = 0;
static bool held = false;

// The log's share of SPIFFS: about a day of packets, at most 45 % of the partition and three quarters of what is free.
static uint32_t logSegments() {
  const uint32_t total = SPIFFS.totalBytes(), used = SPIFFS.usedBytes();
  static uint32_t numbers[FLASH_LOG_MAX_SEGMENTS * 2];
  uint32_t ours = 0, n = spiffs_store.list(numbers, FLASH_LOG_MAX_SEGMENTS * 2);
  for (uint32_t i = 0; i < n; i++) ours += spiffs_store.size(numbers[i]);
  uint32_t budget = LOG_TARGET_BYTES;
  if (budget > total / 100 * 45) budget = total / 100 * 45;
  const uint32_t room = (total > used ? total - used : 0) + ours;
  if (budget > room / 4 * 3) budget = room / 4 * 3;
  return budget / LOG_SEGMENT_BYTES;
}
#endif

void bufferBegin() {
  uint32_t bytes = RAM_BYTES;
  bool psram = false;
#if defined(ESP32)
  if (psramFound()) {
    ring_mem = (uint8_t*)heap_caps_malloc(PSRAM_BYTES, MALLOC_CAP_SPIRAM);
    if (ring_mem) { bytes = PSRAM_BYTES; psram = true; }
  }
#endif
  // Without PSRAM the heap is shared with BLE and Wi-Fi: halve until the reserve stays free, then a small static ring.
  while (!ring_mem && bytes >= 8192) {
#if defined(ESP32)
    if (ESP.getFreeHeap() < bytes + HEAP_RESERVE) { bytes /= 2; continue; }
#endif
    ring_mem = (uint8_t*)malloc(bytes);
    if (!ring_mem) bytes /= 2;
  }
  static uint8_t fallback[4096];
  if (!ring_mem) { ring_mem = fallback; bytes = sizeof(fallback); }
  static RollingBuffer rb(ring_mem, bytes);
  ring = &rb;
  removeLeftoverSegments();
#if HAS_FLASH_LOG
  // The log index comes back from the files; the RAM ring carries on in the same seq space.
  flash_log.begin(&spiffs_store, LOG_SEGMENT_BYTES, psram ? 0 : logSegments());
  if (flash_log.lastSeq()) ring->clear(flash_log.lastSeq() + BOOT_SEQ_GAP);
#else
  (void)psram;
#endif
  boot_seq = ring->info().next_seq;
}

RollingBuffer& buffer() { return *ring; }

BufferInfo bufferInfo() {
  BufferInfo in = ring->info();
  // Unsaved records sit in the ring only; with no flash log every ring drop is lost.
  const uint32_t unsaved = in.next_seq > ring->savedSeq() ? in.next_seq - ring->savedSeq() : 0;
  if (flash_log.enabled() && flash_log.count()) {
    if (!in.count || flash_log.oldestSeq() < in.oldest_seq) in.oldest_seq = flash_log.oldestSeq();
    in.count = flash_log.count() + (unsaved < in.count ? unsaved : in.count);
  }
  in.dropped = ring->lost() + flash_log.dropped();
  return in;
}

uint16_t bufferRead(uint32_t since, uint8_t* out, uint16_t max_bytes, uint16_t* out_len, uint32_t* next) {
  const uint32_t now_ms = millis(), now_epoch = bufferEpoch();
  const BufferInfo in = ring->info();
  const uint32_t ring_oldest = in.count ? in.oldest_seq : in.next_seq;
  // Older than the RAM ring holds: from the flash log, up to where the ring starts.
  if (flash_log.enabled() && since < ring_oldest && flash_log.count() && flash_log.lastSeq() >= since) {
    uint16_t n = flash_log.read(since, ring_oldest, out, max_bytes, out_len, next, now_ms, now_epoch, boot_seq);
    if (n) return n;
  }
  return ring->read(since, out, max_bytes, out_len, next, now_ms, now_epoch);
}

uint32_t bufferMsUntilDue(uint32_t now) {
#if HAS_FLASH_LOG
  if (!flash_log.enabled() || !ring || ring->info().next_seq <= ring->savedSeq()) return 0xFFFFFFFFu;
  const uint32_t due = held && (int32_t)(hold_until_ms - next_check_ms) > 0 ? hold_until_ms : next_check_ms;
  const int32_t d = (int32_t)(due - now);
  return d <= 0 ? 0 : (uint32_t)d;
#else
  (void)now;
  return 0xFFFFFFFFu;
#endif
}

void bufferLoop() {
#if HAS_FLASH_LOG
  if (!flash_log.enabled() || !ring) return;
  const uint32_t now = millis();
  if ((int32_t)(now - next_check_ms) < 0) return;
  next_check_ms = now + LOG_CHECK_MS;
  if (held && (int32_t)(now - hold_until_ms) < 0) return;
  const BufferInfo in = ring->info();
  const uint32_t unsaved = in.next_seq > ring->savedSeq() ? in.next_seq - ring->savedSeq() : 0;
  if (!unsaved) return;
  // Written a sector at a time; sooner only when the ring is nearly full and half of it is unsaved.
  const bool urgent = in.bytes_used + 2 * LOG_CHUNK_BYTES > in.capacity && unsaved * 2 >= in.count;
  uint32_t last = 0;
  const uint32_t n = ring->unsaved(chunk, sizeof(chunk), &last);
  if (!n || (n + BUF_REC_HDR + 255 <= sizeof(chunk) && !urgent)) return;
  if (flash_log.append(chunk, n)) {
    ring->markSaved(last + 1);
    held = false;
  } else {
    held = true;   // no retry on every pass: the next try waits a minute
    hold_until_ms = now + LOG_FAIL_WAIT_MS;
  }
#endif
}

uint32_t bufferEpoch() {
  if (!epoch_base) return 0;
  return epoch_base + (millis() - epoch_set_ms) / 1000;
}

void bufferSetEpoch(uint32_t epoch) {
  epoch_base = epoch;
  epoch_set_ms = millis();
}

uint32_t bufferRecord(uint8_t port, int8_t snr, int8_t rssi, const uint8_t* pkt, uint16_t len) {
  return ring ? ring->push(port, snr, rssi, pkt, len, millis(), bufferEpoch()) : 0;
}

}  // namespace portal
