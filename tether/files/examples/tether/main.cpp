/*
 * MobMesh tether: a LoRa radio for the MobMesh One app, over USB and BLE at once.
 *
 * Upstream's KissModem (examples/kiss_modem) speaks the protocol; this file gives it
 * every host link through MuxStream, answers the MobMesh commands (0x60-0x6F) and
 * refuses identity and crypto: the user's identity and keys live only in the app.
 * Configuration is guarded by the owner key once the tether is claimed.
 *
 * The second network (MediaMesh, KISS port 1) is the repeater's own media-mesh and core
 * channel switching, read unchanged from mods/ at build time (see tether/README.md).
 */
#include <Arduino.h>
#include <target.h>
#include <helpers/ArduinoHelpers.h>
#include <SHA256.h>
#include <helpers/CommonCLI.h>
#include <helpers/CoreIntegration.h>
#include <helpers/ModHooks.h>
#include <helpers/media_mesh/MediaMeshIntegration.h>
#include "../kiss_modem/KissModem.h"
#include "HostPorts.h"
#include "MuxStream.h"
#include "Status.h"
#include "TetherPower.h"
#include "TetherBuffer.h"
#include "TetherPrefs.h"
#include "core/TetherScan.h"
#include "core/TetherCompanion.h"
#include "WifiPort.h"
#include "core/TetherProtocol.h"

#if defined(ESP32)
  #if __has_include(<esp_mac.h>)
    #include <esp_mac.h>
  #else
    #include <esp_system.h>
  #endif
#endif

#ifndef LORA_CR
  #define LORA_CR 5
#endif
#ifndef TETHER_DEFAULT_FREQ
  #define TETHER_DEFAULT_FREQ LORA_FREQ
#endif
#ifndef TETHER_BOARD_KIND
  #define TETHER_BOARD_KIND 0
#endif
#ifndef MAX_LORA_TX_POWER
  #define MAX_LORA_TX_POWER LORA_TX_POWER
#endif

#define NOISE_FLOOR_CALIB_INTERVAL_MS 2000
#define USB_TX_TIMEOUT_MS 50
#define USB_TX_BUFFER_SIZE 1024
#define USB_RX_BUFFER_SIZE 2048
#define BATT_INTERVAL_MS 60000UL

enum : int { LINK_USB = 0, LINK_BLE = 1, LINK_TCP = 1 + TETHER_BLE_LINKS };   // BLE slots 1-3, TCP clients 4 and 5

StdRNG rng;
static mesh::LocalIdentity no_identity;   // never created or stored; identity commands are refused
static rbm::HostMux mux;
static bool usbHostPresent() { return (bool)Serial; }
static StreamPort usb_port(Serial, usbHostPresent);

#if defined(ESP32) && ARDUINO_USB_MODE == 1 && ARDUINO_USB_CDC_ON_BOOT
#include "hal/usb_serial_jtag_ll.h"
// HWCDC stops arming its TX interrupt when its connected flag drops, so a lone frame waits in its
// ring for the next write. Re-arm it while output is queued.
static uint32_t usb_unplug_blips = 0;
static void usbTxKick() {
  static int most_free = 0;
  static bool was_plugged = true;
  bool plugged = HWCDC::isPlugged();
  if (was_plugged && !plugged) usb_unplug_blips++;
  was_plugged = plugged;
  int free_now = Serial.availableForWrite();
  if (free_now > most_free) most_free = free_now;
  if (free_now < most_free && HWCDC::isPlugged()) usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
}
#else
static uint32_t usb_unplug_blips = 0;
static void usbTxKick() {}
#endif
static BlePort ble_ports[TETHER_BLE_LINKS];   // one per phone connected at once
static MuxStream host(mux);
static KissModem* modem;
static tether::Prefs prefs;
static tether::WifiPrefs wifi_prefs;
static char host_name[16];
static bool usb_claimed = false;   // a phone app on USB asked for Bluetooth off (UsbClaim)
#if defined(ESP32)
static WifiLink wifi;
#endif
static uint8_t device_id[6];
static bool link_ready[tether::OwnerAuth::MAX_LINKS];
static uint32_t next_noise_floor_calib_ms = 0;
static uint32_t next_batt_ms = 0;
// Loop health for GetDebug (0x6E): pass rate, longest pass, DIO1 seen high with nothing read.
static struct { uint32_t passes, max_pass_us, dio_high_passes, dio_high_max_us, rx_read, rx_ch1; uint32_t dio_since; } dbg;
static NodePrefs node_prefs;   // what media-mesh and core read as "the node's radio" (modRadioPrefsGet)
static const ModCliContext cli_ctx = { 0, "tether-" TETHER_VERSION, OTA_MOD_BUILD_DATE };

static void hmacSha256(const uint8_t* key, size_t key_len, const uint8_t* msg, size_t msg_len, uint8_t out[32]) {
  SHA256 h;
  h.resetHMAC(key, key_len);
  h.update(msg, msg_len);
  h.finalizeHMAC(key, key_len, out, 32);
}
static tether::OwnerAuth auth(hmacSha256);

void halt() {
  while (1) ;
}

// The 6-byte BLE MAC in display order: the tether's stable id for the app.
static void readChipId(uint8_t id[6]) {
#if defined(NRF52_PLATFORM)
  uint32_t lo = NRF_FICR->DEVICEADDR[0];
  uint32_t hi = NRF_FICR->DEVICEADDR[1];
  id[0] = (uint8_t)((hi >> 8) | 0xC0);   // random static address, as Bluefruit sets it
  id[1] = (uint8_t)hi;
  id[2] = (uint8_t)(lo >> 24);
  id[3] = (uint8_t)(lo >> 16);
  id[4] = (uint8_t)(lo >> 8);
  id[5] = (uint8_t)lo;
#elif defined(ESP32)
  esp_read_mac(id, ESP_MAC_BT);
#else
  memset(id, 0, 6);
#endif
}

// The main channel as media-mesh sees it; it re-plans the second channel when this changes.
static void noteMainRadio(float freq, float bw, uint8_t sf, uint8_t cr) {
  node_prefs.freq = freq;
  node_prefs.bw = bw;
  node_prefs.sf = sf;
  node_prefs.cr = cr;
  modTempRadioSet(freq, bw, sf, cr, true);
}

void onSetRadio(float freq, float bw, uint8_t sf, uint8_t cr) {
  noteMainRadio(freq, bw, sf, cr);
  radio_driver.setParams(freq, bw, sf, cr);
  prefs.freq_hz = (uint32_t)(freq * 1000.0f + 0.5f) * 1000;   // float MHz: round to the nearest kHz
  prefs.bw_hz = (uint32_t)(bw * 1000.0f + 0.5f);
  prefs.sf = sf;
  prefs.cr = cr;
  prefs.radio_valid = 1;
  tether::prefsSave(prefs);
}

void onSetTxPower(uint8_t power) {
  radio_driver.setTxPower(power);
  prefs.tx_power = power;
  prefs.tx_valid = 1;
  tether::prefsSave(prefs);
}

float onGetCurrentRssi() { return radio_driver.getCurrentRSSI(); }

void onGetStats(uint32_t* rx, uint32_t* tx, uint32_t* errors) {
  *rx = radio_driver.getPacketsRecv();
  *tx = radio_driver.getPacketsSent();
  *errors = radio_driver.getPacketsRecvErrors();
}

static void companionOnRx(int8_t snr4, int8_t rssi, const uint8_t* raw, int len);

void pollRadioRx() {
  uint8_t rx_buf[256];
  int rx_len = radio_driver.recvRaw(rx_buf, sizeof(rx_buf));
  if (rx_len > 0) {
    int8_t snr = (int8_t)(radio_driver.getLastSNR() * 4);
    int8_t rssi = (int8_t)radio_driver.getLastRSSI();
    dbg.rx_read++;
    tether::bufferRecord(modRadioChannelNow(), snr, rssi, rx_buf, (uint16_t)rx_len);
    if (modRadioChannelNow() == 1) dbg.rx_ch1++;
    modem->onPacketReceived(snr, rssi, rx_buf, rx_len, modRadioChannelNow());   // KISS port = channel heard on
    if (modRadioChannelNow() == 0) companionOnRx(snr, rssi, rx_buf, rx_len);   // main channel only, like a companion
  }
}

// Frequency scanner state (scanLoop below).
static struct {
  bool active;
  tether::ScanPlan plan;
  int link;
  uint32_t end_ms;
  uint16_t seq, idx, first;
  uint8_t n;
  int8_t buf[tether::SCAN_CHUNK];
} scan;

// Tunes for a send on a port's channel: 0 main, 1 MediaMesh (refused unless it is on and rxtx).
static bool selectPort(uint8_t port) {
  if (scan.active) return false;   // the scanner has the radio
  return modRadioPrepareTx(port);
}

bool onSetRxBoostedGain(bool enable) { return radio_driver.setRxBoostedGainMode(enable); }
bool onGetRxBoostedGain() { return radio_driver.getRxBoostedGainMode(); }

static void ok() { modem->sendHardwareFrame(0xF0, nullptr, 0); }
static void fail(uint8_t code) { modem->sendHardwareError(code); }
static void answer(uint8_t cmd, const uint8_t* data, uint16_t len) { modem->sendHardwareFrame((uint8_t)(cmd | 0x80), data, len); }

#if defined(ESP32)
// Joins the saved network when the power mode allows it; otherwise Wi-Fi is off and the network stays saved.
static void startWifi() {
  bool on = tether::wifiWanted(wifi_prefs.ssid[0] != 0, prefs.power_mode == tether::POWER_MAINS, prefs.wifi_on_battery != 0);
  wifi.begin(host_name, on ? wifi_prefs.ssid : "", on ? wifi_prefs.pass : "", prefs.power_mode == tether::POWER_BATTERY);
}
#endif

static void applyPowerMode() {
  BlePort::setTiming(tether::bleTimingFor(prefs.power_mode));
  node_prefs.powersaving_enabled = prefs.power_mode == tether::POWER_BATTERY ? 1 : 0;
#if defined(ESP32)
  setCpuFrequencyMhz(prefs.power_mode == tether::POWER_BATTERY ? 80 : 240);
  startWifi();
#endif
}

// SetNetworks / GetNetworks / GetNetworkStats speak media-mesh's own `radio2` settings text.
static void radio2Command(uint8_t cmd, const char* text) {
  char command[96], reply[160];
  snprintf(command, sizeof(command), "%s", text);
  reply[0] = 0;
  if (!mediaMeshHandleCli(cli_ctx, command, reply)) snprintf(reply, sizeof(reply), "Error: unknown");
  answer(cmd, (const uint8_t*)reply, (uint16_t)strlen(reply));
}

// ---- frequency scanner: receive only; the radio is out of service until it ends and is restored


// Links with a host actually attached: USB always reports ready, so it counts only while a host has the port open.
static bool linkAttached(int li) { return mux.isReady(li) && mux.hostPresent(li); }

// ---- companion clients (MeshMapper): MeshCore companion commands on each connection's NUS service

static tether::CompanionState comp_state;
static tether::CompanionIdentity comp_ident;   // the owner app's key and name (SetCompanionId), 2 hours, RAM only
static uint8_t comp_id[32];       // stand-in id reported when no identity is set
static char comp_name[24];
struct CompanionOutbox {
  uint8_t len[4];
  uint8_t data[4][tether::COMPANION_MAX_FRAME];
  uint8_t head, count;
};
static CompanionOutbox comp_out[TETHER_BLE_LINKS];

// Live: subscribed to NUS TX, so it gets received-packet pushes.
static bool companionLive(int i) { return ble_ports[i].companion(); }

static int companionCount() {
  int n = 0;
  for (int i = 0; i < TETHER_BLE_LINKS; i++) if (companionLive(i)) n++;
  return n;
}

// Queues one frame for slot i; a full queue drops it (receive pushes only; replies never pile up).
static void companionQueue(int i, const uint8_t* d, uint16_t len) {
  CompanionOutbox& o = comp_out[i];
  if (o.count >= 4 || len == 0 || len > tether::COMPANION_MAX_FRAME) return;
  uint8_t k = (uint8_t)((o.head + o.count) % 4);
  memcpy(o.data[k], d, len);
  o.len[k] = (uint8_t)len;
  o.count++;
}

static void companionFill(tether::CompanionInfo& info) {
  bool live = tether::companionIdLive(comp_ident, millis());
  memcpy(info.pub_key, live ? comp_ident.key : comp_id, 32);
  info.name = live && comp_ident.name[0] ? comp_ident.name : comp_name;
  info.path_hash_mode = live ? comp_ident.path_hash_mode : 0;
  info.tx_power = (int8_t)(prefs.tx_valid ? prefs.tx_power : LORA_TX_POWER);
  info.max_tx_power = (int8_t)MAX_LORA_TX_POWER;
  info.freq_khz = (uint32_t)(node_prefs.freq * 1000.0f + 0.5f);
  info.bw_hz = (uint32_t)(node_prefs.bw * 1000.0f + 0.5f);
  info.sf = node_prefs.sf;
  info.cr = node_prefs.cr;
  info.build_date = OTA_MOD_BUILD_DATE;
  info.manufacturer = board.getManufacturerName();
  info.version = TETHER_UPSTREAM_VERSION "-tether";
  info.noise_floor = (int16_t)radio_driver.getNoiseFloor();
  info.last_rssi = (int8_t)radio_driver.getLastRSSI();
  info.last_snr4 = (int8_t)(radio_driver.getLastSNR() * 4);
  info.battery_mv = board.getBattMilliVolts();
}

// Answers queued commands and sends what is waiting, one notification per frame.
static void companionLoop() {
  for (int i = 0; i < TETHER_BLE_LINKS; i++) {
    CompanionOutbox& o = comp_out[i];
    uint8_t cmd[tether::COMPANION_MAX_FRAME], reply[tether::COMPANION_MAX_FRAME];
    if (!ble_ports[i].isConnected()) { o.count = 0; while (ble_ports[i].readFrame(cmd, sizeof(cmd)) > 0) {} continue; }   // a dropped phone's commands go nowhere
    int n;
    while (o.count < 4 && (n = ble_ports[i].readFrame(cmd, sizeof(cmd))) > 0) {
      tether::CompanionInfo info;
      companionFill(info);
      companionQueue(i, reply, tether::companionHandle(cmd, (uint16_t)n, info, comp_state, millis(), reply));
    }
    while (o.count > 0) {
      int r = ble_ports[i].writeFrame(o.data[o.head], o.len[o.head]);
      if (r == 0) break;   // stack busy: next pass
      o.head = (uint8_t)((o.head + 1) % 4);
      o.count--;
    }
  }
}

// Every received packet goes to companion clients as PUSH_CODE_LOG_RX_DATA.
static void companionOnRx(int8_t snr4, int8_t rssi, const uint8_t* raw, int len) {
  if (len <= 0 || companionCount() == 0) return;
  uint8_t frame[tether::COMPANION_MAX_FRAME];
  uint16_t n = tether::companionLogRx(snr4, rssi, raw, (uint16_t)len, frame);
  if (n == 0) return;
  for (int i = 0; i < TETHER_BLE_LINKS; i++) if (companionLive(i)) companionQueue(i, frame, n);
}

static void companionBegin(const uint8_t id[6], const char* name) {
  static const char tag[] = "mobmesh-tether-id";
  SHA256 h;
  h.update(tag, sizeof(tag) - 1);
  h.update(id, 6);
  h.finalize(comp_id, 32);
  snprintf(comp_name, sizeof(comp_name), "%s", name);
}

// Companion clients count as attached links: the scanner needs the tether to itself.
static int readyLinks() {
  int n = companionCount();
  for (int li = 0; li < mux.count(); li++) if (linkAttached(li)) n++;
  return n;
}

static float scanReadNow() {
  float sum = 0;
  for (int i = 0; i < 4; i++) {
    sum += modRadioRawRssi();
    delayMicroseconds(50);
  }
  return sum / 4;
}

static float scanReadAt(uint32_t khz) {
  modRadioRawStandby();
  modRadioRawTune(khz / 1000.0f);
  modRadioRawStartReceive();
  delayMicroseconds(scan.plan.settle_us);
  return scanReadNow();
}

static void scanFlush() {
  if (!scan.n) return;
  uint8_t out[13 + tether::SCAN_CHUNK];
  uint16_t total = scan.plan.mode == tether::SCAN_ZERO_SPAN ? 0 : scan.plan.bins;
  uint16_t len = tether::scanEncodeChunk(scan.seq, scan.first, total, scan.plan.start_khz, scan.plan.step_khz, scan.buf, scan.n, out);
  modem->sendHardwareFrame(tether::HW_SUB_SCAN_DATA, out, len);
  scan.n = 0;
}

static void scanFinish(uint8_t reason) {
  if (!scan.active) return;
  scanFlush();
  coreRadioScanLeave(node_prefs.freq, node_prefs.bw, node_prefs.sf, node_prefs.cr);
  scan.active = false;
  modem->sendHardwareFrame(tether::HW_SUB_SCAN_ENDED, &reason, 1);
}

static uint8_t scanStart(int link, const uint8_t* data, uint16_t len) {
  tether::ScanRequest req;
  uint8_t err = tether::scanParse(data, len, &req);
  if (err) return err;
  uint32_t main_khz = (uint32_t)(node_prefs.freq * 1000.0f + 0.5f);
  if ((err = tether::scanPlan(req, main_khz, &scan.plan))) return err;
  if (scan.active || readyLinks() != 1 || modem->isTxBusy() || !modRadioCanRetune()) return tether::ERR_RETRY_LATER;
  coreRadioScanEnter(scan.plan.bw_khz);
  uint32_t lo, hi;
  tether::scanBandFor(main_khz, &lo, &hi);
  modRadioScanCalibrate((lo + hi) / 2000.0f);
  if (scan.plan.mode == tether::SCAN_ZERO_SPAN) scanReadAt(scan.plan.start_khz);
  scan.link = link;
  scan.end_ms = millis() + scan.plan.duration_ms;
  scan.seq = scan.idx = scan.first = 0;
  scan.n = 0;
  scan.active = true;
  return 0;
}

// Reads for about 3 ms per pass, and waits while the host link is backed up so no reading is dropped.
static void scanLoop() {
  if (!scan.active) return;
  if ((int32_t)(millis() - scan.end_ms) >= 0) { scanFinish(tether::SCAN_END_TIME); return; }
  if (readyLinks() != 1 || !linkAttached(scan.link)) { scanFinish(tether::SCAN_END_LINK); return; }
  if (modem->isHostOutputBackedUp() || mux.backedUp()) return;
  uint32_t t0 = micros();
  while ((uint32_t)(micros() - t0) < 3000) {
    if (scan.n == 0) scan.first = scan.idx;
    if (scan.plan.mode == tether::SCAN_ZERO_SPAN) {
      scan.buf[scan.n++] = tether::scanByte(scanReadNow());
      delayMicroseconds(scan.plan.settle_us);
      scan.idx++;
      if (scan.n == tether::SCAN_CHUNK) { scanFlush(); scan.seq++; return; }
    } else {
      uint32_t khz = scan.plan.start_khz + (uint32_t)scan.idx * scan.plan.step_khz;
      scan.buf[scan.n++] = tether::scanByte(scanReadAt(khz));
      scan.idx++;
      bool sweep_done = scan.idx >= scan.plan.bins;
      if (scan.n == tether::SCAN_CHUNK || sweep_done) {
        scanFlush();
        if (sweep_done) { scan.idx = 0; scan.seq++; }
        return;
      }
    }
  }
}

// Answers the MobMesh block; everything else returns false for KissModem.
static bool tetherCommand(uint8_t sub, const uint8_t* data, uint16_t len) {
  int link = host.currentLink();
  bool claimed = prefs.claimed != 0;
  if (scan.active && (sub == 0x09 || sub == 0x0A || sub == 0x1C || sub == 0x1E || sub == 0x20
                      || sub == tether::CMD_SET_NETWORKS)) { fail(tether::ERR_RETRY_LATER); return true; }
  switch (tether::commandPolicy(sub, claimed, auth.unlocked(link))) {
    case tether::POLICY_UPSTREAM: return false;
    case tether::POLICY_UNSUPPORTED: fail(tether::ERR_UNSUPPORTED); return true;
    case tether::POLICY_LOCKED: fail(tether::ERR_LOCKED); return true;
    case tether::POLICY_TETHER: break;
  }

  switch (sub) {
    case tether::CMD_GET_CHALLENGE: {
      uint8_t nonce[tether::NONCE_LEN];
      rng.random(nonce, sizeof(nonce));
      auth.setNonce(link, nonce);
      answer(sub, nonce, sizeof(nonce));
      return true;
    }
    case tether::CMD_UNLOCK: {
      if (!claimed) { ok(); return true; }   // nothing to unlock
      uint8_t err = auth.unlock(link, prefs.owner_key, data, len, millis());
      if (err) fail(err); else ok();
      return true;
    }
    case tether::CMD_SET_COMPANION_ID: {
      uint8_t e = tether::companionIdSet(data, len, millis(), comp_ident);
      if (e) { fail(e); return true; }
      ok();
      return true;
    }
    case tether::CMD_USB_CLAIM: {
      uint8_t e = tether::usbClaimSet(data, len, link == LINK_USB, usb_claimed);
      if (e) { fail(e); return true; }
      ok();
      return true;
    }
    case tether::CMD_GET_COMPANION_ID: {
      uint8_t out[4 + 32 + 1 + 32];
      answer(sub, out, tether::companionIdGet(comp_ident, millis(), out));
      return true;
    }
    case tether::CMD_SET_OWNER: {
      if (!tether::setOwnerAllowed(claimed, auth.unlocked(link), link == LINK_USB)) { fail(tether::ERR_LOCKED); return true; }
      if (len == 0) {
        prefs.claimed = 0;
        memset(prefs.owner_key, 0, sizeof(prefs.owner_key));
      } else if (len == tether::OWNER_KEY_LEN) {
        prefs.claimed = 1;
        memcpy(prefs.owner_key, data, tether::OWNER_KEY_LEN);
      } else {
        fail(tether::ERR_INVALID_LENGTH);
        return true;
      }
      auth.resetAll();   // every link proves the new key again
      memset(&comp_ident, 0, sizeof(comp_ident));   // a new owner does not inherit the old owner's companion identity
      if (!tether::prefsSave(prefs)) { fail(tether::ERR_INVALID_PARAM); return true; }
      ok();
      return true;
    }
    case tether::CMD_SET_POWER_MODE: {
      // [mode] or [mode, flags]; flags bit 0 = Wi-Fi on battery.
      if (len < 1 || len > 2) { fail(tether::ERR_INVALID_LENGTH); return true; }
      if (data[0] > tether::POWER_MAINS || (len == 2 && data[1] > 1)) { fail(tether::ERR_INVALID_PARAM); return true; }
      prefs.power_mode = data[0];
      if (len == 2) prefs.wifi_on_battery = data[1];
      tether::prefsSave(prefs);
      applyPowerMode();
      ok();
      return true;
    }
    case tether::CMD_GET_POWER_MODE: {
      uint8_t pm[2] = { prefs.power_mode, prefs.wifi_on_battery };
      answer(sub, pm, 2);
      return true;
    }
    case tether::CMD_GET_TETHER_INFO: {
      uint8_t buf[12];
      buf[0] = tether::TETHER_PROTOCOL_VERSION;
      memcpy(buf + 1, device_id, 6);
      buf[7] = prefs.power_mode;
      buf[8] = prefs.claimed;
      buf[9] = auth.unlocked(link) ? 1 : 0;
      buf[10] = (uint8_t)link;   // 0 USB, 1-3 BLE, 4-5 TCP
      buf[11] = 0;               // bit per connected link
      for (int li = 0; li < mux.count() && li < 8; li++) if (mux.isReady(li)) buf[11] |= (uint8_t)(1 << li);
      answer(sub, buf, sizeof(buf));
      return true;
    }
    case tether::CMD_START_SCAN: {
      uint8_t err = scanStart(link, data, len);
      if (err) { fail(err); return true; }
      uint8_t a[6];
      uint16_t dur = (uint16_t)(scan.plan.duration_ms / 1000);
      memcpy(a, &scan.plan.bins, 2);
      memcpy(a + 2, &scan.plan.step_khz, 2);
      memcpy(a + 4, &dur, 2);
      answer(sub, a, sizeof(a));
      return true;
    }
    case tether::CMD_STOP_SCAN: {
      ok();
      scanFinish(tether::SCAN_END_STOPPED);
      return true;
    }
    case tether::CMD_FACTORY_RESET: {
      if (!tether::factoryResetAllowed(link == LINK_USB)) { fail(tether::ERR_USB_ONLY); return true; }
      if (!tether::prefsFactoryReset()) { fail(tether::ERR_INVALID_PARAM); return true; }
      ok();
      host.flushPending();
      mux.flush(millis());
      delay(200);   // let the OK reach the host before the reboot
#if defined(ESP32)
      ESP.restart();
#else
      NVIC_SystemReset();
#endif
      return true;
    }
    case tether::CMD_SET_NETWORKS: {
      if (len == 0 || len > 60) { fail(tether::ERR_INVALID_LENGTH); return true; }
      if (!modRadioChannelsAvailable()) { fail(tether::ERR_UNSUPPORTED); return true; }
      char text[80];
      memcpy(text, "set radio2 ", 11);
      memcpy(text + 11, data, len);
      text[11 + len] = 0;
      radio2Command(sub, text);
      return true;
    }
    case tether::CMD_GET_BUFFER_INFO: {
      tether::BufferInfo in = tether::buffer().info();
      uint32_t v[6] = { in.oldest_seq, in.next_seq, in.count, in.bytes_used, in.capacity, in.dropped };
      answer(sub, (const uint8_t*)v, sizeof(v));
      return true;
    }
    case tether::CMD_READ_BUFFER: {
      // since u32, optional max bytes u16; answer: count u8, next u32, then whole records.
      if (len < 4) { fail(tether::ERR_INVALID_LENGTH); return true; }
      uint32_t since;
      memcpy(&since, data, 4);
      uint16_t max = 400;
      if (len >= 6) { memcpy(&max, data + 4, 2); if (max > 400) max = 400; }
      static uint8_t out[5 + 400];
      uint16_t used = 0;
      uint32_t next = since;
      uint16_t n = tether::buffer().read(since, out + 5, max, &used, &next, millis(), tether::bufferEpoch());
      out[0] = (uint8_t)n;
      memcpy(out + 1, &next, 4);
      answer(sub, out, (uint16_t)(5 + used));
      return true;
    }
    case tether::CMD_SET_TIME: {
      if (len != 4) { fail(tether::ERR_INVALID_LENGTH); return true; }
      uint32_t epoch;
      memcpy(&epoch, data, 4);
      tether::bufferSetEpoch(epoch);
      ok();
      return true;
    }
    case 0x6E: {   // GetDebug: loop health since the last read, as text
      char text[320];
      const rbm::LinkStats& us = mux.stats(LINK_USB);
      snprintf(text, sizeof(text), "passes=%lu max_pass_us=%lu dio_high=%lu dio_high_max_us=%lu rx=%lu rx_ch1=%lu ch=%u "
               "usb_out=%lu usb_skip=%lu usb_stalls=%lu usb_blips=%lu",
               (unsigned long)dbg.passes, (unsigned long)dbg.max_pass_us, (unsigned long)dbg.dio_high_passes,
               (unsigned long)dbg.dio_high_max_us, (unsigned long)dbg.rx_read, (unsigned long)dbg.rx_ch1, modRadioChannelNow(),
               (unsigned long)us.frames_out, (unsigned long)us.rx_skipped, (unsigned long)us.stalls, (unsigned long)usb_unplug_blips);
      size_t used;
#if defined(ESP32)
      used = strlen(text);
      snprintf(text + used, sizeof(text) - used, " ble_cycles=%lu heap=%lu", (unsigned long)BlePort::powerCycles(), (unsigned long)ESP.getFreeHeap());
#endif
      used = strlen(text);
      snprintf(text + used, sizeof(text) - used, " ble_slots=%d ble_conns=%d", BlePort::slots(), BlePort::connectedCount());
      memset(&dbg, 0, sizeof(dbg));
      answer(sub, (const uint8_t*)text, (uint16_t)strlen(text));
      return true;
    }
#if defined(ESP32)
    case tether::CMD_SET_WIFI: {
      // ssid, then a 0 byte, then the password; empty turns Wi-Fi off.
      tether::WifiPrefs w;
      memset(&w, 0, sizeof(w));
      if (len > 0) {
        const uint8_t* sep = (const uint8_t*)memchr(data, 0, len);
        size_t ssid_len = sep ? (size_t)(sep - data) : len;
        size_t pass_len = sep ? len - ssid_len - 1 : 0;
        if (ssid_len == 0 || ssid_len > 32 || pass_len > 64) { fail(tether::ERR_INVALID_PARAM); return true; }
        memcpy(w.ssid, data, ssid_len);
        if (pass_len) memcpy(w.pass, sep + 1, pass_len);
      }
      wifi_prefs = w;
      if (!tether::wifiSave(wifi_prefs)) { fail(tether::ERR_INVALID_PARAM); return true; }
      ok();
      startWifi();
      return true;
    }
    case tether::CMD_GET_WIFI: {
      // state (0 off, 1 joining, 2 joined), IPv4 (4 bytes), RSSI i8, then the SSID; never the password.
      uint8_t buf[7 + 32];
      // 3 = network saved but off in battery mode.
      bool wanted = tether::wifiWanted(wifi_prefs.ssid[0] != 0, prefs.power_mode == tether::POWER_MAINS, prefs.wifi_on_battery != 0);
      buf[0] = wifi_prefs.ssid[0] == 0 ? 0 : !wanted ? 3 : wifi.joined() ? 2 : 1;
      uint32_t ip = wifi.ip();
      memcpy(buf + 1, &ip, 4);
      buf[5] = (uint8_t)wifi.rssi();
      size_t n = strlen(wifi_prefs.ssid);
      buf[6] = (uint8_t)n;
      memcpy(buf + 7, wifi_prefs.ssid, n);
      answer(sub, buf, (uint16_t)(7 + n));
      return true;
    }
#endif
    case tether::CMD_GET_NETWORKS:
      radio2Command(sub, "get radio2");
      return true;
    case tether::CMD_GET_NETWORK_STATS:
      radio2Command(sub, "get radio2.status");
      return true;
    default:
      // Wi-Fi (phase 3) and the rolling buffer are not in this build yet.
      fail(tether::ERR_UNSUPPORTED);
      return true;
  }
}

static bool anyHost() {
  for (int li = 0; li < mux.count(); li++) if (mux.isReady(li)) return true;
  return companionCount() > 0;
}

// Battery mode: a phone app that claimed USB (UsbClaim) drops BLE phones until it leaves; other USB hosts leave BLE on. Mains mode keeps BLE on.
#define USB_IN_USE_MS 15000UL
static void bleQuietLoop() {
  static uint32_t last_frames = 0, last_seen_ms = 0;
  static bool seen = false, session = false;
  uint32_t frames = mux.stats(LINK_USB).frames_in;
  bool present = mux.hostPresent(LINK_USB);
  if (frames != last_frames) { last_frames = frames; last_seen_ms = millis(); seen = true; if (present) session = true; }
  if (!present) session = false;
  bool usb_in_use = session || (seen && (uint32_t)(millis() - last_seen_ms) < USB_IN_USE_MS);
  if (!usb_in_use) usb_claimed = false;   // the claim ends with the USB session
  BlePort::setQuiet(tether::bleQuiet(usb_claimed, usb_in_use, prefs.power_mode == tether::POWER_MAINS));
}

// A link that connects or drops starts locked; a dropped link's transmits are discarded.
static void trackLinks() {
  for (int li = 0; li < mux.count() && li < tether::OwnerAuth::MAX_LINKS; li++) {
    bool ready = mux.isReady(li);
    if (ready != link_ready[li]) {
      auth.reset(li);
      if (!ready) host.linkGone(li);   // its queued transmits and pending replies go nowhere
      link_ready[li] = ready;
    }
  }
}

static void battLoop() {
  if ((int32_t)(millis() - next_batt_ms) < 0) return;
  next_batt_ms = millis() + BATT_INTERVAL_MS;
  uint16_t mv = board.getBattMilliVolts();
  if (mv == 0) return;
  int pct = ((int)mv - 3000) / 12;   // 3.0 V = 0 %, 4.2 V = 100 %
  BlePort::setBattery((uint8_t)(pct < 0 ? 0 : pct > 100 ? 100 : pct));
}

// Battery mode on nRF52: WFE sleep between passes, which the SoftDevice keeps BLE alive through. ESP32 does not rest.
static void idle() {
#if defined(NRF52_PLATFORM)
  if (prefs.power_mode != tether::POWER_BATTERY) return;
  if (modem->isTxBusy() || modem->isHostOutputBackedUp() || mux.anyOutputPending()) return;
  if (modSleepBusy() || modRxMode(MOD_RX_BUSY, nullptr)) return;
  modRxMode(MOD_RX_SLEEP, nullptr);
  board.sleep(0);
  modRxMode(MOD_RX_WAKE, nullptr);
#endif
}

void setup() {
  board.begin();
  if (!modRadioInit("tether-" TETHER_VERSION "-" OTA_MOD_SHORT_SHA)) halt();
  radio_driver.begin();
  rng.begin(radio_driver.getRngSeed());
  sensors.begin();

  tether::prefsLoad(prefs);
  // Radio and TX power each come from the host's saved value, else the board default (a zero-filled field is never used).
  RadioConfig rc = { (uint32_t)(TETHER_DEFAULT_FREQ * 1000000.0f + 0.5f), (uint32_t)(LORA_BW * 1000.0f + 0.5f),
                     (uint8_t)LORA_SF, (uint8_t)LORA_CR, (uint8_t)LORA_TX_POWER };
  if (prefs.radio_valid && prefs.freq_hz != 0 && prefs.bw_hz != 0) {
    rc.freq_hz = prefs.freq_hz; rc.bw_hz = prefs.bw_hz; rc.sf = prefs.sf; rc.cr = prefs.cr;
  }
  if (prefs.tx_valid) rc.tx_power = prefs.tx_power;
  noteMainRadio(rc.freq_hz / 1000000.0f, rc.bw_hz / 1000.0f, rc.sf, rc.cr);
  radio_driver.setParams(rc.freq_hz / 1000000.0f, rc.bw_hz / 1000.0f, rc.sf, rc.cr);
  radio_driver.setTxPower(rc.tx_power);
  ModBindings bindings = {};
  bindings.prefs = &node_prefs;
  bindings.radio = &radio_driver;
  modBind(&bindings);

#if defined(ESP32) && defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
  Serial.setRxBufferSize(USB_RX_BUFFER_SIZE);   // default 256 B: a burst of host frames overflows during a long loop pass
#endif
  Serial.begin(115200);
  uint32_t start = millis();
  while (!Serial && millis() - start < 3000) delay(10);
  delay(100);
#if defined(ESP32) && defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(USB_TX_TIMEOUT_MS);
#if defined(ARDUINO_USB_MODE) && ARDUINO_USB_MODE
  Serial.setTxBufferSize(USB_TX_BUFFER_SIZE);   // HWCDC only; TinyUSB CDC has no such call
#endif
#endif

  mux.addLink(&usb_port);   // LINK_USB
  for (int i = 0; i < TETHER_BLE_LINKS; i++) mux.addLink(&ble_ports[i]);   // LINK_BLE + slot
#if defined(ESP32)
  for (int i = 0; i < WifiLink::CLIENTS; i++) mux.addLink(&wifi.ports[i]);   // LINK_TCP, LINK_TCP + 1
#endif

  readChipId(device_id);
  char ble_name[24];
  int name_len = rbm::bleName(device_id, sizeof(device_id), ble_name, sizeof(ble_name));
  snprintf(host_name, sizeof(host_name), "tether-%.4s", name_len >= 12 ? ble_name + 8 : "0000");   // "tether-ad1d" for mDNS
  for (char* c = host_name; *c; c++) *c = (char)tolower(*c);
  uint8_t mark[5];
  int mark_len = rbm::classMark(TETHER_BOARD_KIND, (int8_t)MAX_LORA_TX_POWER, mark, sizeof(mark));
  BlePort::beginAll(ble_ports, TETHER_BLE_LINKS, ble_name, mark, (uint8_t)mark_len, tether::bleTimingFor(prefs.power_mode));
  companionBegin(device_id, ble_name);

  modem = new KissModem(host, no_identity, rng, radio_driver, board, sensors);
  modem->setRadioConfig(rc);
  modem->setRadioCallback(onSetRadio);
  modem->setTxPowerCallback(onSetTxPower);
  modem->setGetCurrentRssiCallback(onGetCurrentRssi);
  modem->setGetStatsCallback(onGetStats);
  modem->setPollRxCallback(pollRadioRx);
  if (radio_driver.supportsRxBoostedGain()) {
    modem->setRxBoostedGainCallbacks(onSetRxBoostedGain, onGetRxBoostedGain);
  }
  modem->setHardwareHook(tetherCommand);
  modem->setSelectPortCallback(selectPort);
  modem->setDataPorts(0x3);
  host.router().setDataPorts(0x3);
  uint32_t caps = tether::CAP_TETHER | tether::CAP_BLE;
#if defined(ESP32)
  caps |= tether::CAP_WIFI;
  tether::wifiLoad(wifi_prefs);
  startWifi();
#endif
  if (modRadioChannelsAvailable()) caps |= tether::CAP_MEDIAMESH;
  if (coreUlpAvailable()) caps |= tether::CAP_ULP;
  if (modRadioScanAvailable()) caps |= tether::CAP_SCANNER;
  modem->addCapabilities(caps);
  modem->begin();
  applyPowerMode();

  tether::bufferBegin();
  tether_status::begin();
  board.onBootComplete();
}

void loop() {
  static uint32_t pass_start = micros();
  uint32_t now_us = micros(), pass = now_us - pass_start;
  pass_start = now_us;
  dbg.passes++;
  if (pass > dbg.max_pass_us) dbg.max_pass_us = pass;
  if (modRadioRawPacketWaiting()) {
    dbg.dio_high_passes++;
    if (!dbg.dio_since) dbg.dio_since = now_us | 1;
    else if (now_us - dbg.dio_since > dbg.dio_high_max_us) dbg.dio_high_max_us = now_us - dbg.dio_since;
  } else {
    dbg.dio_since = 0;
  }
  modLoop();   // core and media-mesh: channel switching, timers
  BlePort::loopAll();
  bleQuietLoop();
  companionLoop();
#if defined(ESP32)
  wifi.loop();
#endif
  trackLinks();
  bool connected = anyHost();
  if (tether_status::loop(connected, prefs.power_mode == tether::POWER_MAINS)) {
    prefs.claimed = 0;   // 10 s button hold: owner key cleared
    memset(&comp_ident, 0, sizeof(comp_ident));
    memset(prefs.owner_key, 0, sizeof(prefs.owner_key));
    tether::prefsSave(prefs);
    auth.resetAll();
  }

  modem->loop();
  host.flushPending();
  mux.flush(millis());
  usbTxKick();

  scanLoop();
  if (!scan.active && !modem->isActuallyTransmitting() && !modem->isHostOutputBackedUp() && !mux.backedUp()) {
    pollRadioRx();
  }

  board.loop();
  battLoop();
  if (!modem->isTxBusy()) tether::bufferLoop(prefs.power_mode == tether::POWER_BATTERY);

  if (!scan.active) {
    if ((uint32_t)(millis() - next_noise_floor_calib_ms) >= NOISE_FLOOR_CALIB_INTERVAL_MS) {
      radio_driver.triggerNoiseFloorCalibrate(0);
      next_noise_floor_calib_ms = millis();
    }
    radio_driver.loop();
  }
  idle();
}
