#include <helpers/query/QueryCore.h>

#include <stdio.h>
#include <string.h>

static int failures = 0;
static void expect(const char* what, const char* got, const char* want) {
  if (strcmp(got, want) != 0) { printf("FAIL %s: got [%s] want [%s]\n", what, got, want); failures++; }
}
static const char* filtered(const char* text, const char* filters) {
  static char buf[200];
  strcpy(buf, text);
  char f[64]; strcpy(f, filters);
  for (char* p = f; p; ) { char* e = strchr(p, '|'); if (e) *e++ = 0; queryFilter(buf, p); p = e; }
  return buf;
}

// A fake node: fixed replies per command.
static void fake(char* command, char* out, void*) {
  if (!strcmp(command, "get name")) strcpy(out, "> Bench R8");
  else if (!strcmp(command, "get radio")) strcpy(out, "> 907.525,62.5,7,5");
  else if (!strcmp(command, "get tx")) strcpy(out, "> 22");
  else if (!strcmp(command, "get radio.health")) strcpy(out, "> missed=7 recal=3 rxto=5 crc=21 hdr=4 nocrc=2 spi=1");
  else if (!strcmp(command, "diag")) strcpy(out, "link ok\nnoise floor -112 dBm, busy 3%\nbatt 4012 mV");
  else if (!strcmp(command, "get long")) { memset(out, 'x', 120); out[120] = 0; }
  else if (!strncmp(command, "get ", 4)) sprintf(out, "??: %s", command + 4);
  else strcpy(out, "Unknown command");
}

int main() {
  expect("field", filtered("907.525,62.5,7,5", "2"), "62.5");
  expect("field blank", filtered("a b  c", "3"), "c");
  expect("field missing", filtered("a,b", "5"), "");
  expect("named", filtered("mode=auto rx=on", "rx="), "on");
  expect("named colon", filtered("resent: 4, echo: 2", "echo:"), "2");
  expect("json number", filtered("{\"battery_mv\":3970,\"uptime_secs\":14}", "battery_mv:"), "3970");
  expect("json last", filtered("{\"a\":1,\"errors\":0}", "errors:"), "0");
  expect("json text", filtered("{\"mode\":\"auto\"}", "mode:"), "auto");
  expect("line", filtered("one\r\ntwo\nthree", "L2"), "two");
  expect("grep", filtered("link ok\nnoise floor -112 dBm", "~noise"), "noise floor -112 dBm");
  expect("grep then number", filtered("link ok\nnoise floor -112 dBm", "~noise|#"), "-112");
  expect("number decimal", filtered("SNR +7.25 dB", "#"), "+7.25");

  char items[200], reply[200];
  strcpy(items, "get name;get radio|1;get tx;diag|~noise|#;get nope;reboot;set tx 1");
  // get nope: unknown setting; reboot and set: refused.
  queryRun(items, reply, QUERY_REPLY_MAX, fake, NULL);
  expect("batch", reply, "Bench R8\x1F" "907.525\x1F" "22\x1F" "-112\x1F" "?\x1F" "!\x1F" "!");

  strcpy(items, "get name;get radio.health");
  queryRun(items, reply, QUERY_REPLY_MAX, fake, NULL);
  expect("batch radio.health", reply, "Bench R8\x1F" "missed=7 recal=3 rxto=5 crc=21 hdr=4 nocrc=2 spi=1");

  strcpy(items, "get radio.health|recal=;get radio.health|rxto=");
  queryRun(items, reply, QUERY_REPLY_MAX, fake, NULL);
  expect("radio.health fields", reply, "3\x1F" "5");

  strcpy(items, "get radio.health|crc=;get radio.health|hdr=;get radio.health|nocrc=;get radio.health|spi=");
  queryRun(items, reply, QUERY_REPLY_MAX, fake, NULL);
  expect("radio.health error split", reply, "21\x1F" "4\x1F" "2\x1F" "1");   // crc= never matches inside nocrc=

  strcpy(items, "get long;get long;get tx");
  queryRun(items, reply, QUERY_REPLY_MAX, fake, NULL);
  char want[200]; memset(want, 'x', 120); sprintf(want + 120, "\x1E" "2");
  expect("paging", reply, want);

  expect("allow sync.region", queryAllowed("sync.region") ? "y" : "n", "y");
  expect("allow publish.status", queryAllowed("sync.radio publish.status") ? "y" : "n", "y");
  expect("allow sinkhole list", queryAllowed("sinkhole list") ? "y" : "n", "y");
  expect("allow sinkhole list from", queryAllowed("sinkhole list 9") ? "y" : "n", "y");
  expect("refuse sinkhole list text", queryAllowed("sinkhole list 9 x") ? "y" : "n", "n");
  expect("refuse sync.region publish", queryAllowed("sync.region publish") ? "y" : "n", "n");
  expect("allow get radio.missed", queryAllowed("get radio.missed") ? "y" : "n", "y");
  expect("allow get radio.recal", queryAllowed("get radio.recal") ? "y" : "n", "y");
  expect("allow get radio.rxto", queryAllowed("get radio.rxto") ? "y" : "n", "y");
  expect("allow stats-radio", queryAllowed("stats-radio") ? "y" : "n", "y");
  expect("allow stats-packets", queryAllowed("stats-packets") ? "y" : "n", "y");
  expect("allow power", queryAllowed("power") ? "y" : "n", "y");
  expect("allow powersaving auto", queryAllowed("powersaving auto") ? "y" : "n", "y");
  expect("allow powersaving safe", queryAllowed("powersaving safe") ? "y" : "n", "y");
  expect("refuse powersaving safe on", queryAllowed("powersaving safe on") ? "y" : "n", "n");
  expect("refuse powersaving auto on", queryAllowed("powersaving auto on") ? "y" : "n", "n");
  expect("refuse sinkhole add", queryAllowed("sinkhole add 1") ? "y" : "n", "n");

  printf(failures ? "%d failed\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
