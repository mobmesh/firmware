#pragma once
// MobMesh portal: the rolling buffer's RAM ring and its flash segments (Arduino side).
#include <stdint.h>
#include "core/RollingBuffer.h"

namespace portal {

void bufferBegin();                       // allocates the ring and loads saved segments
RollingBuffer& buffer();
uint32_t bufferEpoch();                   // wall clock from SetTime, 0 until set
void bufferSetEpoch(uint32_t epoch);
void bufferLoop(bool battery);            // flushes unsaved records in batches
uint32_t bufferRecord(uint8_t port, int8_t snr, int8_t rssi, const uint8_t* pkt, uint16_t len);   // its seq, 0 when not buffered

}  // namespace portal
