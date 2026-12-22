#if defined(ESP32)
/*
 * BLE for the MobMesh portal on ESP32 (Arduino Bluedroid): KISS service plus NUS for companion clients.
 * Based on Ratatosk Modem's BleNusEsp32.cpp.
 *
 * Up to PORTAL_BLE_LINKS phones at once: the prebuilt Bluedroid allows 4 ACL links
 * (CONFIG_BT_ACL_CONNECTIONS) and 6 controller activities, advertising included. Replies go to
 * one connection with esp_ble_gatts_send_indicate (BLECharacteristic::notify reaches every peer).
 *
 * No pairing: the link carries only what any radio nearby hears, or packets the
 * app has already encrypted. Configuration is guarded by the owner token instead.
 * Pairing requests are refused and bonds left by older builds are removed at start.
 *
 * TX (radio -> phone): notifications of at most MTU-3 bytes, only when the
 * Bluedroid stack reports a free send buffer (esp_ble_get_cur_sendable_packets_num),
 * the link is not congested and fewer than InflightGate::MAX await confirmation,
 * so loop() never blocks and queued copies cannot fill the heap. RX (phone -> radio): onWrite runs in the BLE task,
 * so the ring is guarded by a portMUX critical section on both sides.
 */
#include "HostPorts.h"
#include "core/LinkFlow.h"
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include "esp_gatt_common_api.h"
#include "esp_gap_ble_api.h"

#define ADV_RESTART_MS 1000

// Refuses every pairing request; the library would accept them with no callbacks set.
class RefusePairing : public BLESecurityCallbacks {
  uint32_t onPassKeyRequest() override { return 0; }
  void onPassKeyNotify(uint32_t) override {}
  bool onSecurityRequest() override { return false; }
  void onAuthenticationComplete(esp_ble_auth_cmpl_t) override {}
  bool onConfirmPIN(uint32_t) override { return false; }
};
static RefusePairing g_refuse;

// Removes bonds stored by builds that still accepted pairing.
static void clearBonds() {
  int n = esp_ble_get_bond_device_num();
  if (n <= 0) return;
  esp_ble_bond_dev_t list[8];
  if (n > 8) n = 8;
  if (esp_ble_get_bond_device_list(&n, list) != ESP_OK) return;
  for (int i = 0; i < n; i++) esp_ble_remove_bond_device(list[i].bd_addr);
}

// One connection per slot; slot i is mux link 1 + i. Written in the BLE task, read in loop.
struct Slot {
  volatile bool connected;
  volatile bool notify[2];        // this phone enabled TX notifications per BlePort::Chan (its own CCCD writes)
  volatile bool params_pending;
  volatile uint32_t fast_until;   // setup timing until this millis(); 0 = the mode's timing
  volatile uint16_t conn_id;
  volatile bool congested;        // Bluedroid's L2CAP queue for this phone is full (ESP_GATTS_CONGEST_EVT)
  portal::InflightGate gate;      // notifications handed to the stack and not yet confirmed
  esp_bd_addr_t peer;
};

static portMUX_TYPE g_rx_mux = portMUX_INITIALIZER_UNLOCKED;
static BlePort* g_ports = nullptr;
static int g_nslots = 0;
static Slot g_slots[PORTAL_BLE_LINKS];
static BLEServer* g_server = nullptr;
static BLECharacteristic* g_tx[2] = { nullptr, nullptr };   // per BlePort::Chan
static BLECharacteristic* g_rx_comp = nullptr;
static BLE2902* g_cccd[2] = { nullptr, nullptr };
static volatile esp_gatt_if_t g_gatts_if = ESP_GATT_IF_NONE;   // from the raw events (BLEServer keeps it private)
static volatile uint32_t g_adv_restart_at = 0;   // 0 = no restart pending
static BleTiming g_timing;
static uint32_t g_adv_started_ms = 0;
static bool g_adv_running = false;
static uint16_t g_adv_units = 0;
static bool g_quiet = false;
static bool g_dropping = false;   // quiet asked while phones were connected: they are being dropped
static char g_name[32];
static uint8_t g_mark[8];
static uint8_t g_mark_len = 0;
static uint32_t g_power_cycles = 0;

static int slotOf(uint16_t conn_id) {
  for (int i = 0; i < g_nslots; i++) if (g_slots[i].connected && g_slots[i].conn_id == conn_id) return i;
  return -1;
}

int BlePort::connectedCount() {
  int n = 0;
  for (int i = 0; i < g_nslots; i++) if (g_slots[i].connected) n++;
  return n;
}

int BlePort::slots() { return g_nslots; }

static void kickAdvertising() {
  uint32_t t = millis() + ADV_RESTART_MS;
  g_adv_restart_at = t ? t : 1;
}

static void startAdvertising(uint16_t units) {
  if (!g_server || g_quiet || g_dropping) return;
  BLEAdvertising* adv = g_server->getAdvertising();
  adv->stop();
  adv->setMinInterval(units);
  adv->setMaxInterval(units);
  adv->start();
  g_adv_running = true;
  g_adv_units = units;
}

static void restartAdvertising() {
  g_adv_started_ms = millis();
  startAdvertising(g_timing.advertisingInterval(0));
}

class PortalBleCallbacks : public BLEServerCallbacks, public BLECharacteristicCallbacks {
public:
  void onConnect(BLEServer* s, esp_ble_gatts_cb_param_t* param) override {
    g_adv_running = false;   // Bluedroid stops advertising on connect
    for (int i = 0; i < g_nslots; i++) {
      Slot& sl = g_slots[i];
      if (sl.connected) continue;
      memcpy(sl.peer, param->connect.remote_bda, sizeof(esp_bd_addr_t));
      sl.conn_id = param->connect.conn_id;
      sl.notify[0] = sl.notify[1] = false;
      sl.congested = false;
      sl.gate.reset();
      uint32_t until = millis() + BLE_SETUP_FAST_MS;
      sl.fast_until = until ? until : 1;
      sl.params_pending = true;
      sl.connected = true;
      kickAdvertising();   // keep advertising while a slot is free
      portalWake();
      return;
    }
    s->disconnect(param->connect.conn_id);   // every slot taken
  }
  void onDisconnect(BLEServer* s, esp_ble_gatts_cb_param_t* param) override {
    (void)s;
    int i = slotOf(param->disconnect.conn_id);
    if (i >= 0) {
      g_slots[i].connected = false;
      g_slots[i].notify[0] = g_slots[i].notify[1] = false;
      g_slots[i].fast_until = 0;
      g_slots[i].congested = false;
      g_slots[i].gate.reset();
    }
    kickAdvertising();
    portalWake();
  }
  void onWrite(BLECharacteristic* c, esp_ble_gatts_cb_param_t* param) override {
    int i = slotOf(param->write.conn_id);
    if (!g_ports || i < 0) return;
    BlePort::Chan ch = c == g_rx_comp ? BlePort::COMP : BlePort::KISS;
    g_ports[i].onRx(ch, param->write.value, param->write.len);   // this write's bytes, not the shared value
  }
};

static PortalBleCallbacks g_cb;

// Raw GATT events: each phone's own CCCD write (BLE2902 keeps one value for every peer).
static void gattsEvent(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t* param) {
  if (event == ESP_GATTS_REG_EVT || (event == ESP_GATTS_CONNECT_EVT && gatts_if != ESP_GATT_IF_NONE)) g_gatts_if = gatts_if;
  // Flow control: each sent notification is confirmed once the stack has taken it; congestion pauses the phone's link.
  if (event == ESP_GATTS_CONF_EVT) {
    int i = slotOf(param->conf.conn_id);
    if (i >= 0) g_slots[i].gate.confirmed(millis());
    portalWake();
    return;
  }
  if (event == ESP_GATTS_CONGEST_EVT) {
    int i = slotOf(param->congest.conn_id);
    if (i >= 0) g_slots[i].congested = param->congest.congested;
    portalWake();
    return;
  }
  if (event != ESP_GATTS_WRITE_EVT || param->write.len < 1) return;
  for (int c = 0; c < 2; c++) {
    if (!g_cccd[c] || param->write.handle != g_cccd[c]->getHandle()) continue;
    int i = slotOf(param->write.conn_id);
    if (i >= 0) g_slots[i].notify[c] = (param->write.value[0] & 0x01) != 0;
    portalWake();
  }
}

// One service with a notify TX (own CCCD) and a write RX; returns the RX characteristic.
static BLECharacteristic* addService(BlePort::Chan c, const char* svc_uuid, const char* tx_uuid, const char* rx_uuid) {
  BLEService* svc = g_server->createService(svc_uuid);
  g_tx[c] = svc->createCharacteristic(tx_uuid, BLECharacteristic::PROPERTY_NOTIFY);
  g_cccd[c] = new BLE2902();
  g_tx[c]->addDescriptor(g_cccd[c]);
  BLECharacteristic* rx = svc->createCharacteristic(rx_uuid, BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  rx->setCallbacks(&g_cb);
  svc->start();
  return rx;
}

static void setAdvertisementData();

int BlePort::beginAll(BlePort* ports, int n, const char* name, const uint8_t* mark, uint8_t mark_len, const BleTiming& timing) {
  if (ports == nullptr || n < 1) return 0;
  if (n > PORTAL_BLE_LINKS) n = PORTAL_BLE_LINKS;
  for (int i = 0; i < n; i++) ports[i]._slot = (uint8_t)i;
  for (int i = 0; i < PORTAL_BLE_LINKS; i++) { g_slots[i].connected = false; g_slots[i].notify[0] = g_slots[i].notify[1] = false; g_slots[i].params_pending = false; }
  g_ports = ports;
  g_nslots = n;
  g_timing = timing;
  if (name != g_name) strlcpy(g_name, name, sizeof(g_name));
  if (mark != g_mark) { g_mark_len = mark_len > sizeof(g_mark) ? sizeof(g_mark) : mark_len; memcpy(g_mark, mark, g_mark_len); }

  BLEDevice::setCustomGattsHandler(gattsEvent);
  BLEDevice::init(name);
  BLEDevice::setSecurityCallbacks(&g_refuse);
  clearBonds();
  BLEDevice::setMTU(RBM_BLE_MTU);

  g_server = BLEDevice::createServer();
  g_server->setCallbacks(&g_cb);

  addService(BlePort::KISS, RBM_KISS_SERVICE_UUID, RBM_KISS_TX_UUID, RBM_KISS_RX_UUID);
  g_rx_comp = addService(BlePort::COMP, RBM_NUS_SERVICE_UUID, RBM_NUS_TX_UUID, RBM_NUS_RX_UUID);

  // Nordic UART and the Portal marker identify the device before the scan response.
  BLEAdvertising* adv = g_server->getAdvertising();
  setAdvertisementData();
  adv->setScanResponse(true);
  BLEAdvertisementData sr;
  sr.setName(name);
  adv->setScanResponseData(sr);
  restartAdvertising();
  return n;
}

// The advertisement with the current mark; the scan response keeps the name.
static void setAdvertisementData() {
  BLEAdvertisementData primary;
  primary.setFlags(ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT);
  primary.setCompleteServices(BLEUUID(RBM_NUS_SERVICE_UUID));
  if (g_mark_len) primary.setManufacturerData(std::string((const char*)g_mark, g_mark_len));
  g_server->getAdvertising()->setAdvertisementData(primary);
}

void BlePort::setMark(const uint8_t* mark, uint8_t mark_len) {
  g_mark_len = mark_len > sizeof(g_mark) ? sizeof(g_mark) : mark_len;
  memcpy(g_mark, mark, g_mark_len);
  if (!g_server || g_quiet) return;   // the next begin uses it
  setAdvertisementData();
  if (g_adv_running) restartAdvertising();
}

void BlePort::setTiming(const BleTiming& timing) {
  g_timing = timing;
  if (g_adv_running) restartAdvertising();
  for (int i = 0; i < g_nslots; i++) if (g_slots[i].connected) g_slots[i].params_pending = true;
}

// Quiet drops connected phones (USB has priority), then powers the controller and Bluedroid down once they are gone.
void BlePort::setQuiet(bool quiet) {
  if (!quiet) g_dropping = false;
  if (quiet && g_server && connectedCount() > 0 && !g_dropping) {
    g_dropping = true;
    g_server->getAdvertising()->stop();
    for (int i = 0; i < g_nslots; i++) if (g_slots[i].connected) g_server->disconnect(g_slots[i].conn_id);
  }
  if (quiet && g_server && connectedCount() == 0) {
    g_dropping = false;
    g_server->getAdvertising()->stop();
    g_server = nullptr;   // the old server objects stay allocated: the library cannot free them
    g_tx[0] = g_tx[1] = nullptr;
    g_cccd[0] = g_cccd[1] = nullptr;
    g_rx_comp = nullptr;
    g_adv_restart_at = 0;
    g_adv_running = false;
    BLEDevice::deinit(false);
    g_quiet = true;
    g_power_cycles++;
  } else if (!quiet && g_quiet) {
    g_quiet = false;
    beginAll(g_ports, g_nslots, g_name, g_mark, g_mark_len, g_timing);
  }
}

uint32_t BlePort::powerCycles() { return g_power_cycles; }

void BlePort::setBattery(uint8_t pct) { (void)pct; }

void BlePort::loopAll() {
  uint32_t now = millis();
  bool slot_free = connectedCount() < g_nslots;
  uint32_t t = g_adv_restart_at;
  if (t != 0 && (int32_t)(now - t) >= 0) {
    g_adv_restart_at = 0;
    if (slot_free) restartAdvertising();
  }
  if (!g_quiet && g_adv_running) {
    const uint16_t units = g_timing.advertisingInterval(millis() - g_adv_started_ms);
    if (units != g_adv_units) startAdvertising(units);
  }
  if (!g_server) return;
  for (int i = 0; i < g_nslots; i++) {
    Slot& sl = g_slots[i];
    if (!sl.connected) continue;
    // A connection's setup window ends: switch it to the power mode's timing (nothing to do when that is already fast).
    if (sl.fast_until && (int32_t)(now - sl.fast_until) >= 0) {
      sl.fast_until = 0;
      if (!bleSetupIsFast(g_timing)) sl.params_pending = true;
    }
    if (!sl.params_pending) continue;
    sl.params_pending = false;
    bool setup = sl.fast_until != 0;
    // 1.25 ms units for the interval, 10 ms units for the supervision timeout.
    g_server->updateConnParams(sl.peer, (uint16_t)((setup ? BLE_SETUP_MIN_MS : g_timing.conn_min_ms) * 4 / 5),
                               (uint16_t)((setup ? BLE_SETUP_MAX_MS : g_timing.conn_max_ms) * 4 / 5),
                               setup ? 0 : g_timing.conn_latency, 400);
  }
}

uint32_t BlePort::msUntilDue(uint32_t now) {
  auto until = [now](uint32_t due) { const int32_t d = (int32_t)(due - now); return d <= 0 ? 0u : (uint32_t)d; };
  uint32_t best = 0xFFFFFFFFu;
  const uint32_t t = g_adv_restart_at;
  if (t != 0) best = until(t);
  if (!g_quiet && g_adv_running) { const uint32_t d = g_timing.msToNextStep(now - g_adv_started_ms); if (d < best) best = d; }
  for (int i = 0; i < g_nslots; i++) {
    const Slot& sl = g_slots[i];
    if (!sl.connected) continue;
    if (sl.params_pending) return 0;
    if (sl.fast_until && until(sl.fast_until) < best) best = until(sl.fast_until);
  }
  return best;
}

void BlePort::onRx(Chan c, const uint8_t* data, uint16_t len) {
  portENTER_CRITICAL(&g_rx_mux);
  bool ok = rxAccept(c, data, len);
  portEXIT_CRITICAL(&g_rx_mux);
  if (!ok) _rx_dropped += len;
  portalWake();
}

int BlePort::readFrame(uint8_t* buf, int max) {
  portENTER_CRITICAL(&g_rx_mux);
  int n = popFrame(buf, max);
  portEXIT_CRITICAL(&g_rx_mux);
  return n;
}

int BlePort::readSome(uint8_t* buf, int max) {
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

bool BlePort::isConnected() const { return _slot < g_nslots && g_slots[_slot].connected; }

void BlePort::disconnect() { if (g_server && isConnected()) g_server->disconnect(g_slots[_slot].conn_id); }

uint16_t BlePort::mtu() const {
  if (!isConnected() || !g_server) return 0;
  return g_server->getPeerMTU(g_slots[_slot].conn_id);
}

bool BlePort::notifyOn(Chan c) { return g_server && isConnected() && g_slots[_slot].notify[c]; }

int BlePort::writeRaw(Chan c, const uint8_t* buf, int len) {
  if (!notifyOn(c) || !g_tx[c] || g_gatts_if == ESP_GATT_IF_NONE || len <= 0) return 0;
  Slot& sl = g_slots[_slot];
  uint16_t conn_id = sl.conn_id;
  // Each notification is copied onto the heap until sent: a few in flight per phone, none while congested.
  const uint32_t now = millis();
  if (sl.congested || !sl.gate.canSend(now)) return 0;
  if (esp_ble_get_cur_sendable_packets_num(conn_id) == 0) return 0;   // stack busy, try next loop
  uint16_t n = rbm::notifyChunk(mtu(), (uint16_t)(len > 0xFFFF ? 0xFFFF : len));
  if (n == 0) return 0;
  if (esp_ble_gatts_send_indicate(g_gatts_if, conn_id, g_tx[c]->getHandle(), n, (uint8_t*)buf, false) != ESP_OK) return 0;
  sl.gate.sent(now);
  return n;
}

#endif
