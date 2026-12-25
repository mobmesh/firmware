#pragma once

// Host stand-in: interrupts are never taken, so the critical section only counts its entries and tracks the mask.
extern int arduino_irq_off;      // noInterrupts() calls so far
extern bool arduino_irq_masked;
inline void noInterrupts() { arduino_irq_off++; arduino_irq_masked = true; }
inline void interrupts() { arduino_irq_masked = false; }
extern unsigned long fake_millis;
inline unsigned long millis() { return fake_millis; }
inline void delay(unsigned long ms) { fake_millis += ms; }   // host time moves only when the code waits
inline void delayMicroseconds(unsigned int) {}
