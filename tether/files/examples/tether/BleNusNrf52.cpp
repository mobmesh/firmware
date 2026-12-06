#if defined(NRF52_PLATFORM)
/*
 * Nordic UART Service for the MobMesh tether on nRF52 (Adafruit Bluefruit).
 * Based on Ratatosk Modem's BleNusNrf52.cpp.
 *
 * No pairing: the link carries only what any radio nearby hears, or packets the
 * app has already encrypted. Configuration is guarded by the owner token instead.
 *
 * Own service instead of BLEUart: sd_ble_gatts_hvx() is called directly; when the
 * SoftDevice queue is full it returns NRF_ERROR_RESOURCES at once and the bytes
 * stay in the mux ring until the next loop.
 */
#include "HostPorts.h"
#include <bluefruit.h>
#include "ble_gap.h"

#define CONN_SUP_TIMEOUT   400     // 10 ms units
#define ADV_WATCHDOG_MS    10000

#ifndef BLE_TX_POWER
#define BLE_TX_POWER 4
#endif

static BLEService        nus_svc(BLEUART_UUID_SERVICE);
static BLEBas            bas_svc;   // Battery Service 0x180F (not advertised: the packet is full)
static BLECharacteristic nus_rx(BLEUART_UUID_CHR_RXD);   // phone writes here
static BLECharacteristic nus_tx(BLEUART_UUID_CHR_TXD);   // we notify here

static BleNusPort* g_port = nullptr;
static volatile uint16_t g_conn = BLE_CONN_HANDLE_INVALID;
static uint32_t g_next_watchdog = 0;
static BleTiming g_timing;

static void fillConnParams(ble_gap_conn_params_t* p) {
  p->min_conn_interval = (uint16_t)(g_timing.conn_min_ms * 4 / 5);   // 1.25 ms units
  p->max_conn_interval = (uint16_t)(g_timing.conn_max_ms * 4 / 5);
  p->slave_latency = g_timing.conn_latency;
  p->conn_sup_timeout = CONN_SUP_TIMEOUT;
}

static void applyAdvTiming() {
  Bluefruit.Advertising.setInterval((uint16_t)(g_timing.adv_fast_ms * 8 / 5), (uint16_t)(g_timing.adv_slow_ms * 8 / 5));
  // 0 = stay fast forever (mains mode).
  Bluefruit.Advertising.setFastTimeout(g_timing.fast_window_ms ? (uint16_t)(g_timing.fast_window_ms / 1000) : 0);
}

static void onConnect(uint16_t conn) {
  g_conn = conn;
  ble_gap_conn_params_t p;
  fillConnParams(&p);
  sd_ble_gap_conn_param_update(conn, &p);
}

static void onDisconnect(uint16_t conn, uint8_t reason) {
  (void)reason;
  if (conn == g_conn) g_conn = BLE_CONN_HANDLE_INVALID;
}

static void onRxWrite(uint16_t conn, BLECharacteristic* chr, uint8_t* data, uint16_t len) {
  (void)chr;
  if (g_port && conn == g_conn) g_port->onRx(data, len);
}

void BleNusPort::begin(const char* name, const uint8_t* mark, uint8_t mark_len, const BleTiming& timing) {
  g_port = this;
  g_timing = timing;

  Bluefruit.autoConnLed(false);
  Bluefruit.configPrphBandwidth(BANDWIDTH_MAX);   // MTU 247, larger event length
  Bluefruit.begin();
  Bluefruit.setTxPower(BLE_TX_POWER);
  Bluefruit.setName(name);

  ble_gap_conn_params_t ppcp;
  fillConnParams(&ppcp);
  sd_ble_gap_ppcp_set(&ppcp);

  Bluefruit.Periph.setConnectCallback(onConnect);
  Bluefruit.Periph.setDisconnectCallback(onDisconnect);

  nus_svc.begin();

  nus_tx.setProperties(CHR_PROPS_NOTIFY);
  nus_tx.setPermission(SECMODE_OPEN, SECMODE_NO_ACCESS);
  nus_tx.setMaxLen(RBM_BLE_MTU - 3);
  nus_tx.begin();

  nus_rx.setProperties(CHR_PROPS_WRITE | CHR_PROPS_WRITE_WO_RESP);
  nus_rx.setPermission(SECMODE_NO_ACCESS, SECMODE_OPEN);
  nus_rx.setMaxLen(RBM_BLE_MTU - 3);
  nus_rx.setWriteCallback(onRxWrite, false);   // direct from the BLE task, no malloc copy
  nus_rx.begin();

  bas_svc.begin();
  bas_svc.write(0);

  Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
  Bluefruit.Advertising.addTxPower();
  Bluefruit.Advertising.addService(nus_svc);
  // flags 3 + TX power 3 + NUS 18 + mark 2+5 = 31, the whole packet
  if (mark && mark_len) Bluefruit.Advertising.addManufacturerData(mark, mark_len);
  Bluefruit.ScanResponse.addName();
  Bluefruit.Advertising.restartOnDisconnect(true);
  applyAdvTiming();
  Bluefruit.Advertising.start(0);   // 0 = advertise until connected

  g_next_watchdog = millis() + ADV_WATCHDOG_MS;
}

static bool g_quiet = false;

void BleNusPort::setQuiet(bool quiet) {
  if (quiet == g_quiet) return;
  g_quiet = quiet;
  Bluefruit.Advertising.restartOnDisconnect(!quiet);
  if (quiet) Bluefruit.Advertising.stop();
  else if (g_conn == BLE_CONN_HANDLE_INVALID) Bluefruit.Advertising.start(0);
}

uint32_t BleNusPort::powerCycles() const { return 0; }

void BleNusPort::setTiming(const BleTiming& timing) {
  g_timing = timing;
  applyAdvTiming();
  if (g_conn == BLE_CONN_HANDLE_INVALID) {
    Bluefruit.Advertising.stop();
    if (!g_quiet) Bluefruit.Advertising.start(0);
  } else {
    ble_gap_conn_params_t p;
    fillConnParams(&p);
    sd_ble_gap_conn_param_update(g_conn, &p);
  }
}

void BleNusPort::loop() {
  // Watchdog: if nobody is connected and advertising stopped, start it again.
  if ((int32_t)(millis() - g_next_watchdog) >= 0) {
    g_next_watchdog = millis() + ADV_WATCHDOG_MS;
    if (!g_quiet && g_conn == BLE_CONN_HANDLE_INVALID && !Bluefruit.Advertising.isRunning()) {
      Bluefruit.Advertising.start(0);
    }
  }
}

void BleNusPort::setBattery(uint8_t pct) {
  if (pct > 100) pct = 100;
  bas_svc.notify(pct);   // also stores the value for reads; notifies only a subscribed phone
}

void BleNusPort::onRx(const uint8_t* data, uint16_t len) {
  uint16_t n = _rx.pushSome(data, len);
  if (n < len) _rx_dropped += (len - n);
}

int BleNusPort::readSome(uint8_t* buf, int max) {
  int n = 0;
  while (n < max) {
    int b = _rx.popByte();
    if (b < 0) break;
    buf[n++] = (uint8_t)b;
  }
  return n;
}

bool BleNusPort::isConnected() const { return g_conn != BLE_CONN_HANDLE_INVALID; }

uint16_t BleNusPort::mtu() const {
  uint16_t conn = g_conn;
  if (conn == BLE_CONN_HANDLE_INVALID) return 0;
  BLEConnection* c = Bluefruit.Connection(conn);
  return c ? c->getMtu() : 0;
}

bool BleNusPort::isReady() {
  uint16_t conn = g_conn;
  if (conn == BLE_CONN_HANDLE_INVALID) return false;
  return nus_tx.notifyEnabled(conn);
}

int BleNusPort::writeSome(const uint8_t* buf, int len) {
  uint16_t conn = g_conn;
  if (conn == BLE_CONN_HANDLE_INVALID || len <= 0) return 0;
  uint16_t n = rbm::notifyChunk(mtu(), (uint16_t)(len > 0xFFFF ? 0xFFFF : len));
  ble_gatts_hvx_params_t hvx;
  memset(&hvx, 0, sizeof(hvx));
  hvx.handle = nus_tx.handles().value_handle;
  hvx.type = BLE_GATT_HVX_NOTIFICATION;
  hvx.offset = 0;
  hvx.p_len = &n;
  hvx.p_data = (uint8_t*)buf;
  uint32_t err = sd_ble_gatts_hvx(conn, &hvx);
  if (err != NRF_SUCCESS) return 0;   // NRF_ERROR_RESOURCES: queue full, try next loop
  return n;
}

#endif
