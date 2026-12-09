#pragma once
// MobMesh portal buzzer: Find my portal beeps and button chirps; compiled where the target sets PORTAL_BUZZER and the board has PIN_BUZZER.
#include <Arduino.h>

namespace portal_buzzer {

#if defined(PORTAL_BUZZER) && defined(PIN_BUZZER)
static const uint16_t FIND_HZ = 2700;
static const uint32_t FIND_ON_MS = 150;
static const uint32_t FIND_PERIOD_MS = 500;
static uint32_t find_until = 0;
static uint32_t next_beep = 0;

inline bool available() { return true; }

inline void power(bool on) {
#ifdef PIN_BUZZER_EN
  digitalWrite(PIN_BUZZER_EN, on ? HIGH : LOW);
#endif
  if (!on) { noTone(PIN_BUZZER); digitalWrite(PIN_BUZZER, LOW); }   // low when idle: a high pin draws current
}

inline void begin() {
#ifdef PIN_BUZZER_EN
  pinMode(PIN_BUZZER_EN, OUTPUT);
#endif
  pinMode(PIN_BUZZER, OUTPUT);
  power(false);
}

// Blocking short tone sequence for button feedback.
inline void chirp(const uint16_t* hz, uint8_t n, uint16_t ms) {
  power(true);
  for (uint8_t i = 0; i < n; i++) { tone(PIN_BUZZER, hz[i], ms); delay(ms + 30); }
  power(false);
}

inline void powerOffChirp() { const uint16_t s[] = {2400, 1600}; chirp(s, 2, 120); }
inline void ownerResetChirp() { const uint16_t s[] = {2700, 2700, 2700}; chirp(s, 3, 80); }

// Find my portal: beep for the given seconds; 0 stops.
inline void find(uint8_t seconds) {
  if (seconds == 0) { find_until = 0; power(false); return; }
  find_until = millis() + seconds * 1000UL;
  next_beep = millis();
  power(true);
}

inline bool busy() { return find_until != 0; }

inline void loop() {
  if (!find_until) return;
  uint32_t now = millis();
  if ((int32_t)(now - find_until) >= 0) { find_until = 0; power(false); return; }
  if ((int32_t)(now - next_beep) >= 0) { tone(PIN_BUZZER, FIND_HZ, FIND_ON_MS); next_beep = now + FIND_PERIOD_MS; }
}
#else
inline bool available() { return false; }
inline void begin() {}
inline void powerOffChirp() {}
inline void ownerResetChirp() {}
inline void find(uint8_t) {}
inline bool busy() { return false; }
inline void loop() {}
#endif

}  // namespace portal_buzzer
