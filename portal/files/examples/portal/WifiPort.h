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
#include "core/LinkFlow.h"
#include "core/WifiRetry.h"

#define PORTAL_TCP_PORT 5055
#define TCP_WRITE_MAX 1460   // one segment per link per pass

class TcpClientPort : public rbm::HostPort {
  WiFiClient _client;
  portal::SendWatch _watch;
  uint32_t _last_ms = 0;   // last byte in or out, for choosing whom to evict
public:
  bool connected() { return _client && _client.connected(); }
  void adopt(WiFiClient c);
  void drop() { if (_client) _client.stop(); }
  uint32_t lastActive() const { return _last_ms; }
  uint32_t peer() { return connected() ? (uint32_t)_client.remoteIP() : 0; }   // the client's IPv4, as WiFi's IPAddress stores it
  int readSome(uint8_t* buf, int max) override;
  int writeSome(const uint8_t* buf, int len) override;   // never blocks: a full socket takes 0 bytes now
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
  // Battery joins: the schedule, and whether the radio is on now (mains keeps it on).
  bool battery() const { return _enabled && _battery; }
  const portal::WifiRetry& retry() const { return _retry; }
  bool radioOn() const { return _radio_on; }
private:
  WiFiServer* _server = nullptr;
  WiFiClient _pending;   // accepted while full; adopted next pass into the evicted slot
  bool _battery = false;    // battery: no auto-reconnect, radio off between scheduled tries
  bool _radio_on = false;
  bool _listening = false;
  portal::WifiRetry _retry;
  void radioStart();
  void radioStop();
  void dropClients();
  bool _enabled = false;
  bool _mdns = false;
  char _host[24];
  char _ssid[33] = "";
  char _pass[65] = "";
  uint32_t _next_retry = 0;
};
#endif
