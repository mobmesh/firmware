#if defined(ESP32)
#include "WifiPort.h"
#include <ESPmDNS.h>
#include <esp_wifi.h>

// With BLE running the Wi-Fi driver aborts unless modem sleep is on, so mains uses the light setting.
static void applyPs(bool battery) { esp_wifi_set_ps(battery ? WIFI_PS_MAX_MODEM : WIFI_PS_MIN_MODEM); }

#define WIFI_RETRY_MS 15000

void WifiLink::begin(const char* hostname, const char* ssid, const char* pass, bool power_save) {
  snprintf(_host, sizeof(_host), "%s", hostname);
  for (int i = 0; i < CLIENTS; i++) ports[i].drop();
  if (_mdns) { MDNS.end(); _mdns = false; }
  if (_server) { _server->end(); }
  WiFi.disconnect(true);
  _enabled = ssid && ssid[0];
  if (!_enabled) {
    WiFi.mode(WIFI_OFF);
    return;
  }
  snprintf(_ssid, sizeof(_ssid), "%s", ssid);
  snprintf(_pass, sizeof(_pass), "%s", pass ? pass : "");
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(_host);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid, pass);
  applyPs(power_save);
  if (!_server) _server = new WiFiServer(PORTAL_TCP_PORT);
  _server->begin();
  _next_retry = millis() + WIFI_RETRY_MS;
}

void WifiLink::setPowerSave(bool on) {
  if (_enabled) applyPs(on);
}

bool WifiLink::joined() const { return _enabled && WiFi.status() == WL_CONNECTED; }
uint32_t WifiLink::ip() const { return joined() ? (uint32_t)WiFi.localIP() : 0; }
int8_t WifiLink::rssi() const { return joined() ? (int8_t)WiFi.RSSI() : 0; }

void WifiLink::loop() {
  if (!_enabled) return;
  if (!joined()) {
    if (_mdns) { MDNS.end(); _mdns = false; }
    if ((int32_t)(millis() - _next_retry) >= 0) {
      _next_retry = millis() + WIFI_RETRY_MS;
      // A fresh begin, not reconnect(): after battery to mains, reconnect() stayed "joining" until a reboot.
      WiFi.begin(_ssid, _pass);
    }
    return;
  }
  if (!_mdns && MDNS.begin(_host)) {
    MDNS.addService("mobmesh-portal", "tcp", PORTAL_TCP_PORT);
    // One TXT item: with none the record carries an empty entry, which Android rejects on every resolve.
    MDNS.addServiceTxt("mobmesh-portal", "tcp", "v", PORTAL_VERSION);
    _mdns = true;
  }
  WiFiClient c = _server->available();
  if (c) {
    for (int i = 0; i < CLIENTS; i++) {
      if (!ports[i].connected()) { ports[i].adopt(c); return; }
    }
    c.stop();   // full
  }
}
#endif
