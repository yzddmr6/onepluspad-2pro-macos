// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750Dp's display and its sound, header only: no link dependency. Their drivers find the service by its class name and call
//   service->callPlatformFunction("Sm8750DpDisplay", false, request, nullptr, nullptr, nullptr)
// Nothing of DisplayPort is powered before a client attached. The calls back come from Sm8750Dp's thread with no lock held; the
// stream stops once `unplugged` returned. What a client asks for returns at once.
#ifndef SM8750_DP_CLIENT_H
#define SM8750_DP_CLIENT_H
#include <Sm8750DpuOutput.h>
#ifdef KERNEL
#include <pexpert/pexpert.h>
#endif

#define kSm8750DpClass "Sm8750Dp"
#define kSm8750DpDisplayFunction "Sm8750DpDisplay"
#define kSm8750DpDisplayVersion 1u

// Boot argument sm8750-dp, on without it. The two tests run the whole path with no display: an open link, and a display made up for
// the client.
enum Sm8750DpMode : uint32_t { kSm8750DpOff = 0, kSm8750DpHotplug, kSm8750DpTest1440p60, kSm8750DpTest2160p60, kSm8750DpModes };
#ifdef KERNEL
inline Sm8750DpMode sm8750DpMode()
{
  uint32_t mode = kSm8750DpHotplug;
  PE_parse_boot_argn("sm8750-dp", &mode, sizeof mode);
  return mode < kSm8750DpModes ? Sm8750DpMode(mode) : kSm8750DpOff;
}
#endif

struct Sm8750DpDisplay {
  static constexpr unsigned kModes = 16;
  struct Mode {
    Sm8750DpuTiming timing;
    uint32_t id, refresh;   // refresh: 16.16 Hz
    bool dsc = false;
    constexpr bool operator==(const Mode &) const = default;
  };
  char vendor[4] = {}, name[14] = {};   // EDID's, NUL terminated
  uint16_t product = 0, year = 0;
  uint32_t serial = 0;
  uint8_t week = 0;
  bool audio = false;           // it plays sound
  uint16_t widthMm = 0, heightMm = 0;   // zero when the display has none to tell
  uint32_t count = 0, current = 0;
  Mode modes[kModes] = {};   // the preferred one first
  constexpr bool operator==(const Sm8750DpDisplay &) const = default;
};

struct Sm8750DpClient {
  // The stream started in modes[current] and is black until a flip. Without an `unplugged` since the last call it is the same display,
  // back from its sleep, a new training or another mode.
  void (*plugged)(void *context, const Sm8750DpDisplay *display);
  void (*unplugged)(void *context);
};

enum Sm8750DpSound : uint32_t {
  kSm8750DpSoundNone = 0,   // no display that plays any
  kSm8750DpSoundSilent,     // the display's stream is down: its sleep, a new training, another mode
  kSm8750DpSoundReady,      // the link takes sound once asked
  kSm8750DpSoundOn,         // asked, and the link carries it: 48 kHz, two channels
};
struct Sm8750DpSoundClient {
  // Down from Ready or On the link stops once this returned, and with it the clock of whoever feeds the controller.
  void (*changed)(void *context, Sm8750DpSound sound, const Sm8750DpDisplay *display);
};

enum Sm8750DpDisplayOp : uint32_t {
  kSm8750DpAttach = 0,   // for good; a display already there is reported again
  kSm8750DpSelect,       // timing: one of the display's modes
  kSm8750DpPower,        // on: false while the display sleeps. Every plug starts awake
  kSm8750DpAttachSound,  // for good; what there is is reported again
  kSm8750DpSoundRun,     // on: until taken back
};
struct Sm8750DpDisplayRequest {
  uint32_t size, version, op;
  bool on;
  Sm8750DpuTiming timing;
  const Sm8750DpClient *client;
  const Sm8750DpSoundClient *soundClient;
  void *context;
};

#endif
