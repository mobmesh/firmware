#pragma once

#include <stddef.h>
#include <stdint.h>

// Pure second-channel arithmetic and text: no radio, clock or storage, so the host tests compile it unchanged.

#define MM_MODE_OFF   0
#define MM_MODE_RX    1
#define MM_MODE_RXTX  2

struct MmChannel {
  float freq;                          // MHz
  float bw;                            // kHz
  uint8_t sf;
  uint8_t cr;
};

struct MmProfile {
  MmChannel channel;
  uint8_t mode;
  uint16_t preamble;                   // symbols; 0 = automatic
};

struct MmTiming {
  uint32_t visit_us[2];                // listen time per visit: main, second
  uint16_t tx_preamble[2];             // symbols sent: main stays stock
};

uint16_t mmStockPreamble(uint8_t sf);
MmTiming mmTiming(const MmChannel& main, const MmProfile& second, uint32_t switch_us);
bool mmValid(const MmProfile& p);      // for a profile from storage: off, or settings set radio2 would accept
bool mmOverlaps(const MmChannel& a, const MmChannel& b);
bool mmIsMediaMesh(const MmProfile& p);
// `off`, a preset name, or `f,bw,sf,cr,rx|rxtx[,preamble|auto]`; text is not changed.
bool mmParse(const char* text, MmProfile* out);
// True when a `region get` reply is about exactly this region; the lookup itself matches by prefix.
bool mmRegionReplyNames(const char* reply, const char* name);
void mmFormat(const MmProfile& p, const MmTiming& t, char* out, size_t len);
// The discovery trailer: version, flags, frequency and bandwidth (x1000, little-endian), SF, CR. Writes MM_TRAILER_LEN.
#define MM_TRAILER_LEN 12
void mmTrailer(const MmProfile& p, uint8_t* out);
