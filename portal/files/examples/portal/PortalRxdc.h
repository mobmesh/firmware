#pragma once
// Portal RX duty cycle (Battery mode, SX1262 and LR1110) and FEM gate (KCT8103L: ULP on ESP32-S3, PPI on nRF52); wired into ModHooks.cpp by portal/patches/0004.
#include <stddef.h>
#include <stdint.h>
#include <helpers/ModHooks.h>
#include "core/PortalRxdc.h"

int16_t portalRxdcRxMode(ModRxEvent event, PhysicalLayer* radio);   // the rx_mode owner
void portalRxdcAgcReset();
void portalRxdcPacketWaiting();                                      // DIO1 high: an armed cycle stops before the packet is read
bool portalRxdcAvailable();                                          // compiled in and an SX1262 or LR1110
uint8_t portalRxdcFlagsKnown();                                      // SetRxDutyCycle flags this radio takes (LR11x0: no false-preamble timeout)
bool portalRxdcFemAvailable();                                       // FEM gate compiled in (MOBMESH_HAS_FEM_LNA and a CTX pin)
void portalRxdcConfigure(uint8_t mode, uint8_t flags);              // saved mode and flags, at boot and on SetRxDutyCycle
void portalRxdcSetHolds(uint8_t holds);                              // once per loop pass
bool portalRxdcArmed();                                              // the radio is duty-cycling now
bool portalRxdcTakeReset();                                          // true once when a stuck BUSY needs the radio reset and set up again (LR1110)
bool portalRxdcAsleep();                                             // the radio sleeps: no SPI until it wakes
uint32_t portalRxdcMsUntilDue(uint32_t now_ms);                     // until the engine has timed work; 0 = every pass
void portalRxdcSleep();                                              // the loop is about to block
void portalRxdcWake();                                               // the loop is running again
void portalRxdcStatus(portal::RxdcStatus* out);
void portalRxdcFemDebug(char* out, size_t cap);                     // GetDebug text: ULP gate counters since boot, never reset

