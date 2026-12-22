#pragma once
// MobMesh portal button gestures (host-tested): hold 3 s powers off where the board wakes on its button; 3 quick presses then a 10 s hold clears the owner key.
#include <cstdint>

namespace portal {

enum class ButtonAction : uint8_t { None, PowerOff, OwnerReset };

struct ButtonGesture {
  static const uint32_t POWER_OFF_HOLD_MS = 3000;
  static const uint32_t OWNER_RESET_HOLD_MS = 10000;
  static const uint32_t TAP_GAP_MS = 600;
  static const uint8_t OWNER_RESET_TAPS = 3;

  bool power_off_enabled = false;
  bool armed = false;
  bool down = false;
  bool fired = false;
  uint8_t taps = 0;
  uint32_t down_at = 0;
  uint32_t up_at = 0;

  // Feed the button level each loop; returns an action once per press.
  ButtonAction update(bool pressed, uint32_t now) {
    if (!pressed) {
      if (down) up_at = now;
      armed = true;
      down = false;
      fired = false;
      return ButtonAction::None;
    }
    if (!armed) return ButtonAction::None;
    if (!down) {
      down = true;
      down_at = now;
      taps = (taps > 0 && (uint32_t)(now - up_at) <= TAP_GAP_MS) ? (uint8_t)(taps + 1) : 1;
      return ButtonAction::None;
    }
    if (fired) return ButtonAction::None;
    uint32_t held = now - down_at;
    if (taps >= OWNER_RESET_TAPS) {
      if (held >= OWNER_RESET_HOLD_MS) { fired = true; taps = 0; return ButtonAction::OwnerReset; }
    } else if (power_off_enabled && held >= POWER_OFF_HOLD_MS) {
      fired = true;
      taps = 0;
      return ButtonAction::PowerOff;
    }
    return ButtonAction::None;
  }

  static const uint32_t HELD_POLL_MS = 20;   // while held, release and hold times are read by polling

  // Milliseconds until update() must run again with no new press: a press itself wakes the loop.
  uint32_t msUntilDue() const { return down ? HELD_POLL_MS : 0xFFFFFFFFu; }
};

}  // namespace portal
