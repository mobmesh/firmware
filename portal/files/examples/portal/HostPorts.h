#pragma once
/*
 * Firmware-side HostPort implementations (from Ratatosk Modem 0.6.1):
 *  - StreamPort: any Arduino Stream (USB CDC), non-blocking via availableForWrite()
 *  - BlePort: one BLE connection slot (nRF52 Bluefruit or ESP32 Bluedroid), KISS and companion services
 */
#include <Arduino.h>
#include "core/KissCore.h"
#include "core/PortalCompanion.h"
#include "core/BleTiming.h"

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
  bool (*_ready)();
  uint32_t _written = 0;
public:
  // present: whether a host has the port open (Serial's bool: DTR on nRF52 and TinyUSB, USB host seen on ESP32 HWCDC); nullptr = always.
  // ready: whether output is worth queuing at all (ESP32: a host enumerates the port); nullptr = always.
  explicit StreamPort(Stream& s, bool (*present)() = nullptr, bool (*ready)() = nullptr) : _s(s), _present(present), _ready(ready) {}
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
    const int n = (int)_s.write(buf, (size_t)avail);
    _written += (uint32_t)n;
    return n;
  }
  uint32_t written() const { return _written; }   // bytes handed to the stream so far
  // As the stock modem, output is attempted whenever ready() allows; a host that never reads is handled by the mux stall timeout.
  bool isReady() override { return _ready ? _ready() : true; }
  bool hostPresent() override { return _present ? _present() : true; }
};


// Phones connected over BLE at once, each its own mux link (USB is link 0, BLE slots follow).
#ifndef PORTAL_BLE_LINKS
#define PORTAL_BLE_LINKS 3
#endif
#if (1 + PORTAL_BLE_LINKS) > RBM_MAX_LINKS
#error "RBM_MAX_LINKS must be at least 1 + PORTAL_BLE_LINKS"
#endif

// BLE, one port per connection slot. Two services on each connection: KISS (its own UUIDs, KissCore.h) carries the mux
// link, NUS carries MeshCore companion commands (PortalCompanion.h). RX arrives in the BLE stack task and goes into the
// slot's single-producer rings; TX goes to that slot's connection only, as notifications of at most MTU-3 bytes, only
// while the stack has a free buffer, so loop() never blocks.

// Each new connection runs at mains timing for this long so its setup round trips are quick, then the mode's timing applies.
static const uint32_t BLE_SETUP_FAST_MS = 10000;
static const uint16_t BLE_SETUP_MIN_MS = 15, BLE_SETUP_MAX_MS = 30;
inline bool bleSetupIsFast(const BleTiming& t) { return t.conn_min_ms <= BLE_SETUP_MIN_MS && t.conn_latency == 0; }

// Wakes the main loop early from its battery-mode wait; safe from any task, not from an ISR. Defined in main.cpp.
void portalWake();

class BlePort : public rbm::HostPort {
public:
  enum Chan : uint8_t { KISS = 0, COMP = 1 };   // which service a write arrived on or a notification goes to

  // Starts the stack for n slots (ports[i] = slot i). name: advertised name ("MobMesh 1A2B 📡");
  // mark: manufacturer data (classMark). No pairing. Returns the slots granted: n, or 1 when the
  // nRF52 SoftDevice RAM is short.
  static int beginAll(BlePort* ports, int n, const char* name, const uint8_t* mark, uint8_t mark_len, const BleTiming& timing);
  static void setTiming(const BleTiming& timing);
  static void setMark(const uint8_t* mark, uint8_t mark_len);   // new advertised manufacturer data, live at once
  // Quiet while a USB host is in use: ESP32 powers BLE down, nRF52 stops advertising. Connected phones stay.
  static void setQuiet(bool quiet);
  static uint32_t powerCycles();
  static void loopAll();   // advertising while a slot is free, watchdog, fast-to-slow switch
  static uint32_t msUntilDue(uint32_t now);   // until loopAll next has timed work: an advertising step, a setup window's end, the watchdog
  // Standard BLE Battery Service (0x180F): every subscribed phone gets it. No KISS command. pct 0-100.
  static void setBattery(uint8_t pct);
  static int slots();            // slots granted at begin
  static int connectedCount();

  // KISS (mux link): bytes on the KISS service; ready while this phone has KISS TX notifications on.
  int readSome(uint8_t* buf, int max) override;
  int writeSome(const uint8_t* buf, int len) override { return writeRaw(KISS, buf, len); }
  bool isReady() override { return notifyOn(KISS); }

  // Companion: one command per NUS write; a client is live while it has NUS TX notifications on.
  bool companion() { return notifyOn(COMP); }
  int readFrame(uint8_t* buf, int max);            // next whole companion command, 0 when none
  // One reply in one notification. 1 sent, 0 busy (try later), -1 never fits.
  int writeFrame(const uint8_t* d, uint16_t len) {
    if (!notifyOn(COMP)) return 0;
    if (rbm::notifyChunk(mtu(), len) < len) return -1;
    return writeRaw(COMP, d, len) == len ? 1 : 0;
  }

  bool isConnected() const;
  void disconnect();                               // ends this phone's connection (DropLink); the slot frees on the stack's disconnect event
  bool notifyOn(Chan c);                           // connected and this phone enabled notifications on c's TX
  uint16_t mtu() const;
  uint8_t slot() const { return _slot; }

  // called from BLE callbacks
  void onRx(Chan c, const uint8_t* data, uint16_t len);
  uint32_t rxDropped() const { return _rx_dropped; }

  // BLE stack side of onRx: KISS bytes go in as they come; a companion command goes in whole as [len lo][len hi][bytes].
  bool rxAccept(Chan c, const uint8_t* d, uint16_t len) {
    if (len == 0) return true;
    if (c == KISS) return _rx.pushSome(d, len) == len;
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
  int writeRaw(Chan c, const uint8_t* buf, int len);   // one notification on c's TX

  rbm::ByteRing<RBM_BLE_RX_SIZE> _rx;
  rbm::ByteRing<RBM_BLE_CMD_SIZE> _crx;
  volatile uint32_t _rx_dropped = 0;
  uint8_t _slot = 0;
};
