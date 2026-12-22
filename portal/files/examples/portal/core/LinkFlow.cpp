#include "LinkFlow.h"

namespace portal {

int idlestSlot(const uint32_t* last_ms, int n, uint32_t now_ms) {
  int best = -1;
  uint32_t best_idle = 0;
  for (int i = 0; i < n; i++) {
    const uint32_t idle = now_ms - last_ms[i];
    if (best < 0 || idle > best_idle) { best = i; best_idle = idle; }
  }
  return best;
}

}  // namespace portal
