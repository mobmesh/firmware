// Host tests for the tether's portable core: reply routing, command policy, owner key unlock.
// Run: python3 tether/build.py test
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <initializer_list>
#include "ReplyRouter.h"
#include "TetherProtocol.h"
#include "KissCore.h"
#include "sha256_ref.h"
#include "RollingBuffer.h"
#include "TxQueue.h"
#include "TetherScan.h"

static int failures = 0, checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

using namespace tether;

static void hmac(const uint8_t* key, size_t key_len, const uint8_t* msg, size_t msg_len, uint8_t out[32]) {
  hmacSha256Ref(key, key_len, msg, msg_len, out);
}

static void testRouterCommands() {
  ReplyRouter r;
  const uint8_t ping[] = {0x06, 0x17};
  const uint8_t radio[] = {0x06, 0x0B};
  r.onInput(0, ping, sizeof(ping));    // USB asks first
  r.onInput(1, radio, sizeof(radio));  // then BLE
  const uint8_t pong[] = {0x06, 0x97};
  const uint8_t radio_ans[] = {0x06, 0x8B, 1, 2};
  CHECK(r.route(pong, sizeof(pong)) == 0);
  CHECK(r.route(radio_ans, sizeof(radio_ans)) == 1);
  CHECK(r.route(pong, sizeof(pong)) == ROUTE_BROADCAST);   // nothing pending
  const uint8_t txdelay[] = {0x01, 50};
  r.onInput(0, txdelay, sizeof(txdelay));   // KISS parameter frames get no reply
  CHECK(r.pendingCommands() == 0);
}

static void testRouterTransmit() {
  ReplyRouter r;
  const uint8_t data[] = {0x00, 0xAA, 0xBB};
  const uint8_t ping[] = {0x06, 0x17};
  r.onInput(1, data, sizeof(data));
  r.onInput(0, ping, sizeof(ping));
  const uint8_t pong[] = {0x06, 0x97};
  const uint8_t done[] = {0x06, 0xF8, 0x01};
  CHECK(r.route(pong, sizeof(pong)) == 0);    // reply order is per FIFO, not global
  CHECK(r.route(done, sizeof(done)) == 1);
  r.onInput(1, data, sizeof(data));
  const uint8_t busy[] = {0x06, 0xF1, 0x07};
  CHECK(r.route(busy, sizeof(busy)) == 1);
  const uint8_t empty_data[] = {0x00};
  r.onInput(0, empty_data, sizeof(empty_data));   // ignored by KissModem: no reply expected
  CHECK(r.pendingTransmits() == 0);
  const uint8_t port1[] = {0x10, 0xAA};
  r.onInput(0, port1, sizeof(port1));   // port 1 disabled until the second network
  CHECK(r.pendingTransmits() == 0);
  r.setDataPorts(0x3);
  r.onInput(0, port1, sizeof(port1));
  CHECK(r.pendingTransmits() == 1);
}

static void testRouterBroadcast() {
  ReplyRouter r;
  const uint8_t ping[] = {0x06, 0x17};
  r.onInput(0, ping, sizeof(ping));
  const uint8_t rx[] = {0x00, 1, 2, 3};
  const uint8_t meta[] = {0x06, 0xF9, 0x10, 0xB0};
  CHECK(r.route(rx, sizeof(rx)) == ROUTE_BROADCAST);
  CHECK(r.route(meta, sizeof(meta)) == ROUTE_BROADCAST);
  CHECK(r.pendingCommands() == 1);   // radio traffic does not consume replies
  const uint8_t err[] = {0x06, 0xF1, 0x05};
  CHECK(r.route(err, sizeof(err)) == 0);
}

static void testPolicy() {
  for (uint8_t sub : {0x01, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08}) {
    CHECK(commandPolicy(sub, false, false) == POLICY_UNSUPPORTED);
    CHECK(commandPolicy(sub, true, true) == POLICY_UNSUPPORTED);
  }
  CHECK(commandPolicy(0x02, true, false) == POLICY_UPSTREAM);   // random stays
  CHECK(commandPolicy(0x09, false, false) == POLICY_UPSTREAM);  // unclaimed: open
  CHECK(commandPolicy(0x09, true, false) == POLICY_LOCKED);
  CHECK(commandPolicy(0x09, true, true) == POLICY_UPSTREAM);
  CHECK(commandPolicy(0x0B, true, false) == POLICY_UPSTREAM);   // gets stay open
  CHECK(commandPolicy(CMD_SET_POWER_MODE, true, false) == POLICY_LOCKED);
  CHECK(commandPolicy(CMD_SET_POWER_MODE, true, true) == POLICY_TETHER);
  CHECK(commandPolicy(CMD_GET_POWER_MODE, true, false) == POLICY_TETHER);
  CHECK(commandPolicy(CMD_UNLOCK, true, false) == POLICY_TETHER);
  CHECK(commandPolicy(CMD_SET_OWNER, true, false) == POLICY_TETHER);   // the owner check is setOwnerAllowed
  CHECK(setOwnerAllowed(false, false, false));    // unclaimed: any link
  CHECK(!setOwnerAllowed(true, false, false));    // claimed, BLE/TCP, not unlocked: refused
  CHECK(setOwnerAllowed(true, true, false));      // claimed, owner unlocked on this link
  CHECK(setOwnerAllowed(true, false, true));      // claimed, USB: physical access
  CHECK(!wifiWanted(false, true, true));          // no saved network: off in any mode
  CHECK(wifiWanted(true, true, false));            // mains: on
  CHECK(!wifiWanted(true, false, false));          // battery: off by default
  CHECK(wifiWanted(true, false, true));            // battery with Wi-Fi on battery: on
  CHECK(commandPolicy(0x1B, true, false) == POLICY_UPSTREAM);
  CHECK(commandPolicy(CMD_FACTORY_RESET, true, false) == POLICY_TETHER);   // the USB check is factoryResetAllowed
  CHECK(factoryResetAllowed(true));
  CHECK(!factoryResetAllowed(false));
}

static void testOwnerAuth() {
  OwnerAuth a(hmac);
  uint8_t key[32], nonce[16], mac[32];
  for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
  for (int i = 0; i < 16; i++) nonce[i] = (uint8_t)(0xA0 + i);
  hmac(key, 32, nonce, 16, mac);

  CHECK(a.unlock(1, key, mac, 16, 0) == ERR_INVALID_PARAM);   // no challenge yet
  a.setNonce(1, nonce);
  CHECK(a.unlock(1, key, mac, 16, 0) == 0);
  CHECK(a.unlocked(1));
  CHECK(!a.unlocked(0));   // per link
  a.reset(1);
  CHECK(!a.unlocked(1));

  a.setNonce(1, nonce);
  uint8_t bad[16];
  memcpy(bad, mac, 16);
  bad[0] ^= 1;
  CHECK(a.unlock(1, key, bad, 16, 1000) == ERR_LOCKED);
  a.setNonce(1, nonce);
  CHECK(a.unlock(1, key, mac, 16, 1100) == ERR_RETRY_LATER);   // 0.5 s back-off
  CHECK(a.unlock(1, key, mac, 16, 1600) == 0);                  // nonce kept across a retry-later
  a.setNonce(1, nonce);
  CHECK(a.unlock(1, key, mac, 15, 1700) == ERR_INVALID_LENGTH);

  // Back-off doubles and caps at 30 s.
  OwnerAuth b(hmac);
  uint32_t t = 0;
  for (int i = 0; i < 12; i++) {
    b.setNonce(0, nonce);
    CHECK(b.unlock(0, key, bad, 16, t) == ERR_LOCKED);
    t += UNLOCK_DELAY_MAX_MS;
  }
  b.setNonce(0, nonce);
  CHECK(b.unlock(0, key, mac, 16, t - 1) == ERR_RETRY_LATER);
  CHECK(b.unlock(0, key, mac, 16, t) == 0);
}

static void testHmacVector() {
  // RFC 4231 test case 2.
  const char* key = "Jefe";
  const char* msg = "what do ya want for nothing?";
  uint8_t out[32];
  hmac((const uint8_t*)key, 4, (const uint8_t*)msg, strlen(msg), out);
  const uint8_t want[4] = {0x5b, 0xdc, 0xc1, 0x46};
  CHECK(memcmp(out, want, 4) == 0);
}

static void testNames() {
  const uint8_t id[6] = {0xCC, 0x68, 0xC7, 0x84, 0xAD, 0x1C};
  char name[24];
  CHECK(rbm::bleName(id, 6, name, sizeof(name)) == 18);
  CHECK(strcmp(name, "MobMesh-Modem-AD1C") == 0);
  CHECK(rbm::bleName(id, 6, name, 18) == 0);   // no room for the terminator
  uint8_t mark[5];
  CHECK(rbm::classMark(2, 22, mark, sizeof(mark)) == 5);
  CHECK(mark[0] == 0xFF && mark[1] == 0xFF && mark[2] == 'T' && mark[3] == 0x12 && mark[4] == 22);
}

static void testRollingBuffer() {
  static uint8_t mem[200];
  RollingBuffer b(mem, sizeof(mem));
  uint8_t pkt[60];
  for (int i = 0; i < 60; i++) pkt[i] = (uint8_t)i;
  CHECK(b.push(0, 10, -50, pkt, 0, 0, 0) == 0);     // empty packet refused
  CHECK(b.push(0, 10, -50, pkt, 60, 1000, 0) == 1);
  CHECK(b.push(1, 11, -51, pkt, 60, 2000, 0) == 2);
  CHECK(b.push(0, 12, -52, pkt, 60, 3000, 0) == 3);  // 3 x 76 > 200: the first drops
  BufferInfo in = b.info();
  CHECK(in.count == 2 && in.oldest_seq == 2 && in.next_seq == 4 && in.dropped == 1);

  uint8_t out[256];
  uint16_t len;
  uint32_t next;
  CHECK(b.read(0, out, sizeof(out), &len, &next, 5000, 0) == 2);   // since before the oldest: from the oldest
  CHECK(next == 4);
  CHECK(out[0] == 60 && out[1] == 2 && out[13] == 1);               // len, seq 2, port 1
  uint32_t age = out[9] | (out[10] << 8);
  CHECK(age == 3);                                                   // (5000 - 2000) / 1000
  CHECK(b.read(4, out, sizeof(out), &len, &next, 5000, 0) == 0 && next == 4);   // nothing new
  CHECK(b.read(3, out, 80, &len, &next, 5000, 0) == 1 && next == 4);
  CHECK(b.read(2, out, 80, &len, &next, 5000, 0) == 1 && next == 3);           // one record per small read

  // Wall clock: age from the epoch.
  RollingBuffer c(mem, sizeof(mem));
  c.push(0, 0, 0, pkt, 10, 0, 1000000);
  c.read(0, out, sizeof(out), &len, &next, 999999, 1000050);
  CHECK((out[9] | (out[10] << 8)) == 50);

  // Unsaved batches, then restore after a "reboot".
  static uint8_t mem2[400];
  RollingBuffer d(mem2, sizeof(mem2));
  d.push(0, 1, -1, pkt, 20, 100, 0);
  d.push(0, 2, -2, pkt, 30, 200, 0);
  uint8_t raw[400];
  uint32_t last;
  uint32_t n = d.unsaved(raw, sizeof(raw), &last);
  CHECK(n == 16 + 20 + 16 + 30 && last == 2);
  d.markSaved(last + 1);
  CHECK(d.unsaved(raw + n, sizeof(raw) - n, &last) == 0);
  static uint8_t mem3[400];
  RollingBuffer e(mem3, sizeof(mem3));
  CHECK(e.restore(raw, 36) && e.restore(raw + 36, 46));
  CHECK(e.info().next_seq == 3 && e.info().count == 2);
  CHECK(e.push(0, 0, 0, pkt, 5, 50, 0) == 3);                        // sequence continues
  e.read(0, out, sizeof(out), &len, &next, 60, 0);
  CHECK(out[9] == 0xFF && out[12] == 0xFF);                          // age unknown for an earlier boot
}

static void testTxQueue() {
  TxQueue q;
  const uint8_t a[] = {0x00, 0xA1}, b[] = {0x00, 0xB1}, c[] = {0x00, 0xC1};
  TxQueue::Entry e;
  CHECK(q.empty() && !q.pop(e));
  // Oldest first within one link.
  CHECK(q.push(1, a, 2) && q.push(1, b, 2));
  CHECK(q.pop(e) && e.link == 1 && e.frame[1] == 0xA1);
  CHECK(q.pop(e) && e.frame[1] == 0xB1);
  // Links take turns: 1,1,1 then 2,2 and 3 come out 1,2,3,1,2,1.
  q.clear();
  CHECK(q.push(1, a, 2) && q.push(1, a, 2) && q.push(1, a, 2) && q.push(2, b, 2) && q.push(2, b, 2) && q.push(3, c, 2));
  int order[6];
  for (int i = 0; i < 6; i++) { CHECK(q.pop(e)); order[i] = e.link; }
  CHECK(order[0] == 1 && order[1] == 2 && order[2] == 3 && order[3] == 1 && order[4] == 2 && order[5] == 1);
  // Per-link share of 4, whole queue of 8.
  q.clear();
  for (int i = 0; i < 4; i++) CHECK(q.push(1, a, 2));
  CHECK(!q.push(1, a, 2));
  for (int i = 0; i < 4; i++) CHECK(q.push(2, b, 2));
  CHECK(q.size() == 8 && !q.push(3, c, 2));
  // A gone link's packets are dropped; the others stay in order.
  CHECK(q.dropLink(1) == 4 && q.size() == 4 && q.countFor(1) == 0);
  CHECK(q.pop(e) && e.link == 2);
  // Bad lengths are refused.
  CHECK(!q.push(1, a, 1) && !q.push(1, nullptr, 2) && !q.push(-1, a, 2));
  uint8_t big[257] = {0};
  CHECK(!q.push(1, big, sizeof(big)) && q.push(1, big, 256));
}

static void testRouterGoneLink() {
  ReplyRouter r;
  const uint8_t data[] = {0x00, 0xAA};
  const uint8_t ping[] = {0x06, 0x17};
  CHECK(r.isTransmit(data, sizeof(data)));
  CHECK(!r.isTransmit(ping, sizeof(ping)));
  const uint8_t empty_data[] = {0x00};
  CHECK(!r.isTransmit(empty_data, sizeof(empty_data)));
  r.onInput(2, data, sizeof(data));
  r.onInput(2, ping, sizeof(ping));
  r.onInput(3, ping, sizeof(ping));
  r.forgetLink(2);   // phone on link 2 disconnects with a transmit and a command outstanding
  const uint8_t done[] = {0x06, 0xF8, 0x01};
  const uint8_t pong[] = {0x06, 0x97};
  CHECK(r.route(done, sizeof(done)) == ROUTE_DROP);   // not to a phone that reconnects on link 2
  CHECK(r.route(pong, sizeof(pong)) == ROUTE_DROP);
  CHECK(r.route(pong, sizeof(pong)) == 3);            // other links keep their order
  CHECK(r.pendingTransmits() == 0 && r.pendingCommands() == 0);
}

static void putLe(uint8_t* p, uint32_t v, int n) { for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static void scanReq(uint8_t* b, uint32_t start, uint32_t stop, uint16_t step, uint16_t bw, uint16_t dur, uint8_t mode, uint16_t settle) {
  putLe(b, start, 4); putLe(b + 4, stop, 4); putLe(b + 8, step, 2); putLe(b + 10, bw, 2); putLe(b + 12, dur, 2); b[14] = mode; putLe(b + 15, settle, 2);
}

static void testScan() {
  uint8_t b[SCAN_REQUEST_LEN];
  ScanRequest r;
  ScanPlan p;
  CHECK(scanParse(b, 16, &r) == ERR_INVALID_LENGTH);
  scanReq(b, 902000, 928000, 125, 12500, 0, SCAN_SWEEP, 0);
  CHECK(scanParse(b, SCAN_REQUEST_LEN, &r) == 0);
  CHECK(r.start_khz == 902000 && r.stop_khz == 928000 && r.step_khz == 125 && r.bw_10hz == 12500);
  CHECK(scanPlan(r, 910525, &p) == 0);
  CHECK(p.bins == 209 && p.step_khz == 125 && p.duration_ms == 30000 && p.settle_us == 1000);
  CHECK(p.bw_khz > 124.9f && p.bw_khz < 125.1f);
  CHECK(scanPlan(r, 2400000, &p) == ERR_UNSUPPORTED);          // main channel outside a covered band
  r.stop_khz = 929000; CHECK(scanPlan(r, 910525, &p) == ERR_INVALID_PARAM);   // past the band edge
  r.stop_khz = 928000; r.step_khz = 25; CHECK(scanPlan(r, 910525, &p) == ERR_INVALID_PARAM);   // over 512 bins
  r.step_khz = 125; r.duration_s = 121; CHECK(scanPlan(r, 910525, &p) == ERR_INVALID_PARAM);
  r.duration_s = 120; CHECK(scanPlan(r, 910525, &p) == 0 && p.duration_ms == 120000);
  r.bw_10hz = 5000; CHECK(scanPlan(r, 910525, &p) == ERR_INVALID_PARAM);
  r.bw_10hz = 6250; r.settle_us = 100; CHECK(scanPlan(r, 910525, &p) == ERR_INVALID_PARAM);
  scanReq(b, 910525, 0, 0, 12500, 10, SCAN_ZERO_SPAN, 500);
  scanParse(b, SCAN_REQUEST_LEN, &r);
  CHECK(scanPlan(r, 910525, &p) == 0 && p.step_khz == 0 && p.bins == SCAN_CHUNK && p.settle_us == 500);
  CHECK(scanByte(-90.4f) == -90 && scanByte(-90.6f) == -91 && scanByte(3.0f) == 0 && scanByte(-200.0f) == -128);
  int8_t v[3] = { -100, -95, -120 };
  uint8_t out[16];
  CHECK(scanEncodeChunk(7, 96, 209, 902000, 125, v, 3, out) == 16);
  CHECK(out[0] == 7 && out[2] == 96 && out[4] == 209 && out[5] == 0 && out[12] == 3 && (int8_t)out[15] == -120);
  CHECK(out[6] == (uint8_t)902000 && out[9] == 0 && out[10] == 125);
  CHECK(commandPolicy(CMD_START_SCAN, true, false) == POLICY_LOCKED);
  CHECK(commandPolicy(CMD_START_SCAN, false, false) == POLICY_TETHER);
  CHECK(commandPolicy(CMD_STOP_SCAN, true, false) == POLICY_TETHER);
}

int main() {
  testRollingBuffer();
  testRouterCommands();
  testRouterTransmit();
  testRouterBroadcast();
  testRouterGoneLink();
  testTxQueue();
  testPolicy();
  testScan();
  testOwnerAuth();
  testHmacVector();
  testNames();
  std::printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
