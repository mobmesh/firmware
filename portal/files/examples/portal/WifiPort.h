#pragma once
/*
 * MobMesh portal: KISS over TCP on Wi-Fi (ESP32 only), one HostPort per client.
 *
 * The portal joins the network saved with SetWifi (0x63), listens on TCP 5055 and
 * announces itself over mDNS as _mobmesh-portal._tcp. Same rules as BLE: data and
 * Get commands are open; configuration needs an unlocked connection.
 */
#if defined(ESP32)
#include <Arduino.h>
#include <WiFi.h>
#include "core/KissCore.h"

#define PORTAL_TCP_PORT 5055

class TcpClientPort : public rbm::HostPort {
  WiFiClient _client;
public:
  bool connected() { return _client && _client.connected(); }
  void adopt(WiFiClient c) { _client = c; _client.setNoDelay(true); }
  void drop() { if (_client) _client.stop(); }
  uint32_t peer() { return connected() ? (uint32_t)_client.remoteIP() : 0; }   // the client's IPv4, as WiFi's IPAddress stores it
  int readSome(uint8_t* buf, int max) override {
    if (!connected()) return 0;
    int n = _client.available();
    if (n <= 0) return 0;
    return _client.read(buf, n < max ? n : max);
  }
  int writeSome(const uint8_t* buf, int len) override {
    if (!connected()) return 0;
    size_t n = _client.write(buf, (size_t)len);
    return (int)n;
  }
  bool isReady() override { return connected(); }
};

class WifiLink {
public:
  static const int CLIENTS = 2;
  TcpClientPort ports[CLIENTS];
  // ssid empty = Wi-Fi off. power_save: modem sleep between beacons (battery mode).
  void begin(const char* hostname, const char* ssid, const char* pass, bool power_save);
  void setPowerSave(bool on);
  void loop();
  bool joined() const;
  uint32_t ip() const;
  int8_t rssi() const;
private:
  WiFiServer* _server = nullptr;
  bool _enabled = false;
  bool _mdns = false;
  char _host[24];
  char _ssid[33] = "";
  char _pass[65] = "";
  uint32_t _next_retry = 0;
};
#endif
