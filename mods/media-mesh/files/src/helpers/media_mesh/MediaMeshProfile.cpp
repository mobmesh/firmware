#include <helpers/media_mesh/MediaMeshProfile.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LISTEN_SYMBOLS    4.6
#define MIN_PREAMBLE      32.0
#define MAX_PREAMBLE      512.0
#define ACQUIRE_SYMBOLS   16.0
#define SPACING_GUARD_KHZ 6.0f
#define MEDIAMESH_MHZ     911.150f

static double symbolUs(const MmChannel& c) {
  return (double)(1UL << c.sf) * 1000.0 / c.bw;
}

static uint16_t roundPreamble(double symbols) {
  if (symbols < MIN_PREAMBLE) symbols = MIN_PREAMBLE;
  symbols = ceil(symbols / 8.0) * 8.0;
  return (uint16_t)(symbols > MAX_PREAMBLE ? MAX_PREAMBLE : symbols);
}

uint16_t mmStockPreamble(uint8_t sf) {
  return sf <= 8 ? 32 : 16;
}

// Two visits to the slow channel fit in its preamble; the fast one takes what is left.
MmTiming mmTiming(const MmChannel& main, const MmProfile& second, uint32_t switch_us) {
  const double t_main = symbolUs(main), t_second = symbolUs(second.channel);
  const bool main_slow = t_main >= t_second;
  const double t_slow = main_slow ? t_main : t_second, t_fast = main_slow ? t_second : t_main;
  const double overhead = 2.0 * switch_us;
  const double slow_visit = ceil(LISTEN_SYMBOLS * t_slow), min_fast = ceil(LISTEN_SYMBOLS * t_fast);
  // Neighbours on the main channel keep stock preambles, so a slow main sets the budget.
  const double slow_preamble = main_slow ? mmStockPreamble(main.sf)
                                         : roundPreamble(2.0 * (slow_visit + min_fast + overhead) / t_slow);
  const double spare = slow_preamble / 2.0 * t_slow - slow_visit - overhead;
  const double fast_visit = spare > min_fast ? floor(spare) : min_fast;
  const uint16_t fast_preamble = roundPreamble((slow_visit + overhead) / t_fast + ACQUIRE_SYMBOLS);

  MmTiming t;
  t.visit_us[0] = (uint32_t)(main_slow ? slow_visit : fast_visit);
  t.visit_us[1] = (uint32_t)(main_slow ? fast_visit : slow_visit);
  t.tx_preamble[0] = mmStockPreamble(main.sf);
  t.tx_preamble[1] = second.preamble ? second.preamble : (main_slow ? fast_preamble : (uint16_t)slow_preamble);
  return t;
}

bool mmOverlaps(const MmChannel& a, const MmChannel& b) {
  return fabsf(a.freq - b.freq) * 1000.0f < (a.bw + b.bw) / 2.0f + SPACING_GUARD_KHZ;
}

bool mmIsMediaMesh(const MmProfile& p) {
  return p.mode != MM_MODE_OFF && fabsf(p.channel.freq - MEDIAMESH_MHZ) < 0.0005f
         && (p.channel.bw == 250.0f || p.channel.bw == 125.0f) && p.channel.sf == 7 && p.channel.cr == 5;
}

static bool validBandwidth(float bw) {
  static const float allowed[] = {7.8f, 10.4f, 15.6f, 20.8f, 31.25f, 41.7f, 62.5f, 125.0f, 250.0f, 500.0f};
  for (float b : allowed) {
    if (fabsf(b - bw) < 0.01f) return true;
  }
  return false;
}

bool mmValid(const MmProfile& p) {
  if (p.mode == MM_MODE_OFF) return true;
  return p.mode <= MM_MODE_RXTX && p.channel.freq >= 150.0f && p.channel.freq <= 960.0f && validBandwidth(p.channel.bw)
         && p.channel.sf >= 5 && p.channel.sf <= 12 && p.channel.cr >= 5 && p.channel.cr <= 8
         && (p.preamble == 0 || (p.preamble >= 8 && p.preamble <= (uint16_t)MAX_PREAMBLE));
}

bool mmParse(const char* text, MmProfile* out) {
  memset(out, 0, sizeof(*out));
  if (strcmp(text, "off") == 0) return true;
  const char* tuple = text;
  if (strcmp(text, "mediamesh") == 0) tuple = "911.150,250,7,5,rxtx";
  else if (strcmp(text, "mediamesh-range") == 0) tuple = "911.150,125,7,5,rxtx";

  char buf[48], *parts[6] = {};
  if (strlen(tuple) >= sizeof(buf)) return false;
  strcpy(buf, tuple);
  int n = 0;
  for (char* p = strtok(buf, ","); p && n < 7; p = strtok(nullptr, ",")) {
    if (n == 6) return false;
    parts[n++] = p;
  }
  if (n < 5) return false;

  out->channel.freq = (float)atof(parts[0]);
  out->channel.bw = (float)atof(parts[1]);
  int sf = atoi(parts[2]), cr = atoi(parts[3]);
  if (sf < 0 || sf > 255 || cr < 0 || cr > 255) return false;
  out->channel.sf = (uint8_t)sf;
  out->channel.cr = (uint8_t)cr;
  if (strcmp(parts[4], "rx") == 0) out->mode = MM_MODE_RX;
  else if (strcmp(parts[4], "rxtx") == 0) out->mode = MM_MODE_RXTX;
  else return false;
  if (n == 6 && strcmp(parts[5], "auto") != 0 && strcmp(parts[5], "0") != 0) {
    int preamble = atoi(parts[5]);
    if (preamble < 8 || preamble > (int)MAX_PREAMBLE) return false;
    out->preamble = (uint16_t)preamble;
  }
  return mmValid(*out);
}

bool mmRegionReplyNames(const char* reply, const char* name) {
  while (*reply == ' ') reply++;
  size_t len = strlen(name);
  return strncmp(reply, name, len) == 0 && (reply[len] == ' ' || reply[len] == 0);
}

void mmFormat(const MmProfile& p, const MmTiming& t, char* out, size_t len) {
  if (p.mode == MM_MODE_OFF) {
    snprintf(out, len, "> off");
    return;
  }
  snprintf(out, len, "> %.3f,%.3f,%u,%u,%s,%u%s", p.channel.freq, p.channel.bw, p.channel.sf, p.channel.cr,
           p.mode == MM_MODE_RX ? "rx" : "rxtx", t.tx_preamble[1], p.preamble ? "" : " (auto)");
}

static void put32(uint8_t* out, uint32_t v) {
  for (int i = 0; i < 4; i++) out[i] = (uint8_t)(v >> (8 * i));
}

void mmTrailer(const MmProfile& p, uint8_t* out) {
  memset(out, 0, MM_TRAILER_LEN);
  out[0] = 1;
  if (p.mode == MM_MODE_OFF) return;
  out[1] = (uint8_t)(1 | (p.mode << 1));
  put32(&out[2], (uint32_t)(p.channel.freq * 1000.0f + 0.5f));
  put32(&out[6], (uint32_t)(p.channel.bw * 1000.0f + 0.5f));
  out[10] = p.channel.sf;
  out[11] = p.channel.cr;
}
