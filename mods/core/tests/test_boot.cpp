// Boot-time guard: the first-sleep gate survives the millis() wrap.
#include <helpers/ModIdle.h>

#include <stdio.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int arduino_irq_off;
bool arduino_irq_masked;
unsigned long fake_millis;
bool modIdleRestAllowed() { return true; }

int main() {
  // First sleep: refused before the delay, allowed after, and still allowed across the signed and unsigned wraps.
  const uint32_t after = 120000;
  CHECK(!modFirstSleepPassed(0, after) && !modFirstSleepPassed(after - 1, after));
  CHECK(modFirstSleepPassed(after, after));
  const uint32_t later[] = {2147483648UL + 130000UL, 2147483648UL + 120000UL, 4294967295UL, 5, 119999};
  for (uint32_t now : later) CHECK(modFirstSleepPassed(now, after));

  if (failures) { printf("%d failed\n", failures); return 1; }
  printf("ok\n");
  return 0;
}
