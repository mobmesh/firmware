#if defined(NRF52_PLATFORM)
/*
 * BLE for the MobMesh portal on nRF52 (Adafruit Bluefruit): KISS service plus NUS for companion clients.
 * Based on Ratatosk Modem's BleNusNrf52.cpp.
 *
 * Up to PORTAL_BLE_LINKS phones at once (slot model from Ratatosk Modem 0.7.0).
 *
 * No pairing: the link carries only what any radio nearby hears, or packets the
 * app has already encrypted. Configuration is guarded by the owner token instead.
 * The build's Bluefruit52Lib copy refuses pairing (portal_bluefruit.py); bonds left by older builds are cleared at start.
 *
 * Own services instead of BLEUart: sd_ble_gatts_hvx() is called directly; when the
 * SoftDevice queue is full it returns NRF_ERROR_RESOURCES at once and the bytes
 * stay in the mux ring until the next loop.
 */
#include "HostPorts.h"
#include <bluefruit.h>
#include <InternalFileSystem.h>
#include "ble_gap.h"

#define CONN_SUP_TIMEOUT   400     // 10 ms units
#define ADV_WATCHDOG_MS    10000

#ifndef BLE_TX_POWER
#define BLE_TX_POWER 4
#endif

// RBM_KISS_*_UUID from KissCore.h, little-endian for Bluefruit.
static const uint8_t KISS_SVC_UUID[16] = { 0xFA, 0xF1, 0x6F, 0xC5, 0x0D, 0xB5, 0xEB, 0xB7, 0xCD, 0x4A, 0xA8, 0x2E, 0x01, 0x00, 0x70, 0xE8 };
static const uint8_t KISS_RX_UUID[16]  = { 0xFA, 0xF1, 0x6F, 0xC5, 0x0D, 0xB5, 0xEB, 0xB7, 0xCD, 0x4A, 0xA8, 0x2E, 0x02, 0x00, 0x70, 0xE8 };
static const uint8_t KISS_TX_UUID[16]  = { 0xFA, 0xF1, 0x6F, 0xC5, 0x0D, 0xB5, 0xEB, 0xB7, 0xCD, 0x4A, 0xA8, 0x2E, 0x03, 0x00, 0x70, 0xE8 };

static BLEService        kiss_svc(KISS_SVC_UUID);   // mux link (not advertised: the packet is full; found by discovery)
static BLECharacteristic kiss_rx(KISS_RX_UUID);     // phone writes here
static BLECharacteristic kiss_tx(KISS_TX_UUID);     // we notify here
static BLEService        nus_svc(BLEUART_UUID_SERVICE);   // companion commands
static BLECharacteristic nus_rx(BLEUART_UUID_CHR_RXD);
static BLECharacteristic nus_tx(BLEUART_UUID_CHR_TXD);
static BLEBas            bas_svc;   // Battery Service 0x180F (not advertised: the packet is full)

// Slot i is mux link 1 + i; g_conn[i] is its connection handle.
static BlePort* g_ports = nullptr;
static int g_nslots = 0;
static volatile uint16_t g_conn[PORTAL_BLE_LINKS];
static volatile bool g_adv_kick = false;   // a phone came or went: check advertising in loop
static uint32_t g_next_watchdog = 0;
static BleTiming g_timing;
static uint32_t g_adv_started_ms = 0;
static uint16_t g_adv_units = 0;
static bool g_quiet = false;
static volatile uint32_t g_fast_until[PORTAL_BLE_LINKS];   // setup timing until this millis(); 0 = the mode's timing

static int slotOf(uint16_t conn) {
  if (conn == BLE_CONN_HANDLE_INVALID) return -1;
  for (int i = 0; i < g_nslots; i++) if (g_conn[i] == conn) return i;
  return -1;
}

int BlePort::connectedCount() {
  int n = 0;
  for (int i = 0; i < g_nslots; i++) if (g_conn[i] != BLE_CONN_HANDLE_INVALID) n++;
  return n;
}

int BlePort::slots() { return g_nslots; }

static void fillConnParams(ble_gap_conn_params_t* p, bool setup = false) {
  p->min_conn_interval = (uint16_t)((setup ? BLE_SETUP_MIN_MS : g_timing.conn_min_ms) * 4 / 5);   // 1.25 ms units
  p->max_conn_interval = (uint16_t)((setup ? BLE_SETUP_MAX_MS : g_timing.conn_max_ms) * 4 / 5);
  p->slave_latency = setup ? 0 : g_timing.conn_latency;
  p->conn_sup_timeout = CONN_SUP_TIMEOUT;
}

static void startAdvertising(uint16_t units) {
  if (Bluefruit.Advertising.isRunning() && !Bluefruit.Advertising.stop()) return;
  Bluefruit.Advertising.setInterval(units, units);
  Bluefruit.Advertising.setFastTimeout(0);
  if (Bluefruit.Advertising.start(0)) g_adv_units = units;
}

static void restartAdvertising() {
  g_adv_started_ms = millis();
  startAdvertising(g_timing.advertisingInterval(0));
}

static void onConnect(uint16_t conn) {
  for (int i = 0; i < g_nslots; i++) {
    if (g_conn[i] != BLE_CONN_HANDLE_INVALID) continue;
    g_conn[i] = conn;
    uint32_t until = millis() + BLE_SETUP_FAST_MS;
    g_fast_until[i] = until ? until : 1;
    ble_gap_conn_params_t p;
    fillConnParams(&p, true);
    sd_ble_gap_conn_param_update(conn, &p);
    g_adv_kick = true;   // advertising stops on connect; loop starts it again while a slot is free
    portalWake();
    return;
  }
  // No free slot (the SoftDevice allows only g_nslots): refuse it.
  BLEConnection* c = Bluefruit.Connection(conn);
  if (c) c->disconnect();
}

static void onDisconnect(uint16_t conn, uint8_t reason) {
  (void)reason;
  int i = slotOf(conn);
  if (i < 0) return;
  g_conn[i] = BLE_CONN_HANDLE_INVALID;
  g_fast_until[i] = 0;
  g_adv_kick = true;
  portalWake();
}

static void onRxWrite(uint16_t conn, BLECharacteristic* chr, uint8_t* data, uint16_t len) {
  int i = slotOf(conn);
  if (g_ports && i >= 0) g_ports[i].onRx(chr == &nus_rx ? BlePort::COMP : BlePort::KISS, data, len);
}

// A phone turned notifications on or off: the loop recounts hosts now.
static void onCccd(uint16_t conn, BLECharacteristic* chr, uint16_t value) { (void)conn; (void)chr; (void)value; portalWake(); }

// One notify characteristic and one write characteristic for a service.
static void beginPair(BLEService& svc, BLECharacteristic& tx, BLECharacteristic& rx) {
  svc.begin();
  tx.setProperties(CHR_PROPS_NOTIFY);
  tx.setCccdWriteCallback(onCccd, false);   // direct from the BLE task
  tx.setPermission(SECMODE_OPEN, SECMODE_NO_ACCESS);
  tx.setMaxLen(RBM_BLE_MTU - 3);
  tx.begin();
  rx.setProperties(CHR_PROPS_WRITE | CHR_PROPS_WRITE_WO_RESP);
  rx.setPermission(SECMODE_NO_ACCESS, SECMODE_OPEN);
  rx.setMaxLen(RBM_BLE_MTU - 3);
  rx.setWriteCallback(onRxWrite, false);   // direct from the BLE task, no malloc copy
  rx.begin();
}

// True when the peripheral bond folder holds any file (bonds stored by builds that accepted pairing).
static bool hasBonds() {
  Adafruit_LittleFS_Namespace::File dir = InternalFS.open("/adafruit/bond_prph");
  if (!dir) return false;
  bool any = false;
  if (dir.isDirectory()) {
    Adafruit_LittleFS_Namespace::File f = dir.openNextFile();
    any = (bool)f;
    if (f) f.close();
  }
  dir.close();
  return any;
}

int BlePort::beginAll(BlePort* ports, int n, const char* name, const uint8_t* mark, uint8_t mark_len, const BleTiming& timing) {
  if (ports == nullptr || n < 1) return 0;
  if (n > PORTAL_BLE_LINKS) n = PORTAL_BLE_LINKS;
  for (int i = 0; i < PORTAL_BLE_LINKS; i++) g_conn[i] = BLE_CONN_HANDLE_INVALID;
  for (int i = 0; i < n; i++) ports[i]._slot = (uint8_t)i;
  g_ports = ports;
  g_timing = timing;

  Bluefruit.autoConnLed(false);
  bool ok = false;
  if (n > 1) {
    // MTU 247, short connection event (6 x 1.25 ms) so the phones share the radio's time and
    // the SoftDevice RAM for n links stays small; 3 notifications queued per link, 1 write command.
    Bluefruit.configPrphConn(247, 6, 3, 1);
    ok = Bluefruit.begin(n, 0);
    if (!ok) {
      sd_softdevice_disable();   // SoftDevice RAM short for n links: one phone, as before
      n = 1;
    }
  }
  if (!ok) {
    Bluefruit.configPrphBandwidth(BANDWIDTH_MAX);   // MTU 247, larger event length
    Bluefruit.begin(1, 0);
  }
  g_nslots = n;
  Bluefruit.setTxPower(BLE_TX_POWER);
  Bluefruit.setName(name);
  if (hasBonds()) Bluefruit.Periph.clearBonds();   // only when an older build stored one: clearing writes flash

  ble_gap_conn_params_t ppcp;
  fillConnParams(&ppcp);
  sd_ble_gap_ppcp_set(&ppcp);

  Bluefruit.Periph.setConnectCallback(onConnect);
  Bluefruit.Periph.setDisconnectCallback(onDisconnect);

  beginPair(kiss_svc, kiss_tx, kiss_rx);
  beginPair(nus_svc, nus_tx, nus_rx);

  bas_svc.begin();
  bas_svc.write(0);

  setMark(mark, mark_len);
  Bluefruit.ScanResponse.addName();
  Bluefruit.Advertising.restartOnDisconnect(false);   // loopAll restarts it while a slot is free
  restartAdvertising();

  g_next_watchdog = millis() + ADV_WATCHDOG_MS;
  return n;
}

void BlePort::setMark(const uint8_t* mark, uint8_t mark_len) {
  const bool running = Bluefruit.Advertising.isRunning();
  if (running) Bluefruit.Advertising.stop();
  Bluefruit.Advertising.clearData();
  Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
  Bluefruit.Advertising.addTxPower();
  Bluefruit.Advertising.addService(nus_svc);
  // flags 3 + TX power 3 + NUS 18 + mark 2+5 = 31, the whole packet
  if (mark && mark_len) Bluefruit.Advertising.addManufacturerData(mark, mark_len);
  if (running) startAdvertising(g_adv_units);
}

void BlePort::setQuiet(bool quiet) {
  if (quiet == g_quiet) return;
  g_quiet = quiet;
  if (!quiet) { g_adv_kick = true; return; }
  Bluefruit.Advertising.stop();
  for (int i = 0; i < g_nslots; i++) {   // USB has priority: phones are dropped
    BLEConnection* c = g_conn[i] == BLE_CONN_HANDLE_INVALID ? nullptr : Bluefruit.Connection(g_conn[i]);
    if (c) c->disconnect();
  }
}

uint32_t BlePort::powerCycles() { return 0; }

void BlePort::setTiming(const BleTiming& timing) {
  g_timing = timing;
  if (Bluefruit.Advertising.isRunning()) g_adv_kick = true;
  for (int i = 0; i < g_nslots; i++) {
    uint16_t conn = g_conn[i];
    if (conn == BLE_CONN_HANDLE_INVALID || g_fast_until[i]) continue;   // still in setup: relaxes to the new timing later
    ble_gap_conn_params_t p;
    fillConnParams(&p);
    sd_ble_gap_conn_param_update(conn, &p);
  }
}

void BlePort::loopAll() {
  // A connection's setup window ends: switch it to the power mode's timing (nothing to do when that is already fast).
  for (int i = 0; i < g_nslots; i++) {
    uint32_t until = g_fast_until[i];
    if (!until || (int32_t)(millis() - until) < 0) continue;
    g_fast_until[i] = 0;
    uint16_t conn = g_conn[i];
    if (conn == BLE_CONN_HANDLE_INVALID || bleSetupIsFast(g_timing)) continue;
    ble_gap_conn_params_t p;
    fillConnParams(&p);
    sd_ble_gap_conn_param_update(conn, &p);
  }
  // Advertising stops when a phone connects: keep it going while a slot is free (right after a
  // connect or disconnect, and by the watchdog in case it stopped).
  bool kick = g_adv_kick;
  if (kick || (int32_t)(millis() - g_next_watchdog) >= 0) {
    g_adv_kick = false;
    g_next_watchdog = millis() + ADV_WATCHDOG_MS;
    if (!g_quiet && connectedCount() < g_nslots && (kick || !Bluefruit.Advertising.isRunning())) {
      restartAdvertising();
    }
  }
  if (!g_quiet && Bluefruit.Advertising.isRunning()) {
    const uint16_t units = g_timing.advertisingInterval(millis() - g_adv_started_ms);
    if (units != g_adv_units) startAdvertising(units);
  }
}

void BlePort::setBattery(uint8_t pct) {
  if (pct > 100) pct = 100;
  bas_svc.write(pct);   // stored for reads
  // notify(level) reaches only the last connection: notify each phone.
  for (int i = 0; i < g_nslots; i++) {
    uint16_t conn = g_conn[i];
    if (conn != BLE_CONN_HANDLE_INVALID) bas_svc.notify(conn, pct);
  }
}

void BlePort::onRx(Chan c, const uint8_t* data, uint16_t len) {
  if (!rxAccept(c, data, len)) _rx_dropped += len;
  portalWake();
}

uint32_t BlePort::msUntilDue(uint32_t now) {
  auto until = [now](uint32_t due) { const int32_t d = (int32_t)(due - now); return d <= 0 ? 0u : (uint32_t)d; };
  if (g_adv_kick) return 0;
  uint32_t best = until(g_next_watchdog);
  if (!g_quiet && Bluefruit.Advertising.isRunning()) { const uint32_t d = g_timing.msToNextStep(now - g_adv_started_ms); if (d < best) best = d; }
  for (int i = 0; i < g_nslots; i++) if (g_fast_until[i] && until(g_fast_until[i]) < best) best = until(g_fast_until[i]);
  return best;
}

int BlePort::readFrame(uint8_t* buf, int max) { return popFrame(buf, max); }

int BlePort::readSome(uint8_t* buf, int max) {
  int n = 0;
  while (n < max) {
    int b = _rx.popByte();
    if (b < 0) break;
    buf[n++] = (uint8_t)b;
  }
  return n;
}

bool BlePort::isConnected() const { return _slot < g_nslots && g_conn[_slot] != BLE_CONN_HANDLE_INVALID; }

void BlePort::disconnect() {
  BLEConnection* c = isConnected() ? Bluefruit.Connection(g_conn[_slot]) : nullptr;
  if (c) c->disconnect();
}

uint16_t BlePort::mtu() const {
  if (_slot >= g_nslots) return 0;
  uint16_t conn = g_conn[_slot];
  if (conn == BLE_CONN_HANDLE_INVALID) return 0;
  BLEConnection* c = Bluefruit.Connection(conn);
  return c ? c->getMtu() : 0;
}

bool BlePort::notifyOn(Chan c) {
  if (_slot >= g_nslots) return false;
  uint16_t conn = g_conn[_slot];
  if (conn == BLE_CONN_HANDLE_INVALID) return false;
  return (c == COMP ? nus_tx : kiss_tx).notifyEnabled(conn);
}

int BlePort::writeRaw(Chan c, const uint8_t* buf, int len) {
  if (_slot >= g_nslots || len <= 0) return 0;
  uint16_t conn = g_conn[_slot];
  if (conn == BLE_CONN_HANDLE_INVALID) return 0;
  uint16_t n = rbm::notifyChunk(mtu(), (uint16_t)(len > 0xFFFF ? 0xFFFF : len));
  ble_gatts_hvx_params_t hvx;
  memset(&hvx, 0, sizeof(hvx));
  hvx.handle = (c == COMP ? nus_tx : kiss_tx).handles().value_handle;
  hvx.type = BLE_GATT_HVX_NOTIFICATION;
  hvx.offset = 0;
  hvx.p_len = &n;
  hvx.p_data = (uint8_t*)buf;
  uint32_t err = sd_ble_gatts_hvx(conn, &hvx);
  if (err != NRF_SUCCESS) return 0;   // NRF_ERROR_RESOURCES: queue full, try next loop
  return n;
}

#endif
