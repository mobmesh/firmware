/*
 * MobMesh portal: a LoRa radio for the MobMesh One app, over USB and BLE at once.
 *
 * Upstream's KissModem (examples/kiss_modem) speaks the protocol; this file gives it
 * every host link through MuxStream, answers the MobMesh commands (0x60-0x6F) and
 * refuses identity and crypto: the user's identity and keys live only in the app.
 * Configuration is guarded by the owner key once the portal is claimed.
 *
 * The second network (MediaMesh, KISS port 1) is the repeater's own media-mesh and core
 * channel switching, read unchanged from mods/ at build time (see portal/README.md).
 */
#include <Arduino.h>
#include <target.h>
#include <helpers/ArduinoHelpers.h>
#include <SHA256.h>
#include <Utils.h>
#include <helpers/CommonCLI.h>
#include <helpers/CoreIntegration.h>
#include <helpers/ModHooks.h>
#include <helpers/media_mesh/MediaMeshIntegration.h>
#include <helpers/media_mesh/MediaMeshProfile.h>
#include "../kiss_modem/KissModem.h"
#include "HostPorts.h"
#include "MuxStream.h"
#include "Status.h"
#include "Buzzer.h"
#include "PortalPower.h"
#include "PortalBuffer.h"
#include "PortalPrefs.h"
#include "core/PortalScan.h"
#include "core/PortalCompanion.h"
#include "WifiPort.h"
#include "core/PortalProtocol.h"
#include "core/PortalLinks.h"
#include "core/LoopWait.h"
#include "PortalRxdc.h"
#include "PortalAgc.h"
#include "PortalGps.h"
#if defined(ESP32)
#include <esp_pm.h>
#include <esp_log.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include <hal/gpio_ll.h>
#endif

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
#ifndef PORTAL_DEFAULT_FREQ
  #define PORTAL_DEFAULT_FREQ LORA_FREQ
#endif
#ifndef PORTAL_BOARD_KIND
  #define PORTAL_BOARD_KIND 0
#endif
#ifndef MAX_LORA_TX_POWER
  #define MAX_LORA_TX_POWER LORA_TX_POWER
#endif

#define NOISE_FLOOR_CALIB_INTERVAL_MS 2000
#define USB_TX_TIMEOUT_MS 50
#define USB_TX_BUFFER_SIZE 1024
#define USB_RX_BUFFER_SIZE 2048
#define BATT_INTERVAL_MS 60000UL

enum : int { LINK_USB = 0, LINK_BLE = 1, LINK_TCP = 1 + PORTAL_BLE_LINKS };   // BLE slots 1-3, TCP clients 4 and 5

StdRNG rng;
static mesh::LocalIdentity no_identity;   // never created or stored; identity commands are refused
static rbm::HostMux mux;
static bool usbHostPresent() { return (bool)Serial; }
static bool usbLinkReady();
static StreamPort usb_port(Serial, usbHostPresent, usbLinkReady);

#if defined(ESP32) && ARDUINO_USB_MODE == 1 && ARDUINO_USB_CDC_ON_BOOT
#include "hal/usb_serial_jtag_ll.h"
// HWCDC stops arming its TX interrupt when its connected flag drops, so a lone frame waits in its
// ring for the next write. Re-arm it while output is queued.
static uint32_t usb_unplug_blips = 0;
// Output to USB only while a host enumerates the port (start-of-frame packets); with no host, frames would only fill HWCDC's ring.
static bool usbLinkReady() { return HWCDC::isPlugged(); }
static void usbTxKick() {
  static int most_free = 0;
  static bool was_plugged = true;
  bool plugged = HWCDC::isPlugged();
  if (was_plugged && !plugged) usb_unplug_blips++;
  was_plugged = plugged;
  int free_now = Serial.availableForWrite();
  if (free_now > most_free) most_free = free_now;
  static int last_free = -1;
  if (free_now < most_free && plugged) {
    usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
    // A plug blip inside the ISR clears IN_EMPTY with nothing left to raise it; flushing the empty FIFO raises it again.
    if (free_now == last_free && usb_serial_jtag_ll_txfifo_writable()) usb_serial_jtag_ll_txfifo_flush();
  }
  last_free = free_now;
  // HWCDC sends no zero-length packet, so output ending on a full 64-byte packet waits in the host for more: one spare FEND (an empty KISS frame) follows each burst.
  static uint32_t seen = 0;
  static bool tail_due = false;
  if (usb_port.written() != seen) { seen = usb_port.written(); tail_due = true; }
  else if (tail_due && free_now == most_free && plugged) { static const uint8_t fend = 0xC0; Serial.write(&fend, 1); tail_due = false; }
}
#else
static uint32_t usb_unplug_blips = 0;
static bool usbLinkReady() { return (bool)Serial; }   // nRF52 TinyUSB: the port open (DTR), the same signal the USB-host hold reads
static void usbTxKick() {}
#endif
static BlePort ble_ports[PORTAL_BLE_LINKS];   // one per phone connected at once
static MuxStream host(mux);
static KissModem* modem;
static portal::Prefs prefs;
static portal::WifiPrefs wifi_prefs;
static char host_name[16];
static bool usb_claimed = false;   // a phone app on USB asked for Bluetooth off (UsbClaim)
#if defined(ESP32)
static WifiLink wifi;
#endif
static uint8_t device_id[6];
static bool link_ready[portal::OwnerAuth::MAX_LINKS];
static uint32_t next_noise_floor_calib_ms = 0;
static uint32_t next_batt_ms = 0;
// Loop health for GetDebug (0x6E), reset on each read: pass rate, longest pass, longest awake part of a pass, DIO1 seen high with nothing read.
static struct { uint32_t passes, max_pass_us, max_awake_us, max_awake_at, max_radio_us, max_gate_us, dio_high_passes, dio_high_max_us, rx_read, rx_ch1; uint32_t dio_since, blocks, woken; } dbg;
// Awake time per loop section in the current pass; GetDebug names the longest section of the longest awake pass.
enum { SEC_MOD, SEC_LINKS, SEC_MODEM, SEC_HOSTS, SEC_RX, SEC_BOARD, SEC_BUFFER, SEC_RADIO, SEC_IDLE, SEC_N };
static const char* const sec_names[SEC_N] = { "mod", "links", "modem", "hosts", "rx", "board", "buffer", "radio", "idle" };
static uint32_t sec_us[SEC_N];
#define SECTION(i, ...) do { uint32_t t_ = micros(); __VA_ARGS__; sec_us[i] += micros() - t_; } while (0)
static uint32_t pass_wait_us;   // time the last pass spent blocked or asleep in idle(), left out of max_awake_us
static NodePrefs node_prefs;   // what media-mesh and core read as "the node's radio" (modRadioPrefsGet)
static const ModCliContext cli_ctx = { 0, "portal-" PORTAL_VERSION, OTA_MOD_BUILD_DATE };

static void hmacSha256(const uint8_t* key, size_t key_len, const uint8_t* msg, size_t msg_len, uint8_t out[32]) {
  SHA256 h;
  h.resetHMAC(key, key_len);
  h.update(msg, msg_len);
  h.finalizeHMAC(key, key_len, out, 32);
}
static portal::OwnerAuth auth(hmacSha256);

void halt() {
  while (1) ;
}

// The 6-byte BLE MAC in display order: the portal's stable id for the app.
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
  portalAgcGuardApply();   // the retune left the radio in standby
  prefs.freq_hz = (uint32_t)(freq * 1000.0f + 0.5f) * 1000;   // float MHz: round to the nearest kHz
  prefs.bw_hz = (uint32_t)(bw * 1000.0f + 0.5f);
  prefs.sf = sf;
  prefs.cr = cr;
  prefs.radio_valid = 1;
  portal::prefsSave(prefs);
}

void onSetTxPower(uint8_t power) {
  radio_driver.setTxPower(power);
  prefs.tx_power = power;
  prefs.tx_valid = 1;
  portal::prefsSave(prefs);
}

// A duty-cycled radio answers from a settled continuous window; SPI while it sleeps would stall on BUSY.
float onGetCurrentRssi() {
  if (!portalRxdcArmed()) return radio_driver.getCurrentRSSI();
  float rssi;
  return coreRadioRssiNow(&rssi) ? rssi : radio_driver.getNoiseFloor();
}

// Opens a continuous window on a duty-cycled radio for a register access; true once it is open.
static bool rxdcWindowOpen() {
  uint32_t asked = millis();
  while (modRxMode(MOD_RX_PAUSE, nullptr) == 1) {
    if (millis() - asked > 250) { modRxMode(MOD_RX_RESUME, nullptr); return false; }
    delay(2);
  }
  return true;
}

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
    uint32_t seq = portal::bufferRecord(modRadioChannelNow(), snr, rssi, rx_buf, (uint16_t)rx_len);
    host.noteBuffered(modRadioChannelNow(), rx_buf, (uint16_t)rx_len, seq);
    if (modRadioChannelNow() == 1) dbg.rx_ch1++;
    modem->onPacketReceived(snr, rssi, rx_buf, rx_len, modRadioChannelNow());   // KISS port = channel heard on
    if (modRadioChannelNow() == 0) companionOnRx(snr, rssi, rx_buf, rx_len);   // main channel only, like a companion
  }
}

// Frequency scanner state (scanLoop below).
static struct {
  bool active;
  portal::ScanPlan plan;
  int link;
  uint32_t end_ms;
  uint16_t seq, idx, first;
  uint8_t n;
  int8_t buf[portal::SCAN_CHUNK];
} scan;

// Tunes for a send on a port's channel: 0 main, 1 MediaMesh (refused unless it is on and rxtx).
static bool selectPort(uint8_t port) {
  if (scan.active) return false;   // the scanner has the radio
  return modRadioPrepareTx(port);
}

bool onSetRxBoostedGain(bool enable) {
  if (!rxdcWindowOpen()) return false;
  bool ok = radio_driver.setRxBoostedGainMode(enable);
  modRxMode(MOD_RX_RESUME, nullptr);
  return ok;
}
bool onGetRxBoostedGain() {
  bool open = rxdcWindowOpen();
  bool on = radio_driver.getRxBoostedGainMode();
  if (open) modRxMode(MOD_RX_RESUME, nullptr);
  return on;
}

static void ok() { modem->sendHardwareFrame(0xF0, nullptr, 0); }
static void fail(uint8_t code) { modem->sendHardwareError(code); }
static void answer(uint8_t cmd, const uint8_t* data, uint16_t len) { modem->sendHardwareFrame((uint8_t)(cmd | 0x80), data, len); }

#if defined(ESP32)
// Joins the saved network when the power mode allows it; otherwise Wi-Fi is off and the network stays saved.
static void startWifi() {
  bool on = portal::wifiWanted(wifi_prefs.ssid[0] != 0 && !wifi_prefs.off, prefs.power_mode == portal::POWER_MAINS, prefs.wifi_on_battery != 0);
  wifi.begin(host_name, on ? wifi_prefs.ssid : "", on ? wifi_prefs.pass : "", prefs.power_mode == portal::POWER_BATTERY);
}
#endif

// The portal class mark with this power mode, for the advertisement.
static int powerMark(uint8_t* mark) {
  return rbm::classMark(PORTAL_BOARD_KIND, (int8_t)MAX_LORA_TX_POWER, mark, 5, prefs.power_mode == portal::POWER_MAINS ? 1 : 0);
}

static void applyPowerMode() {
  BlePort::setTiming(portal::bleTimingFor(prefs.power_mode));
  // Phones see the mode in the advertisement before they connect.
  uint8_t mark[5];
  BlePort::setMark(mark, (uint8_t)powerMark(mark));
  node_prefs.powersaving_enabled = prefs.power_mode == portal::POWER_BATTERY ? 1 : 0;
#if defined(ESP32)
  // Battery: automatic light sleep between loop passes (the BLE controller keeps the link); mains: full speed, no sleep.
  esp_pm_config_esp32s3_t pm = {};
  pm.max_freq_mhz = prefs.power_mode == portal::POWER_BATTERY ? 80 : 240;
  pm.min_freq_mhz = prefs.power_mode == portal::POWER_BATTERY ? 40 : 240;
  pm.light_sleep_enable = prefs.power_mode == portal::POWER_BATTERY;
  if (esp_pm_configure(&pm) != ESP_OK) setCpuFrequencyMhz(pm.max_freq_mhz);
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
static uint8_t hostCount();

// ---- link list (GetLinks, Hello, DropLink): what is on each mux slot, since when, last heard, and the app's name
static portal::LinkTable links;

// ---- heap: free now and the lowest seen since boot, sampled once a second and on every GetDebug
#if defined(NRF52_PLATFORM)
#include <malloc.h>
extern "C" char __HeapLimit[];
extern "C" void* _sbrk(ptrdiff_t);
#endif
#if defined(NRF52_PLATFORM) && defined(PORTAL_DCDC)
#include <nrf_soc.h>
// Upstream's T096 and T1 boards are DC-DC boards whose begin() skips the DC-DC step; switch REG1 to DC-DC here.
static void portalDcdcOn() {
  uint8_t sd_on = 0;
  sd_softdevice_is_enabled(&sd_on);
  if (sd_on) sd_power_dcdc_mode_set(NRF_POWER_DCDC_ENABLE);
  else NRF_POWER->DCDCEN = 1;
}
#endif
static uint32_t heap_min = UINT32_MAX;
static uint32_t heap_boot = 0;   // free heap at the end of setup()
static uint32_t heapFree() {
#if defined(ESP32)
  uint32_t f = ESP.getFreeHeap();
#elif defined(NRF52_PLATFORM)
  // newlib heap: never-claimed room up to the stack, plus freed blocks inside it.
  uint32_t f = (uint32_t)(__HeapLimit - (char*)_sbrk(0)) + (uint32_t)mallinfo().fordblks;
#else
  uint32_t f = 0;
#endif
  if (f < heap_min) heap_min = f;
  return f;
}
static uint32_t heapMin() {
#if defined(ESP32)
  uint32_t m = ESP.getMinFreeHeap();
  return m < heap_min ? m : heap_min;
#else
  return heap_min;
#endif
}

// ---- companion clients (MeshMapper): MeshCore companion commands on each connection's NUS service

// One companion session per Bluetooth slot, and the identity each link's MobMesh app asked for (SetCompanionId); RAM only.
static portal::CompanionSession comp_sessions[PORTAL_BLE_LINKS];
static portal::CompanionIdentity link_ident[portal::LinkTable::MAX];
struct CompanionOutbox {
  uint8_t len[4];
  uint8_t data[4][portal::COMPANION_MAX_FRAME];
  uint8_t head, count;
};
static CompanionOutbox comp_out[PORTAL_BLE_LINKS];

// Live: a running session subscribed to NUS TX, so it gets received-packet pushes.
static bool companionLive(int i) { return ble_ports[i].companion() && comp_sessions[i].active; }

static int companionCount() {
  int n = 0;
  for (int i = 0; i < PORTAL_BLE_LINKS; i++) if (companionLive(i)) n++;
  return n;
}

// Queues one frame for slot i; a full queue drops it (receive pushes only; replies never pile up).
static void companionQueue(int i, const uint8_t* d, uint16_t len) {
  CompanionOutbox& o = comp_out[i];
  if (o.count >= 4 || len == 0 || len > portal::COMPANION_MAX_FRAME) return;
  uint8_t k = (uint8_t)((o.head + o.count) % 4);
  memcpy(o.data[k], d, len);
  o.len[k] = (uint8_t)len;
  o.count++;
}

// The radio and board fields; the key, name and hop width come from the slot's session.
static void companionFill(portal::CompanionInfo& info) {
  memset(info.pub_key, 0, sizeof(info.pub_key));
  info.name = "";
  info.path_hash_mode = 0;
  info.tx_power = (int8_t)(prefs.tx_valid ? prefs.tx_power : LORA_TX_POWER);
  info.max_tx_power = (int8_t)MAX_LORA_TX_POWER;
  info.freq_khz = (uint32_t)(node_prefs.freq * 1000.0f + 0.5f);
  info.bw_hz = (uint32_t)(node_prefs.bw * 1000.0f + 0.5f);
  info.sf = node_prefs.sf;
  info.cr = node_prefs.cr;
  info.build_date = OTA_MOD_BUILD_DATE;
  info.manufacturer = board.getManufacturerName();
  info.version = PORTAL_UPSTREAM_VERSION "-portal";
  info.noise_floor = (int16_t)radio_driver.getNoiseFloor();
  info.last_rssi = (int8_t)radio_driver.getLastRSSI();
  info.last_snr4 = (int8_t)(radio_driver.getLastSNR() * 4);
  info.battery_mv = board.getBattMilliVolts();
}

static void compSha256(uint8_t out[32], const uint8_t* data, size_t len) { mesh::Utils::sha256(out, 32, data, (int)len); }
static int compEncrypt(const uint8_t key[16], uint8_t* dest, const uint8_t* src, int len) {
  uint8_t secret[32] = {0};   // channel secrets are 128-bit, zero-padded like upstream GroupChannel
  memcpy(secret, key, 16);
  return mesh::Utils::encryptThenMAC(secret, dest, src, len);
}
static const portal::CompanionCrypto comp_crypto = { compSha256, compEncrypt };
static portal::CompanionTx comp_tx;          // a companion client's channel send waiting for the radio
static uint32_t comp_tx_ms;
static const uint32_t COMP_TX_WAIT_MS = 10000;   // dropped if the radio stays busy this long

// Hands a waiting companion channel send to the radio on the main channel.
static void companionTxLoop() {
  if (comp_tx.len == 0) return;
  if (modem->queueLocalTx(comp_tx.pkt, comp_tx.len, 0)) comp_tx.len = 0;
  else if (millis() - comp_tx_ms > COMP_TX_WAIT_MS) comp_tx.len = 0;
}

// Answers queued commands and sends what is waiting, one notification per frame.
static void companionLoop() {
  companionTxLoop();
  for (int i = 0; i < PORTAL_BLE_LINKS; i++) {
    CompanionOutbox& o = comp_out[i];
    uint8_t cmd[portal::COMPANION_MAX_FRAME], reply[portal::COMPANION_MAX_FRAME];
    // A dropped phone's commands go nowhere and its session ends with the connection.
    if (!ble_ports[i].isConnected()) { o.count = 0; memset(&comp_sessions[i], 0, sizeof(comp_sessions[i])); while (ble_ports[i].readFrame(cmd, sizeof(cmd)) > 0) {} continue; }
    int n;
    while (o.count < 4 && (n = ble_ports[i].readFrame(cmd, sizeof(cmd))) > 0) {
      links.heard(LINK_BLE + i, millis());
      portal::CompanionInfo info;
      companionFill(info);
      portal::CompanionTx tx;
      tx.len = 0;
      char hello[portal::LINK_NAME_MAX + 1];
      links.name(LINK_BLE + i, hello);
      uint16_t r = portal::companionSessionHandle(cmd, (uint16_t)n, info, comp_sessions[i], link_ident[LINK_BLE + i], hello, millis(), reply, &comp_crypto, &tx);
      if (tx.len && comp_tx.len) { reply[0] = portal::CR_ERR; reply[1] = portal::CE_TABLE_FULL; r = 2; }   // one send at a time
      else if (tx.len) { comp_tx = tx; comp_tx_ms = millis(); }
      companionQueue(i, reply, r);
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
  uint8_t frame[portal::COMPANION_MAX_FRAME];
  uint16_t n = portal::companionLogRx(snr4, rssi, raw, (uint16_t)len, frame);
  if (n == 0) return;
  for (int i = 0; i < PORTAL_BLE_LINKS; i++) if (companionLive(i)) companionQueue(i, frame, n);
}

// Companion clients count as attached links: the scanner needs the portal to itself.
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
  uint8_t out[13 + portal::SCAN_CHUNK];
  uint16_t total = scan.plan.mode == portal::SCAN_ZERO_SPAN ? 0 : scan.plan.bins;
  uint16_t len = portal::scanEncodeChunk(scan.seq, scan.first, total, scan.plan.start_khz, scan.plan.step_khz, scan.buf, scan.n, out);
  modem->sendHardwareFrame(portal::HW_SUB_SCAN_DATA, out, len);
  scan.n = 0;
}

static void scanFinish(uint8_t reason) {
  if (!scan.active) return;
  scanFlush();
  coreRadioScanLeave(node_prefs.freq, node_prefs.bw, node_prefs.sf, node_prefs.cr);
  portalAgcGuardApply();   // the restore's AGC reset sets it too, unless a packet arriving refused the reset
  scan.active = false;
  modem->sendHardwareFrame(portal::HW_SUB_SCAN_ENDED, &reason, 1);
}

static uint8_t scanStart(int link, const uint8_t* data, uint16_t len) {
  portal::ScanRequest req;
  uint8_t err = portal::scanParse(data, len, &req);
  if (err) return err;
  uint32_t main_khz = (uint32_t)(node_prefs.freq * 1000.0f + 0.5f);
  if ((err = portal::scanPlan(req, main_khz, &scan.plan))) return err;
  if (scan.active || readyLinks() != 1 || modem->isTxBusy() || !modRadioCanRetune()) return portal::ERR_RETRY_LATER;
  coreRadioScanEnter(scan.plan.bw_khz);
  uint32_t lo, hi;
  portal::scanBandFor(main_khz, &lo, &hi);
  modRadioScanCalibrate((lo + hi) / 2000.0f);
  if (scan.plan.mode == portal::SCAN_ZERO_SPAN) scanReadAt(scan.plan.start_khz);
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
  if ((int32_t)(millis() - scan.end_ms) >= 0) { scanFinish(portal::SCAN_END_TIME); return; }
  if (readyLinks() != 1 || !linkAttached(scan.link)) { scanFinish(portal::SCAN_END_LINK); return; }
  if (modem->isHostOutputBackedUp() || mux.backedUp()) return;
  uint32_t t0 = micros();
  while ((uint32_t)(micros() - t0) < 3000) {
    if (scan.n == 0) scan.first = scan.idx;
    if (scan.plan.mode == portal::SCAN_ZERO_SPAN) {
      scan.buf[scan.n++] = portal::scanByte(scanReadNow());
      delayMicroseconds(scan.plan.settle_us);
      scan.idx++;
      if (scan.n == portal::SCAN_CHUNK) { scanFlush(); scan.seq++; return; }
    } else {
      uint32_t khz = scan.plan.start_khz + (uint32_t)scan.idx * scan.plan.step_khz;
      scan.buf[scan.n++] = portal::scanByte(scanReadAt(khz));
      scan.idx++;
      bool sweep_done = scan.idx >= scan.plan.bins;
      if (scan.n == portal::SCAN_CHUNK || sweep_done) {
        scanFlush();
        if (sweep_done) { scan.idx = 0; scan.seq++; }
        return;
      }
    }
  }
}

// DropLink: Bluetooth disconnects the phone, Wi-Fi closes the socket, USB ends the session (claim, unlock and name); the cable stays attached.
static void dropLink(int slot) {
  if (slot >= LINK_BLE && slot < LINK_BLE + PORTAL_BLE_LINKS) ble_ports[slot - LINK_BLE].disconnect();
#if defined(ESP32)
  else if (slot >= LINK_TCP && slot < LINK_TCP + WifiLink::CLIENTS) wifi.ports[slot - LINK_TCP].drop();
#endif
  else if (slot == LINK_USB) usb_claimed = false;
  auth.reset(slot);
  host.linkGone(slot);
  links.hello(slot, nullptr, 0);
  if (slot < portal::LinkTable::MAX) memset(&link_ident[slot], 0, sizeof(link_ident[slot]));
}

// Answers the MobMesh block; everything else returns false for KissModem.
static bool portalCommand(uint8_t sub, const uint8_t* data, uint16_t len) {
  int link = host.currentLink();
  bool claimed = prefs.claimed != 0;
  if (scan.active && (sub == 0x09 || sub == 0x0A || sub == 0x1E || sub == 0x20
                      || sub == portal::CMD_SET_NETWORKS)) { fail(portal::ERR_RETRY_LATER); return true; }
  switch (portal::commandPolicy(sub, claimed, auth.unlocked(link))) {
    case portal::POLICY_UPSTREAM: return false;
    case portal::POLICY_UNSUPPORTED: fail(portal::ERR_UNSUPPORTED); return true;
    case portal::POLICY_LOCKED: fail(portal::ERR_LOCKED); return true;
    case portal::POLICY_PORTAL: break;
  }

  switch (sub) {
    case portal::CMD_GET_CHALLENGE: {
      uint8_t nonce[portal::NONCE_LEN];
      rng.random(nonce, sizeof(nonce));
      auth.setNonce(link, nonce);
      answer(sub, nonce, sizeof(nonce));
      return true;
    }
    case portal::CMD_UNLOCK: {
      if (!claimed) { ok(); return true; }   // nothing to unlock
      uint8_t err = auth.unlock(link, prefs.owner_key, data, len, millis());
      if (err) fail(err); else ok();
      return true;
    }
    case portal::CMD_SET_COMPANION_ID: {
      if (link < 0 || link >= portal::LinkTable::MAX) { fail(portal::ERR_INVALID_PARAM); return true; }
      uint8_t e = portal::companionIdSet(data, len, millis(), link_ident[link]);   // this link's own; a running session keeps its copy
      if (e) { fail(e); return true; }
      ok();
      return true;
    }
    case portal::CMD_USB_CLAIM: {
      uint8_t e = portal::usbClaimSet(data, len, link == LINK_USB, usb_claimed);
      if (e) { fail(e); return true; }
      ok();
      return true;
    }
    case portal::CMD_GET_COMPANION_ID: {
      uint8_t out[4 + 32 + 1 + 32];
      static const portal::CompanionIdentity none = {};
      answer(sub, out, portal::companionIdGet(link >= 0 && link < portal::LinkTable::MAX ? link_ident[link] : none, out));
      return true;
    }
    case portal::CMD_SET_OWNER: {
      if (!portal::setOwnerAllowed(claimed, auth.unlocked(link), link == LINK_USB)) { fail(portal::ERR_LOCKED); return true; }
      if (len == 0) {
        prefs.claimed = 0;
        memset(prefs.owner_key, 0, sizeof(prefs.owner_key));
      } else if (len == portal::OWNER_KEY_LEN) {
        prefs.claimed = 1;
        memcpy(prefs.owner_key, data, portal::OWNER_KEY_LEN);
      } else {
        fail(portal::ERR_INVALID_LENGTH);
        return true;
      }
      auth.resetAll();   // every link proves the new key again
      memset(link_ident, 0, sizeof(link_ident));   // a new owner does not inherit the old owner's companion identities
      if (!portal::prefsSave(prefs)) { fail(portal::ERR_INVALID_PARAM); return true; }
      ok();
      return true;
    }
    case portal::CMD_SET_POWER_MODE: {
      // [mode] or [mode, flags]; flags bit 0 = Wi-Fi on battery.
      if (len < 1 || len > 2) { fail(portal::ERR_INVALID_LENGTH); return true; }
      if (data[0] > portal::POWER_MAINS || (len == 2 && data[1] > 1)) { fail(portal::ERR_INVALID_PARAM); return true; }
      prefs.power_mode = data[0];
      if (len == 2) prefs.wifi_on_battery = data[1];
      portal::prefsSave(prefs);
      applyPowerMode();
      ok();
      return true;
    }
    case portal::CMD_BEEP: {
      int secs = portal::beepSeconds(data, len);
      if (!portal_buzzer::available()) { fail(portal::ERR_UNSUPPORTED); return true; }
      if (secs < 0) { fail(portal::ERR_INVALID_PARAM); return true; }
      portal_buzzer::find((uint8_t)secs);
      ok();
      return true;
    }
    case portal::CMD_SET_LIGHT: {
      if (len != 1) { fail(portal::ERR_INVALID_LENGTH); return true; }
      if (data[0] > portal::LIGHT_OFF) { fail(portal::ERR_INVALID_PARAM); return true; }
      prefs.light_mode = data[0];
      portal::prefsSave(prefs);
      ok();
      return true;
    }
    case portal::CMD_GET_LIGHT: {
      answer(sub, &prefs.light_mode, 1);
      return true;
    }
    case portal::CMD_GET_POWER_MODE: {
      uint8_t pm[2] = { prefs.power_mode, prefs.wifi_on_battery };
      answer(sub, pm, 2);
      return true;
    }
    case portal::CMD_GET_PORTAL_INFO: {
      static const char ver[] = PORTAL_VERSION;
      uint8_t buf[14 + sizeof(ver) - 1];
      buf[0] = portal::PORTAL_PROTOCOL_VERSION;
      memcpy(buf + 1, device_id, 6);
      buf[7] = prefs.power_mode;
      buf[8] = prefs.claimed;
      buf[9] = auth.unlocked(link) ? 1 : 0;
      buf[10] = (uint8_t)link;   // 0 USB, 1-3 BLE, 4-5 TCP
      buf[11] = 0;               // bit per connected link
      for (int li = 0; li < mux.count() && li < 8; li++) if (mux.isReady(li)) buf[11] |= (uint8_t)(1 << li);
      buf[12] = (uint8_t)(sizeof(ver) - 1);   // firmware version text, length-prefixed
      memcpy(buf + 13, ver, sizeof(ver) - 1);
      buf[13 + sizeof(ver) - 1] = hostCount();   // clients connected, counted as the status light counts them
      answer(sub, buf, sizeof(buf));
      return true;
    }
    case portal::CMD_START_SCAN: {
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
    case portal::CMD_STOP_SCAN: {
      ok();
      scanFinish(portal::SCAN_END_STOPPED);
      return true;
    }
    case portal::CMD_FACTORY_RESET: {
      if (!portal::factoryResetAllowed(link == LINK_USB)) { fail(portal::ERR_USB_ONLY); return true; }
      if (!portal::prefsFactoryReset()) { fail(portal::ERR_INVALID_PARAM); return true; }
      ok();
      host.flushPending();
      for (int i = 0; i < 4; i++) mux.flush(millis());   // one write per link per call
      delay(200);   // let the OK reach the host before the reboot
#if defined(ESP32)
      ESP.restart();
#else
      NVIC_SystemReset();
#endif
      return true;
    }
    case portal::CMD_SET_NETWORKS: {
      if (len == 0 || len > 60) { fail(portal::ERR_INVALID_LENGTH); return true; }
      if (!modRadioChannelsAvailable()) { fail(portal::ERR_UNSUPPORTED); return true; }
      char text[80];
      memcpy(text, "set radio2 ", 11);
      memcpy(text + 11, data, len);
      text[11 + len] = 0;
      radio2Command(sub, text);
      return true;
    }
    case portal::CMD_GET_BUFFER_INFO: {
      portal::BufferInfo in = portal::bufferInfo();
      uint32_t v[6] = { in.oldest_seq, in.next_seq, in.count, in.bytes_used, in.capacity, in.dropped };
      answer(sub, (const uint8_t*)v, sizeof(v));
      return true;
    }
    case portal::CMD_READ_BUFFER: {
      // since u32, optional max bytes u16; answer: count u8, next u32, then whole records.
      if (len < 4) { fail(portal::ERR_INVALID_LENGTH); return true; }
      uint32_t since;
      memcpy(&since, data, 4);
      uint16_t max = 400;
      if (len >= 6) { memcpy(&max, data + 4, 2); if (max > 400) max = 400; }
      static uint8_t out[5 + 400];
      uint16_t used = 0;
      uint32_t next = since;
      uint16_t n = portal::bufferRead(since, out + 5, max, &used, &next);
      out[0] = (uint8_t)n;
      memcpy(out + 1, &next, 4);
      answer(sub, out, (uint16_t)(5 + used));
      return true;
    }
    case portal::CMD_SET_TIME: {
      if (len != 4) { fail(portal::ERR_INVALID_LENGTH); return true; }
      uint32_t epoch;
      memcpy(&epoch, data, 4);
      portal::bufferSetEpoch(epoch);
      ok();
      return true;
    }
    case 0x6E: {   // GetDebug: loop health since the last read, as text
      char text[rbm::MAX_FRAME - 1];   // type and command bytes plus the text fit one KISS frame; a longer reply is dropped unrouted
      const rbm::LinkStats& us = mux.stats(LINK_USB);
      snprintf(text, sizeof(text), "passes=%lu blocks=%lu woken=%lu max_pass_us=%lu max_awake_us=%lu max_awake_at=%s max_radio_us=%lu max_gate_us=%lu dio_high=%lu dio_high_max_us=%lu rx=%lu rx_ch1=%lu ch=%u "
               "usb_out=%lu usb_skip=%lu usb_stalls=%lu usb_blips=%lu",
               (unsigned long)dbg.passes, (unsigned long)dbg.blocks, (unsigned long)dbg.woken, (unsigned long)dbg.max_pass_us, (unsigned long)dbg.max_awake_us, sec_names[dbg.max_awake_at],
               (unsigned long)dbg.max_radio_us, (unsigned long)dbg.max_gate_us, (unsigned long)dbg.dio_high_passes,
               (unsigned long)dbg.dio_high_max_us, (unsigned long)dbg.rx_read, (unsigned long)dbg.rx_ch1, modRadioChannelNow(),
               (unsigned long)us.frames_out, (unsigned long)us.rx_skipped, (unsigned long)us.stalls, (unsigned long)usb_unplug_blips);
      size_t used;
#if defined(ESP32)
      used = strlen(text);
      snprintf(text + used, sizeof(text) - used, " ble_cycles=%lu", (unsigned long)BlePort::powerCycles());
      // Battery Wi-Fi schedule: radio on or off, the phase (0 trying, 1 joined, 2 waiting), tries since reset, s left, next gap s.
      if (wifi.battery()) {
        used = strlen(text);
        snprintf(text + used, sizeof(text) - used, " wifi_radio=%d wifi_phase=%d wifi_tries=%lu wifi_left_s=%lu wifi_gap_s=%lu", wifi.radioOn() ? 1 : 0,
                 (int)wifi.retry().phase(), (unsigned long)wifi.retry().tries(), (unsigned long)(wifi.retry().remaining(millis()) / 1000),
                 (unsigned long)(wifi.retry().gap() / 1000));
      }
#elif defined(NRF52_PLATFORM)
      used = strlen(text);
      snprintf(text + used, sizeof(text) - used, " dcdc=%lu", (unsigned long)NRF_POWER->DCDCEN);   // 1 = REG1 on DC-DC
#endif
      used = strlen(text);
      uint32_t heap_now = heapFree();
      snprintf(text + used, sizeof(text) - used, " heap=%lu heap_min=%lu heap_boot=%lu ble_slots=%d ble_conns=%d comp=%d", (unsigned long)heap_now,
               (unsigned long)heapMin(), (unsigned long)heap_boot, BlePort::slots(), BlePort::connectedCount(), companionCount());
      {
        // The guard is read back from the radio: a duty-cycled one opens a continuous window first, as boosted gain does.
        const bool readable = !scan.active && !modem->isActuallyTransmitting() && (!portalRxdcArmed() || rxdcWindowOpen());
        used = strlen(text);
        portalAgcDebug(text + used, sizeof(text) - used, readable);
        if (readable) modRxMode(MOD_RX_RESUME, nullptr);
      }
      used = strlen(text);
      portalRxdcFemDebug(text + used, sizeof(text) - used);
      memset(&dbg, 0, sizeof(dbg));
      answer(sub, (const uint8_t*)text, (uint16_t)strlen(text));
      return true;
    }
#if defined(ESP32)
    case portal::CMD_SET_WIFI: {
      size_t ssid_len, pass_len;
      portal::WifiAction act = portal::wifiAction(data, len, ssid_len, pass_len);
      if (act == portal::WIFI_BAD) { fail(portal::ERR_INVALID_PARAM); return true; }
      if (act == portal::WIFI_ON_SAVED && wifi_prefs.ssid[0] == 0) { fail(portal::ERR_INVALID_PARAM); return true; }
      portal::WifiPrefs w = wifi_prefs;
      if (act == portal::WIFI_FORGET || act == portal::WIFI_JOIN) memset(&w, 0, sizeof(w));
      if (act == portal::WIFI_JOIN) {
        memcpy(w.ssid, data, ssid_len);
        if (pass_len) memcpy(w.pass, data + ssid_len + 1, pass_len);
      }
      w.off = act == portal::WIFI_OFF_KEEP ? 1 : 0;
      wifi_prefs = w;
      if (!portal::wifiSave(wifi_prefs)) { fail(portal::ERR_INVALID_PARAM); return true; }
      ok();
      startWifi();
      return true;
    }
    case portal::CMD_GET_WIFI: {
      // state (0 off, 1 joining, 2 joined), IPv4 (4 bytes), RSSI i8, then the SSID; never the password.
      uint8_t buf[7 + 32];
      bool wanted = portal::wifiWanted(wifi_prefs.ssid[0] != 0, prefs.power_mode == portal::POWER_MAINS, prefs.wifi_on_battery != 0);
      buf[0] = portal::wifiState(wifi_prefs.ssid[0] != 0, wifi_prefs.off, wanted, wifi.joined());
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
    case portal::CMD_GET_NETWORKS:
      radio2Command(sub, "get radio2");
      return true;
    case portal::CMD_GET_NETWORK_STATS:
      radio2Command(sub, "get radio2.status");
      return true;
    case portal::CMD_GET_LINKS: {
      uint8_t out[portal::LinkTable::ENCODED_MAX];
      // A companion session goes by the identity copied at its start.
      const char* names[portal::LinkTable::MAX] = {};
      for (int i = 0; i < PORTAL_BLE_LINKS && LINK_BLE + i < portal::LinkTable::MAX; i++) if (comp_sessions[i].active) names[LINK_BLE + i] = comp_sessions[i].id.name;
      answer(sub, out, (uint16_t)links.encode(link, millis(), (uint8_t)BlePort::slots(), names, out, sizeof(out)));
      return true;
    }
    case portal::CMD_SET_RX_SEQ: {   // u8 0 off, 1 on: this link's received packets carry their buffer seq
      if (len != 1 || data[0] > 1) { fail(len != 1 ? portal::ERR_INVALID_LENGTH : portal::ERR_INVALID_PARAM); return true; }
      mux.setRxSeq(link, data[0] == 1);
      ok();
      return true;
    }
    case portal::CMD_HELLO: {
      uint8_t e = links.hello(link, data, len);
      if (e) fail(e); else ok();
      return true;
    }
    case portal::CMD_END_COMPANION: {
      int slot = len == 1 ? data[0] : -1;
      bool has = slot >= LINK_BLE && slot < LINK_BLE + PORTAL_BLE_LINKS && comp_sessions[slot - LINK_BLE].active;
      uint8_t e = portal::endCompanionCheck(data, len, link, claimed, auth.unlocked(link), has);
      if (e) { fail(e); return true; }
      // Only the session ends: the MobMesh link stays, and the companion app gets ERR bad state until it starts again.
      memset(&comp_sessions[slot - LINK_BLE], 0, sizeof(comp_sessions[0]));
      ok();
      return true;
    }
    case portal::CMD_SET_RXDC: {
      if (!portalRxdcAvailable()) { fail(portal::ERR_UNSUPPORTED); return true; }
      uint8_t mode = prefs.rxdc_mode, flags = prefs.rxdc_flags;
      uint8_t e = portal::rxdcSetParse(data, len, &mode, &flags, portalRxdcFlagsKnown());   // LR11x0: no false-preamble timeout
      if (e) { fail(e); return true; }
      prefs.rxdc_mode = mode;
      prefs.rxdc_flags = flags;
      if (!portal::prefsSave(prefs)) { fail(portal::ERR_INVALID_PARAM); return true; }
      portalRxdcConfigure(mode, flags);
      ok();
      return true;
    }
    case portal::CMD_SET_AGC_GUARD: {
      if (!coreAgcGuardAvailable()) { fail(portal::ERR_UNSUPPORTED); return true; }
      uint8_t value = 0;
      uint8_t e = portal::agcGuardSetParse(data, len, &value);
      if (e) { fail(e); return true; }
      prefs.agc_guard = value;   // 0 stores no choice, so a later firmware default reaches this portal
      if (!portal::prefsSave(prefs)) { fail(portal::ERR_INVALID_PARAM); return true; }
      coreAgcGuardSelect(value);
      coreAgcGuardPoll();   // at once when the radio is awake and idle, else on a later pass
      ok();
      return true;
    }
    case portal::CMD_GET_AGC_GUARD: {
      if (!coreAgcGuardAvailable()) { fail(portal::ERR_UNSUPPORTED); return true; }
      const uint8_t out[2] = { coreAgcGuardStored(), (uint8_t)coreAgcGuardSelected() };
      answer(sub, out, 2);
      return true;
    }
    case portal::CMD_GET_RXDC: {
      if (!portalRxdcAvailable()) { fail(portal::ERR_UNSUPPORTED); return true; }
      portal::RxdcStatus st;
      portalRxdcStatus(&st);
      uint8_t out[portal::RXDC_STATUS_LEN];
      answer(sub, out, portal::rxdcStatusEncode(st, out));
      return true;
    }
    case portal::CMD_SET_LOCATION: {
      bool clear = false;
      int32_t lat = 0, lon = 0;
      uint8_t e = portal::locationSetParse(data, len, clear, lat, lon);
      if (e) { fail(e); return true; }
      prefs.loc_set = clear ? 0 : 1;
      memcpy(prefs.loc_lat_e6, clear ? (const uint8_t*)"\0\0\0\0" : data, 4);
      memcpy(prefs.loc_lon_e6, clear ? (const uint8_t*)"\0\0\0\0" : data + 4, 4);
      if (!portal::prefsSave(prefs)) { fail(portal::ERR_INVALID_PARAM); return true; }
      ok();
      return true;
    }
    case portal::CMD_GET_LOCATION: {
      uint8_t out[9];
      uint8_t raw[8];
      memcpy(raw, prefs.loc_lat_e6, 4);
      memcpy(raw + 4, prefs.loc_lon_e6, 4);
      bool ignore = false;
      int32_t lat = 0, lon = 0;
      // Stored values pass the same range check as a set; anything else reads as unset.
      bool set = prefs.loc_set == 1 && portal::locationSetParse(raw, 8, ignore, lat, lon) == 0;
      answer(sub, out, portal::locationEncode(set, lat, lon, out));
      return true;
    }
    case portal::CMD_DROP_LINK: {
      uint8_t e = portal::dropLinkCheck(data, len, link, claimed, auth.unlocked(link), links);
      if (e) { fail(e); return true; }
      ok();
      dropLink(data[0]);
      return true;
    }
    default:
      // Wi-Fi (phase 3) and the rolling buffer are not in this build yet.
      fail(portal::ERR_UNSUPPORTED);
      return true;
  }
}

// Hosts for the status light: each attached link once (USB only with a host on the cable), and a BLE phone once even with both its KISS and companion channels open.
static uint8_t hostCount() {
  int n = 0;
  for (int li = 0; li < mux.count(); li++) if (linkAttached(li)) n++;
  for (int i = 0; i < PORTAL_BLE_LINKS; i++) if (companionLive(i) && !linkAttached(LINK_BLE + i)) n++;
  return (uint8_t)(n > 255 ? 255 : n);
}

// Battery mode: a phone app that claimed USB (UsbClaim) drops BLE phones until it leaves; other USB hosts leave BLE on. Mains mode keeps BLE on.
#define USB_IN_USE_MS 15000UL
static bool usb_busy = false;

// A USB host is on the cable (start-of-frame packets seen): stay out of light sleep, which the USB peripheral does not survive, so flashers can connect.
static bool usbCableHost() {
#if defined(ESP32) && ARDUINO_USB_MODE == 1 && ARDUINO_USB_CDC_ON_BOOT
  return HWCDC::isPlugged();
#else
  return false;
#endif
}   // a USB host has the port open or sent recently: native USB does not survive light sleep
static uint32_t usb_last_seen_ms = 0;
static bool usb_seen = false, usb_session = false;
static void bleQuietLoop() {
  static uint32_t last_frames = 0;
  uint32_t frames = mux.stats(LINK_USB).frames_in;
  bool present = mux.hostPresent(LINK_USB);
  if (frames != last_frames) { last_frames = frames; usb_last_seen_ms = millis(); usb_seen = true; if (present) usb_session = true; }
  if (!present) usb_session = false;
  bool usb_in_use = usb_session || (usb_seen && (uint32_t)(millis() - usb_last_seen_ms) < USB_IN_USE_MS);
  usb_busy = usb_in_use || present || usbCableHost();
  if (!usb_in_use) usb_claimed = false;   // the claim ends with the USB session
  BlePort::setQuiet(portal::bleQuiet(usb_claimed, usb_in_use, prefs.power_mode == portal::POWER_MAINS));
}

// A link that connects or drops starts locked; a dropped link's transmits are discarded. The link list follows every slot.
static void trackLinks() {
  static uint32_t frames_seen[portal::LinkTable::MAX];
  uint32_t now = millis();
  for (int li = 0; li < mux.count() && li < portal::LinkTable::MAX; li++) {
    bool ble = li >= LINK_BLE && li < LINK_BLE + PORTAL_BLE_LINKS;
    uint8_t kind = (linkAttached(li) ? portal::LINK_KIND_APP : 0) | (ble && companionLive(li - LINK_BLE) ? portal::LINK_KIND_COMPANION : 0);
    links.observe(li, kind, li == LINK_USB ? portal::TRANSPORT_USB : ble ? portal::TRANSPORT_BLE : portal::TRANSPORT_WIFI, now);
    uint32_t frames = mux.stats(li).frames_in;
    if (frames != frames_seen[li]) { frames_seen[li] = frames; links.heard(li, now); }
#if defined(ESP32)
    if (li >= LINK_TCP && li < LINK_TCP + WifiLink::CLIENTS && kind) {
      uint32_t ip = wifi.ports[li - LINK_TCP].peer();
      const uint8_t a[4] = { (uint8_t)ip, (uint8_t)(ip >> 8), (uint8_t)(ip >> 16), (uint8_t)(ip >> 24) };
      links.address(li, a);
    }
#endif
  }
  for (int li = 0; li < mux.count() && li < portal::OwnerAuth::MAX_LINKS; li++) {
    bool ready = mux.isReady(li);
    if (ready != link_ready[li]) {
      auth.reset(li);
      if (!ready && li < portal::LinkTable::MAX) memset(&link_ident[li], 0, sizeof(link_ident[li]));   // a running session keeps its copy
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

// ---- battery-mode wait: the loop blocks until its nearest timer or a wake source (DIO1, BLE, USB, button) notifies it
static TaskHandle_t loop_task = nullptr;
#if defined(ESP32)
#define PORTAL_ISR_ATTR IRAM_ATTR
#else
#define PORTAL_ISR_ATTR
#endif

// Wakes the loop early; safe from any task.
void portalWake() { if (loop_task) xTaskNotifyGive(loop_task); }

static void PORTAL_ISR_ATTR portalWakeFromIsr() {
  if (!loop_task) return;
  BaseType_t woken = pdFALSE;
  vTaskNotifyGiveFromISR(loop_task, &woken);
#if defined(ESP32)
  if (woken) portYIELD_FROM_ISR();
#else
  portYIELD_FROM_ISR(woken);
#endif
}

#if defined(P_LORA_DIO_1)
// Replaces the driver's DIO1 handler, which is not reachable from here: this one only wakes the loop, and latchDio1 sets the driver's flag.
static void PORTAL_ISR_ATTR dio1Isr() {
#if defined(ESP32)
  gpio_ll_set_intr_type(&GPIO, (gpio_num_t)P_LORA_DIO_1, GPIO_INTR_POSEDGE);   // armed as a level wake before a block; an edge from here, or it storms
#endif
  portalWakeFromIsr();
}
#endif

// First in each pass: DIO1 high while receiving or sending is the driver's packet or send-done flag, as its own handler set it on the edge.
static void latchDio1() {
  if (!modRadioRawPacketWaiting()) return;
  const uint8_t st = modRadioRxState();
  if (st == MOD_RXS_RX || st == MOD_RXS_TX_WAIT) modRadioRxMarkReady();
}

#if defined(PIN_USER_BTN)
static void PORTAL_ISR_ATTR buttonIsr() {
#if defined(ESP32)
  gpio_ll_set_intr_type(&GPIO, (gpio_num_t)PIN_USER_BTN, GPIO_INTR_DISABLE);   // a level wake: off until the button is up again
#endif
  portalWakeFromIsr();
}
#endif

#if defined(ESP32) && ARDUINO_USB_CDC_ON_BOOT && !ARDUINO_USB_MODE
static void usbRxEvent(void*, esp_event_base_t, int32_t, void*) { portalWake(); }
#endif
#if defined(NRF52_PLATFORM)
extern "C" void tud_cdc_rx_cb(uint8_t itf) { (void)itf; portalWake(); }   // TinyUSB task: host bytes arrived
#endif

// DIO1, the button and USB input wake a blocked loop; on ESP32, DIO1 and the button also end light sleep.
static void wakeSourcesBegin() {
#if defined(P_LORA_DIO_1)
  attachInterrupt(digitalPinToInterrupt(P_LORA_DIO_1), dio1Isr, RISING);
#endif
#if defined(PIN_USER_BTN)
  attachInterrupt(digitalPinToInterrupt(PIN_USER_BTN), buttonIsr, CHANGE);
#endif
#if defined(ESP32)
#if defined(P_LORA_DIO_1)
  gpio_wakeup_enable((gpio_num_t)P_LORA_DIO_1, GPIO_INTR_HIGH_LEVEL);
  gpio_set_intr_type((gpio_num_t)P_LORA_DIO_1, GPIO_INTR_POSEDGE);
#endif
#if defined(PIN_USER_BTN)
  gpio_wakeup_enable((gpio_num_t)PIN_USER_BTN, USER_BTN_PRESSED == LOW ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL);
  gpio_set_intr_type((gpio_num_t)PIN_USER_BTN, GPIO_INTR_DISABLE);
#endif
  esp_sleep_enable_gpio_wakeup();
#if ARDUINO_USB_CDC_ON_BOOT && !ARDUINO_USB_MODE
  Serial.onEvent(ARDUINO_USB_CDC_RX_EVENT, usbRxEvent);
#endif
#endif
}

// Blocks until notified or wait_ms passes.
static void loopBlock(uint32_t wait_ms) {
  uint32_t t0 = micros();
  dbg.blocks++;
  if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms) + 1) != 0) dbg.woken++;   // one tick over: never wake just short of a deadline
  pass_wait_us += micros() - t0;
}

#if defined(ESP32)
#define IDLE_WAIT_MS 20           // the ULP waiter's poll for the end of a ULP session
#define IDLE_BOOT_GRACE_MS 60000
#ifndef PORTAL_ULP_SESSION_US
#define PORTAL_ULP_SESSION_US 1000000UL   // longest ULP session; a packet, a host write or BLE traffic ends it sooner
#endif  // no sleep right after boot, so a flasher can still reach the USB port

static bool radio2On() {
  uint8_t t[MM_TRAILER_LEN];
  return mediaMeshDiscoverTrailer(0x02, t) != 0;
}

// The ULP's wait: block so the power manager can light-sleep while the ULP hops; return on a packet, a host write or the session end.
static void ulpWait(uint32_t max_us) {
  uint32_t t0 = micros();
  while (!coreUlpHopStopped() && micros() - t0 < max_us) {
    if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(IDLE_WAIT_MS)) != 0) break;
  }
  pass_wait_us += micros() - t0;
}

// Whether anything needs the loop to keep spinning; otherwise it blocks and the power manager can light-sleep.
// tx_wait: only a KISS slot or TX delay wait is under way, which may block without the FEM gate.
static bool espBusy(bool* tx_wait) {
  *tx_wait = false;
  if (prefs.power_mode != portal::POWER_BATTERY || millis() < IDLE_BOOT_GRACE_MS) return true;
  if (usb_busy || wifi.joined() || scan.active) return true;
  if (modem->isHostOutputBackedUp() || mux.anyOutputPending() || mux.backedUp()) return true;
  if (modSleepBusy() || modRxMode(MOD_RX_BUSY, nullptr)) return true;
  if (modRadioRawPacketWaiting() || (!portalRxdcAsleep() && modRadioRawIsReceiving())) return true;   // no SPI while a duty-cycled radio sleeps
  if (radio2On() && !coreUlpHopsOn()) return true;   // Radio2 on without the ULP: hops need the loop's timing
  for (int i = 0; i < PORTAL_BLE_LINKS; i++) if (comp_out[i].count) return true;
  if (modem->isTxBusy()) {
    if (modem->msUntilDue(millis()) == 0) return true;   // channel check, sending and done replies poll
    *tx_wait = true;
  }
  return false;
}

// Before a block: DIO1 and the button become level wakes. False when DIO1 is already high (a packet to read).
static bool espArmWakes() {
#if defined(P_LORA_DIO_1)
  if (gpio_get_level((gpio_num_t)P_LORA_DIO_1)) return false;
  gpio_set_intr_type((gpio_num_t)P_LORA_DIO_1, GPIO_INTR_HIGH_LEVEL);
#endif
#if defined(PIN_USER_BTN)
  if (digitalRead(PIN_USER_BTN) != USER_BTN_PRESSED) gpio_set_intr_type((gpio_num_t)PIN_USER_BTN, USER_BTN_PRESSED == LOW ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL);
#endif
  return true;
}
#endif

// RX duty cycle holds, fed once per pass: Battery mode only, and never while the CPU is kept awake or the radio is otherwise owned.
static portal::TransferHold transfer_hold;
static void rxdcPolicyLoop() {
  uint32_t now = millis();
  if (modem->isTxBusy()) transfer_hold.note(now);   // host DATA and companion sends both go through the KISS transmit queue
  portal::RxdcInputs in = {};
  in.mains = prefs.power_mode == portal::POWER_MAINS;
  in.scan = scan.active;
  in.radio2 = modRadioChannelsActive();
  in.transfer = transfer_hold.active(now);
  in.usb = usb_busy;
#if defined(ESP32)
  in.wifi = wifi.joined();
  in.boot = now < IDLE_BOOT_GRACE_MS;
#endif
  portalRxdcSetHolds(portal::rxdcHolds(in));
}

// How long the loop may block: the nearest loop-owned timer, capped at portal::LOOP_WAIT_CAP_MS; 0 = run again now.
static uint32_t loopWaitMs() {
  if (scan.active) return 0;
  const uint32_t now = millis();
  portal::NextWake w;
  w.in(portal_status::msUntilDue(hostCount(), prefs.power_mode == portal::POWER_MAINS, prefs.light_mode));
  w.in(BlePort::msUntilDue(now));
  w.in(modem->msUntilDue(now));
  w.in(portalRxdcMsUntilDue(now));
  w.in(transfer_hold.msLeft(now));
  w.in(portal::msUntil(next_batt_ms, now));
  w.in(portal::bufferMsUntilDue(now));
  if (comp_tx.len) w.in(portal::msLeft(comp_tx_ms, COMP_TX_WAIT_MS, now));
  if (usb_seen && !usb_session && (uint32_t)(now - usb_last_seen_ms) < USB_IN_USE_MS) w.in(USB_IN_USE_MS - (now - usb_last_seen_ms));   // the USB-in-use window ends
#if defined(ESP32)
  if (wifi.battery()) w.in(wifi.retry().remaining(now));
#endif
  return w.wait_ms;
}

// Battery mode: block until the nearest loop timer or a wake source; mains never blocks.
// ESP32: the power manager light-sleeps through the block (BLE kept by its controller). nRF52: FreeRTOS idles the SoftDevice through it.
static void idle() {
  if (portal_buzzer::busy()) return;   // Find my portal times its beeps from the loop
#if defined(ESP32)
  if (!loop_task) { loop_task = xTaskGetCurrentTaskHandle(); coreUlpSetWaiter(ulpWait, PORTAL_ULP_SESSION_US); }
  bool tx_wait;
  if (espBusy(&tx_wait)) return;
  const uint32_t wait_ms = loopWaitMs();
  if (wait_ms == 0 || !espArmWakes()) return;
  if (tx_wait) {   // the radio sends next: no FEM gate and no ULP session
    loopBlock(wait_ms);
    return;
  }
  if (radio2On()) {
    mediaMeshUlpHop();   // the ULP hops while the loop waits; it rearms DIO1 itself
    return;
  }
  uint32_t g0 = micros();
  portalRxdcSleep();   // FEM gate: the ULP bypasses the LNA while the radio sleeps; only the loop task transmits
  uint32_t t0 = micros();
  loopBlock(wait_ms);
  uint32_t t1 = micros();
  portalRxdcWake();
  uint32_t gate_us = (t0 - g0) + (micros() - t1);
  if (gate_us > dbg.max_gate_us) dbg.max_gate_us = gate_us;
#endif
#if defined(NRF52_PLATFORM)
  if (prefs.power_mode != portal::POWER_BATTERY) return;
  if (modem->isHostOutputBackedUp() || mux.anyOutputPending()) return;
  if (modSleepBusy() || modRxMode(MOD_RX_BUSY, nullptr)) return;
  if (!loop_task) loop_task = xTaskGetCurrentTaskHandle();
  const uint32_t wait_ms = loopWaitMs();
  if (modem->isTxBusy()) {   // a KISS slot or TX delay wait blocks without the FEM hooks; the rest polls as before
    if (wait_ms) loopBlock(wait_ms);
    return;
  }
  // Radio2 hops on the loop's timing (its visit end is not exposed), and work due now: WFE until the next interrupt, as before.
  if (wait_ms == 0 || modRadioChannelsActive() || modRadioRawPacketWaiting()) {
    modRxMode(MOD_RX_SLEEP, nullptr);
    uint32_t t0 = micros();
    board.sleep(0);
    pass_wait_us += micros() - t0;
    modRxMode(MOD_RX_WAKE, nullptr);
    return;
  }
  modRxMode(MOD_RX_SLEEP, nullptr);
  loopBlock(wait_ms);
  modRxMode(MOD_RX_WAKE, nullptr);
#endif
}

// Radio and TX power each come from the host's saved value, else the board default (a zero-filled field is never used).
static RadioConfig savedRadioConfig() {
  RadioConfig rc = { (uint32_t)(PORTAL_DEFAULT_FREQ * 1000000.0f + 0.5f), (uint32_t)(LORA_BW * 1000.0f + 0.5f),
                     (uint8_t)LORA_SF, (uint8_t)LORA_CR, (uint8_t)LORA_TX_POWER };
  if (prefs.radio_valid && prefs.freq_hz != 0 && prefs.bw_hz != 0) {
    rc.freq_hz = prefs.freq_hz; rc.bw_hz = prefs.bw_hz; rc.sf = prefs.sf; rc.cr = prefs.cr;
  }
  if (prefs.tx_valid) rc.tx_power = prefs.tx_power;
  return rc;
}

// Stuck BUSY after a duty-cycle stop (LR1110): the board's radio_init resets the chip through RESET, then setup's radio settings go back on.
static void radioRecover() {
  const bool boosted = radio_driver.getRxBoostedGainMode();
  radio_init();
  const RadioConfig rc = savedRadioConfig();
  radio_driver.setParams(rc.freq_hz / 1000000.0f, rc.bw_hz / 1000.0f, rc.sf, rc.cr);
  portalAgcGuardApply();
  radio_driver.setTxPower(rc.tx_power);
  if (radio_driver.supportsRxBoostedGain()) radio_driver.setRxBoostedGainMode(boosted);
}

void setup() {
#if defined(ESP32)
  // No one reads the UART console, and a first log line while the heap is spent aborts creating its lock.
  esp_log_level_set("*", ESP_LOG_NONE);
#endif
  board.begin();
#if defined(NRF52_PLATFORM) && defined(PORTAL_DCDC)
  portalDcdcOn();
#endif
  if (!modRadioInit("portal-" PORTAL_VERSION "-" OTA_MOD_SHORT_SHA)) halt();
  radio_driver.begin();
  rng.begin(radio_driver.getRngSeed());
  portalSensorsBegin(sensors);

  portal::prefsLoad(prefs);
  coreAgcGuardSelect(prefs.agc_guard);
  portalRxdcConfigure(prefs.rxdc_mode, prefs.rxdc_flags);
  const RadioConfig rc = savedRadioConfig();
  noteMainRadio(rc.freq_hz / 1000000.0f, rc.bw_hz / 1000.0f, rc.sf, rc.cr);
  radio_driver.setParams(rc.freq_hz / 1000000.0f, rc.bw_hz / 1000.0f, rc.sf, rc.cr);
  portalAgcGuardApply();   // the saved guard, with the radio in standby after the retune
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
  for (int i = 0; i < PORTAL_BLE_LINKS; i++) mux.addLink(&ble_ports[i]);   // LINK_BLE + slot
#if defined(ESP32)
  for (int i = 0; i < WifiLink::CLIENTS; i++) mux.addLink(&wifi.ports[i]);   // LINK_TCP, LINK_TCP + 1
#endif

  readChipId(device_id);
  char ble_name[24];
  int name_len = rbm::bleName(device_id, sizeof(device_id), ble_name, sizeof(ble_name));
  snprintf(host_name, sizeof(host_name), "portal-%.4s", name_len >= 12 ? ble_name + 8 : "0000");   // "portal-ad1d" for mDNS
  for (char* c = host_name; *c; c++) *c = (char)tolower(*c);
  uint8_t mark[5];
  int mark_len = powerMark(mark);
  BlePort::beginAll(ble_ports, PORTAL_BLE_LINKS, ble_name, mark, (uint8_t)mark_len, portal::bleTimingFor(prefs.power_mode));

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
  modem->setHardwareHook(portalCommand);
  modem->setSelectPortCallback(selectPort);
  modem->setDataPorts(0x3);
  host.router().setDataPorts(0x3);
  uint32_t caps = portal::CAP_PORTAL | portal::CAP_BLE | portal::CAP_COMPANION_SLOTS;
#if defined(ESP32)
  caps |= portal::CAP_WIFI;
  portal::wifiLoad(wifi_prefs);
  startWifi();
#endif
  if (modRadioChannelsAvailable()) caps |= portal::CAP_MEDIAMESH;
  if (coreUlpAvailable()) caps |= portal::CAP_ULP;
  if (modRadioScanAvailable()) caps |= portal::CAP_SCANNER;
  if (portal_buzzer::available()) caps |= portal::CAP_BUZZER;
  caps |= portal::rxdcCapabilities(portalRxdcAvailable(), portalRxdcFemAvailable());
  caps |= portal::CAP_LOCATION;
  caps |= portal::CAP_RX_SEQ;
#ifdef PIN_STATUS_LED
  caps |= portal::CAP_LIGHT;
#endif
  caps |= portal::CAP_LINKS;
  modem->addCapabilities(caps);
  modem->begin();
  applyPowerMode();

  portal::bufferBegin();
  portal_status::begin();
  portal_buzzer::begin();
  wakeSourcesBegin();
  board.onBootComplete();
  heap_boot = heapFree();
}

void loop() {
  static uint32_t pass_start = micros();
  uint32_t now_us = micros(), pass = now_us - pass_start;
  pass_start = now_us;
  dbg.passes++;
  if (pass > dbg.max_pass_us) dbg.max_pass_us = pass;
  uint32_t awake = pass > pass_wait_us ? pass - pass_wait_us : 0;
  sec_us[SEC_IDLE] = sec_us[SEC_IDLE] > pass_wait_us ? sec_us[SEC_IDLE] - pass_wait_us : 0;
  pass_wait_us = 0;
  if (awake > dbg.max_awake_us) {
    dbg.max_awake_us = awake;
    uint32_t top = 0;
    for (uint32_t i = 1; i < SEC_N; i++) if (sec_us[i] > sec_us[top]) top = i;
    dbg.max_awake_at = top;
  }
  if (sec_us[SEC_RX] + sec_us[SEC_RADIO] > dbg.max_radio_us) dbg.max_radio_us = sec_us[SEC_RX] + sec_us[SEC_RADIO];   // radio SPI: BUSY stalls land here
  memset(sec_us, 0, sizeof(sec_us));
  static uint32_t heap_at = 0;
  if (millis() - heap_at >= 1000) { heap_at = millis(); heapFree(); }
  latchDio1();
  if (modRadioRawPacketWaiting()) {
    portalRxdcPacketWaiting();   // first thing in the pass: the cycle timer is stopped before it can put the chip to sleep under the packet
    dbg.dio_high_passes++;
    if (!dbg.dio_since) dbg.dio_since = now_us | 1;
    else if (now_us - dbg.dio_since > dbg.dio_high_max_us) dbg.dio_high_max_us = now_us - dbg.dio_since;
  } else {
    dbg.dio_since = 0;
  }
  SECTION(SEC_MOD, modLoop());   // core and media-mesh: channel switching, timers
  uint32_t links_t0 = micros();
  BlePort::loopAll();
  bleQuietLoop();
  companionLoop();
#if defined(ESP32)
  wifi.loop();
#endif
  trackLinks();
  portal::ButtonAction button = portal_status::loop(hostCount(), prefs.power_mode == portal::POWER_MAINS, prefs.light_mode);
  portal_buzzer::loop();
  sec_us[SEC_LINKS] += micros() - links_t0;
  if (button == portal::ButtonAction::PowerOff) {
    portal_buzzer::powerOffChirp();
    radio_driver.powerOff();   // radio to sleep before the board cuts power
    board.powerOff();   // waits for the button release; the next press wakes the board
  }
  if (button == portal::ButtonAction::OwnerReset) {
    portal_buzzer::ownerResetChirp();
    prefs.claimed = 0;   // 3 presses then a 10 s hold: owner key cleared
    memset(link_ident, 0, sizeof(link_ident));
    memset(prefs.owner_key, 0, sizeof(prefs.owner_key));
    portal::prefsSave(prefs);
    auth.resetAll();
  }

  SECTION(SEC_MODEM, modem->loop());
  SECTION(SEC_HOSTS, host.flushPending(); mux.flush(millis()); usbTxKick());

  SECTION(SEC_RX,
    scanLoop();
    if (!scan.active && !modem->isActuallyTransmitting() && !modem->isHostOutputBackedUp() && !mux.backedUp()) pollRadioRx();
    else if (!scan.active && !modem->isActuallyTransmitting() && radio_driver.rxState() == MOD_RXS_IDLE) radio_driver.rxStart());   // a host backlog holds reads, not receive: re-arm an idle radio with nothing waiting

  SECTION(SEC_BOARD, board.loop(); battLoop());
  SECTION(SEC_BUFFER, if (!modem->isTxBusy()) portal::bufferLoop());
  SECTION(SEC_RADIO,
    rxdcPolicyLoop();
    if (portalRxdcTakeReset()) radioRecover();
    if (!scan.active) {
      if ((uint32_t)(millis() - next_noise_floor_calib_ms) >= NOISE_FLOOR_CALIB_INTERVAL_MS) {
        radio_driver.triggerNoiseFloorCalibrate(0);
        next_noise_floor_calib_ms = millis();
      }
      radio_driver.loop();
      portalAgcLoop(millis(), !modem->isTxBusy() && !portalRxdcArmed() && modRadioInRecvMode());   // never wakes a duty-cycled radio
    });
  SECTION(SEC_IDLE, idle());
}
