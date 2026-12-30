// Host tests for the portal's portable core: reply routing, command policy, owner key unlock.
// Run: python3 portal/build.py test
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <initializer_list>
#include "ReplyRouter.h"
#include "PortalProtocol.h"
#include "KissCore.h"
#include "sha256_ref.h"
#include "RollingBuffer.h"
#include "TxQueue.h"
#include "BleTiming.h"
#include "PortalScan.h"
#include "PortalCompanion.h"
#include "ButtonGesture.h"
#include "StatusLight.h"
#include "PortalLinks.h"
#include "PortalRxdc.h"
#include "PortalPrefs.h"
#include "RxSeqMap.h"
#include "FlashLog.h"
#include "LinkFlow.h"
#include "WifiRetry.h"
#include "LoopWait.h"
#include "AgcWatch.h"
#include "RxSettle.h"
#include "rxdc/RxdcEngine.h"
#include <map>
#include <vector>
#include <cstddef>

static int failures = 0, checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

using namespace portal;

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
  for (uint8_t sub : {0x1C, 0x1D}) {   // former AGC interval: KissModem answers UnknownCmd, never LOCKED
    CHECK(commandPolicy(sub, true, false) == POLICY_UPSTREAM);
    CHECK(commandPolicy(sub, false, false) == POLICY_UPSTREAM);
  }
  CHECK(commandPolicy(0x09, false, false) == POLICY_UPSTREAM);  // unclaimed: open
  CHECK(commandPolicy(0x09, true, false) == POLICY_LOCKED);
  CHECK(commandPolicy(0x09, true, true) == POLICY_UPSTREAM);
  CHECK(commandPolicy(0x0B, true, false) == POLICY_UPSTREAM);   // gets stay open
  CHECK(commandPolicy(CMD_SET_POWER_MODE, true, false) == POLICY_LOCKED);
  CHECK(commandPolicy(CMD_SET_POWER_MODE, true, true) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_GET_POWER_MODE, true, false) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_UNLOCK, true, false) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_SET_OWNER, true, false) == POLICY_PORTAL);   // the owner check is setOwnerAllowed
  CHECK(setOwnerAllowed(false, false, false));    // unclaimed: any link
  CHECK(!setOwnerAllowed(true, false, false));    // claimed, BLE/TCP, not unlocked: refused
  CHECK(setOwnerAllowed(true, true, false));      // claimed, owner unlocked on this link
  CHECK(setOwnerAllowed(true, false, true));      // claimed, USB: physical access
  CHECK(!wifiWanted(false, true, true));          // no saved network: off in any mode
  CHECK(wifiWanted(true, true, false));            // mains: on
  CHECK(!wifiWanted(true, false, false));          // battery: off by default
  CHECK(wifiWanted(true, false, true));            // battery with Wi-Fi on battery: on
  {
    size_t sl, pl;
    const uint8_t off[] = {1}, on[] = {2}, join[] = {'h','o','m','e',0,'p','w'}, nossid[] = {0,'p'};
    CHECK(wifiAction(nullptr, 0, sl, pl) == WIFI_FORGET);
    CHECK(wifiAction(off, 1, sl, pl) == WIFI_OFF_KEEP);
    CHECK(wifiAction(on, 1, sl, pl) == WIFI_ON_SAVED);
    CHECK(wifiAction(join, sizeof(join), sl, pl) == WIFI_JOIN && sl == 4 && pl == 2);
    CHECK(wifiAction(join, 4, sl, pl) == WIFI_JOIN && sl == 4 && pl == 0);   // open network
    CHECK(wifiAction(nossid, sizeof(nossid), sl, pl) == WIFI_BAD);
    uint8_t longssid[33]; memset(longssid, 'a', sizeof(longssid));
    CHECK(wifiAction(longssid, sizeof(longssid), sl, pl) == WIFI_BAD);
    CHECK(wifiState(false, false, true, true) == 0);
    CHECK(wifiState(true, true, true, true) == 4);    // turned off, network kept
    CHECK(wifiState(true, false, false, false) == 3);
    CHECK(wifiState(true, false, true, false) == 1);
    CHECK(wifiState(true, false, true, true) == 2);
  }
  CHECK(commandPolicy(0x1B, true, false) == POLICY_UPSTREAM);
  CHECK(commandPolicy(CMD_FACTORY_RESET, true, false) == POLICY_PORTAL);   // the USB check is factoryResetAllowed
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
  CHECK(rbm::bleName(id, 6, name, sizeof(name)) == 17);
  CHECK(strcmp(name, "MobMesh AD1C \xF0\x9F\x93\xA1") == 0);
  CHECK(rbm::bleName(id, 6, name, 17) == 0);   // no room for the terminator
  uint8_t mark[5];
  CHECK(rbm::classMark(2, 22, mark, sizeof(mark)) == 5);
  CHECK(mark[0] == 0xFF && mark[1] == 0xFF && mark[2] == 'P' && mark[3] == 0x12 && mark[4] == 22);
  // The power mode rides in the last byte: bit 7 present, bit 6 mains, the dBm below; the class byte stays as the app filters it.
  CHECK(rbm::classMark(4, 22, mark, sizeof(mark), 1) == 5 && mark[3] == 0x14 && mark[4] == (0x80 | 0x40 | 22));
  CHECK(rbm::classMark(4, 22, mark, sizeof(mark), 0) == 5 && mark[4] == (0x80 | 22));
  CHECK(rbm::classMark(1, 28, mark, sizeof(mark), 1) == 5 && (mark[4] & 0x3F) == 28);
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
  CHECK(commandPolicy(CMD_START_SCAN, false, false) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_STOP_SCAN, true, false) == POLICY_PORTAL);
}


static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

// Fake cipher: records the key, writes MAC EE EE then the plaintext, so the layout can be checked.
static uint8_t fake_key[16];
static void fakeSha(uint8_t out[32], const uint8_t* d, size_t n) { sha256Ref(d, n, out); }
static int fakeEtm(const uint8_t key[16], uint8_t* dest, const uint8_t* src, int len) {
  memcpy(fake_key, key, 16);
  dest[0] = dest[1] = 0xEE;
  memcpy(dest + 2, src, len);
  return 2 + len;
}

// Channel sends: '#' slots key from the name, private slots use their secret; flood GRP_TXT, upstream plaintext.
static void testCompanionSend(const CompanionInfo& base, CompanionState& st) {
  const CompanionCrypto crypto = { fakeSha, fakeEtm };
  CompanionInfo info = base;
  info.name = "Base Mobile";
  info.path_hash_mode = 1;
  uint8_t out[COMPANION_MAX_FRAME];
  CompanionTx tx;
  uint8_t send[] = { CC_SEND_CHANNEL_TXT, 0, 2, 0x10, 0x20, 0x30, 0x40, 'M', 'M', ':', 'x' };
  tx.len = 0;
  CHECK(companionHandle(send, sizeof(send), info, st, 0, out, &crypto, &tx) == 1 && out[0] == CR_OK);
  uint8_t want[32], ch[32];
  sha256Ref((const uint8_t*)"#wardriving", 11, want);
  CHECK(memcmp(fake_key, want, 16) == 0);                  // derived, not the stored AB..CD secret
  sha256Ref(want, 16, ch);
  CHECK(tx.pkt[0] == 0x15 && tx.pkt[1] == 0x40 && tx.pkt[2] == ch[0]);   // GRP_TXT flood, 2-byte hops, channel hash
  CHECK(tx.pkt[3] == 0xEE && tx.pkt[4] == 0xEE);
  const uint8_t* p = tx.pkt + 5;
  CHECK(p[0] == 0x10 && p[3] == 0x40 && p[4] == 0);       // timestamp as given, plain text
  CHECK(memcmp(p + 5, "Base Mobile: MM:x", 17) == 0 && tx.len == 5 + 5 + 17);
  // Private slot: the stored secret is the key.
  uint8_t sc[2 + 32 + 16];
  memset(sc, 0, sizeof(sc));
  sc[0] = CC_SET_CHANNEL; sc[1] = 3; memcpy(sc + 2, "ops", 3);
  for (int k = 0; k < 16; k++) sc[34 + k] = (uint8_t)(k + 1);
  CHECK(companionHandle(sc, sizeof(sc), info, st, 0, out) == 1);
  send[2] = 3; tx.len = 0;
  CHECK(companionHandle(send, sizeof(send), info, st, 0, out, &crypto, &tx) == 1 && tx.len > 0);
  CHECK(fake_key[0] == 1 && fake_key[15] == 16);
  // Long text is clipped so name and text fit upstream MAX_TEXT_LEN.
  uint8_t big[7 + 200];
  memset(big, 'a', sizeof(big));
  big[0] = CC_SEND_CHANNEL_TXT; big[1] = 0; big[2] = 2;
  tx.len = 0;
  CHECK(companionHandle(big, sizeof(big), info, st, 0, out, &crypto, &tx) == 1 && tx.len == 5 + 5 + COMPANION_MAX_TEXT);
  // Errors: empty slot, past the end, non-plain text type, short frame; nothing queued.
  send[2] = 5; tx.len = 0;
  CHECK(companionHandle(send, sizeof(send), info, st, 0, out, &crypto, &tx) == 2 && out[1] == CE_NOT_FOUND && tx.len == 0);
  send[2] = COMPANION_CHANNELS;
  CHECK(companionHandle(send, sizeof(send), info, st, 0, out, &crypto, &tx) == 2 && out[1] == CE_NOT_FOUND);
  send[2] = 2; send[1] = 1;
  CHECK(companionHandle(send, sizeof(send), info, st, 0, out, &crypto, &tx) == 2 && out[1] == CE_UNSUPPORTED && tx.len == 0);
  send[1] = 0;
  CHECK(companionHandle(send, 6, info, st, 0, out, &crypto, &tx) == 2 && out[1] == CE_ILLEGAL_ARG && tx.len == 0);
}

// Per-slot sessions: identity copied at APP_START, refused without a MobMesh identity, independent channels, replaced by a new start, EndCompanion gate.
static void testCompanionSessions() {
  CompanionInfo info;
  memset(&info, 0, sizeof(info));
  info.manufacturer = "T1000-E"; info.version = "v1.19.0-portal"; info.build_date = "12 Dec 2026";
  uint8_t out[COMPANION_MAX_FRAME];
  CompanionIdentity a, b, none;
  memset(&a, 0, sizeof(a)); memset(&b, 0, sizeof(b)); memset(&none, 0, sizeof(none));
  uint8_t ida[33 + 4], idb[33 + 3];
  memset(ida, 0xA1, 32); ida[32] = 1; memcpy(ida + 33, "Anna", 4);
  memset(idb, 0xB2, 32); idb[32] = 0; memcpy(idb + 33, "Bob", 3);
  CHECK(companionIdSet(ida, sizeof(ida), 0, a) == 0 && companionIdSet(idb, sizeof(idb), 0, b) == 0);
  CompanionSession s1, s2, s3;
  memset(&s1, 0, sizeof(s1)); memset(&s2, 0, sizeof(s2)); memset(&s3, 0, sizeof(s3));
  const uint8_t as[8] = {CC_APP_START, 3, 0, 0, 0, 0, 0, 0};
  // No MobMesh identity on the connection: refused, no session.
  CHECK(companionSessionHandle(as, 8, info, s3, none, "Hello", 0, out) == 2 && out[0] == CR_ERR && out[1] == CE_BAD_STATE && !s3.active);
  const uint8_t batt[1] = {CC_GET_BATTERY};
  CHECK(companionSessionHandle(batt, 1, info, s3, none, nullptr, 0, out) == 2 && out[1] == CE_BAD_STATE);   // nothing else before a start
  const uint8_t dq[2] = {CC_DEVICE_QUERY, 3};
  CHECK(companionSessionHandle(dq, 2, info, s3, none, nullptr, 0, out) > 2 && out[0] == CR_DEVICE_INFO);   // the handshake's first step still answers
  // Each slot copies its own link's identity.
  uint16_t n = companionSessionHandle(as, 8, info, s1, a, nullptr, 0, out);
  CHECK(n > 4 + 32 && out[0] == CR_SELF_INFO && out[4] == 0xA1 && memcmp(out + n - 4, "Anna", 4) == 0 && s1.active);
  n = companionSessionHandle(as, 8, info, s2, b, nullptr, 0, out);
  CHECK(out[4] == 0xB2 && memcmp(out + n - 3, "Bob", 3) == 0);
  // Another write to the link identity does not touch a running session.
  CHECK(companionIdSet(idb, sizeof(idb), 0, a) == 0);
  CHECK(s1.id.key[0] == 0xA1 && strcmp(s1.id.name, "Anna") == 0 && s1.id.path_hash_mode == 1);
  CHECK(companionSessionHandle(dq, 2, info, s1, a, nullptr, 0, out) > 2 && out[out[0] == CR_DEVICE_INFO ? 81 : 0] == 1);   // the session's hop width
  // Channels are per session.
  uint8_t sc[2 + 32 + 16] = {CC_SET_CHANNEL, 0};
  memcpy(sc + 2, "#anna", 5);
  CHECK(companionSessionHandle(sc, sizeof(sc), info, s1, a, nullptr, 0, out) == 1 && out[0] == CR_OK);
  const uint8_t gc[2] = {CC_GET_CHANNEL, 0};
  CHECK(companionSessionHandle(gc, 2, info, s2, b, nullptr, 0, out) > 2 && out[2] == 0);
  CHECK(companionSessionHandle(gc, 2, info, s1, a, nullptr, 0, out) > 2 && memcmp(out + 2, "#anna", 5) == 0);
  // A new start on the slot replaces the session with the link's current identity and empty channels.
  companionSessionHandle(as, 8, info, s1, a, nullptr, 0, out);
  CHECK(s1.id.key[0] == 0xB2 && s1.st.channels[0].name[0] == 0);
  // An identity without a name takes the Hello name.
  CompanionIdentity bare;
  CHECK(companionIdSet(ida, 33, 0, bare) == 0);
  n = companionSessionHandle(as, 8, info, s3, bare, "Hello", 0, out);
  CHECK(memcmp(out + n - 5, "Hello", 5) == 0);
  // EndCompanion: own slot always; another slot only for the owner; nothing running refused; length checked.
  const uint8_t one = 1, two = 2;
  CHECK(endCompanionCheck(&one, 1, 1, true, false, true) == 0);
  CHECK(endCompanionCheck(&two, 1, 1, true, false, true) == ERR_LOCKED);
  CHECK(endCompanionCheck(&two, 1, 1, true, true, true) == 0);
  CHECK(endCompanionCheck(&two, 1, 1, false, false, true) == 0);
  CHECK(endCompanionCheck(&two, 1, 1, true, true, false) == ERR_INVALID_PARAM);
  CHECK(endCompanionCheck(&two, 0, 1, true, true, true) == ERR_INVALID_LENGTH);
  CHECK(commandPolicy(CMD_END_COMPANION, true, false) == POLICY_PORTAL);
}

static void testCompanion() {
  CompanionInfo info;
  memset(&info, 0, sizeof(info));
  for (int i = 0; i < 32; i++) info.pub_key[i] = (uint8_t)i;
  info.name = "MobMesh-Modem-1A2B"; info.tx_power = 22; info.max_tx_power = 22;
  info.freq_khz = 907525; info.bw_hz = 62500; info.sf = 7; info.cr = 5;
  info.build_date = "2026-12-06"; info.manufacturer = "Heltec T096"; info.version = "v1.19.0-portal";
  info.noise_floor = -117; info.last_rssi = -80; info.last_snr4 = 26; info.battery_mv = 4100;
  CompanionState st;
  memset(&st, 0, sizeof(st));
  uint8_t out[COMPANION_MAX_FRAME];
  // DEVICE_QUERY: MeshMapper reads ver, 6 reserved, 12-byte date, then the rest as the model string.
  uint8_t dq[] = { CC_DEVICE_QUERY, 3 };
  uint16_t n = companionHandle(dq, 2, info, st, 0, out);
  CHECK(n == 1 + 1 + 6 + 12 + 40 + 20 + 2 && out[0] == CR_DEVICE_INFO && out[3] == COMPANION_CHANNELS);
  CHECK(strcmp((const char*)out + 8, "2026-12-06") == 0 && strcmp((const char*)out + 20, "Heltec T096") == 0);
  CHECK(strcmp((const char*)out + 60, "v1.19.0-portal") == 0);
  // APP_START: SELF_INFO with the 32-byte id and the radio in kHz / Hz.
  uint8_t as[] = { CC_APP_START, 1, 0, 0, 0, 0, 0, 0, 't', 'e', 's', 't' };
  n = companionHandle(as, sizeof(as), info, st, 0, out);
  CHECK(out[0] == CR_SELF_INFO && out[1] == 1 && out[2] == 22 && out[4] == 0 && out[35] == 31);
  CHECK(rd32(out + 48) == 907525 && rd32(out + 52) == 62500 && out[56] == 7 && out[57] == 5);
  CHECK(n == 58 + strlen(info.name) && memcmp(out + 58, info.name, strlen(info.name)) == 0);
  CHECK(companionHandle(as, 7, info, st, 0, out) == 2 && out[0] == CR_ERR);   // short APP_START
  // Time: set, then read back advanced by elapsed seconds.
  uint8_t stime[] = { CC_SET_TIME, 0x10, 0x27, 0, 0 };   // 10000
  CHECK(companionHandle(stime, 5, info, st, 1000, out) == 1 && out[0] == CR_OK);
  uint8_t gtime[] = { CC_GET_TIME };
  CHECK(companionHandle(gtime, 1, info, st, 6000, out) == 5 && out[0] == CR_CURR_TIME && rd32(out + 1) == 10005);
  // Radio stats: noise floor int16, rssi, snr x4, two zero counters.
  uint8_t gs[] = { CC_GET_STATS, 1 };
  n = companionHandle(gs, 2, info, st, 0, out);
  CHECK(n == 14 && out[0] == CR_STATS && out[1] == 1 && (int16_t)(out[2] | (out[3] << 8)) == -117);
  CHECK((int8_t)out[4] == -80 && (int8_t)out[5] == 26);
  gs[1] = 0; CHECK(companionHandle(gs, 2, info, st, 0, out) == 2 && out[1] == CE_UNSUPPORTED);
  // Channels: empty slots read back, set then get, past the end is NOT_FOUND (how MeshMapper stops listing).
  uint8_t gc[] = { CC_GET_CHANNEL, 0 };
  n = companionHandle(gc, 2, info, st, 0, out);
  CHECK(n == 2 + 32 + 16 && out[0] == CR_CHANNEL_INFO && out[2] == 0);
  uint8_t sc[2 + 32 + 16];
  memset(sc, 0, sizeof(sc));
  sc[0] = CC_SET_CHANNEL; sc[1] = 2; memcpy(sc + 2, "#wardriving", 11); sc[34] = 0xAB; sc[49] = 0xCD;
  CHECK(companionHandle(sc, sizeof(sc), info, st, 0, out) == 1 && out[0] == CR_OK);
  gc[1] = 2; n = companionHandle(gc, 2, info, st, 0, out);
  CHECK(strcmp((const char*)out + 2, "#wardriving") == 0 && out[34] == 0xAB && out[49] == 0xCD);
  gc[1] = COMPANION_CHANNELS; CHECK(companionHandle(gc, 2, info, st, 0, out) == 2 && out[1] == CE_NOT_FOUND);
  sc[1] = COMPANION_CHANNELS; CHECK(companionHandle(sc, sizeof(sc), info, st, 0, out) == 2 && out[1] == CE_NOT_FOUND);
  // Without crypto a send is refused, never silent.
  uint8_t send[] = { CC_SEND_CHANNEL_TXT, 0, 2, 0x10, 0x20, 0x30, 0x40, 'h', 'i' };
  CHECK(companionHandle(send, sizeof(send), info, st, 0, out) == 2 && out[0] == CR_ERR && out[1] == CE_UNSUPPORTED);
  testCompanionSend(info, st);
  uint8_t sync[] = { CC_SYNC_NEXT };
  CHECK(companionHandle(sync, 1, info, st, 0, out) == 1 && out[0] == CR_NO_MORE_MSGS);
  uint8_t batt[] = { CC_GET_BATTERY };
  CHECK(companionHandle(batt, 1, info, st, 0, out) == 3 && out[0] == CR_BATTERY && (out[1] | (out[2] << 8)) == 4100);
  // LOG_RX_DATA: code, snr x4, rssi, raw bytes; too long for a frame gives 0.
  uint8_t raw[200];
  memset(raw, 0x5A, sizeof(raw));
  n = companionLogRx(26, -80, raw, 40, out);
  CHECK(n == 43 && out[0] == CP_LOG_RX_DATA && (int8_t)out[1] == 26 && (int8_t)out[2] == -80 && out[3] == 0x5A);
  CHECK(companionLogRx(26, -80, raw, COMPANION_MAX_FRAME - 2, out) == 0);
  // Companion identity: one slot, any link may write it (the last writer wins), 2-hour life, empty clears.
  CHECK(commandPolicy(CMD_SET_COMPANION_ID, true, false) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_GET_COMPANION_ID, true, false) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_USB_CLAIM, true, false) == POLICY_PORTAL);
  {
    bool claimed = false;
    const uint8_t on = 1, off = 0, bad = 2;
    CHECK(usbClaimSet(&on, 1, false, claimed) == ERR_USB_ONLY && !claimed);   // Bluetooth links cannot claim
    CHECK(usbClaimSet(&on, 0, true, claimed) == ERR_INVALID_LENGTH && !claimed);
    CHECK(usbClaimSet(&bad, 1, true, claimed) == ERR_INVALID_PARAM && !claimed);
    CHECK(usbClaimSet(&on, 1, true, claimed) == 0 && claimed);
    CHECK(usbClaimSet(&off, 1, true, claimed) == 0 && !claimed);
    CHECK(!bleQuiet(false, true, false));   // laptop or tool on USB: Bluetooth stays on
    CHECK(bleQuiet(true, true, false));     // claiming app on USB, battery: quiet
    CHECK(!bleQuiet(true, true, true));     // mains keeps Bluetooth on
    CHECK(!bleQuiet(true, false, false));   // USB gone: back on
  }
  CompanionIdentity id;
  memset(&id, 0, sizeof(id));
  uint8_t idb[33 + 5];
  for (int i = 0; i < 32; i++) idb[i] = (uint8_t)(0xA0 + i);
  idb[32] = 1;                                  // 2-byte hops
  memcpy(idb + 33, "David", 5);
  CHECK(companionIdSet(idb, 32, 0, id) == ERR_INVALID_LENGTH && !id.set);
  CHECK(companionIdSet(idb, 33 + 32, 0, id) == ERR_INVALID_LENGTH);
  idb[32] = 3; CHECK(companionIdSet(idb, sizeof(idb), 0, id) == ERR_INVALID_PARAM); idb[32] = 1;
  CHECK(companionIdSet(idb, sizeof(idb), 1000, id) == 0 && id.set && strcmp(id.name, "David") == 0 && id.key[0] == 0xA0 && id.path_hash_mode == 1);
  n = companionIdGet(id, out);
  CHECK(n == 37 + 5 && rd32(out) == COMPANION_ID_FOREVER && out[4] == 0xA0 && out[36] == 1 && memcmp(out + 37, "David", 5) == 0);
  CHECK(companionIdLive(id));   // kept until the link goes, however long
  CompanionIdentity unset;
  memset(&unset, 0, sizeof(unset));
  CHECK(companionIdGet(unset, out) == 4 && rd32(out) == 0);
  CHECK(companionIdSet(idb, 33, 5, id) == 0 && id.set && id.name[0] == 0);   // key and mode alone are fine
  CHECK(companionIdSet(idb, 0, 6, id) == 0 && !id.set);                       // empty clears
  info.path_hash_mode = 1;
  n = companionHandle(dq, 2, info, st, 0, out);
  CHECK(out[n - 1] == 1);                                                     // DEVICE_INFO reports the width
  testCompanionSessions();
}

// Feeds a button level from t0 to t1 in 10 ms steps; returns the first action seen.
static portal::ButtonAction feed(portal::ButtonGesture& g, bool pressed, uint32_t t0, uint32_t t1) {
  portal::ButtonAction got = portal::ButtonAction::None;
  for (uint32_t t = t0; t < t1; t += 10) {
    portal::ButtonAction a = g.update(pressed, t);
    if (a != portal::ButtonAction::None && got == portal::ButtonAction::None) got = a;
  }
  return got;
}

static void testButtonGesture() {
  using A = portal::ButtonAction;
  portal::ButtonGesture g;
  g.power_off_enabled = true;
  CHECK(feed(g, true, 0, 5000) == A::None);   // held from boot: not armed
  CHECK(feed(g, false, 5000, 6000) == A::None);
  CHECK(feed(g, true, 6000, 8900) == A::None);   // 2.9 s: nothing yet
  CHECK(feed(g, true, 8900, 9100) == A::PowerOff);   // 3 s hold powers off
  CHECK(feed(g, true, 9100, 20000) == A::None);   // once per press
  CHECK(feed(g, false, 20000, 21000) == A::None);
  portal::ButtonGesture r;
  r.power_off_enabled = true;
  feed(r, false, 0, 100);
  feed(r, true, 100, 200); feed(r, false, 200, 400);
  feed(r, true, 400, 500); feed(r, false, 500, 700);
  CHECK(feed(r, true, 700, 10650) == A::None);   // third press: power off suppressed, 9.95 s
  CHECK(feed(r, true, 10650, 10800) == A::OwnerReset);   // 10 s on the third press
  portal::ButtonGesture slow;
  slow.power_off_enabled = true;
  feed(slow, false, 0, 100);
  feed(slow, true, 100, 200); feed(slow, false, 200, 1000);   // 800 ms gap breaks the series
  feed(slow, true, 1000, 1100); feed(slow, false, 1100, 1300);
  CHECK(feed(slow, true, 1300, 4400) == A::PowerOff);   // only 2 in the series: a hold powers off
  portal::ButtonGesture off;
  feed(off, false, 0, 100);
  CHECK(feed(off, true, 100, 9000) == A::None);   // power off disabled on this board
  feed(off, false, 9000, 9100);
  feed(off, true, 9100, 9200); feed(off, false, 9200, 9300);
  feed(off, true, 9300, 9400); feed(off, false, 9400, 9500);
  CHECK(feed(off, true, 9500, 19600) == A::OwnerReset);   // owner reset still works
}

static void testLightAndBeep() {
  using namespace portal;
  CHECK(ledOnAt(0, 0, false, LIGHT_QUIET));   // quiet: alive blink while nobody is connected
  CHECK(!ledOnAt(0, 1, false, LIGHT_QUIET));   // quiet: dark with a host
  CHECK(!ledOnAt(0, 1, true, LIGHT_QUIET));
  CHECK(!ledOnAt(210, 0, false, LIGHT_QUIET));
  CHECK(ledCycleMs(0, LIGHT_QUIET) == 4000);
  // normal on battery: one 20 ms blink a minute alone, N blinks every 30 s with N hosts
  CHECK(ledCycleMs(0, LIGHT_NORMAL) == 60000 && ledCycleMs(2, LIGHT_NORMAL) == 30000);
  CHECK(ledOnAt(0, 0, false, LIGHT_NORMAL) && !ledOnAt(20, 0, false, LIGHT_NORMAL) && !ledOnAt(200, 0, false, LIGHT_NORMAL));
  CHECK(ledOnAt(0, 2, false, LIGHT_NORMAL) && ledOnAt(200, 2, false, LIGHT_NORMAL) && !ledOnAt(400, 2, false, LIGHT_NORMAL));
  CHECK(ledOnAt(400, 3, false, LIGHT_NORMAL) && !ledOnAt(600, 3, false, LIGHT_NORMAL));
  CHECK(!ledOnAt(100, 3, false, LIGHT_NORMAL));   // dark between counted blinks
  // normal on mains: the inverse, steady with dark pulses (one a minute alone, N every 30 s)
  CHECK(!ledOnAt(0, 0, true, LIGHT_NORMAL) && ledOnAt(150, 0, true, LIGHT_NORMAL) && ledOnAt(30000, 0, true, LIGHT_NORMAL));
  CHECK(!ledOnAt(0, 2, true, LIGHT_NORMAL) && ledOnAt(200, 2, true, LIGHT_NORMAL) && !ledOnAt(400, 2, true, LIGHT_NORMAL) && ledOnAt(800, 2, true, LIGHT_NORMAL));
  CHECK(ledOnAt(7 * 200, 200, false, LIGHT_NORMAL));     // many hosts are capped: the 8th blink still shows
  CHECK(!ledOnAt(8 * 200, 200, false, LIGHT_NORMAL));     // at most 8 counted blinks
  CHECK(!ledOnAt(0, 0, false, LIGHT_OFF) && !ledOnAt(1000, 1, true, LIGHT_OFF));
  uint8_t z = 0, ten = 10, big = 31, two[2] = {1, 2};
  CHECK(beepSeconds(nullptr, 0) == 10);
  CHECK(beepSeconds(&z, 1) == 0);
  CHECK(beepSeconds(&ten, 1) == 10);
  CHECK(beepSeconds(&big, 1) == -1);
  CHECK(beepSeconds(two, 2) == -1);
  CHECK(commandPolicy(CMD_BEEP, true, false) == POLICY_PORTAL);   // anyone connected can beep
  CHECK(commandPolicy(CMD_GET_LIGHT, true, false) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_SET_LIGHT, true, false) == POLICY_LOCKED);
  CHECK(commandPolicy(CMD_SET_LIGHT, true, true) == POLICY_PORTAL);
}

static uint32_t u32At(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void testLinks() {
  // Policy: the list and Hello are open to every link; DropLink is locked like SetRadio while claimed.
  CHECK(commandPolicy(CMD_GET_LINKS, true, false) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_HELLO, true, false) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_DROP_LINK, true, false) == POLICY_LOCKED);
  CHECK(commandPolicy(CMD_DROP_LINK, true, true) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_DROP_LINK, false, false) == POLICY_PORTAL);

  LinkTable t;
  uint8_t out[LinkTable::ENCODED_MAX];
  CHECK(t.encode(0, 1000, 3, nullptr, out, sizeof(out)) == 2 && out[0] == 0 && out[1] == 3);   // nothing connected
  t.observe(0, LINK_KIND_APP, TRANSPORT_USB, 1000);
  t.observe(2, LINK_KIND_APP | LINK_KIND_COMPANION, TRANSPORT_BLE, 5000);
  t.observe(4, LINK_KIND_APP, TRANSPORT_WIFI, 9000);
  const uint8_t ip[4] = {192, 168, 1, 7};
  t.address(4, ip);
  const uint8_t name[] = {'R', 'i', 'd', 'g', 'e'};
  CHECK(t.hello(2, name, sizeof(name)) == 0);
  t.heard(2, 20000);
  t.observe(2, LINK_KIND_APP | LINK_KIND_COMPANION, TRANSPORT_BLE, 21000);   // still connected: since and name kept
  size_t n = t.encode(2, 65000, 3, nullptr, out, sizeof(out));
  CHECK(out[0] == 3);
  CHECK(n == 2 + 3 * 17 + sizeof(name));
  // USB: slot 0, transport 0, app, not self, 64 s connected, 64 s idle, no name.
  CHECK(out[2] == 0 && out[3] == TRANSPORT_USB && out[4] == LINK_KIND_APP && out[5] == 0);
  CHECK(u32At(out + 6) == 64 && u32At(out + 10) == 64 && u32At(out + 14) == 0 && out[18] == 0);
  // BLE slot 2: both kinds, this link, 60 s connected, 45 s since its last frame, its Hello name.
  const uint8_t* b = out + 19;
  CHECK(b[0] == 2 && b[1] == TRANSPORT_BLE && b[2] == (LINK_KIND_APP | LINK_KIND_COMPANION) && b[3] == LINK_FLAG_SELF);
  CHECK(u32At(b + 4) == 60 && u32At(b + 8) == 45 && b[16] == sizeof(name) && std::memcmp(b + 17, name, sizeof(name)) == 0);
  const uint8_t* w = out + 19 + 17 + sizeof(name);
  CHECK(w[0] == 4 && w[12] == 192 && w[15] == 7);   // then Wi-Fi slot 4 with its client's address
  // Hello: 31 bytes at most; empty clears.
  uint8_t long_name[32];
  std::memset(long_name, 'n', sizeof(long_name));
  CHECK(t.hello(2, long_name, 32) == ERR_INVALID_LENGTH);
  CHECK(t.hello(2, long_name, 31) == 0);
  CHECK(t.hello(2, nullptr, 0) == 0);
  CHECK(t.encode(2, 65000, 3, nullptr, out, sizeof(out)) == 2 + 3 * 17);
  // A link that goes loses its name; a new connection on the slot starts fresh.
  CHECK(t.hello(4, name, sizeof(name)) == 0);
  t.observe(4, 0, TRANSPORT_WIFI, 70000);
  CHECK(!t.connected(4));
  t.observe(4, LINK_KIND_APP, TRANSPORT_WIFI, 80000);
  n = t.encode(0, 81000, 3, nullptr, out, sizeof(out));
  CHECK(n == 2 + 3 * 17 && u32At(out + n - 17 + 4) == 1 && u32At(out + n - 17 + 12) == 0);   // a new client starts with no address
  // A full table fits the answer buffer; a short buffer stops at whole entries.
  for (int i = 0; i < LinkTable::MAX; i++) { t.observe(i, LINK_KIND_APP, TRANSPORT_BLE, 0); CHECK(t.hello(i, long_name, 31) == 0); }
  CHECK(t.encode(0, 0, 1, nullptr, out, sizeof(out)) == LinkTable::ENCODED_MAX && out[0] == LinkTable::MAX && out[1] == 1);
  CHECK(t.encode(0, 0, 3, nullptr, out, 2 + 48 + 10) == 2 + 48 && out[0] == 1);
  // Handles: a companion-only link goes by the companion identity name; a Hello name wins; an app with neither stays nameless.
  LinkTable h;
  h.observe(1, LINK_KIND_COMPANION, TRANSPORT_BLE, 0);
  h.observe(2, LINK_KIND_APP | LINK_KIND_COMPANION, TRANSPORT_BLE, 0);
  h.observe(3, LINK_KIND_APP, TRANSPORT_BLE, 0);
  const uint8_t ridge[] = {'R', 'i', 'd', 'g', 'e'};
  CHECK(h.hello(2, ridge, sizeof(ridge)) == 0);
  const char* names[LinkTable::MAX] = {nullptr, "EGL1", "Other", nullptr, nullptr, nullptr};
  n = h.encode(0, 0, 3, names, out, sizeof(out));
  CHECK(out[0] == 3);
  CHECK(out[2] == 1 && out[2 + 16] == 4 && std::memcmp(out + 2 + 17, "EGL1", 4) == 0);
  const uint8_t* second = out + 2 + 17 + 4;
  CHECK(second[0] == 2 && second[16] == 5 && std::memcmp(second + 17, "Ridge", 5) == 0);
  const uint8_t* third = second + 17 + 5;
  CHECK(third[0] == 3 && third[16] == 0);
  CHECK(h.encode(0, 0, 3, nullptr, out, sizeof(out)) == 2 + 3 * 17 + 5);   // no session names: the companion link stays nameless
  // A link with both and no Hello goes by its session's name; the Hello name wins once sent.
  LinkTable both;
  both.observe(1, LINK_KIND_APP | LINK_KIND_COMPANION, TRANSPORT_BLE, 0);
  n = both.encode(0, 0, 3, names, out, sizeof(out));
  CHECK(out[2 + 16] == 4 && std::memcmp(out + 2 + 17, "EGL1", 4) == 0);
  char got[LINK_NAME_MAX + 1];
  h.name(2, got); CHECK(strcmp(got, "Ridge") == 0);
  h.name(3, got); CHECK(got[0] == 0);
  h.name(5, got); CHECK(got[0] == 0);

  // DropLink: owner gate, length, own slot refused, empty slot refused.
  LinkTable d;
  d.observe(0, LINK_KIND_APP, TRANSPORT_USB, 0);
  d.observe(1, LINK_KIND_COMPANION, TRANSPORT_BLE, 0);
  const uint8_t one = 1, zero = 0, five = 5;
  CHECK(dropLinkCheck(&one, 1, 0, true, false, d) == ERR_LOCKED);
  CHECK(dropLinkCheck(&one, 1, 0, true, true, d) == 0);
  CHECK(dropLinkCheck(&one, 1, 0, false, false, d) == 0);
  CHECK(dropLinkCheck(&zero, 1, 0, true, true, d) == ERR_INVALID_PARAM);   // the caller's own link
  CHECK(dropLinkCheck(&five, 1, 0, true, true, d) == ERR_INVALID_PARAM);   // nothing there
  CHECK(dropLinkCheck(&one, 0, 0, true, true, d) == ERR_INVALID_LENGTH);
  CHECK(dropLinkCheck(nullptr, 0, 0, true, false, d) == ERR_LOCKED);       // the gate comes first
}

static void testRxdc() {
  // Hold bits: each input alone, then all together.
  CHECK(rxdcHolds(RxdcInputs{}) == 0);
  CHECK(rxdcHolds(RxdcInputs{true, false, false, false, false, false, false}) == RXDC_HOLD_MAINS);
  CHECK(rxdcHolds(RxdcInputs{false, true, false, false, false, false, false}) == RXDC_HOLD_SCAN);
  CHECK(rxdcHolds(RxdcInputs{false, false, true, false, false, false, false}) == RXDC_HOLD_RADIO2);
  CHECK(rxdcHolds(RxdcInputs{false, false, false, true, false, false, false}) == RXDC_HOLD_TRANSFER);
  CHECK(rxdcHolds(RxdcInputs{false, false, false, false, true, false, false}) == RXDC_HOLD_USB);
  CHECK(rxdcHolds(RxdcInputs{false, false, false, false, false, true, false}) == RXDC_HOLD_WIFI);
  CHECK(rxdcHolds(RxdcInputs{false, false, false, false, false, false, true}) == RXDC_HOLD_BOOT);
  CHECK(rxdcHolds(RxdcInputs{true, true, true, true, true, true, true}) == 0x7F);

  // Wanted only in auto with no holds; radio2 is the engine's own business.
  CHECK(rxdcPowerWanted(RXDC_AUTO, 0));
  CHECK(!rxdcPowerWanted(RXDC_OFF, 0));
  CHECK(rxdcPowerWanted(RXDC_AUTO, RXDC_HOLD_RADIO2));
  for (uint8_t bit : {RXDC_HOLD_MAINS, RXDC_HOLD_SCAN, RXDC_HOLD_TRANSFER, RXDC_HOLD_USB, RXDC_HOLD_WIFI, RXDC_HOLD_BOOT})
    CHECK(!rxdcPowerWanted(RXDC_AUTO, bit));
  CHECK(rxdcModeFromPrefs(0) == RXDC_AUTO);
  CHECK(rxdcModeFromPrefs(1) == RXDC_OFF);
  CHECK(rxdcModeFromPrefs(7) == RXDC_AUTO);
  CHECK(rxdcPowerWanted(9, 0));   // an unknown saved mode reads as auto

  // Transfer hold: 15 s from the last note, never before the first, across a millis wrap.
  TransferHold t;
  CHECK(!t.active(0));
  CHECK(!t.active(123456));
  t.note(1000);
  CHECK(t.active(1000));
  CHECK(t.active(15999));
  CHECK(!t.active(16000));
  t.note(0xFFFFF000UL);
  CHECK(t.active(0x00000100UL));
  CHECK(t.active(0x00002A97UL));
  CHECK(!t.active(0x00002A98UL));

  // SetRxDutyCycle parsing.
  uint8_t mode = 9, flags = 9;
  CHECK(rxdcSetParse(nullptr, 0, &mode, &flags) == ERR_INVALID_LENGTH);
  const uint8_t three[] = {0, 0, 0};
  CHECK(rxdcSetParse(three, 3, &mode, &flags) == ERR_INVALID_LENGTH);
  const uint8_t bad_mode[] = {2};
  CHECK(rxdcSetParse(bad_mode, 1, &mode, &flags) == ERR_INVALID_PARAM);
  const uint8_t bad_flags[] = {0, 0x04};
  CHECK(rxdcSetParse(bad_flags, 2, &mode, &flags) == ERR_INVALID_PARAM);
  CHECK(mode == 9 && flags == 9);   // nothing applied on an error
  const uint8_t off[] = {1};
  CHECK(rxdcSetParse(off, 1, &mode, &flags) == 0 && mode == 1 && flags == 9);   // one byte keeps the flags
  const uint8_t both[] = {0, RXDC_FLAG_FEM_OFF | RXDC_FLAG_TIMEOUT_ON};
  CHECK(rxdcSetParse(both, 2, &mode, &flags) == 0 && mode == 0 && flags == 3);
  // LR11x0 boards refuse the false-preamble timeout (bit 1) and keep the FEM bit; a refusal applies nothing.
  mode = 9; flags = 9;
  CHECK(rxdcSetParse(both, 2, &mode, &flags, RXDC_FLAGS_KNOWN_LR11X0) == ERR_INVALID_PARAM && mode == 9 && flags == 9);
  const uint8_t timeout_only[] = {0, RXDC_FLAG_TIMEOUT_ON};
  CHECK(rxdcSetParse(timeout_only, 2, &mode, &flags, RXDC_FLAGS_KNOWN_LR11X0) == ERR_INVALID_PARAM && flags == 9);
  const uint8_t fem_only[] = {1, RXDC_FLAG_FEM_OFF};
  CHECK(rxdcSetParse(fem_only, 2, &mode, &flags, RXDC_FLAGS_KNOWN_LR11X0) == 0 && mode == 1 && flags == RXDC_FLAG_FEM_OFF);
  const uint8_t none[] = {0, 0};
  CHECK(rxdcSetParse(none, 2, &mode, &flags, RXDC_FLAGS_KNOWN_LR11X0) == 0 && mode == 0 && flags == 0);
  CHECK(rxdcSetParse(off, 1, &mode, &flags, RXDC_FLAGS_KNOWN_LR11X0) == 0 && mode == 1 && flags == 0);
  CHECK(rxdcSetParse(bad_flags, 2, &mode, &flags, RXDC_FLAGS_KNOWN_LR11X0) == ERR_INVALID_PARAM);
  // A wider board mask never widens the protocol's known set.
  CHECK(rxdcSetParse(bad_flags, 2, &mode, &flags, 0xFF) == ERR_INVALID_PARAM);
  // Capabilities: the T1000-E sets 28 without 29; an SX1262 FEM board sets both; no duty cycle, neither.
  CHECK(rxdcCapabilities(true, false) == CAP_RXDC);
  CHECK(rxdcCapabilities(true, true) == (CAP_RXDC | CAP_FEM_GATE));
  CHECK(rxdcCapabilities(false, false) == 0 && rxdcCapabilities(false, true) == 0);

  // State codes from the engine's RxdcState.
  CHECK(rxdcStateCode(RXDC_OFF, 0, 1) == RXDC_ST_OFF);
  CHECK(rxdcStateCode(RXDC_AUTO, RXDC_HOLD_USB, 0) == RXDC_ST_HELD);
  CHECK(rxdcStateCode(RXDC_AUTO, RXDC_HOLD_USB | RXDC_HOLD_RADIO2, 6) == RXDC_ST_HELD);
  CHECK(rxdcStateCode(RXDC_AUTO, RXDC_HOLD_RADIO2, 6) == RXDC_ST_RADIO2);
  CHECK(rxdcStateCode(RXDC_AUTO, 0, 6) == RXDC_ST_RADIO2);
  CHECK(rxdcStateCode(RXDC_AUTO, 0, 1) == RXDC_ST_ARMED);
  CHECK(rxdcStateCode(RXDC_AUTO, 0, 2) == RXDC_ST_CALIBRATING);
  CHECK(rxdcStateCode(RXDC_AUTO, 0, 3) == RXDC_ST_PAUSED);
  CHECK(rxdcStateCode(RXDC_AUTO, 0, 4) == RXDC_ST_NO_GEOMETRY);
  CHECK(rxdcStateCode(RXDC_AUTO, 0, 5) == RXDC_ST_FALLBACK);

  // GetRxDutyCycle layout: 59 bytes, little-endian.
  RxdcStatus st = {};
  st.mode = 0; st.flags = 2; st.state = RXDC_ST_ARMED; st.holds = RXDC_HOLD_RADIO2;
  st.rx_us = 28016; st.sleep_us = 44646; st.arms = 0x01020304; st.fails = 5;
  st.last_error = -707; st.calib_age_s = 0xFFFF; st.fem_state = RXDC_FEM_ACTING; st.fem_bypasses = 0xA0B0C0D0;
  st.rx_caught = 11; st.rx_asleep = 2; st.wake_retries = 3; st.wake_failed = 0x11223344; st.rx_age_s = 0xFFFE;
  st.agc_max_us = 9075195; st.agc_wake_retries = 7; st.radio_resets = 0x55667788;
  uint8_t out[RXDC_STATUS_LEN];
  CHECK(RXDC_STATUS_LEN == 59 && rxdcStatusEncode(st, out) == 59);
  CHECK(out[0] == 0 && out[1] == 2 && out[2] == RXDC_ST_ARMED && out[3] == RXDC_HOLD_RADIO2);
  uint32_t v;
  memcpy(&v, out + 4, 4); CHECK(v == 28016);
  memcpy(&v, out + 8, 4); CHECK(v == 44646);
  memcpy(&v, out + 12, 4); CHECK(v == 0x01020304);
  memcpy(&v, out + 16, 4); CHECK(v == 5);
  int16_t e; memcpy(&e, out + 20, 2); CHECK(e == -707);
  uint16_t age; memcpy(&age, out + 22, 2); CHECK(age == 0xFFFF);
  CHECK(out[24] == RXDC_FEM_ACTING);
  memcpy(&v, out + 25, 4); CHECK(v == 0xA0B0C0D0);
  memcpy(&v, out + 29, 4); CHECK(v == 11);
  memcpy(&v, out + 33, 4); CHECK(v == 2);
  memcpy(&v, out + 37, 4); CHECK(v == 3);
  memcpy(&v, out + 41, 4); CHECK(v == 0x11223344);
  memcpy(&age, out + 45, 2); CHECK(age == 0xFFFE);
  memcpy(&v, out + 47, 4); CHECK(v == 9075195);
  memcpy(&v, out + 51, 4); CHECK(v == 7);
  memcpy(&v, out + 55, 4); CHECK(v == 0x55667788);
  // An LR11x0 board: no FEM (state 6), no AGC reset fields, its stuck-BUSY reset count last.
  RxdcStatus lrs = {};
  lrs.fem_state = RXDC_FEM_UNSUPPORTED; lrs.radio_resets = 2;
  CHECK(rxdcStatusEncode(lrs, out) == 59 && RXDC_FEM_UNSUPPORTED == 6 && out[24] == 6);
  memcpy(&v, out + 47, 4); CHECK(v == 0);
  memcpy(&v, out + 51, 4); CHECK(v == 0);
  memcpy(&v, out + 55, 4); CHECK(v == 2);

  // Commands: the setter is locked like SetRadio, the getter open.
  CHECK(CMD_SET_RXDC == 0x5C && CMD_GET_RXDC == 0x5D);
  CHECK(commandPolicy(CMD_SET_RXDC, false, false) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_SET_RXDC, true, false) == POLICY_LOCKED);
  CHECK(commandPolicy(CMD_SET_RXDC, true, true) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_GET_RXDC, true, false) == POLICY_PORTAL);
  CHECK(CAP_RXDC == (1UL << 28) && CAP_FEM_GATE == (1UL << 29));
  CHECK(!(CAP_RXDC & (CAP_PORTAL | CAP_BLE | CAP_WIFI | CAP_MEDIAMESH | CAP_ULP | CAP_SCANNER | CAP_BUZZER | CAP_LIGHT | CAP_LINKS | CAP_COMPANION_SLOTS)));

  // Prefs: same size as before 0.2.23, and a zero-filled file reads as auto, FEM gate on, timeout off.
  CHECK(sizeof(Prefs) == 112);
  CHECK(offsetof(Prefs, rxdc_mode) == 110 && offsetof(Prefs, rxdc_flags) == 111);
  Prefs p;
  memset(&p, 0, sizeof(p));
  CHECK(rxdcModeFromPrefs(p.rxdc_mode) == RXDC_AUTO);
  CHECK(!(p.rxdc_flags & RXDC_FLAG_FEM_OFF) && !(p.rxdc_flags & RXDC_FLAG_TIMEOUT_ON));

  // AGC guard: the last reserved byte, zero (follow the firmware default) in older files; set locked like SetRadio, get open.
  CHECK(offsetof(Prefs, agc_guard) == 100 && offsetof(Prefs, loc_set) == 101 && p.agc_guard == 0);
  CHECK(commandPolicy(CMD_SET_AGC_GUARD, false, false) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_SET_AGC_GUARD, true, false) == POLICY_LOCKED);
  CHECK(commandPolicy(CMD_SET_AGC_GUARD, true, true) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_GET_AGC_GUARD, true, false) == POLICY_PORTAL);
  uint8_t guard = 9;
  const uint8_t g0[] = {0}, g2[] = {2}, g3[] = {3}, g11[] = {1, 1};
  CHECK(agcGuardSetParse(g0, 1, &guard) == 0 && guard == 0);   // back to the default
  CHECK(agcGuardSetParse(g2, 1, &guard) == 0 && guard == 2);
  CHECK(agcGuardSetParse(g3, 1, &guard) == ERR_INVALID_PARAM && guard == 2);
  CHECK(agcGuardSetParse(g11, 2, &guard) == ERR_INVALID_LENGTH && agcGuardSetParse(nullptr, 0, &guard) == ERR_INVALID_LENGTH);
}

static void testBleTiming() {
  // Battery: 20 ms for 30 s, 152.5 ms to the two-minute mark, then 318.75 ms (0.625 ms units).
  const BleTiming b = portal::bleTiming(false);
  CHECK(b.advertisingInterval(0) == 32);
  CHECK(b.advertisingInterval(29999) == 32);
  CHECK(b.advertisingInterval(30000) == 244);
  CHECK(b.advertisingInterval(119999) == 244);
  CHECK(b.advertisingInterval(120000) == 510);
  CHECK(b.advertisingInterval(0xFFFFFFFFu) == 510);
  CHECK(b.conn_min_ms == 90 && b.conn_max_ms == 150 && b.conn_latency == 2);
  // Mains: 20 ms forever.
  const BleTiming m = portal::bleTiming(true);
  CHECK(m.advertisingInterval(0) == 32);
  CHECK(m.advertisingInterval(120000) == 32);
  CHECK(m.advertisingInterval(0xFFFFFFFFu) == 32);
  CHECK(m.conn_min_ms == 15 && m.conn_max_ms == 30 && m.conn_latency == 0);
}

static void testLocation() {
  // Owner-only set while claimed, like the other configuration commands; get is open to every link.
  CHECK(commandPolicy(CMD_SET_LOCATION, false, false) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_SET_LOCATION, true, false) == POLICY_LOCKED);
  CHECK(commandPolicy(CMD_SET_LOCATION, true, true) == POLICY_PORTAL);
  CHECK(commandPolicy(CMD_GET_LOCATION, true, false) == POLICY_PORTAL);

  bool clear = false;
  int32_t lat = 7, lon = 7;
  CHECK(locationSetParse(nullptr, 0, clear, lat, lon) == 0 && clear);   // empty clears
  const uint8_t short4[] = {0, 0, 0, 0};
  CHECK(locationSetParse(short4, 4, clear, lat, lon) == ERR_INVALID_LENGTH);
  // 30.694356, -88.043055 (Mobile, AL) as degrees x 1e6.
  const uint8_t mobile[] = {0xD4, 0x5B, 0xD4, 0x01, 0xD1, 0x91, 0xC0, 0xFA};
  clear = true;
  CHECK(locationSetParse(mobile, 8, clear, lat, lon) == 0 && !clear && lat == 30694356 && lon == -88043055);
  const uint8_t south_pole[] = {0x80, 0xB5, 0xA2, 0xFA, 0x00, 0x00, 0x00, 0x00};   // -90.0, 0
  CHECK(locationSetParse(south_pole, 8, clear, lat, lon) == 0 && lat == -90000000);
  const uint8_t too_north[] = {0x81, 0x4A, 0x5D, 0x05, 0x00, 0x00, 0x00, 0x00};   // 90.000001
  CHECK(locationSetParse(too_north, 8, clear, lat, lon) == ERR_INVALID_PARAM);
  const uint8_t too_east[] = {0x00, 0x00, 0x00, 0x00, 0x01, 0x95, 0xBA, 0x0A};   // 180.000001
  CHECK(locationSetParse(too_east, 8, clear, lat, lon) == ERR_INVALID_PARAM);
  CHECK(lat == -90000000);   // nothing applied on an error

  uint8_t out[9];
  CHECK(locationEncode(false, 1, 2, out) == 1 && out[0] == 0);   // unset
  CHECK(locationEncode(true, 30694356, -88043055, out) == 9 && out[0] == 1 && std::memcmp(out + 1, mobile, 8) == 0);
}

// A host port that takes everything, for HostMux tests.
struct SinkPort : rbm::HostPort {
  uint8_t got[2048]; int n = 0; bool ready = true;
  int readSome(uint8_t*, int) override { return 0; }
  int writeSome(const uint8_t* b, int len) override { std::memcpy(got + n, b, len); n += len; return len; }
  bool isReady() override { return ready; }
};

static int frameCount(const uint8_t* b, int n) {
  int frames = 0;
  for (int i = 1; i < n; i++) if (b[i] == rbm::FEND && b[i - 1] != rbm::FEND) frames++;
  return frames;
}

static void testRxSeq() {
  // Only the link that asked gets RX_SEQ, after DATA and RX_META; others see the stock pair.
  rbm::HostMux m;
  SinkPort plain, tagged;
  int a = m.addLink(&plain), b = m.addLink(&tagged);
  m.flush(0);
  m.setRxSeq(b, true);
  CHECK(!m.rxSeq(a) && m.rxSeq(b));
  const uint8_t pkt[3] = { 1, 2, 3 }, meta[2] = { 40, (uint8_t)-80 };
  CHECK(m.broadcastRx(pkt, 3, meta, 0x00, 0x01020304) == 2);
  m.flush(1);
  CHECK(frameCount(plain.got, plain.n) == 2);
  CHECK(frameCount(tagged.got, tagged.n) == 3);
  const uint8_t tail[8] = { rbm::FEND, 0x06, 0xFA, 0x04, 0x03, 0x02, 0x01, rbm::FEND };
  CHECK(tagged.n >= 8 && std::memcmp(tagged.got + tagged.n - 8, tail, 8) == 0);
  // No seq known: the tagged link gets the stock pair too.
  plain.n = tagged.n = 0;
  m.broadcastRx(pkt, 3, meta, 0x00, 0);
  m.flush(2);
  CHECK(frameCount(tagged.got, tagged.n) == 2);
  // The setting goes with the link.
  tagged.ready = false;
  m.flush(3);
  tagged.ready = true;
  m.flush(4);
  CHECK(!m.rxSeq(b));

  // The seq map: by port and content, oldest first, each taken once.
  portal::RxSeqMap s;
  s.note(0, pkt, 3, 7);
  s.note(0, pkt, 3, 9);
  s.note(1, pkt, 3, 8);
  s.note(0, pkt, 3, 0);                      // not buffered: nothing noted
  CHECK(s.take(1, pkt, 3) == 8);
  CHECK(s.take(0, pkt, 3) == 7 && s.take(0, pkt, 3) == 9 && s.take(0, pkt, 3) == 0);

  // A wrap skips seq 0, which means "none".
  static uint8_t mem[200];
  RollingBuffer r(mem, sizeof(mem));
  r.clear(0xFFFFFFFFu);
  CHECK(r.push(0, 0, 0, pkt, 3, 0, 0) == 0xFFFFFFFFu);
  CHECK(r.push(0, 0, 0, pkt, 3, 0, 0) == 1);
  CHECK(portal::commandPolicy(portal::CMD_SET_RX_SEQ, true, false) == portal::POLICY_PORTAL);
}

// The flash log behind the RAM ring: append in chunks, roll the oldest segment off, serve older seqs, rebuild at boot.
namespace {
struct MemStore : portal::LogStore {
  std::map<uint32_t, std::vector<uint8_t>> files;
  int fail_appends = 0;          // the next n appends write half and fail
  uint32_t list(uint32_t* numbers, uint32_t cap) override {
    uint32_t n = 0;
    for (auto& f : files) if (n < cap) numbers[n++] = f.first;
    return n;
  }
  uint32_t size(uint32_t number) override { auto it = files.find(number); return it == files.end() ? 0 : (uint32_t)it->second.size(); }
  uint32_t read(uint32_t number, uint32_t offset, uint8_t* out, uint32_t len) override {
    auto it = files.find(number);
    if (it == files.end() || offset >= it->second.size()) return 0;
    uint32_t n = std::min<uint32_t>(len, (uint32_t)it->second.size() - offset);
    std::memcpy(out, it->second.data() + offset, n);
    return n;
  }
  bool append(uint32_t number, const uint8_t* data, uint32_t len) override {
    auto& f = files[number];
    if (fail_appends > 0) { fail_appends--; f.insert(f.end(), data, data + len / 2); return false; }
    f.insert(f.end(), data, data + len);
    return true;
  }
  void remove(uint32_t number) override { files.erase(number); }
};

// Pushes count packets of len bytes into the ring and saves them to the log in chunks of chunk bytes.
void fill(RollingBuffer& r, FlashLog& log, uint32_t count, uint8_t len, uint32_t chunk) {
  static uint8_t pkt[255], buf[8192];
  for (uint32_t i = 0; i < count; i++) {
    pkt[0] = (uint8_t)i;
    r.push(0, 4, -90, pkt, len, 1000 + i, 0);
    uint32_t last = 0;
    uint32_t n = r.unsaved(buf, chunk, &last);
    if (n + BUF_REC_HDR + len > chunk && log.append(buf, n)) r.markSaved(last + 1);
  }
}

// Reads every record from since through the log then the ring, as the app does; returns the seqs in order.
std::vector<uint32_t> readAll(RollingBuffer& r, FlashLog& log, uint32_t since) {
  std::vector<uint32_t> seqs;
  static uint8_t out[400];
  for (int guard = 0; guard < 10000; guard++) {
    uint16_t used = 0; uint32_t next = since; uint16_t n = 0;
    BufferInfo in = r.info();
    uint32_t ring_oldest = in.count ? in.oldest_seq : in.next_seq;
    if (since < ring_oldest && log.count() && log.lastSeq() >= since) n = log.read(since, ring_oldest, out, 400, &used, &next, 0, 0, 1);
    if (!n) n = r.read(since, out, 400, &used, &next, 0, 0);
    uint16_t off = 0;
    for (uint16_t i = 0; i < n; i++) {
      uint32_t seq = (uint32_t)out[off + 1] | ((uint32_t)out[off + 2] << 8) | ((uint32_t)out[off + 3] << 16) | ((uint32_t)out[off + 4] << 24);
      seqs.push_back(seq);
      off += 1 + BUF_OUT_HDR + out[off];
    }
    if (n == 0) break;
    since = next;
  }
  return seqs;
}
}  // namespace

static void testFlashLog() {
  MemStore st;
  FlashLog log;
  log.begin(&st, 1024, 4);                                    // four 1 KB segments
  static uint8_t mem[600];
  RollingBuffer r(mem, sizeof(mem));
  fill(r, log, 200, 40, 512);                                 // 56-byte records: ~11 KB through a 600-byte ring
  CHECK(log.segments() == 4);                                 // rolled: never more than four
  CHECK(st.files.size() == 4);
  CHECK(log.dropped() > 0);
  CHECK(log.oldestSeq() > 1 && log.lastSeq() < 201);
  CHECK(log.oldestSeq() < r.info().oldest_seq);               // the log holds what the ring lost
  // A client from before the log's start gets everything from the log's oldest on, without gaps or repeats.
  std::vector<uint32_t> seqs = readAll(r, log, 1);
  CHECK(!seqs.empty() && seqs.front() == log.oldestSeq() && seqs.back() == 200);
  bool contiguous = true;
  for (size_t i = 1; i < seqs.size(); i++) if (seqs[i] != seqs[i - 1] + 1) contiguous = false;
  CHECK(contiguous);
  // From the middle of the log.
  uint32_t mid = log.oldestSeq() + 10;
  seqs = readAll(r, log, mid);
  CHECK(!seqs.empty() && seqs.front() == mid && seqs.back() == 200);
  // The log stops where the ring starts: nothing served twice.
  uint16_t used = 0; uint32_t next = 0; static uint8_t out[400];
  uint32_t ring_oldest = r.info().oldest_seq;
  log.read(ring_oldest - 1, ring_oldest, out, 400, &used, &next, 0, 0, 1);
  CHECK(next == ring_oldest);

  // Rebuilt at boot from the files alone.
  FlashLog again;
  again.begin(&st, 1024, 4);
  CHECK(again.oldestSeq() == log.oldestSeq() && again.lastSeq() == log.lastSeq() && again.count() == log.count());
  // Fewer segments allowed now: the oldest go.
  FlashLog fewer;
  fewer.begin(&st, 1024, 2);
  CHECK(fewer.segments() == 2 && st.files.size() == 2 && fewer.lastSeq() == log.lastSeq());
  // None allowed (a PSRAM board): every segment goes.
  FlashLog none;
  none.begin(&st, 1024, 0);
  CHECK(!none.enabled() && st.files.empty());

  // A failed write: a new segment's partial file is removed; an old segment's partial tail is ignored and sealed.
  MemStore fs;
  FlashLog flog;
  flog.begin(&fs, 4096, 4);
  static uint8_t mem2[4096];
  RollingBuffer r2(mem2, sizeof(mem2));
  fill(r2, flog, 30, 40, 512);
  uint32_t before = flog.count(), segs = flog.segments();
  fs.fail_appends = 1;
  static uint8_t pkt[40] = { 0 }, buf[1024];
  for (int i = 0; i < 9; i++) r2.push(0, 0, 0, pkt, 40, 0, 0);
  uint32_t last = 0, n = r2.unsaved(buf, 512, &last);
  CHECK(!flog.append(buf, n));
  CHECK(flog.count() == before && flog.segments() == segs);
  CHECK(flog.append(buf, n));                                  // the retry goes to a new segment
  CHECK(flog.segments() == segs + 1 && flog.count() == before + n / 56);
  FlashLog rebuilt;
  rebuilt.begin(&fs, 4096, 4);                                 // the partial tail is skipped at boot
  CHECK(rebuilt.count() == flog.count() && rebuilt.lastSeq() == flog.lastSeq());
  // Out-of-order chunks are refused.
  CHECK(!flog.append(buf, n));

  // Ages: rx_ms counts only for this boot's seqs.
  MemStore as;
  FlashLog alog;
  alog.begin(&as, 4096, 2);
  static uint8_t mem3[2048];
  RollingBuffer r3(mem3, sizeof(mem3));
  fill(r3, alog, 20, 40, 512);
  alog.read(1, 100, out, 400, &used, &next, 11000, 0, 5);
  uint32_t age_old = (uint32_t)out[9] | ((uint32_t)out[10] << 8) | ((uint32_t)out[11] << 16) | ((uint32_t)out[12] << 24);
  CHECK(age_old == AGE_UNKNOWN);                               // seq 1: an earlier boot
  alog.read(5, 100, out, 400, &used, &next, 11004, 0, 5);
  uint32_t age_now = (uint32_t)out[9] | ((uint32_t)out[10] << 8) | ((uint32_t)out[11] << 16) | ((uint32_t)out[12] << 24);
  CHECK(age_now == 10);                                        // received at 1004 ms, read at 11004
}

// A host port that takes at most cap bytes per write, for the one-write-per-pass pump.
struct TrickleSink : rbm::HostPort {
  uint8_t got[8192]; int n = 0, writes = 0, cap = 8;
  int readSome(uint8_t*, int) override { return 0; }
  int writeSome(const uint8_t* b, int len) override { writes++; if (len > cap) len = cap; std::memcpy(got + n, b, len); n += len; return len; }
  bool isReady() override { return true; }
};

static void testLinkFlow() {
  // The pump makes one write per link per flush, so a slow port never holds the loop.
  rbm::HostMux m;
  TrickleSink t;
  int a = m.addLink(&t);
  m.flush(0);
  const uint8_t pkt[20] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20 };
  CHECK(m.sendTo(a, 0x00, pkt, sizeof(pkt)));
  m.flush(1);
  CHECK(t.writes == 1 && t.n == 8);
  for (int i = 0; i < 10 && m.outUsed(a); i++) m.flush(2 + i);
  CHECK(m.outUsed(a) == 0 && t.n == 23 && frameCount(t.got, t.n) == 1);

  // A slow link (a trickle, nearly full) stops holding the others after RBM_STALL_MS, and counts again once half drained.
  rbm::HostMux m2;
  TrickleSink slowp, other;
  slowp.cap = 1;
  int s1 = m2.addLink(&slowp), o1 = m2.addLink(&other);
  m2.flush(0);
  uint8_t big[200];
  std::memset(big, 0x55, sizeof(big));
  while (m2.sendTo(s1, 0x00, big, sizeof(big))) {}
  m2.flush(10);
  CHECK(m2.backedUp() && !m2.slow(s1));
  m2.flush(10 + RBM_STALL_MS - 1);
  CHECK(m2.backedUp());
  m2.flush(10 + RBM_STALL_MS);
  CHECK(m2.slow(s1) && !m2.stalled(s1) && !m2.backedUp());
  CHECK(m2.sendTo(o1, 0x00, pkt, sizeof(pkt)));
  slowp.cap = 4096; slowp.n = 0;
  for (int i = 0; i < 4 && m2.outUsed(s1) > RBM_LINK_OUT_SIZE / 2; i++) m2.flush(10 + RBM_STALL_MS + 1 + i);
  m2.flush(10 + RBM_STALL_MS + 10);
  CHECK(!m2.slow(s1));

  // In-flight gate: MAX unconfirmed, a confirm frees one, a stall clears all, reset empties.
  portal::InflightGate g;
  for (int i = 0; i < portal::InflightGate::MAX; i++) { CHECK(g.canSend(100)); g.sent(100); }
  CHECK(!g.canSend(100) && !g.canSend(100 + portal::InflightGate::STALL_MS - 1));
  g.confirmed(200);
  CHECK(g.canSend(200) && g.inflight() == portal::InflightGate::MAX - 1);
  g.sent(200);
  CHECK(!g.canSend(500));
  CHECK(g.canSend(200 + portal::InflightGate::STALL_MS) && g.inflight() == 0);
  g.sent(5000); g.reset();
  CHECK(g.inflight() == 0 && g.canSend(5000));
  g.confirmed(5001);
  CHECK(g.inflight() == 0);   // a stray confirm never wraps

  // Send watch: only DEAD_MS of nothing taken drops the client; any progress restarts it.
  portal::SendWatch w;
  w.start(0);
  CHECK(!w.update(false, 1000));
  CHECK(!w.update(false, 1000 + portal::SendWatch::DEAD_MS - 1));
  CHECK(!w.update(true, 1000 + portal::SendWatch::DEAD_MS));
  CHECK(!w.update(false, 30000));
  CHECK(w.update(false, 30000 + portal::SendWatch::DEAD_MS));
  w.start(0xFFFFF000u);
  CHECK(!w.update(false, 0xFFFFF000u));
  CHECK(w.update(false, 0xFFFFF000u + portal::SendWatch::DEAD_MS));   // across the millis() wrap

  // Eviction picks the client idle longest, across the millis() wrap too.
  const uint32_t last[2] = { 900, 100 };
  CHECK(portal::idlestSlot(last, 2, 1000) == 1);
  const uint32_t wrap[2] = { 0xFFFFFF00u, 50 };
  CHECK(portal::idlestSlot(wrap, 2, 100) == 0);
  CHECK(portal::idlestSlot(last, 0, 1000) == -1);
}

static void testWifiRetry() {
  using portal::WifiRetry;
  WifiRetry r;
  uint32_t t = 1000;
  r.reset(t);
  CHECK(r.phase() == WifiRetry::TRYING && r.tries() == 1);
  // No AP: each try ends after TRY_MS with the radio off; gaps go 15, 30, 60, 120, 240, 300, 300 s.
  const uint32_t want[] = { 15000, 30000, 60000, 120000, 240000, 300000, 300000 };
  for (uint32_t w : want) {
    CHECK(r.step(false, t + WifiRetry::TRY_MS - 1) == WifiRetry::NONE);
    t += WifiRetry::TRY_MS;
    CHECK(r.step(false, t) == WifiRetry::STOP && r.phase() == WifiRetry::WAITING);
    CHECK(r.remaining(t) == w);
    CHECK(r.step(false, t + w - 1) == WifiRetry::NONE);
    t += w;
    CHECK(r.step(false, t) == WifiRetry::START && r.phase() == WifiRetry::TRYING);
  }
  CHECK(r.tries() == 8);
  // A join resets the gap; a drop retries after FIRST_GAP_MS, then doubles again.
  CHECK(r.step(true, t + 5000) == WifiRetry::NONE && r.phase() == WifiRetry::JOINED && r.gap() == WifiRetry::FIRST_GAP_MS);
  CHECK(r.remaining(t + 5000) == 0);
  CHECK(r.step(true, t + 100000) == WifiRetry::NONE);
  t += 200000;
  CHECK(r.step(false, t) == WifiRetry::STOP && r.remaining(t) == WifiRetry::FIRST_GAP_MS);
  t += WifiRetry::FIRST_GAP_MS;
  CHECK(r.step(false, t) == WifiRetry::START);
  t += WifiRetry::TRY_MS;
  CHECK(r.step(false, t) == WifiRetry::STOP && r.remaining(t) == 30000);
  // Reset (boot, setting change, power mode change) tries at once with the first gap.
  r.reset(t + 1);
  CHECK(r.phase() == WifiRetry::TRYING && r.gap() == WifiRetry::FIRST_GAP_MS && r.tries() == 1);
  // Across the millis() wrap.
  WifiRetry w;
  uint32_t u = 0xFFFFF000u;
  w.reset(u);
  u += WifiRetry::TRY_MS;
  CHECK(w.step(false, u) == WifiRetry::STOP);
  CHECK(w.step(false, u + WifiRetry::FIRST_GAP_MS - 1) == WifiRetry::NONE);
  CHECK(w.step(false, u + WifiRetry::FIRST_GAP_MS) == WifiRetry::START);
}

// Fake radio for the duty-cycle engine: arms and restarts always succeed.
struct WaitRadio : RxdcRadio {
  int16_t arm(uint32_t, uint32_t) override { return 0; }
  int16_t continuous() override { return 0; }
  void stop() override {}
  bool busy() override { return false; }
  bool restart(bool) override { return true; }
  uint8_t sf() override { return 7; }
  float bw() override { return 62.5f; }
  uint32_t transitionUs() override { return 6000; }
  bool recalibrate() override { return true; }
  float temperatureC() override { return 25.0f; }
};

static void testLoopWait() {
  using namespace portal;
  // the nearest timer wins, capped at 1 s
  NextWake w;
  CHECK(w.wait_ms == LOOP_WAIT_CAP_MS);
  w.in(LOOP_NOT_DUE); CHECK(w.wait_ms == 1000);
  w.in(300); w.in(700); CHECK(w.wait_ms == 300 && !w.now());
  w.in(0); CHECK(w.now());
  CHECK(msLeft(100, 50, 120) == 30 && msLeft(100, 50, 150) == 0 && msLeft(100, 50, 400) == 0);
  CHECK(msLeft(0xFFFFFFF0u, 100, 0x10) == 68);   // across the millis() wrap
  CHECK(msUntil(500, 200) == 300 && msUntil(200, 500) == 0 && msUntil(0x10, 0xFFFFFFF0u) == 32);

  // the light: the wait lands exactly on the next change of ledOnAt, for every mode, host count and moment of the cycle
  int bad = 0;
  for (uint8_t mode : {LIGHT_NORMAL, LIGHT_QUIET, LIGHT_OFF})
    for (int mains = 0; mains < 2; mains++)
      for (uint8_t hosts : {0, 1, 3, 8, 12}) {
        const uint32_t cycle = ledCycleMs(hosts, mode);
        for (uint32_t t = 0; t < cycle; t++) {
          const uint32_t d = ledMsToChange(t, hosts, mains, mode);
          const bool on = ledOnAt(t, hosts, mains, mode);
          if (d == 0 || t + d > cycle) { bad++; continue; }
          for (uint32_t k = t + 1; k < t + d; k++) if (ledOnAt(k, hosts, mains, mode) != on) { bad++; break; }
          if (t + d < cycle && ledOnAt(t + d, hosts, mains, mode) == on) bad++;   // a wake that changes nothing
        }
      }
  CHECK(bad == 0);
  CHECK(ledMsToChange(0, 0, false, LIGHT_NORMAL) == LED_ON_MS);
  CHECK(ledMsToChange(LED_ON_MS, 0, false, LIGHT_NORMAL) == 60000 - LED_ON_MS);   // alone: one wake a minute after the blink
  CHECK(ledMsToChange(60000, 0, false, LIGHT_NORMAL) == 0);

  // the button: a press wakes the loop; while held it is polled for release and hold times
  ButtonGesture g;
  CHECK(g.msUntilDue() == LOOP_NOT_DUE);
  g.update(false, 900);
  g.update(true, 1000);
  CHECK(g.msUntilDue() == ButtonGesture::HELD_POLL_MS);
  g.update(false, 1100);
  CHECK(g.msUntilDue() == LOOP_NOT_DUE);

  // advertising steps: 20 ms for 30 s, 152.5 ms to 120 s, then 318.75 ms; mains never steps
  const BleTiming b = bleTiming(false);
  CHECK(b.msToNextStep(0) == 30000 && b.msToNextStep(29999) == 1);
  CHECK(b.msToNextStep(30000) == 90000 && b.msToNextStep(119000) == 1000);
  CHECK(b.msToNextStep(120000) == LOOP_NOT_DUE);
  for (uint32_t e : {0u, 12345u, 29999u, 30000u, 77777u, 119999u})
    CHECK(b.advertisingInterval(e) == b.advertisingInterval(e + b.msToNextStep(e) - 1) && b.advertisingInterval(e) != b.advertisingInterval(e + b.msToNextStep(e)));
  CHECK(bleTiming(true).msToNextStep(0) == LOOP_NOT_DUE);

  // the transfer hold ends on time
  TransferHold h;
  CHECK(h.msLeft(5000) == LOOP_NOT_DUE);
  h.note(1000);
  CHECK(h.msLeft(1000) == TransferHold::HOLD_MS && h.msLeft(16000 - 1) == 1 && h.msLeft(16000) == LOOP_NOT_DUE);

  // the duty-cycle engine: every pass while it holds the CPU, then the calibration and recalibration clocks
  WaitRadio r;
  RxdcEngine e;
  CHECK(e.msUntilDue(0) == LOOP_NOT_DUE);   // off: nothing timed
  e.setPowerSaving(true);
  CHECK(e.msUntilDue(0) == 0);              // switching on is pending
  e.loop(r, 0);
  CHECK(e.msUntilDue(1) == 0);              // held until the restart re-arms
  e.start(r, 2);
  CHECK(e.armed() && e.msUntilDue(2) == 0);   // first calibration due
  e.loop(r, 3);
  CHECK(e.msUntilDue(4) == 0);              // calibrating
  e.floorDone(100);
  e.loop(r, 101);
  e.start(r, 102);
  CHECK(e.armed() && e.msUntilDue(102) == RXDC_CALIB_EVERY_MS - 2);
  CHECK(e.msUntilDue(100 + RXDC_CALIB_EVERY_MS) == 0);
  e.setRecal(true);
  CHECK(e.msUntilDue(200) == 0);            // the first recalibration base is taken on the next pass
  e.loop(r, 200);
  CHECK(e.msUntilDue(200) == RXDC_CALIB_EVERY_MS - 100);   // the batch comes before the temperature read
  e.agcReset(r);
  CHECK(e.msUntilDue(300) == 0);
}

static void testAgcWatch() {
  using namespace portal;
  const uint8_t calm[2] = {0x00, 0x00}, busy[2] = {0x08, 0x12}, half[2] = {0x08, 0x00};
  AgcWatch w;
  CHECK(!w.due(1000, true));                                   // the first pass only starts the clock
  CHECK(!w.due(1000 + AGC_CHECK_EVERY_MS - 1, true));
  CHECK(!w.due(1000 + AGC_CHECK_EVERY_MS, false));             // never on a pass where the radio is not ready
  CHECK(w.due(1000 + AGC_CHECK_EVERY_MS + 5000, true));        // a late ready pass still checks
  uint32_t t = 1000 + AGC_CHECK_EVERY_MS + 5000;
  CHECK(w.read(t, true, calm) == AGC_NONE);
  CHECK(!w.due(t + AGC_CHECK_EVERY_MS - 1, true) && w.due(t + AGC_CHECK_EVERY_MS, true));   // once a minute at most
  CHECK(agcBusyState(busy) && !agcBusyState(half) && !agcBusyState(calm));

  // guard off: re-applied and counted, no reset
  t += AGC_CHECK_EVERY_MS;
  CHECK(w.read(t, false, calm) == AGC_FIX_GUARD && w.guard_fixes == 1 && w.locks == 0);
  CHECK(w.read(t, false, calm) == AGC_FIX_GUARD && w.guard_fixes == 2);   // each off read counts, whichever guard is selected

  // busy once, then calm: a strong signal on air, never a reset
  t += AGC_CHECK_EVERY_MS;
  CHECK(w.read(t, true, busy) == AGC_NONE);
  CHECK(!w.due(t + AGC_CONFIRM_MS - 1, true) && w.due(t + AGC_CONFIRM_MS, true));   // re-read soon
  CHECK(w.read(t + AGC_CONFIRM_MS, true, calm) == AGC_NONE && w.locks == 0);
  CHECK(!w.due(t + AGC_CONFIRM_MS + 1, true));                 // back to the minute clock

  // busy twice: one reset; refused (packet arriving) retries shortly; done counts one lock
  t += AGC_CHECK_EVERY_MS;
  CHECK(w.read(t, true, busy) == AGC_NONE);
  t += AGC_CONFIRM_MS;
  CHECK(w.read(t, true, busy) == AGC_RESET);
  w.resetDone(t, false);
  CHECK(w.locks == 0 && !w.due(t + AGC_RETRY_MS - 1, true) && w.due(t + AGC_RETRY_MS, true));
  t += AGC_RETRY_MS;
  CHECK(w.read(t, false, busy) == (AGC_RESET | AGC_FIX_GUARD));
  w.resetDone(t, true);
  CHECK(w.locks == 1 && !w.due(t + AGC_CHECK_EVERY_MS - 1, true) && w.due(t + AGC_CHECK_EVERY_MS, true));
  // after a reset the next busy read starts a fresh confirmation
  t += AGC_CHECK_EVERY_MS;
  CHECK(w.read(t, true, busy) == AGC_NONE && w.locks == 1);

  // fuzz: over random reads a reset only ever follows two busy reads in a row, and checks never come closer than the retry
  AgcWatch f;
  uint32_t seed = 12345, now = 0, last_check = 0, resets = 0, bad = 0;
  bool prev_busy = false, have_prev = false;
  f.due(now, true);
  for (int i = 0; i < 200000; i++) {
    seed = seed * 1103515245u + 12345u;
    now += (seed >> 16) % 3000;
    const bool ready = ((seed >> 8) & 3) != 0;
    if (!f.due(now, ready)) continue;
    if (have_prev && now - last_check < AGC_RETRY_MS) bad++;
    last_check = now;
    seed = seed * 1103515245u + 12345u;
    const bool b = ((seed >> 20) & 3) == 0;
    const uint8_t act = f.read(now, (seed >> 4) & 1, b ? busy : calm);
    if (act & AGC_RESET) {
      if (!(b && have_prev && prev_busy)) bad++;
      const bool done = (seed >> 12) & 1;
      f.resetDone(now, done);
      if (done) resets++;
      prev_busy = !done;
    } else {
      prev_busy = b;
    }
    have_prev = true;
  }
  CHECK(bad == 0 && resets > 0 && f.locks == resets);
}

static void testRxSettle() {
  using namespace portal;
  RxSettle st;
  CHECK(!st.ok(0) && !st.ok(100000));          // no receive started yet: no samples
  st.start(1000);
  CHECK(!st.ok(1000) && !st.ok(1000 + RX_SETTLE_MS) && st.ok(1000 + RX_SETTLE_MS + 1));
  st.start(5000);                                // every restart (after TX, CAD, AGC reset, retune) settles again
  CHECK(!st.ok(5010) && st.ok(5021));
  st.start(0xFFFFFFF8u);                         // across the millis() wrap
  CHECK(!st.ok(0x0Bu) && st.ok(0x0Du));
}

int main() {
  testFlashLog();
  testLinkFlow();
  testWifiRetry();
  testRxSeq();
  testRollingBuffer();
  testRouterCommands();
  testRouterTransmit();
  testRouterBroadcast();
  testRouterGoneLink();
  testTxQueue();
  testPolicy();
  testScan();
  testCompanion();
  testOwnerAuth();
  testHmacVector();
  testNames();
  testButtonGesture();
  testLightAndBeep();
  testLinks();
  testRxdc();
  testBleTiming();
  testLocation();
  testLoopWait();
  testAgcWatch();
  testRxSettle();
  std::printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
