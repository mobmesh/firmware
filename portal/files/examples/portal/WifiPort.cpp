#if defined(ESP32)
#include "WifiPort.h"
#include <ESPmDNS.h>
#include <esp_wifi.h>
#include <lwip/sockets.h>
#include <errno.h>

// With BLE running the Wi-Fi driver aborts unless modem sleep is on, so mains uses the light setting.
static void applyPs(bool battery) { esp_wifi_set_ps(battery ? WIFI_PS_MAX_MODEM : WIFI_PS_MIN_MODEM); }

#define WIFI_RETRY_MS 15000

// Keepalive drops a client that stops answering: probes after 30 s of silence, every 5 s, gone after 3 misses.
void TcpClientPort::adopt(WiFiClient c) {
  _client = c;
  _client.setNoDelay(true);
  const int fd = _client.fd();
  int on = 1, idle = 30, intvl = 5, cnt = 3;
  setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
  _last_ms = millis();
  _watch.start(_last_ms);
}

int TcpClientPort::readSome(uint8_t* buf, int max) {
  if (!connected()) return 0;
  int n = _client.available();
  if (n <= 0) return 0;
  n = _client.read(buf, n < max ? n : max);
  if (n > 0) _last_ms = millis();
  return n;
}

int TcpClientPort::writeSome(const uint8_t* buf, int len) {
  if (!connected() || len <= 0) return 0;
  if (len > TCP_WRITE_MAX) len = TCP_WRITE_MAX;
  const int w = send(_client.fd(), buf, len, MSG_DONTWAIT);
  const uint32_t now = millis();
  if (w > 0) {
    _last_ms = now;
    _watch.update(true, now);
    return w;
  }
  if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK) { drop(); return 0; }
  if (_watch.update(false, now)) drop();   // nothing taken for 20 s: the peer is gone
  return 0;
}

void WifiLink::dropClients() {
  for (int i = 0; i < CLIENTS; i++) ports[i].drop();
  if (_pending) _pending.stop();
  _pending = WiFiClient();
  if (_mdns) { MDNS.end(); _mdns = false; }
}

void WifiLink::begin(const char* hostname, const char* ssid, const char* pass, bool power_save) {
  snprintf(_host, sizeof(_host), "%s", hostname);
  dropClients();
  if (_server) { _server->end(); _listening = false; }
  WiFi.disconnect(true);
  _enabled = ssid && ssid[0];
  _battery = power_save;
  if (!_enabled) {
    WiFi.mode(WIFI_OFF);
    _radio_on = false;
    return;
  }
  snprintf(_ssid, sizeof(_ssid), "%s", ssid);
  snprintf(_pass, sizeof(_pass), "%s", pass ? pass : "");
  if (!_server) _server = new WiFiServer(PORTAL_TCP_PORT);
  if (_battery) {
    // The driver's auto-reconnect rescans at once after every failed join, so battery schedules its own tries.
    _retry.reset(millis());
    radioStart();
    return;
  }
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(_host);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid, pass);
  applyPs(power_save);
  _radio_on = true;
  _server->begin();
  _listening = true;
  _next_retry = millis() + WIFI_RETRY_MS;
}

void WifiLink::radioStart() {
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(_host);
  WiFi.setAutoReconnect(false);
  WiFi.begin(_ssid, _pass);
  applyPs(true);
  _radio_on = true;
}

void WifiLink::radioStop() {
  dropClients();
  if (_server && _listening) { _server->end(); _listening = false; }
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);   // the radio is off until the next try
  _radio_on = false;
}

void WifiLink::setPowerSave(bool on) {
  if (_enabled) applyPs(on);
}

bool WifiLink::joined() const { return _enabled && WiFi.status() == WL_CONNECTED; }
uint32_t WifiLink::ip() const { return joined() ? (uint32_t)WiFi.localIP() : 0; }
int8_t WifiLink::rssi() const { return joined() ? (int8_t)WiFi.RSSI() : 0; }

void WifiLink::loop() {
  if (!_enabled) return;
  if (_battery) {
    const portal::WifiRetry::Action a = _retry.step(joined(), millis());
    if (a == portal::WifiRetry::START) radioStart();
    else if (a == portal::WifiRetry::STOP) radioStop();
    if (!joined()) return;
    if (!_listening) { _server->begin(); _listening = true; }
  } else if (!joined()) {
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
  // A client waiting for an evicted slot gets it one pass later, after the link list and unlock state saw the old one go.
  if (_pending) {
    for (int i = 0; i < CLIENTS; i++) {
      if (!ports[i].connected()) { ports[i].adopt(_pending); _pending = WiFiClient(); return; }
    }
    _pending.stop();
    _pending = WiFiClient();
  }
  WiFiClient c = _server->available();
  if (c) {
    for (int i = 0; i < CLIENTS; i++) {
      if (!ports[i].connected()) { ports[i].adopt(c); return; }
    }
    // Full: the client idle longest makes room, so a half-open one cannot hold a slot.
    uint32_t last[CLIENTS];
    for (int i = 0; i < CLIENTS; i++) last[i] = ports[i].lastActive();
    ports[portal::idlestSlot(last, CLIENTS, millis())].drop();
    _pending = c;
  }
}
#endif
