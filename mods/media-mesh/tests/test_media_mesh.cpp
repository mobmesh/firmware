#include <helpers/media_mesh/MediaMeshProfile.h>

#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main() {
  MmProfile p;
  char text[64];

  CHECK(mmParse("off", &p) && p.mode == MM_MODE_OFF);
  CHECK(mmParse("mediamesh", &p) && p.mode == MM_MODE_RXTX && p.channel.bw == 250.0f && p.channel.sf == 7 && p.preamble == 0);
  CHECK(mmIsMediaMesh(p));
  CHECK(mmParse("mediamesh-range", &p) && p.channel.bw == 125.0f && mmIsMediaMesh(p));
  CHECK(mmParse("911.15,250,7,5,rxtx", &p) && mmIsMediaMesh(p));
  CHECK(mmParse("910.5,500,8,5,rx", &p) && p.mode == MM_MODE_RX && !mmIsMediaMesh(p));
  CHECK(mmParse("910.5,500,8,5,rx,88", &p) && p.preamble == 88);
  CHECK(mmParse("910.5,500,8,5,rx,auto", &p) && p.preamble == 0);
  CHECK(!mmParse("910.5,500,8,5", &p));
  CHECK(!mmParse("910.5,500,8,5,both", &p));
  CHECK(!mmParse("910.5,333,8,5,rx", &p));
  const char* bandwidths[] = {"7.8", "10.4", "15.6", "20.8", "31.25", "41.7", "62.5", "125", "250", "500"};
  for (const char* bw : bandwidths) {
    char tuple[40];
    snprintf(tuple, sizeof(tuple), "910.5,%s,8,5,rx", bw);
    CHECK(mmParse(tuple, &p));
  }
  CHECK(!mmParse("910.5,500,13,5,rx", &p));
  CHECK(!mmParse("910.5,500,8,9,rx", &p));
  CHECK(!mmParse("910.5,500,8,5,rx,4", &p));
  CHECK(!mmParse("910.5,500,8,5,rx,32,9", &p));
  CHECK(!mmParse("garbage", &p));

  // What a damaged or hand-edited file could hold; off needs no other field.
  CHECK(mmParse("911.15,250,7,5,rxtx", &p) && mmValid(p));
  p.channel.sf = 13;
  CHECK(!mmValid(p));
  mmParse("911.15,250,7,5,rxtx", &p);
  p.channel.bw = 0;
  CHECK(!mmValid(p));
  mmParse("911.15,250,7,5,rxtx", &p);
  p.mode = 3;
  CHECK(!mmValid(p));
  memset(&p, 0, sizeof(p));
  CHECK(mmValid(p));

  MmChannel main = {910.525f, 62.5f, 7, 5};
  mmParse("mediamesh", &p);
  CHECK(!mmOverlaps(main, p.channel));
  MmChannel close = {910.7f, 500.0f, 7, 5};
  CHECK(mmOverlaps(main, close));

  // The published 9,421 microsecond slow visit, two of them within the stock 32-symbol main preamble.
  MmTiming t = mmTiming(main, p, 1500);
  CHECK(t.visit_us[0] == 9421);
  CHECK(t.visit_us[1] == 32768 - 9421 - 3000);
  CHECK(t.tx_preamble[0] == 32);
  CHECK(t.tx_preamble[1] == 48);

  // A slower switch needs a longer preamble on the fast channel, and main never changes.
  t = mmTiming(main, p, 4400);
  CHECK(t.tx_preamble[0] == 32);
  CHECK(t.tx_preamble[1] == 56);
  CHECK(t.visit_us[1] == 32768 - 9421 - 8800);

  // Too little spare time still leaves the fast channel its minimum visit.
  t = mmTiming(main, p, 20000);
  CHECK(t.visit_us[1] == 2356);

  // A fixed preamble is sent as asked.
  mmParse("911.15,250,7,5,rxtx,96", &p);
  t = mmTiming(main, p, 1500);
  CHECK(t.tx_preamble[1] == 96);

  // A slower second channel sets its own preamble, and main takes the fast visit.
  MmChannel fast_main = {910.525f, 500.0f, 7, 5};
  mmParse("911.5,62.5,7,5,rxtx", &p);
  t = mmTiming(fast_main, p, 1500);
  CHECK(t.visit_us[1] == 9421);
  CHECK(t.visit_us[0] > 9421);
  CHECK(t.tx_preamble[0] == 32);
  CHECK(t.tx_preamble[1] == 32);

  mmParse("mediamesh", &p);
  t = mmTiming(main, p, 1500);
  mmFormat(p, t, text, sizeof(text));
  CHECK(strcmp(text, "> 911.150,250.000,7,5,rxtx,48 (auto)") == 0);
  mmParse("off", &p);
  mmFormat(p, t, text, sizeof(text));
  CHECK(strcmp(text, "> off") == 0);

  CHECK(mmRegionReplyNames(" mediamesh F", "mediamesh"));
  CHECK(mmRegionReplyNames(" mediamesh ", "mediamesh"));
  CHECK(mmRegionReplyNames(" mediamesh", "mediamesh"));
  CHECK(mmRegionReplyNames(" mediamesh (parent) F", "mediamesh"));
  CHECK(!mmRegionReplyNames(" mediamesh2 F", "mediamesh"));
  CHECK(!mmRegionReplyNames("Err - unknown region", "mediamesh"));

  uint8_t trailer[MM_TRAILER_LEN];
  mmParse("mediamesh", &p);
  mmTrailer(p, trailer);
  uint32_t freq = trailer[2] | trailer[3] << 8 | trailer[4] << 16 | (uint32_t)trailer[5] << 24;
  uint32_t bw = trailer[6] | trailer[7] << 8 | trailer[8] << 16 | (uint32_t)trailer[9] << 24;
  CHECK(trailer[0] == 1);
  CHECK(trailer[1] == (1 | (2 << 1)));
  CHECK(freq == 911150);
  CHECK(bw == 250000);
  CHECK(trailer[10] == 7 && trailer[11] == 5);

  printf(failures ? "%d FAILED\n" : "OK\n", failures);
  return failures ? 1 : 0;
}
