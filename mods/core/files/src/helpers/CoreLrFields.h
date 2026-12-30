#pragma once

#include <RadioLib.h>

// LRxxxx keeps its cached LoRa settings protected even under RADIOLIB_GODMODE; member pointers named through a subclass reach them.
struct CoreLr : LRxxxx {
  template <typename T> static T& at(LRxxxx& r, T LRxxxx::* m) { return r.*m; }
  static uint8_t& sf(LRxxxx& r)   { return at(r, &CoreLr::spreadingFactor); }
  static uint8_t& bw(LRxxxx& r)   { return at(r, &CoreLr::bandwidth); }
  static float& khz(LRxxxx& r)    { return at(r, &CoreLr::bandwidthKhz); }
  static uint8_t& cr(LRxxxx& r)   { return at(r, &CoreLr::codingRate); }
  static uint8_t& ldro(LRxxxx& r) { return at(r, &CoreLr::ldrOptimize); }
  static uint16_t& pre(LRxxxx& r) { return at(r, &CoreLr::preambleLengthLoRa); }
  static uint8_t& hdr(LRxxxx& r)  { return at(r, &CoreLr::headerType); }
  static size_t& len(LRxxxx& r)   { return at(r, &CoreLr::implicitLen); }
  static uint8_t& crc(LRxxxx& r)  { return at(r, &CoreLr::crcTypeLoRa); }
  static bool& iq(LRxxxx& r)      { return at(r, &CoreLr::invertIQEnabled); }
  static float& freq(LRxxxx& r)   { return at(r, &CoreLr::freqMHz); }
  static uint32_t& tcxo(LRxxxx& r)   { return at(r, &CoreLr::tcxoDelay); }   // TCXO delay in microseconds
};
