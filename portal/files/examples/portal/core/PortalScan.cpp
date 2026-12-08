#include "PortalScan.h"
#include "PortalProtocol.h"

namespace portal {

static uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static void put32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

uint8_t scanParse(const uint8_t* data, uint16_t len, ScanRequest* out) {
  if (len != SCAN_REQUEST_LEN) return ERR_INVALID_LENGTH;
  out->start_khz = le32(data);
  out->stop_khz = le32(data + 4);
  out->step_khz = le16(data + 8);
  out->bw_10hz = le16(data + 10);
  out->duration_s = le16(data + 12);
  out->mode = data[14];
  out->settle_us = le16(data + 15);
  return 0;
}

bool scanBandFor(uint32_t main_khz, uint32_t* lo_khz, uint32_t* hi_khz) {
  static const uint32_t bands[][2] = { { 902000, 928000 }, { 863000, 876000 }, { 433050, 434790 } };
  for (const auto& b : bands) {
    if (main_khz >= b[0] && main_khz <= b[1]) { *lo_khz = b[0]; *hi_khz = b[1]; return true; }
  }
  return false;
}

uint8_t scanPlan(const ScanRequest& req, uint32_t main_khz, ScanPlan* out) {
  uint32_t lo, hi;
  if (!scanBandFor(main_khz, &lo, &hi)) return ERR_UNSUPPORTED;
  if (req.mode > SCAN_ZERO_SPAN) return ERR_INVALID_PARAM;
  if (req.bw_10hz != 6250 && req.bw_10hz != 12500 && req.bw_10hz != 25000) return ERR_INVALID_PARAM;
  if (req.duration_s > SCAN_MAX_S) return ERR_INVALID_PARAM;
  uint16_t settle = req.settle_us ? req.settle_us : SCAN_DEFAULT_SETTLE_US;
  if (settle < 200 || settle > 5000) return ERR_INVALID_PARAM;
  if (req.start_khz < lo || req.start_khz > hi) return ERR_INVALID_PARAM;
  out->start_khz = req.start_khz;
  out->bw_khz = req.bw_10hz / 100.0f;
  out->duration_ms = (uint32_t)(req.duration_s ? req.duration_s : SCAN_DEFAULT_S) * 1000UL;
  out->settle_us = settle;
  out->mode = req.mode;
  if (req.mode == SCAN_ZERO_SPAN) {
    out->step_khz = 0;
    out->bins = SCAN_CHUNK;
    return 0;
  }
  if (req.step_khz == 0 || req.stop_khz <= req.start_khz || req.stop_khz > hi) return ERR_INVALID_PARAM;
  uint32_t bins = (req.stop_khz - req.start_khz) / req.step_khz + 1;
  if (bins < 2 || bins > SCAN_MAX_BINS) return ERR_INVALID_PARAM;
  out->step_khz = req.step_khz;
  out->bins = (uint16_t)bins;
  return 0;
}

int8_t scanByte(float dbm) {
  if (dbm >= 0) return 0;
  if (dbm <= -128) return -128;
  return (int8_t)(dbm - 0.5f);
}

uint16_t scanEncodeChunk(uint16_t seq, uint16_t first, uint16_t total, uint32_t start_khz, uint16_t step_khz,
                         const int8_t* readings, uint8_t count, uint8_t* out) {
  put16(out, seq);
  put16(out + 2, first);
  put16(out + 4, total);
  put32(out + 6, start_khz);
  put16(out + 10, step_khz);
  out[12] = count;
  for (uint8_t i = 0; i < count; i++) out[13 + i] = (uint8_t)readings[i];
  return (uint16_t)(13 + count);
}

}  // namespace portal
