#pragma once

#include <stdint.h>
#include <RadioLib.h>

// LoRa time on air in microseconds from an SX126x's cached settings, filled exactly as RadioLib's SX126x::getTimeOnAir fills it for LoRa; no SPI.
inline uint32_t coreSx126xAirtimeUs(SX126x& r, size_t len) {
  uint8_t cr = r.codingRate;
  if (cr < 5) {
    cr = cr + 4;
  } else if (cr == 7) {
    cr = cr + 1;
  }
  DataRate_t dr = {};
  PacketConfig_t pc = {};
  dr.lora.codingRate = cr;
  dr.lora.spreadingFactor = r.spreadingFactor;
  dr.lora.bandwidth = r.bandwidthKhz;
  pc.lora.preambleLength = r.preambleLengthLoRa;
  pc.lora.crcEnabled = (bool)r.crcTypeLoRa;
  pc.lora.implicitHeader = r.headerType == RADIOLIB_SX126X_LORA_HEADER_IMPLICIT;
  pc.lora.ldrOptimize = (bool)r.ldrOptimize;
  return (uint32_t)r.calculateTimeOnAir(RADIOLIB_MODEM_LORA, dr, pc, len);
}

// A RadioLib airtime, with a status code (a negative int16 converted to RadioLibTime_t) read as 0.
inline uint32_t coreAirtimeChecked(RadioLibTime_t t) {
  return t >= (RadioLibTime_t)(int32_t)INT16_MIN ? 0 : (uint32_t)t;
}
