#pragma once

#include <helpers/ModHooks.h>

void mediaMeshLoop();
bool mediaMeshIdleSleep();
bool mediaMeshUlpHop();
bool mediaMeshIdleRestAllowed();
bool mediaMeshHandleCli(const ModCliContext& context, char* command, char* reply);
size_t mediaMeshDiscoverTrailer(uint8_t request_flags, uint8_t* out);   // 0 unless asked and the second channel is on
