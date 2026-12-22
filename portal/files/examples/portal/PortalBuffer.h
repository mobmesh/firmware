#pragma once
// MobMesh portal: the rolling buffer's RAM ring and, on ESP32 without PSRAM, its flash log (Arduino side).
#include <stdint.h>
#include "core/RollingBuffer.h"

namespace portal {

void bufferBegin();                       // allocates the ring, rebuilds the flash log's index, removes old-format segments
RollingBuffer& buffer();
BufferInfo bufferInfo();                  // the RAM ring and the flash log together, as GetBufferInfo answers
// ReadBuffer: records from since on, from the flash log where older than the RAM ring holds.
uint16_t bufferRead(uint32_t since, uint8_t* out, uint16_t max_bytes, uint16_t* out_len, uint32_t* next);
uint32_t bufferMsUntilDue(uint32_t now);  // until bufferLoop has records to look at; 0xFFFFFFFF with none unsaved
void bufferLoop();                        // writes unsaved records to the flash log a sector at a time (ESP32 without PSRAM)
uint32_t bufferEpoch();                   // wall clock from SetTime, 0 until set
void bufferSetEpoch(uint32_t epoch);
uint32_t bufferRecord(uint8_t port, int8_t snr, int8_t rssi, const uint8_t* pkt, uint16_t len);   // its seq, 0 when not buffered

}  // namespace portal
