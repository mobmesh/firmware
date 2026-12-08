#pragma once
/*
 * Firmware-side HostPort implementations (from Ratatosk Modem 0.6.1):
 *  - StreamPort: any Arduino Stream (USB CDC), non-blocking via availableForWrite()
 *  - BleNusPort: Nordic UART Service over BLE (nRF52 Bluefruit or ESP32 Bluedroid)
 */
#include <Arduino.h>
#include "core/KissCore.h"
#include "core/TetherCompanion.h"

#ifndef RBM_BLE_RX_SIZE
#define RBM_BLE_RX_SIZE 1024
#endif
#ifndef RBM_BLE_CMD_SIZE
#define RBM_BLE_CMD_SIZE 512
#endif
#ifndef RBM_BLE_MTU
#define RBM_BLE_MTU 247
#endif

class StreamPort : public rbm::HostPort {
  Stream& _s;
  bool (*_present)();
public:
  // present: tells whether a host has the port open (for USB CDC: Serial's
  // bool, i.e. DTR on nRF52 and TinyUSB, USB host seen on ESP32 HWCDC).
  // nullptr = always present.
  explicit StreamPort(Stream& s, bool (*present)() = nullptr) : _s(s), _present(present) {}
  int readSome(uint8_t* buf, int max) override {
    int n = 0;
    while (n < max && _s.available() > 0) {
      int b = _s.read();
      if (b < 0) break;
      buf[n++] = (uint8_t)b;
    }
    return n;
  }
  int writeSome(const uint8_t* buf, int len) override {
    int avail = _s.availableForWrite();
    if (avail <= 0) return 0;
    if (avail > len) avail = len;
    return (int)_s.write(buf, (size_t)avail);
  }
  // Same as the stock modem: USB output is always attempted. A host that
  // never reads is handled by the mux stall timeout.
  bool isReady() override { return true; }
  bool hostPresent() override { return _present ? _present() : true; }
};


// Phones connected over BLE at once, each its own mux link (USB is link 0, BLE slots follow).
#ifndef TETHER_BLE_LINKS
#define TETHER_BLE_LINKS 3
#endif
#if (1 + TETHER_BLE_LINKS) > RBM_MAX_LINKS
#error "RBM_MAX_LINKS must be at least 1 + TETHER_BLE_LINKS"
#endif

// BLE Nordic UART Service, one port per connection slot. RX (phone -> radio) arrives in the
// BLE stack task and goes into the slot's single-producer ring; TX (radio -> phone) is sent to
// that slot's connection only, as notifications of at most MTU-3 bytes, only while the stack
// has a free buffer, so loop() never blocks.
// Advertising and connection timing, chosen by the power mode (TetherPower.h).
struct BleTiming {
  uint16_t adv_fast_ms;       // advertising interval right after boot or disconnect
  uint16_t adv_slow_ms;       // interval after the fast window
  uint32_t fast_window_ms;    // 0 = stay fast
  uint16_t conn_min_ms;       // requested connection interval
  uint16_t conn_max_ms;
  uint16_t conn_latency;      // connection events the tether may skip
};

// Each new connection runs at mains timing for this long so its setup round trips are quick, then the mode's timing applies.
static const uint32_t BLE_SETUP_FAST_MS = 10000;
static const uint16_t BLE_SETUP_MIN_MS = 15, BLE_SETUP_MAX_MS = 30;
inline bool bleSetupIsFast(const BleTiming& t) { return t.conn_min_ms <= BLE_SETUP_MIN_MS && t.conn_latency == 0; }

class BleNusPort : public rbm::HostPort {
public:
  // Starts the stack for n slots (ports[i] = slot i). name: advertised name ("MobMesh 1A2B 📡");
  // mark: manufacturer data (classMark). No pairing. Returns the slots granted: n, or 1 when the
  // nRF52 SoftDevice RAM is short.
  static int beginAll(BleNusPort* ports, int n, const char* name, const uint8_t* mark, uint8_t mark_len, const BleTiming& timing);
  static void setTiming(const BleTiming& timing);
  // Quiet while a USB host is in use: ESP32 powers BLE down, nRF52 stops advertising. Connected phones stay.
  static void setQuiet(bool quiet);
  static uint32_t powerCycles();
  static void loopAll();   // advertising while a slot is free, watchdog, fast-to-slow switch
  // Standard BLE Battery Service (0x180F): every subscribed phone gets it. No KISS command. pct 0-100.
  static void setBattery(uint8_t pct);
  static int slots();            // slots granted at begin
  static int connectedCount();

  int readSome(uint8_t* buf, int max) override;   // KISS bytes only
  // KISS output: tracks frame edges so a companion reply never lands inside a KISS frame.
  int writeSome(const uint8_t* buf, int len) override {
    int w = writeRaw(buf, len);
    if (w > 0) _out_edge.feed(buf, (uint16_t)w);
    return w;
  }
  bool isReady() override;                         // false for a link that has only spoken companion

  // Each write picks its protocol: KISS, or a MeshCore companion command (TetherCompanion.h). Android shares one
  // link between apps on the same phone, so one connection can carry both.
  bool companion() const { return _seen_comp; }
  void resetProtocol() { _seen_kiss = false; _seen_comp = false; _in_edge.reset(); _out_edge.reset(); }
  bool notifyOn();                                 // connected and this phone enabled TX notifications
  int readFrame(uint8_t* buf, int max);            // next whole companion command (one write), 0 when none
  // Companion: one frame in one notification, never inside a KISS frame. 1 sent, 0 busy (try later), -1 never fits.
  int writeFrame(const uint8_t* d, uint16_t len) {
    if (!notifyOn() || _out_edge.open) return 0;
    if (rbm::notifyChunk(mtu(), len) < len) return -1;
    return writeRaw(d, len) == len ? 1 : 0;
  }

  bool isConnected() const;
  uint16_t mtu() const;
  uint8_t slot() const { return _slot; }

  // called from BLE callbacks
  void onRx(const uint8_t* data, uint16_t len);
  uint32_t rxDropped() const { return _rx_dropped; }

  // BLE stack side of onRx: KISS bytes go in as they come; a companion command goes in whole as [len lo][len hi][bytes].
  bool rxAccept(const uint8_t* d, uint16_t len) {
    if (len == 0) return true;
    if (!tether::companionWrite(_in_edge, d, len)) {
      _seen_kiss = true;
      _in_edge.feed(d, len);
      return _rx.pushSome(d, len) == len;
    }
    _seen_comp = true;
    if (_crx.freeSpace() < (uint16_t)(len + 2)) return false;
    uint8_t h[2] = { (uint8_t)len, (uint8_t)(len >> 8) };
    return _crx.push(h, 2) && _crx.push(d, len);
  }
  // Loop side: pops one length-prefixed companion command.
  int popFrame(uint8_t* buf, int max) {
    if (_crx.used() < 2) return 0;
    int lo = _crx.popByte(), hi = _crx.popByte();
    int n = lo | (hi << 8), got = 0;
    for (int k = 0; k < n; k++) { int b = _crx.popByte(); if (b < 0) break; if (got < max) buf[got++] = (uint8_t)b; }
    return got;
  }
  int writeRaw(const uint8_t* buf, int len);       // one notification, no frame tracking
  volatile bool _seen_kiss = false;
  volatile bool _seen_comp = false;
  tether::KissEdge _in_edge;    // BLE side only
  tether::KissEdge _out_edge;   // loop side only

  rbm::ByteRing<RBM_BLE_RX_SIZE> _rx;
  rbm::ByteRing<RBM_BLE_CMD_SIZE> _crx;
  volatile uint32_t _rx_dropped = 0;
  uint8_t _slot = 0;
};
