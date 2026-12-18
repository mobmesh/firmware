#pragma once

#include <stddef.h>
#include <stdint.h>
#include <helpers/ModHooks.h>

bool queryHandleCli(const ModCliContext& context, char* command, char* reply);
