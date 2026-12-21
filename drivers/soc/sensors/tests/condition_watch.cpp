// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Sm8750Sensors/SensorsWatch.h:
// verifies NativeGopDisplay Follow integration, ErhaiKeyboard gIOFirstPublishNotification + CAS,
// interest registration, and filtering of erhai-keyboard-hall vs erhai-keyboard-attached.
#include "SensorsWatch.h"
#include <assert.h>
#include <cstdio>
#include <string>
#include <vector>

namespace {

struct SensorHarness {
  sm8750sensors::ConditionWatch watch{};
  int wakes = 0;
  std::vector<std::pair<std::string, bool>> found{};
  int displayStateAtFound = sm8750display::kUnknown;

  static void onWake(void *ctx)
  {
    ++static_cast<SensorHarness *>(ctx)->wakes;
  }

  static void onFound(void *ctx, const char *cls, bool interested)
  {
    auto *h = static_cast<SensorHarness *>(ctx);
    h->found.emplace_back(cls, interested);
    if (strcmp(cls, "NativeGopDisplay") == 0) {
      h->displayStateAtFound = h->watch.displayState();
    }
  }
};

void
testDisplayAndKeyboardNotifications()
{
  host_iokit::reset();
  SensorHarness h;
  assert(h.watch.startDisplay(&SensorHarness::onWake, &SensorHarness::onFound, &h));
  assert(h.watch.startKeyboard(&SensorHarness::onWake, &SensorHarness::onFound, &h));
  assert(h.watch.displayState() == sm8750display::kUnknown);
  assert(h.watch.keyboard() == nullptr);
  assert(h.found.empty() && h.wakes == 0);

  // Late NativeGopDisplay with power already off: state() is kOff by the time found fires.
  auto *panel = new IOService("NativeGopDisplay");
  panel->setProp(sm8750display::kMessagesKey, new OSBoolean(true));
  panel->setProp(sm8750display::kPowerKey, new OSBoolean(false));
  host_iokit::publishService(panel);
  assert(h.found.size() == 1 && h.found[0].first == "NativeGopDisplay" && h.found[0].second);
  assert(h.displayStateAtFound == sm8750display::kOff);
  assert(h.watch.displayState() == sm8750display::kOff);
  const int wakesAfterPanel = h.wakes;
  assert(wakesAfterPanel >= 1);

  // Power on wakes the main thread immediately.
  panel->setProp(sm8750display::kPowerKey, new OSBoolean(true));
  panel->messagePropertyChange(sm8750display::kPowerKey);
  assert(h.watch.displayState() == sm8750display::kOn);
  assert(h.wakes == wakesAfterPanel + 1);

  // Late ErhaiKeyboard claimed once via gIOFirstPublishNotification and interest registered.
  auto *kb = new IOService("ErhaiKeyboard");
  kb->setProp("CoverConnected", new OSBoolean(true));
  host_iokit::publishService(kb);
  assert(h.watch.keyboard() == kb && h.watch.keyboardInterested());
  assert(h.found.size() == 2 && h.found[1].first == "ErhaiKeyboard" && h.found[1].second);
  const int wakesAfterKb = h.wakes;
  assert(wakesAfterKb == wakesAfterPanel + 2);

  // Hall-sensor messages are ignored (c.lid is unused); attached messages wake immediately.
  kb->messagePropertyChange("erhai-keyboard-hall");
  assert(h.wakes == wakesAfterKb);
  kb->setProp("CoverConnected", new OSBoolean(false));
  kb->messagePropertyChange("erhai-keyboard-attached");
  assert(h.wakes == wakesAfterKb + 1);

  // A second ErhaiKeyboard instance is rejected by CAS without leaking or re-logging.
  auto *kb2 = new IOService("ErhaiKeyboard");
  host_iokit::publishService(kb2);
  assert(h.watch.keyboard() == kb && h.found.size() == 2);
  assert(kb2->interestCount() == 0 && kb2->retainCount() == 1);

  h.watch.stop();
  panel->release();
  kb->release();
  kb2->release();
  assert(host_iokit::liveLocks == 0 && host_iokit::liveNotifiers == 0 && host_iokit::liveObjects == 0);
}

void
testAlreadyPublishedServicesAndMessageFilter()
{
  host_iokit::reset();
  assert(!sm8750sensors::isKeyboardAttachedMessage(0xe0000001u, "erhai-keyboard-attached"));
  assert(!sm8750sensors::isKeyboardAttachedMessage(kIOMessageServicePropertyChange, "erhai-keyboard-hall"));
  assert(sm8750sensors::isKeyboardAttachedMessage(kIOMessageServicePropertyChange, "erhai-keyboard-attached"));
  assert(sm8750sensors::isKeyboardAttachedMessage(kIOMessageServicePropertyChange, nullptr));

  auto *panel = new IOService("NativeGopDisplay");
  panel->setProp(sm8750display::kMessagesKey, new OSBoolean(true));
  panel->setProp(sm8750display::kPowerKey, new OSBoolean(true));
  auto *kb = new IOService("ErhaiKeyboard");
  host_iokit::publishService(panel);
  host_iokit::publishService(kb);

  SensorHarness h;
  assert(h.watch.startDisplay(&SensorHarness::onWake, &SensorHarness::onFound, &h));
  assert(h.watch.startKeyboard(&SensorHarness::onWake, &SensorHarness::onFound, &h));
  assert(h.found.size() == 2);
  assert(h.found[0].first == "NativeGopDisplay" && h.found[0].second);
  assert(h.found[1].first == "ErhaiKeyboard" && h.found[1].second);
  assert(h.watch.displayState() == sm8750display::kOn && h.watch.keyboard() == kb);

  h.watch.stop();
  panel->release();
  kb->release();
  assert(host_iokit::liveLocks == 0 && host_iokit::liveNotifiers == 0 && host_iokit::liveObjects == 0);
}

}  // namespace

int
main()
{
  testDisplayAndKeyboardNotifications();
  testAlreadyPublishedServicesAndMessageFilter();
  std::printf("PASS sensors condition_watch host\n");
  return 0;
}
