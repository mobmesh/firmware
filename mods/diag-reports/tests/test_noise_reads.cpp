#include <helpers/diag_reports/DiagNoise.h>

#include "check.h"

#define NOW 500016U                    // local midnight at tz 0

static DiagStore store;
static DiagOut out;

static NoiseView quietView(uint32_t hours = 24) {
  storeInit(store);
  for (uint32_t k = 24 - hours; k < 24; k++) storeNoiseHour(store, NOW - 24 + k, -112, STORE_LNA_ON, true, 100, 0);
  return noiseAnalyse(store, NOW, 0, STORE_LNA_ON, NOISE_NO_MARGIN);
}

static bool has(const char* text) { return strstr(out.buf, text) != nullptr; }
#define HAS(text) do { if (!has(text)) { printf("FAIL %s:%d missing '%s' in\n%s\n", __FILE__, __LINE__, text, out.buf); failures++; } } while (0)
#define HAS_NOT(text) do { if (has(text)) { printf("FAIL %s:%d unexpected '%s' in\n%s\n", __FILE__, __LINE__, text, out.buf); failures++; } } while (0)

// Fits the reply limits and a phone: 37 characters a line.
static void checkShape() {
  char line[200];
  CHECK(!out.truncated && outRowCount(out) <= DIAG_ROWS_MAX);
  for (int i = 0; outGetLine(out, i, line, sizeof(line)); i++) {
    int chars = 0;
    for (const char* c = line; *c; c++) chars += (*c & 0xC0) != 0x80;
    if (chars > 37) {
      printf("FAIL line too wide (%d): %s\n", chars, line);
      failures++;
    }
  }
}

static void format(const NoiseView& v) {
  DiagNote note;
  noteReset(note);
  noteAdd(note, "relation line");
  outReset(out);
  noiseFormat(v, "C5FB", nullptr, 0, &note, out);
  checkShape();
  // Diag speaks in plain words: never a counter name.
  HAS_NOT("hdr");
  HAS_NOT("spi");
  HAS_NOT("crc");
}

int main() {
  // Thresholds: 20% of 50 or more reads; 19% or 49 reads is not enough.
  struct Edge { uint32_t noise, reads; bool lead; };
  const Edge edges[] = {
    {49, 49, false}, {10, 50, true}, {9, 50, false}, {19, 100, false}, {20, 100, true},
    {199, 1000, false}, {200, 1000, true}, {0, 0, false}, {500, 500, true},
  };
  for (const Edge& e : edges) {
    NoiseView v = quietView();
    noiseMarkReads(v, e.noise, e.reads, NOISE_FIX_SCAN);
    if (v.noise_reads != e.lead) {
      printf("FAIL %s:%d %lu of %lu reads: lead %d\n", __FILE__, __LINE__, (unsigned long)e.noise, (unsigned long)e.reads, v.noise_reads);
      failures++;
    }
  }
  NoiseView v = quietView();
  noiseMarkReads(v, 20, 100, NOISE_FIX_SCAN);
  CHECK(v.noise_read_pct == 20);
  noiseMarkReads(v, 10, 100, NOISE_FIX_SCAN);
  CHECK(!v.noise_reads);   // a later, lower window clears the lead

  // The action from the node's settings: the timeout outranks the LNA; with neither, a scan.
  CHECK(noiseReadFixFor(true, true) == NOISE_FIX_TIMEOUT);
  CHECK(noiseReadFixFor(true, false) == NOISE_FIX_TIMEOUT);
  CHECK(noiseReadFixFor(false, true) == NOISE_FIX_LNA);
  CHECK(noiseReadFixFor(false, false) == NOISE_FIX_SCAN);

  // Each action branch: one action, after the `~`, in place of the relation's advice.
  const struct { bool timeout_on, lna_on; const char* line1; const char* action; } fixes[] = {
    {true, true, "The false-preamble timeout makes", "Try: set radio.rxdc.timeout off"},
    {true, false, "The false-preamble timeout makes", "Try: set radio.rxdc.timeout off"},
    {false, true, "The LNA is lifting noise.", "Try: set radio.fem.rxgain off"},
    {false, false, "Something near the antenna is", "Try: diag radio.rfscan"},
  };
  for (const auto& f : fixes) {
    v = quietView();
    noiseMarkReads(v, 40, 100, noiseReadFixFor(f.timeout_on, f.lna_on));
    format(v);
    HAS("\U0001F50A Noise: \U0001F7E1 Noise Mistaken for Packets");
    HAS("~\n40% of reads were noise.\n");
    HAS(f.line1);
    HAS(f.action);
    HAS_NOT("relation line");
    HAS_NOT("Quiet Site");
    HAS_NOT("Nothing to fix.");
    int tries = 0;
    for (const char* p = out.buf; (p = strstr(p, "Try: ")) != nullptr; p++) tries++;
    CHECK(tries == 1);
  }

  // Below the threshold the report is unchanged: quiet, with the relation's lines.
  v = quietView();
  noiseMarkReads(v, 19, 100, NOISE_FIX_TIMEOUT);
  format(v);
  HAS("Quiet Site");
  HAS("relation line");
  HAS_NOT("Mistaken");

  // A freeze or a red verdict keeps the lead.
  v = quietView();
  v.kind = NOISE_K_FREEZES;
  noiseMarkReads(v, 50, 100, NOISE_FIX_SCAN);
  CHECK(!v.noise_reads);
  v = quietView();
  v.level = DIAG_PROBLEM;
  noiseMarkReads(v, 50, 100, NOISE_FIX_SCAN);
  CHECK(!v.noise_reads);
  // A yellow verdict gives way.
  v = quietView();
  v.kind = NOISE_K_LOUD_OK;
  v.level = DIAG_CAUTION;
  noiseMarkReads(v, 50, 100, NOISE_FIX_SCAN);
  CHECK(v.noise_reads);

  // While still watching, and even before the first hour, the verdict shows once the reads are there.
  v = quietView(2);
  noiseMarkReads(v, 30, 60, NOISE_FIX_LNA);
  format(v);
  HAS("Noise Mistaken for Packets");
  HAS("2 of 24h watched so far.");
  storeInit(store);
  v = noiseAnalyse(store, NOW, 0, STORE_LNA_ON, NOISE_NO_MARGIN);
  noiseMarkReads(v, 30, 60, NOISE_FIX_LNA);
  format(v);
  HAS("Noise Mistaken for Packets");
  HAS_NOT("The first hour closes");

  // The window: closed hours in the 24 before now; the hour in progress and older hours stay out.
  NoiseReads r;
  noiseReadsClear(r);
  uint32_t noise, reads;
  noiseReadsWindow(r, NOW, &noise, &reads);
  CHECK(noise == 0 && reads == 0);
  noiseReadsAddHour(r, NOW - 24, 7, 20);
  noiseReadsAddHour(r, NOW - 1, 5, 10);
  noiseReadsAddHour(r, 0, 100, 100);         // no clock: ignored
  noiseReadsWindow(r, NOW, &noise, &reads);
  CHECK(noise == 12 && reads == 30);
  noiseReadsAddHour(r, NOW, 100, 100);       // shares a slot with NOW - 24 and replaces it
  noiseReadsWindow(r, NOW, &noise, &reads);
  CHECK(noise == 5 && reads == 10);          // the open hour is the caller's to add live
  noiseReadsWindow(r, NOW + 1, &noise, &reads);
  CHECK(noise == 105 && reads == 110);
  noiseReadsAddHour(r, NOW + 23, 1, 1);      // replaces NOW - 1
  noiseReadsWindow(r, NOW + 24, &noise, &reads);
  CHECK(noise == 101 && reads == 101);       // NOW is 24 hours back, still in
  noiseReadsWindow(r, NOW + 25, &noise, &reads);
  CHECK(noise == 1 && reads == 1);
  noiseReadsAddHour(r, NOW + 22, 50, 10);    // never more noise than reads
  noiseReadsWindow(r, NOW + 25, &noise, &reads);
  CHECK(noise == 11 && reads == 11);
  noiseReadsClear(r);
  noiseReadsWindow(r, NOW, &noise, &reads);
  CHECK(noise == 0 && reads == 0);
  DONE();
}
