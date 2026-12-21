// SPDX-License-Identifier: BSD-2-Clause-Patent
// Notification-driven watchers for NativeGopDisplay (via Sm8750DisplayFollow.h) and ErhaiKeyboard
// (gIOFirstPublishNotification + gIOGeneralInterest filtered to erhai-keyboard-attached).
#ifndef SM8750_SENSORS_WATCH_H
#define SM8750_SENSORS_WATCH_H

#include <IOKit/IOMessage.h>
#include <IOKit/IONotifier.h>
#include <IOKit/IOService.h>
#include <Sm8750DisplayFollow.h>
#include <string.h>

namespace sm8750sensors {

constexpr const char *kKeyboardClass = "ErhaiKeyboard";
constexpr const char *kKeyboardAttachedKey = "erhai-keyboard-attached";

inline bool isKeyboardAttachedMessage(UInt32 type, const void *arg)
{
  if (type != kIOMessageServicePropertyChange) return false;
  const char *name = static_cast<const char *>(arg);
  return name == nullptr || strcmp(name, kKeyboardAttachedKey) == 0;
}

class ConditionWatch {
 public:
  using WakeFn = void (*)(void *ctx);
  using FoundFn = void (*)(void *ctx, const char *cls, bool interested);

  bool startDisplay(WakeFn wake, FoundFn found, void *ctx)
  {
    wake_ = wake;
    found_ = found;
    ctx_ = ctx;
    return display_.start(&ConditionWatch::onDisplayPower, this, &ConditionWatch::onDisplayPublished);
  }

  bool startKeyboard(WakeFn wake, FoundFn found, void *ctx)
  {
    wake_ = wake;
    found_ = found;
    ctx_ = ctx;
    OSDictionary *matching = IOService::serviceMatching(kKeyboardClass);
    if (!matching) return false;
    keyboardPublish_ = IOService::addMatchingNotification(
        gIOFirstPublishNotification, matching, &ConditionWatch::onKeyboardPublished, this, nullptr);
    matching->release();
    return keyboardPublish_ != nullptr;
  }

  void stop()
  {
    display_.stop();
    if (keyboardPublish_) {
      keyboardPublish_->remove();
      keyboardPublish_ = nullptr;
    }
    if (keyboardInterest_) {
      keyboardInterest_->remove();
      keyboardInterest_ = nullptr;
    }
    IOService *kb = __atomic_exchange_n(&keyboard_, nullptr, __ATOMIC_ACQ_REL);
    OSSafeReleaseNULL(kb);
  }

  int displayState() const { return display_.state(); }
  bool displayInterested() const { return display_.interested(); }
  IOService *keyboard() const { return __atomic_load_n(&keyboard_, __ATOMIC_ACQUIRE); }
  bool keyboardInterested() const { return keyboardInterest_ != nullptr; }

 private:
  static void onDisplayPower(void *ctx, int)
  {
    auto *self = static_cast<ConditionWatch *>(ctx);
    if (self->wake_) self->wake_(self->ctx_);
  }

  static void onDisplayPublished(void *ctx, IOService *)
  {
    auto *self = static_cast<ConditionWatch *>(ctx);
    if (self->found_) self->found_(self->ctx_, "NativeGopDisplay", self->display_.interested());
    if (self->wake_) self->wake_(self->ctx_);
  }

  static IOReturn onKeyboardChanged(void *target, void *, UInt32 type, IOService *, void *arg, vm_size_t)
  {
    auto *self = static_cast<ConditionWatch *>(target);
    if (isKeyboardAttachedMessage(type, arg) && self->wake_) self->wake_(self->ctx_);
    return kIOReturnSuccess;
  }

  static bool onKeyboardPublished(void *target, void *, IOService *service, IONotifier *)
  {
    auto *self = static_cast<ConditionWatch *>(target);
    if (!service) return true;
    IOService *expected = nullptr;
    service->retain();
    if (!__atomic_compare_exchange_n(&self->keyboard_, &expected, service, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
      service->release();
      return true;
    }
    self->keyboardInterest_ = service->registerInterest(gIOGeneralInterest, &ConditionWatch::onKeyboardChanged, self, nullptr);
    if (self->found_) self->found_(self->ctx_, kKeyboardClass, self->keyboardInterest_ != nullptr);
    if (self->wake_) self->wake_(self->ctx_);
    return true;
  }

  sm8750display::Follow display_{};
  IOService *keyboard_ = nullptr;
  IONotifier *keyboardPublish_ = nullptr;
  IONotifier *keyboardInterest_ = nullptr;
  WakeFn wake_ = nullptr;
  FoundFn found_ = nullptr;
  void *ctx_ = nullptr;
};

}  // namespace sm8750sensors

#endif
