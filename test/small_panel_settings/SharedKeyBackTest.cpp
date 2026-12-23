// Murphy M3 OK/power key (lib/hal/SharedKeyBack.h): a power hold released before
// the sleep hold is Back, except the hold that woke the board and a hold that
// became a combination with Up or Down (OK + Down is the screenshot).
#include <gtest/gtest.h>

#include "SharedKeyBack.h"

namespace {
struct Key {
  SharedKeyBack logic;
  // One input update: edges and levels as InputManager reports them.
  bool step(bool powerPressed, bool powerReleased, bool otherPressed = false, bool otherHeld = false,
            bool physicallyDown = false) {
    return logic.update(powerPressed, powerReleased, otherPressed, otherHeld, physicallyDown);
  }
};
}  // namespace

TEST(SharedKeyBack, HoldReleasedIsBack) {
  Key k;
  EXPECT_FALSE(k.step(false, false));                // key up since boot
  EXPECT_FALSE(k.step(false, false, false, false, true));  // pressed (click window)
  EXPECT_FALSE(k.step(true, false, false, false, true));   // 400 ms: power asserts
  EXPECT_TRUE(k.step(false, true));                  // released before the sleep hold: Back
  EXPECT_FALSE(k.step(false, false));                // once
}

TEST(SharedKeyBack, WakeHoldIsNotBack) {
  Key k;
  // The key is still down from the wake: power asserts before it was ever seen up.
  EXPECT_FALSE(k.step(true, false, false, false, true));
  EXPECT_FALSE(k.step(false, true));
  // The next hold counts.
  EXPECT_FALSE(k.step(true, false, false, false, true));
  EXPECT_TRUE(k.step(false, true));
}

TEST(SharedKeyBack, ScreenshotComboIsNotBack) {
  Key k;
  k.step(false, false);
  // OK held past 400 ms, then Down: the screenshot combination.
  EXPECT_FALSE(k.step(true, false, false, false, true));
  EXPECT_FALSE(k.step(false, false, true, true, true));
  EXPECT_FALSE(k.step(false, false, false, false, true));  // Down released, OK still held
  EXPECT_FALSE(k.step(false, true));                       // OK released: no Back
  // Down first, then OK held: power asserts with Down already held.
  EXPECT_FALSE(k.step(false, false, true, true, false));
  EXPECT_FALSE(k.step(true, false, false, true, true));
  EXPECT_FALSE(k.step(false, true, false, true));
  // A plain hold afterwards is Back again.
  EXPECT_FALSE(k.step(true, false, false, false, true));
  EXPECT_TRUE(k.step(false, true));
}

TEST(SharedKeyBack, UpDuringHoldCancelsBack) {
  Key k;
  k.step(false, false);
  EXPECT_FALSE(k.step(true, false, false, false, true));
  EXPECT_FALSE(k.step(false, false, true, true, true));  // Up pressed mid-hold
  EXPECT_FALSE(k.step(false, true));
}
