#pragma once

#include <helpers/ModHooks.h>

void trySetLoop();
uint32_t trySetSleepDeadlineMs();
bool trySetHandleCli(const ModCliContext& context, char* command, char* reply);
