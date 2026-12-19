#include "PortalBuffer.h"
#include <Arduino.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(NRF52_PLATFORM)
  #include <InternalFileSystem.h>
  #define BUF_FS InternalFS
  using namespace Adafruit_LittleFS_Namespace;
  #define RAM_BYTES      (32u * 1024u)
  #define FLASH_SEGMENTS 4u
#elif defined(ESP32)
  #include <SPIFFS.h>
  #include <esp_heap_caps.h>
  #define BUF_FS SPIFFS
  #define RAM_BYTES      (96u * 1024u)
  #define PSRAM_BYTES    (1024u * 1024u)
  #define FLASH_SEGMENTS 16u
#endif

#define SEGMENT_BYTES   (16u * 1024u)
#define FLUSH_MAINS_MS  60000UL
#define FLUSH_BATTERY_MS 600000UL

namespace portal {

static uint8_t* ring_mem = nullptr;
static RollingBuffer* ring = nullptr;
static uint32_t epoch_base = 0, epoch_set_ms = 0;
static uint32_t next_flush_ms = 0;
static uint32_t first_segment = 0, next_segment = 0;   // segment numbers in flash: [first, next)
static uint8_t seg_buf[SEGMENT_BYTES];

static void segmentName(uint32_t n, char* out, size_t cap) { snprintf(out, cap, "/b%06lu.bin", (unsigned long)n); }

static bool readSegment(uint32_t n, uint32_t* len) {
  char name[16];
  segmentName(n, name, sizeof(name));
  File f = BUF_FS.open(name);
  if (!f) return false;
  *len = f.read(seg_buf, sizeof(seg_buf));
  f.close();
  return true;
}

// One directory pass: segment names are "b<number>.bin"; numbers are contiguous.
static void loadSegments() {
  bool any = false;
  uint32_t lo = 0, hi = 0;
  File root = BUF_FS.open("/");
  if (root) {
    for (File f = root.openNextFile(); f; f = root.openNextFile()) {
      const char* name = f.name();
      const char* base = strrchr(name, '/');
      base = base ? base + 1 : name;
      unsigned long n;
      if (sscanf(base, "b%06lu.bin", &n) == 1) {
        if (!any || n < lo) lo = n;
        if (!any || n > hi) hi = n;
        any = true;
      }
      f.close();
    }
    root.close();
  }
  if (!any) { first_segment = next_segment = 0; return; }
  first_segment = lo;
  next_segment = hi + 1;
  for (uint32_t n = first_segment; n < next_segment; n++) {
    uint32_t len = 0;
    if (!readSegment(n, &len)) continue;
    uint32_t off = 0;
    while (off + BUF_REC_HDR <= len) {
      uint32_t rec = BUF_REC_HDR + seg_buf[off + 15];
      if (off + rec > len || !ring->restore(seg_buf + off, rec)) break;
      off += rec;
    }
  }
}

void bufferBegin() {
  uint32_t bytes = RAM_BYTES;
#if defined(ESP32)
  if (psramFound()) {
    ring_mem = (uint8_t*)heap_caps_malloc(PSRAM_BYTES, MALLOC_CAP_SPIRAM);
    if (ring_mem) bytes = PSRAM_BYTES;
  }
#endif
  // Without PSRAM the heap is shared with BLE and Wi-Fi: halve until it fits, then a small static ring.
  while (!ring_mem && bytes >= 8192) {
    ring_mem = (uint8_t*)malloc(bytes);
    if (!ring_mem) bytes /= 2;
  }
  static uint8_t fallback[4096];
  if (!ring_mem) { ring_mem = fallback; bytes = sizeof(fallback); }
  static RollingBuffer rb(ring_mem, bytes);
  ring = &rb;
  loadSegments();
}

RollingBuffer& buffer() { return *ring; }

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

static void flush() {
  uint32_t last = 0;
  uint32_t n = ring->unsaved(seg_buf, sizeof(seg_buf), &last);
  if (n == 0) return;
  char name[16];
  segmentName(next_segment, name, sizeof(name));
#if defined(NRF52_PLATFORM)
  File f = BUF_FS.open(name, FILE_O_WRITE);
#else
  File f = BUF_FS.open(name, "w");
#endif
  if (!f) return;
  size_t w = f.write(seg_buf, n);
  f.close();
  if (w != n) return;
  ring->markSaved(last + 1);
  next_segment++;
  while (next_segment - first_segment > FLASH_SEGMENTS) {
    segmentName(first_segment++, name, sizeof(name));
    BUF_FS.remove(name);
  }
}

void bufferLoop(bool battery) {
  if (!ring) return;
  uint32_t now = millis();
  BufferInfo in = ring->info();
  uint32_t unsaved = in.next_seq > ring->savedSeq() ? in.next_seq - ring->savedSeq() : 0;
  bool due = (int32_t)(now - next_flush_ms) >= 0;
  // Flush early when a quarter of a segment's worth of records waits (about 4 KB).
  bool big = unsaved >= 64;
  if (!(due || big) || unsaved == 0) {
    if (due) next_flush_ms = now + (battery ? FLUSH_BATTERY_MS : FLUSH_MAINS_MS);
    return;
  }
  flush();
  next_flush_ms = now + (battery ? FLUSH_BATTERY_MS : FLUSH_MAINS_MS);
}

}  // namespace portal
