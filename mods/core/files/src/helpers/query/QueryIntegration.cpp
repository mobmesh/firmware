#include <helpers/CoreIntegration.h>
#include "QueryCore.h"

#include <string.h>

// The last `q` reply, so `qr` can resend it after a loss without running anything again.
static char last_reply[QUERY_REPLY_MAX];

static void runOne(char* command, char* out, void* ctx) {
  modRunCli(*(uint32_t*)ctx, command, out);
}

bool coreQueryCli(const ModCliContext& context, char* command, char* reply) {
  if (strcmp(command, "qr") == 0) {
    strcpy(reply, last_reply[0] ? last_reply : "?");
    return true;
  }
  if (strncmp(command, "q ", 2) != 0) return false;
  uint32_t ts = context.sender_timestamp;
  queryRun(command + 2, reply, QUERY_REPLY_MAX, runOne, &ts);
  strncpy(last_reply, reply, sizeof(last_reply) - 1);
  last_reply[sizeof(last_reply) - 1] = 0;
  return true;
}
