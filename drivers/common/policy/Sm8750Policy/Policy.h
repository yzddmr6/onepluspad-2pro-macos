// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750Policy's portable part: the laptop-class policy of piano (cover, keyboard, power key, power profile) as a pure state machine,
// host-tested (tests/policy_host.cpp). Sm8750Policy.cpp gathers the inputs from the other drivers' published state and carries out
// the actions; docs/policy.md is the page (signals, the table, what each driver adds).
//
// Inputs: the cover's hall sensor and attach bit (ErhaiKeyboard), the power source (Sm8750Power's AppleSmartBattery), the display
// power (NativeGopDisplay, a message per change: no polling), macOS Low Power Mode (machdep.sm8750_policy_lpm, which erhai-thermald mirrors), whether system sleep
// exists (machdep.sm8750_sleep "on") with its wake mask.
// Outputs: IOPMrootDomain power notifications (the clamshell, clamshell sleep allowed or not, the AC adaptor), user-active
// requests (display wake), sleep now (the power key), Sm8750Thermal's profile, Sm8750Gpu's GPU ceiling (client 1 of its slots).
//
// The rules (Ubuntu's, docs/ubuntu-history/device.md 2.2-2.3 and kernel.md 2.3/2.9, as behaviour):
//   cover closed                     -> macOS's clamshell rule, only with system sleep on, the cover-open wake armed
//                                       (sm8750-sleep-wake bit 2) and the cover seen open since boot; else lock only (no sleep).
//                                       The rule is a Mac's: sleep, but not on external power with an external display (powerd
//                                       holds the clamshell off then, and WindowServer turns only the panel off)
//   cover opened                     -> clamshell open and a user-active request (the display wakes; from a suspend 0062 wakes)
//   keyboard status (gpio95) rising  -> display wake, only while the display is off, the cover open and attached, and the display
//                                       has been off for the hold-off (1 s); never gpio97 (not an input here at all)
//   power key short press            -> display on (or not known): sleep now; display off: display wake; no system sleep, a long
//                                       press, level 1: macOS's own power key (ErhaiButtons's HID usage, as today)
//   Low Power Mode                   -> Power Saver (Sm8750Thermal's Low Power Mode CPU ceiling, the GPU ceiling); without it -> Balanced
#ifndef SM8750_POLICY_POLICY_H
#define SM8750_POLICY_POLICY_H

#include <stdint.h>
#include <ErhaiTouchWakeGrant.h>

namespace sm8750policy {

enum class Lid : uint8_t { unknown, open, closed };
enum class Power : uint8_t { unknown, battery, external };
enum class Screen : uint8_t { unknown, on, off };
enum class Profile : uint8_t { saver, balanced };
enum class Close : uint8_t { none, sleep, lock };        // what closing the cover does (none: the cover part is off)
enum class Key : uint8_t { passThrough, sleep, wakeDisplay };   // the power key's short press

// The kernel's wake sources (sm8750-sleep-wake).
constexpr uint32_t kWakePowerKey = 1, kWakeLid = 2, kWakeUsb = 4, kWakeVolumeDown = 8, kWakeKeyboard = 16;

// IOPMrootDomain::receivePowerNotification messages (IOKit/pwr_mgt/IOPM.h, IOPMPrivate.h; Sm8750Policy.cpp checks the values).
constexpr uint32_t kSleepNow = 1u << 0, kClamshellClosed = 1u << 4, kDisableClamshell = 1u << 6, kEnableClamshell = 1u << 7,
                   kClamshellOpened = 1u << 10, kSetValue = 1u << 16, kSetAcAdaptorConnected = 1u << 18;

// Sm8750Thermal's profile call ("sm8750-thermal-profile"): 0 nothing sent yet (no ceiling at boot), 1 Power Saver, 2 Balanced.
constexpr uint32_t kThermalAuto = 0, kThermalSaver = 1, kThermalBalanced = 2;
// Sm8750Gpu keeps a ceiling per caller and runs the GPU at the lowest: Sm8750Thermal's passive ceiling (client 0) stays in force
// whatever the power profile writes to its own.
constexpr uint32_t kGpuClientPolicy = 1;
// NativeGopDisplay's capability (docs/policy.md 5.6): published true on the panel's service before it registers, it says that each
// change of sm8750-display-power is messaged (kIOMessageServicePropertyChange, the property's name). Without it (an older KC) a
// message seen proves the same; else the display is polled by the tick (Engine::tickWhy).
constexpr const char *kDisplayMessagesKey = "sm8750-display-power-messages";
inline bool displayEvents(bool marked, uint32_t messagesSeen) { return marked || messagesSeen > 0; }
// Thresholds of the power key (ErhaiButtons measures the press).
constexpr uint32_t kLongPressMs = 1500;
// The display off at least this long before gpio95 counts.
constexpr uint32_t kHoldoffMs = 1000;

// Power Saver's GPU ceiling: the lowest level that draws the whole desktop, about 4 million cycles, within a 120 Hz refresh.
// Sm8750Gpu applies the lowest of its ceiling slots.
constexpr uint32_t kPowerSaverGpuKhz = 607000;

struct Config {
  bool act = false;              // sm8750-policy=2 (1: decisions logged, nothing sent)
  bool lid = false;              // sm8750-policy-lid=1: act on the cover (only once the hall polarity is verified)
};

struct Inputs {
  Lid lid = Lid::unknown;        // ErhaiKeyboard erhai-keyboard-hall (1 open, 0 closed); unknown without the service or the hall
  bool attached = false;         // erhai-keyboard-attached
  Power power = Power::unknown;  // IOPMPowerSource ExternalConnected
  Screen screen = Screen::unknown;   // NativeGopDisplay sm8750-display-power (always since 2026-11-11; before: erhai-backlight=2)
  bool displayEvents = false;    // the display found messages each change of it (its sm8750-display-power-messages, or one seen)
  bool lpm = false;              // machdep.sm8750_policy_lpm
  bool sleepOn = false;          // machdep.sm8750_sleep begins with "on" (sm8750-sleep=1)
  uint32_t wakeMask = 0;         // its "wake mask"
};

// What one set of inputs means (no history but whether the cover was ever seen open).
struct View {
  Close close = Close::none;
  const char *closeWhy = "";
  Profile profile = Profile::saver;
  const char *profileWhy = "";
  uint32_t gpuKhz = 0;           // the ceiling wanted (0: none)
  bool keyboardWake = false;     // gpio95 may wake the display now
  bool keyboardLatch = false;    // a key of the cover may end a system sleep (the wake mask's bit 16): ErhaiKeyboard keeps its supply on
};

inline View view(const Config &c, const Inputs &in, bool seenOpen)
{
  View v;
  if (!c.lid) {
    v.closeWhy = "sm8750-policy-lid=0: the cover is not acted on";
  } else if (in.lid == Lid::unknown) {
    v.closeWhy = "no hall reading (ErhaiKeyboard absent or erhai-keyboard-hall=0)";
  } else {
    v.close = Close::lock;
    if (in.power == Power::unknown) v.closeWhy = "power source unknown: lock only";
    else if (!in.sleepOn) v.closeWhy = "no system sleep (sm8750-sleep=1 turns it on): lock only";
    else if (!(in.wakeMask & kWakeLid)) v.closeWhy = "the cover-open wake is not armed (sm8750-sleep-wake lacks 2): lock only";
    else if (!seenOpen) v.closeWhy = "the cover has not been seen open since boot: lock only";
    else {
      v.close = Close::sleep;
      v.closeWhy = "macOS's clamshell rule";
    }
  }
  // Power Saver is the user's choice (macOS Low Power Mode), not the power source: Ubuntu's tuned-ppd on this tablet maps the same
  // profile on battery as on AC (erhai-ppd.conf [battery]).
  if (in.lpm) {
    v.profile = Profile::saver;
    v.profileWhy = "Low Power Mode";
  } else {
    v.profile = Profile::balanced;
    v.profileWhy = "Low Power Mode off";
  }
  v.gpuKhz = v.profile == Profile::saver ? kPowerSaverGpuKhz : 0;
  v.keyboardWake = in.screen == Screen::off && in.lid == Lid::open && in.attached;
  v.keyboardLatch = in.lid == Lid::open && in.attached && in.sleepOn && (in.wakeMask & kWakeKeyboard);
  return v;
}

enum class Kind : uint8_t { root, userActive, thermalProfile, gpuCeiling };
struct Action {
  Kind kind;
  uint32_t value;      // root: the message; thermalProfile: the mode; gpuCeiling: kHz (0 clears); userActive: unused
  const char *why;
};
struct Actions {
  static constexpr unsigned kMax = 8;
  Action a[kMax];
  unsigned n = 0;
  void add(Kind k, uint32_t v, const char *why)
  {
    if (n < kMax) a[n++] = Action{k, v, why};
  }
};

// Reserve before sampling: ErhaiKeyboard publishes the closed property before delivering
// its message. Check cancellation again after the read. A null grant only queries eligibility.
template<class Sample>
inline bool touchWake(const Config &c, erhaitouch::WakeGrant *grant, Sample sample, Inputs &in, Actions &out)
{
  if (!c.act || (grant && !grant->consume())) return false;
  in = sample();
  if (in.lid != Lid::open || in.screen != Screen::off || (grant && !grant->valid())) return false;
  if (grant) out.add(Kind::userActive, 0, "double tap");
  return true;
}

// What the shell reports back for a call to another driver.
enum class Result : uint8_t { taken, absent, unsupported };

class Engine {
 public:
  explicit Engine(const Config &c) : c_(c) {}
  const Config &config() const { return c_; }
  bool seenOpen() const { return seenOpen_; }
  uint32_t gpuWritten() const { return gpuWritten_; }
  bool profileUnsupported() const { return profileUnsupported_; }

  // After any input change (and on the tick): brings what IOPMrootDomain, Sm8750Thermal and Sm8750Gpu were told in line with the
  // inputs. Each action is sent (or, at level 1, logged) in order; then gpuDone / profileDone for the calls to other drivers.
  Actions step(const Inputs &in, uint64_t nowMs)
  {
    Actions out;
    if (in.lid == Lid::open) seenOpen_ = true;
    if (in.screen != screen_) {
      if (in.screen == Screen::off) screenOffMs_ = nowMs;
      else keyboardWoke_ = false;
      screen_ = in.screen;
    }
    const View v = view(c_, in, seenOpen_);
    const bool allow = v.close == Close::sleep;
    if (!allow && (clamshell_ == 1 || (clamshell_ < 0 && v.close != Close::none))) {
      out.add(Kind::root, kDisableClamshell, v.closeWhy);
      clamshell_ = 0;
    }
    if (v.close != Close::none) {
      // Report a reopening before anything can re-evaluate the previously closed clamshell.
      if (lid_ == 1 && in.lid == Lid::open) {
        out.add(Kind::root, kClamshellOpened, "cover open");
        out.add(Kind::userActive, 0, "cover open");
        lid_ = 0;
      }
      // Disable before reporting AC connected, and report AC disconnected before enabling sleep.
      if (in.power != Power::unknown) {
        const int ac = in.power == Power::external ? 1 : 0;
        if (ac_ != ac) {
          out.add(Kind::root, kSetAcAdaptorConnected | (ac ? kSetValue : 0), ac ? "external power" : "on battery");
          ac_ = ac;
        }
      }
      if (allow && clamshell_ != 1) {
        out.add(Kind::root, kEnableClamshell, v.closeWhy);
        clamshell_ = 1;
      }
      const int closed = in.lid == Lid::closed ? 1 : 0;
      if (lid_ != closed) {
        out.add(Kind::root, closed ? kClamshellClosed : kClamshellOpened, closed ? v.closeWhy : "cover open");
        lid_ = closed;
      }
    }
    const uint32_t mode = in.lpm ? kThermalSaver : kThermalBalanced;
    if (!profileUnsupported_ && mode != profileSent_)
      out.add(Kind::thermalProfile, mode, in.lpm ? "Low Power Mode: Power Saver whatever the power source"
                                                  : "Low Power Mode off: Balanced whatever the power source");
    if (v.gpuKhz != gpuWritten_)
      out.add(Kind::gpuCeiling, v.gpuKhz, v.gpuKhz ? "Power Saver's GPU ceiling" : "Balanced: no GPU ceiling");
    return out;
  }

  // The shell's answer to a thermalProfile action.
  void profileDone(uint32_t mode, Result r)
  {
    if (r == Result::taken) profileSent_ = mode;
    else if (r == Result::unsupported) profileUnsupported_ = true;
  }

  // The shell's answer to a gpuCeiling action.
  void gpuDone(uint32_t khz, Result r)
  {
    if (r == Result::taken) gpuWritten_ = khz;
  }

  // The power key's short press (ErhaiButtons's "sm8750-policy-power-key"): sleep now with the display on (or not known), a display
  // wake with it off; without system sleep, or at level 1, or for a long press, macOS's own power key (ErhaiButtons's HID usage).
  Key powerKey(const Inputs &in, uint32_t heldMs, Actions &out, const char **why) const
  {
    if (!c_.act) return *why = "sm8750-policy=1: decisions only", Key::passThrough;
    if (heldMs >= kLongPressMs) return *why = "a long press is macOS's", Key::passThrough;
    if (!in.sleepOn) return *why = "no system sleep: macOS's own power key", Key::passThrough;
    if (in.screen == Screen::off) {
      out.add(Kind::userActive, 0, "power key");
      return *why = "the display is off: wake it", Key::wakeDisplay;
    }
    out.add(Kind::root, kSleepNow, "power key");
    return *why = in.screen == Screen::on ? "the display is on: sleep now" : "display state unknown: sleep now", Key::sleep;
  }

  // gpio95 went high (ErhaiKeyboard's erhai-keyboard-status 0 -> 1). One display wake per display-off period.
  bool keyboardRise(const Inputs &in, uint64_t nowMs, Actions &out, const char **why)
  {
    const View v = view(c_, in, seenOpen_);
    if (in.screen != Screen::off) return *why = in.screen == Screen::on ? "the display is on" : "display state unknown", false;
    if (in.lid != Lid::open) return *why = in.lid == Lid::closed ? "the cover is closed" : "no hall reading", false;
    if (!v.keyboardWake) return *why = "no cover attached", false;
    if (screen_ != Screen::off || nowMs - screenOffMs_ < kHoldoffMs) return *why = "within the hold-off after the display went off", false;
    if (keyboardWoke_) return *why = "a wake was already asked for", false;
    keyboardWoke_ = true;
    out.add(Kind::userActive, 0, "keyboard");
    return *why = "display off, cover open: wake the display", true;
  }

  // How often the shell must look again without an event, in ms (0: no tick): the display state while a keyboard wake could come,
  // only where the display sends no message per change (no sm8750-display-power-messages and no message seen). The hold-off is then
  // timed from the turn that first saw the display off, so it is between kHoldoffMs and kHoldoffMs + kTickMs.
  static constexpr uint32_t kTickMs = 5000;
  uint32_t tickMs(const Inputs &in) const
  {
    return in.attached && in.lid == Lid::open && in.screen != Screen::unknown && !in.displayEvents ? kTickMs : 0;
  }

 private:
  Config c_;
  bool seenOpen_ = false;
  int ac_ = -1, clamshell_ = -1, lid_ = -1;    // what IOPMrootDomain was told (-1 nothing yet)
  uint32_t profileSent_ = kThermalAuto;         // nothing sent yet
  bool profileUnsupported_ = false;
  uint32_t gpuWritten_ = 0;                     // no ceiling at boot
  Screen screen_ = Screen::unknown;
  uint64_t screenOffMs_ = 0;
  bool keyboardWoke_ = false;
};

// machdep.sm8750_sleep ("on; wake mask 0x13, ..."; "off; ..." without sm8750-sleep=1): whether system sleep exists, and the
// kernel's wake mask. A null string: it could not be read, taken as no system sleep.
inline void parseSleep(const char *s, bool *on, uint32_t *mask)
{
  *on = false;
  *mask = 0;
  if (!s) return;
  *on = s[0] == 'o' && s[1] == 'n' && s[2] == ';';
  static const char kKey[] = "wake mask ";
  for (const char *p = s; *p; ++p) {
    unsigned i = 0;
    while (kKey[i] && p[i] == kKey[i]) ++i;
    if (kKey[i]) continue;
    p += i;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    uint32_t v = 0;
    for (;; ++p) {
      const char ch = *p;
      const int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
      if (d < 0) break;
      if (v > UINT32_MAX / 16) return;
      v = v * 16 + uint32_t(d);
    }
    if (*p && *p != ',' && *p != ';' && *p != ' ' && *p != '\n') return;
    *mask = v;
    return;
  }
}

// The second (UTC) of the root domain's wake-by-date setting; a year of 0 is none.
inline uint32_t wakeSecond(uint32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute, uint32_t second)
{
  if (year < 1970 || month < 1 || month > 12) return 0;
  const uint32_t y = month <= 2 ? year - 1 : year, m = (month + 9) % 12;   // the year from March: a leap day is its last
  const uint32_t days = y * 365 + y / 4 - y / 100 + y / 400 + (m * 153 + 2) / 5 + day - 1 - 719468;
  return days * 86400 + hour * 3600 + minute * 60 + second;
}

inline const char *lidName(Lid l) { return l == Lid::open ? "open" : l == Lid::closed ? "closed" : "unknown"; }
inline const char *powerName(Power p) { return p == Power::external ? "external power" : p == Power::battery ? "battery" : "unknown"; }
inline const char *screenName(Screen s) { return s == Screen::on ? "on" : s == Screen::off ? "off" : "unknown"; }
inline const char *closeName(Close c) { return c == Close::sleep ? "sleep" : c == Close::lock ? "lock" : "none"; }
inline const char *profileName(Profile p) { return p == Profile::saver ? "Power Saver" : "Balanced"; }
inline const char *rootName(uint32_t m)
{
  switch (m) {
    case kSleepNow: return "kIOPMSleepNow";
    case kClamshellClosed: return "kIOPMClamshellClosed";
    case kClamshellOpened: return "kIOPMClamshellOpened";
    case kDisableClamshell: return "kIOPMDisableClamshell";
    case kEnableClamshell: return "kIOPMEnableClamshell";
    case kSetAcAdaptorConnected: return "kIOPMSetACAdaptorConnected (none)";
    case kSetAcAdaptorConnected | kSetValue: return "kIOPMSetACAdaptorConnected (connected)";
    default: return "?";
  }
}

}  // namespace sm8750policy

#endif
