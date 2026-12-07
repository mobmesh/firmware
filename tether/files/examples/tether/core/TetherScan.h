#pragma once
/*
 * MobMesh tether frequency scanner: request parsing, band limits and frame layout (portable, host-tested).
 * Byte layouts: tether/docs/protocol.md, "Frequency scanner".
 */
#include <stdint.h>
#include <stddef.h>

namespace tether {

static const uint8_t HW_SUB_SCAN_DATA = 0xFC;    // unsolicited: one chunk of readings
static const uint8_t HW_SUB_SCAN_ENDED = 0xFD;   // unsolicited: the scan stopped and the radio is restored

static const uint8_t SCAN_SWEEP = 0;      // step across start..stop
static const uint8_t SCAN_ZERO_SPAN = 1;  // stay on start, sample over time

static const uint16_t SCAN_MAX_BINS = 512;
static const uint16_t SCAN_DEFAULT_S = 30;
static const uint16_t SCAN_MAX_S = 120;
static const uint16_t SCAN_DEFAULT_SETTLE_US = 1000;
static const uint8_t SCAN_CHUNK = 96;     // readings per ScanData frame

enum ScanEnd : uint8_t { SCAN_END_STOPPED = 0, SCAN_END_TIME = 1, SCAN_END_LINK = 2, SCAN_END_ERROR = 3 };

static const size_t SCAN_REQUEST_LEN = 17;

struct ScanRequest {
  uint32_t start_khz;
  uint32_t stop_khz;
  uint16_t step_khz;
  uint16_t bw_10hz;       // scan bandwidth in 10 Hz units: 6250 = 62.5 kHz, 12500 = 125 kHz, 25000 = 250 kHz
  uint16_t duration_s;    // 0 = default
  uint8_t mode;
  uint16_t settle_us;     // 0 = default
};

struct ScanPlan {
  uint32_t start_khz;
  uint16_t step_khz;      // 0 in zero-span
  uint16_t bins;          // readings per sweep; zero-span: readings per frame
  float bw_khz;
  uint32_t duration_ms;
  uint16_t settle_us;
  uint8_t mode;
};

// Decodes the 17-byte StartScan payload (little endian). Returns 0 or an error code.
uint8_t scanParse(const uint8_t* data, uint16_t len, ScanRequest* out);

// The band the main channel sits in, in kHz; false when the scanner does not cover it.
bool scanBandFor(uint32_t main_khz, uint32_t* lo_khz, uint32_t* hi_khz);

// Checks a request against the main channel's band and fills the plan. Returns 0 or an error code.
uint8_t scanPlan(const ScanRequest& req, uint32_t main_khz, ScanPlan* out);

// Rounds a reading in dBm to the byte sent: -128..0.
int8_t scanByte(float dbm);

// ScanData payload: seq u16, first u16, total u16, start kHz u32, step kHz u16, count u8, readings i8.
// Returns the bytes written (out needs 13 + count).
uint16_t scanEncodeChunk(uint16_t seq, uint16_t first, uint16_t total, uint32_t start_khz, uint16_t step_khz,
                         const int8_t* readings, uint8_t count, uint8_t* out);

}  // namespace tether
