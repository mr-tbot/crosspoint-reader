#pragma once

// Murphy M3: OK (GPIO0) is also power, and the board has no Back key. With the
// shared-pin input style a click is OK and a hold is power; a hold released
// before the sleep hold fires is Back. Pure logic, fed once per input update
// from InputManager's edges, so it is host-tested (test/small_panel_settings).
struct SharedKeyBack {
  bool seenUp = false;  // the key was up at some point since boot
  bool hold = false;    // the current power hold began after that, alone

  // powerPressed / powerReleased: the logical power edges of this update (power
  // asserts once the key has been held 400 ms). otherPressed / otherHeld: Up or
  // Down. physicallyDown: the key's pin. Returns true on the update whose release
  // is Back.
  bool update(const bool powerPressed, const bool powerReleased, const bool otherPressed, const bool otherHeld,
              const bool physicallyDown) {
    // Up or Down during the hold makes it a combination (OK + Down is the
    // screenshot), not Back.
    if (otherPressed) hold = false;
    const bool back = hold && powerReleased;
    if (powerReleased) hold = false;
    // The hold that woke the board does not count: the key must have been seen up.
    if (powerPressed) hold = seenUp && !otherHeld;
    if (!physicallyDown) seenUp = true;
    return back;
  }
};
