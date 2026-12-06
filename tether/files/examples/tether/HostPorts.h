#pragma once
/*
 * Firmware-side HostPort implementations (from Ratatosk Modem 0.6.1):
 *  - StreamPort: any Arduino Stream (USB CDC), non-blocking via availableForWrite()
 *  - BleNusPort: Nordic UART Service over BLE (nRF52 Bluefruit or ESP32 Bluedroid)
 */
#include <Arduino.h>
#include "core/KissCore.h"

#ifndef RBM_BLE_RX_SIZE
#define RBM_BLE_RX_SIZE 1024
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

class BleNusPort : public rbm::HostPort {
public:
  // Starts the stack for n slots (ports[i] = slot i). name: advertised name ("MobMesh-Modem-1A2B");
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

  int readSome(uint8_t* buf, int max) override;
  int writeSome(const uint8_t* buf, int len) override;
  bool isReady() override;

  bool isConnected() const;
  uint16_t mtu() const;
  uint8_t slot() const { return _slot; }

  // called from BLE callbacks
  void onRx(const uint8_t* data, uint16_t len);
  uint32_t rxDropped() const { return _rx_dropped; }

  rbm::ByteRing<RBM_BLE_RX_SIZE> _rx;
  volatile uint32_t _rx_dropped = 0;
  uint8_t _slot = 0;
};
