#if defined(ESP32)
/*
 * Nordic UART Service for the MobMesh tether on ESP32 (Arduino Bluedroid BLE).
 * Based on Ratatosk Modem's BleNusEsp32.cpp.
 *
 * No pairing: the link carries only what any radio nearby hears, or packets the
 * app has already encrypted. Configuration is guarded by the owner token instead.
 *
 * TX (radio -> phone): notifications of at most MTU-3 bytes, only when the
 * Bluedroid stack reports a free send buffer (esp_ble_get_cur_sendable_packets_num),
 * so loop() never blocks. RX (phone -> radio): onWrite runs in the BLE task,
 * so the ring is guarded by a portMUX critical section on both sides.
 */
#include "HostPorts.h"
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include "esp_gatt_common_api.h"

#define NUS_SERVICE "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define NUS_RX      "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"   // phone writes here
#define NUS_TX      "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"   // we notify here
#define ADV_RESTART_MS 1000

static portMUX_TYPE g_rx_mux = portMUX_INITIALIZER_UNLOCKED;
static BleNusPort* g_port = nullptr;
static BLEServer* g_server = nullptr;
static BLECharacteristic* g_tx = nullptr;
static BLE2902* g_cccd = nullptr;
static volatile bool g_connected = false;
static volatile uint16_t g_conn_id = 0;
static volatile uint32_t g_adv_restart_at = 0;   // 0 = no restart pending
static esp_bd_addr_t g_peer;
static volatile bool g_conn_params_pending = false;
static BleTiming g_timing;
static uint32_t g_adv_started_ms = 0;
static bool g_adv_slow = false;
static bool g_quiet = false;
static char g_name[32];
static uint8_t g_mark[8];
static uint8_t g_mark_len = 0;
static uint32_t g_power_cycles = 0;

static void startAdvertising(bool slow) {
  if (!g_server || g_quiet) return;
  BLEAdvertising* adv = g_server->getAdvertising();
  adv->stop();
  uint16_t units = (uint16_t)(((slow ? g_timing.adv_slow_ms : g_timing.adv_fast_ms) * 8) / 5);   // 0.625 ms units
  adv->setMinInterval(units);
  adv->setMaxInterval(units);
  adv->start();
  g_adv_slow = slow;
  g_adv_started_ms = millis();
}

class TetherBleCallbacks : public BLEServerCallbacks, public BLECharacteristicCallbacks {
public:
  void onConnect(BLEServer* s, esp_ble_gatts_cb_param_t* param) override {
    (void)s;
    g_conn_id = param->connect.conn_id;
    memcpy(g_peer, param->connect.remote_bda, sizeof(esp_bd_addr_t));
    g_conn_params_pending = true;
    g_connected = true;
    g_adv_restart_at = 0;
  }
  void onDisconnect(BLEServer* s) override {
    (void)s;
    g_connected = false;
    uint32_t t = millis() + ADV_RESTART_MS;
    g_adv_restart_at = t ? t : 1;
  }
  void onWrite(BLECharacteristic* c, esp_ble_gatts_cb_param_t* param) override {
    (void)param;
    if (!g_port || !g_connected) return;
    g_port->onRx(c->getData(), (uint16_t)c->getLength());
  }
};

static TetherBleCallbacks g_cb;

void BleNusPort::begin(const char* name, const uint8_t* mark, uint8_t mark_len, const BleTiming& timing) {
  g_port = this;
  g_timing = timing;
  if (name != g_name) strlcpy(g_name, name, sizeof(g_name));
  if (mark != g_mark) { g_mark_len = mark_len > sizeof(g_mark) ? sizeof(g_mark) : mark_len; memcpy(g_mark, mark, g_mark_len); }

  BLEDevice::init(name);
  BLEDevice::setMTU(RBM_BLE_MTU);

  g_server = BLEDevice::createServer();
  g_server->setCallbacks(&g_cb);

  BLEService* svc = g_server->createService(NUS_SERVICE);
  g_tx = svc->createCharacteristic(NUS_TX, BLECharacteristic::PROPERTY_NOTIFY);
  g_cccd = new BLE2902();
  g_tx->addDescriptor(g_cccd);
  BLECharacteristic* rx = svc->createCharacteristic(NUS_RX,
      BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  rx->setCallbacks(&g_cb);
  svc->start();

  BLEAdvertising* adv = g_server->getAdvertising();
  adv->addServiceUUID(NUS_SERVICE);
  adv->setScanResponse(true);
  BLEAdvertisementData sr;
  sr.setName(name);
  if (mark && mark_len) sr.setManufacturerData(std::string((const char*)mark, mark_len));
  adv->setScanResponseData(sr);
  startAdvertising(false);
}

void BleNusPort::setTiming(const BleTiming& timing) {
  g_timing = timing;
  if (!g_connected && !g_quiet) startAdvertising(false);
}

// Quiet powers the controller and Bluedroid down; a connected phone keeps it up until it leaves.
void BleNusPort::setQuiet(bool quiet) {
  if (quiet && g_server && !g_connected) {
    g_server->getAdvertising()->stop();
    g_server = nullptr;   // the old server objects stay allocated: the library cannot free them
    g_tx = nullptr;
    g_cccd = nullptr;
    g_adv_restart_at = 0;
    BLEDevice::deinit(false);
    g_quiet = true;
    g_power_cycles++;
  } else if (!quiet && g_quiet) {
    g_quiet = false;
    begin(g_name, g_mark, g_mark_len, g_timing);
  }
}

uint32_t BleNusPort::powerCycles() const { return g_power_cycles; }

void BleNusPort::setBattery(uint8_t pct) { (void)pct; }

void BleNusPort::loop() {
  uint32_t now = millis();
  uint32_t t = g_adv_restart_at;
  if (t != 0 && !g_connected && (int32_t)(now - t) >= 0) {
    g_adv_restart_at = 0;
    startAdvertising(false);
  }
  // Fast advertising for a window after boot or disconnect, then slow (battery mode only).
  if (!g_quiet && !g_connected && !g_adv_slow && g_timing.fast_window_ms
      && (uint32_t)(now - g_adv_started_ms) >= g_timing.fast_window_ms) {
    startAdvertising(true);
  }
  if (g_conn_params_pending && g_connected && g_server) {
    g_conn_params_pending = false;
    // 1.25 ms units for the interval, 10 ms units for the supervision timeout.
    g_server->updateConnParams(g_peer, (uint16_t)(g_timing.conn_min_ms * 4 / 5),
                               (uint16_t)(g_timing.conn_max_ms * 4 / 5), g_timing.conn_latency, 400);
  }
}

void BleNusPort::onRx(const uint8_t* data, uint16_t len) {
  portENTER_CRITICAL(&g_rx_mux);
  uint16_t n = _rx.pushSome(data, len);
  portEXIT_CRITICAL(&g_rx_mux);
  if (n < len) _rx_dropped += (len - n);
}

int BleNusPort::readSome(uint8_t* buf, int max) {
  int n = 0;
  portENTER_CRITICAL(&g_rx_mux);
  while (n < max) {
    int b = _rx.popByte();
    if (b < 0) break;
    buf[n++] = (uint8_t)b;
  }
  portEXIT_CRITICAL(&g_rx_mux);
  return n;
}

bool BleNusPort::isConnected() const { return g_connected; }

uint16_t BleNusPort::mtu() const {
  if (!g_connected || !g_server) return 0;
  return g_server->getPeerMTU(g_conn_id);
}

bool BleNusPort::isReady() { return g_connected && g_cccd && g_cccd->getNotifications(); }

int BleNusPort::writeSome(const uint8_t* buf, int len) {
  if (!isReady() || len <= 0) return 0;
  if (esp_ble_get_cur_sendable_packets_num(g_conn_id) == 0) return 0;   // stack busy, try next loop
  uint16_t n = rbm::notifyChunk(mtu(), (uint16_t)(len > 0xFFFF ? 0xFFFF : len));
  if (n == 0) return 0;
  g_tx->setValue((uint8_t*)buf, n);
  g_tx->notify();
  return n;
}

#endif
