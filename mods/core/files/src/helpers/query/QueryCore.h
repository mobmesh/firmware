#pragma once

#include <stddef.h>

// Separates values in a reply.
#define QUERY_SEP '\x1F'
// Starts the paging marker: the 1-based item to resend from.
#define QUERY_MORE '\x1E'
// Reply text budget: 160 bytes less the 3-byte reflected tag and the NUL.
#define QUERY_REPLY_MAX 156
#define QUERY_MAX_ITEMS 16

// True for commands `q` may run: every `get`, plus named read-only commands.
bool queryAllowed(const char* command);

// Applies one filter (`N`, `k=`, `LN`, `~text`, `#`) to text in place; false for an unknown filter.
bool queryFilter(char* text, const char* filter);

// Drops upstream's leading "> " and surrounding blanks, in place.
void queryTrim(char* text);

// Runs a `q` request (the text after "q "); run(cmd, out) executes one command into a 161-byte buffer.
void queryRun(char* items, char* reply, size_t reply_max, void (*run)(char* command, char* out, void* ctx), void* ctx);
