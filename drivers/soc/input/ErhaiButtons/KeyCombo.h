// SPDX-License-Identifier: BSD-2-Clause-Patent
// Screenshot chord (power + the volume key adjacent to it from board.toml [input] near_volume_bit), recognized on the
// debounced physical keys before any orientation volume mapping or PowerKey short-press action while Sm8750Policy holds
// the power key. Timing follows Android's KeyCombinationManager
// (services/core/java/com/android/server/policy/KeyCombinationManager.java, COMBINE_KEY_DELAY_MILLIS = 150): only when
// the near volume key goes down first is its report held back, for at most 150 ms; power within that window pairs the
// chord, an earlier release emits a volume tap, and reaching 150 ms reports the held volume key. Power first (held back
// by PowerKey) pairs when the near key follows within 150 ms. The far volume key is never delayed, and any press of it
// cancels an unfinished chord (no three-key trigger). A paired chord held to kLongPressMs (1500 ms) leaves the long
// press to PowerKey instead of taking a screenshot.
#ifndef ERHAI_BUTTONS_KEY_COMBO_H
#define ERHAI_BUTTONS_KEY_COMBO_H
#include <stdint.h>
#include <ErhaiInputBoard.h>
#include "HidReports.h"
#include "PowerKey.h"

#ifndef ERHAI_INPUT_NEAR_VOLUME_BIT
#define ERHAI_INPUT_NEAR_VOLUME_BIT 0u
#endif

namespace erhaibuttons {

static_assert(ERHAI_INPUT_NEAR_VOLUME_BIT == 0u || ERHAI_INPUT_NEAR_VOLUME_BIT == kKeyVolumeUp ||
              ERHAI_INPUT_NEAR_VOLUME_BIT == kKeyVolumeDown,
              "ERHAI_INPUT_NEAR_VOLUME_BIT must be 0, kKeyVolumeUp or kKeyVolumeDown");

constexpr uint32_t kCombineKeyDelayMs = 150;   // Android KeyCombinationManager.COMBINE_KEY_DELAY_MILLIS
constexpr uint8_t kKeyNearVolume = uint8_t(ERHAI_INPUT_NEAR_VOLUME_BIT);
constexpr uint8_t kKeyFarVolume = kKeyNearVolume ? uint8_t((kKeyVolumeUp | kKeyVolumeDown) & ~kKeyNearVolume) : 0;
constexpr uint8_t kScreenshotKeys = kKeyNearVolume ? uint8_t(kKeyPower | kKeyNearVolume) : 0;

struct ComboStep {
  uint8_t keys = 0;         // debounced keys left for HID volume reporting and PowerKey
  bool pulseNear = false;   // near key released before kCombineKeyDelayMs without pairing: emit a down-up report
  bool screenshot = false;  // short-press chord completed: notify user space once
  bool takePower = false;   // chord owns the power key press: reset PowerKey instead of asking Sm8750Policy
};

class KeyCombo {
 public:
  ComboStep update(uint8_t down, bool powerHeld, uint64_t ms)
  {
    down &= kKeysAll;
    ComboStep out{down, false, false, false};
    if (!powerHeld || !kKeyNearVolume) {
      reset();
      return out;
    }
    const uint64_t dt = ms >= since_ ? ms - since_ : 0;

    switch (state_) {
    case State::idle:
      return enterFromIdle(down, ms);

    case State::waitPower:
      if (down & kKeyFarVolume) {
        state_ = State::blocked;
        out.pulseNear = !(down & kKeyNearVolume);
      } else if ((down & kScreenshotKeys) == kScreenshotKeys && dt <= kCombineKeyDelayMs) {
        state_ = State::matched;
        powerSince_ = ms;
        out.keys = uint8_t(down & ~kKeyNearVolume);
      } else if (!(down & kKeyNearVolume)) {
        out.pulseNear = true;
        state_ = down == kKeyPower ? (since_ = ms, State::waitNear) : (down ? State::blocked : State::idle);
      } else if (dt >= kCombineKeyDelayMs) {
        state_ = State::blocked;
      } else {
        out.keys = uint8_t(down & ~kKeyNearVolume);
      }
      return out;

    case State::waitNear:
      if (down & kKeyFarVolume) state_ = State::blocked;
      else if (!(down & kKeyPower)) return down == kKeyNearVolume ? enterFromIdle(down, ms) : (state_ = down ? State::blocked : State::idle, out);
      else if ((down & kScreenshotKeys) == kScreenshotKeys && dt <= kCombineKeyDelayMs) {
        state_ = State::matched;
        powerSince_ = since_;
        out.keys = uint8_t(down & ~kKeyNearVolume);
      } else if (dt >= kCombineKeyDelayMs) state_ = State::blocked;
      return out;

    case State::matched:
      if (down & kKeyFarVolume) {
        state_ = State::blocked;
      } else if ((down & kScreenshotKeys) == kScreenshotKeys) {
        if (ms >= powerSince_ && ms - powerSince_ >= kLongPressMs) state_ = State::longHold;
        out.keys = uint8_t(down & ~kKeyNearVolume);
      } else {
        state_ = down ? State::consumed : State::idle;
        out.keys = uint8_t(down & ~kScreenshotKeys);
        out.screenshot = out.takePower = true;
        ++screenshots_;
      }
      return out;

    case State::longHold:
    case State::consumed:
      if (!down) state_ = State::idle;
      else out.keys = uint8_t(down & ~(state_ == State::consumed ? kScreenshotKeys : kKeyNearVolume));
      return out;

    case State::blocked:
      if (!down) state_ = State::idle;
      return out;
    }
    return out;
  }

  void reset() { state_ = State::idle; }
  uint32_t screenshots() const { return screenshots_; }

 private:
  enum class State : uint8_t { idle, waitPower, waitNear, matched, longHold, consumed, blocked };

  ComboStep enterFromIdle(uint8_t down, uint64_t ms)
  {
    ComboStep out{down, false, false, false};
    if (!down) state_ = State::idle;
    else if (down & kKeyFarVolume) state_ = State::blocked;
    else if (down == kScreenshotKeys) { state_ = State::matched; since_ = powerSince_ = ms; out.keys = uint8_t(down & ~kKeyNearVolume); }
    else if (down == kKeyNearVolume) { state_ = State::waitPower; since_ = ms; out.keys = 0; }
    else { state_ = State::waitNear; since_ = ms; }
    return out;
  }

  State state_ = State::idle;
  uint64_t since_ = 0, powerSince_ = 0;
  uint32_t screenshots_ = 0;
};

}  // namespace erhaibuttons
#endif
