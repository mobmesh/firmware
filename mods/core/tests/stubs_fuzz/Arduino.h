#pragma once

// Host stand-in: the interrupt flag is a model, so the fuzz can defer an interrupt raised inside a critical section.
extern int arduino_irq_off;      // noInterrupts() calls so far
extern bool arduino_irq_masked;
extern void fuzz_irq_changed();
inline void noInterrupts() { arduino_irq_off++; arduino_irq_masked = true; fuzz_irq_changed(); }
inline void interrupts() { arduino_irq_masked = false; fuzz_irq_changed(); }
extern unsigned long fake_millis;
inline unsigned long millis() { return fake_millis; }
