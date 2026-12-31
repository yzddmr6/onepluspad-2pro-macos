// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sm8750Policy: piano's laptop-class policy for native macOS 27 (backlog B2 cover/keyboard/power key, B5 Low Power Mode), so that
// the drivers stay mechanisms. It owns no hardware: it reads what the other drivers publish, decides (Policy.h, host-tested) and
// tells IOPMrootDomain, Sm8750Thermal and Sm8750Gpu through their public calls. docs/policy.md is the page. Inert without
// sm8750-policy (the service does not even probe).
//
// Inputs (no link to the drivers it watches; services found by class):
//   ErhaiKeyboard     erhai-keyboard-hall (0 closed, 1 open), -attached, -status (gpio95), each change a
//                     kIOMessageServicePropertyChange to interested clients (this one)
//   IOPMPowerSource   ExternalConnected (ErhaiPower's AppleSmartBattery); kIOPMMessageBatteryStatusHasChanged
//   NativeGopDisplay  sm8750-display-power (every power change since 2026-11-11), a kIOMessageServicePropertyChange per change: the
//                     display is an event, no polling (docs/policy.md 5.6). Its sm8750-display-power-messages (or a message seen) says
//                     so; a NativeGopDisplay without either (an older KC) is read every 5 s while a keyboard wake could come (the
//                     hold-off's timing), and that fallback is logged once
//   machdep.sm8750_policy_lpm   macOS Low Power Mode, written by root: erhai-thermald mirrors the system's setting into it
//   machdep.sm8750_sleep   "on" = system sleep exists (sm8750-sleep=1), and its wake mask; read once at start
// Outputs (level 2):
//   IOPMrootDomain    receivePowerNotification: kIOPMClamshellClosed / Opened (with sm8750-policy-lid=1), kIOPMEnableClamshell /
//                     kIOPMDisableClamshell (closing sleeps or only locks), kIOPMSetACAdaptorConnected (the power source, so its
//                     clamshell rules see it), kIOPMSleepNow (the power key); requestUserActive (display wake: cover open, power
//                     key with the display off, gpio95)
//   the kernel        sm8750_sleep_alarm: the wake that pmset or an application scheduled (the root domain's wake-by-date setting)
//   Sm8750Thermal      callPlatformFunction("sm8750-thermal-profile", mode): 1 Power Saver with Low Power Mode, 2 Balanced without
//   Sm8750Gpu         callPlatformFunction("sm8750-gpu-ceiling", kHz, client): Power Saver's ceiling (607 MHz),
//                     0 clears; Sm8750Gpu applies the lowest of its slots and its own maximum. Ours is client 1: Sm8750Thermal's
//                     passive ceiling is in another
// Answers (platform functions on this service, any thread):
//   "sm8750-policy-power-key"     param1 = the press in ms (ErhaiButtons, on the release of a short press): kIOReturnSuccess when
//                                consumed (sleep now, or a display wake), kIOReturnUnsupported: send macOS the HID Power usage
//   "sm8750-policy-keyboard-wake" param1 = bool *: a key of the cover may end a system sleep (the wake mask's bit 16);
//                                param2 = bool *: gpio95 may wake the display now
//   "sm8750-policy-touch-wake"    param1 = watched hall service, param2 = null to query or a synchronous WakeGrant *
// Properties: sm8750-policy, -close (sleep/lock/none), -profile, -gpu-khz, -keyboard-wake, -keyboard-latch, -lpm, -changes, each
// change a kIOMessageServicePropertyChange. sysctl machdep.sm8750_policy: the state, decisions and counters.
//
// Boot arguments:
//   sm8750-policy=1          decisions logged ("would ..."), nothing sent; the platform functions answer kIOReturnUnsupported
//   sm8750-policy=2          act
//   sm8750-policy-lid=1      act on the cover (clamshell, clamshell sleep, AC adaptor). Only once the hall polarity is verified
//                           (docs/drivers/keyboard.md 10.3)
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <LogLine.h>
#include <Sm8750BoardServices.h>
#include <Sm8750PowerContract.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPrivate.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
#include <stdarg.h>
#include "BootArg.h"
#include "Policy.h"

using namespace sm8750policy;

static_assert(kSleepNow == kIOPMSleepNow && kClamshellClosed == kIOPMClamshellClosed && kClamshellOpened == kIOPMClamshellOpened &&
              kDisableClamshell == kIOPMDisableClamshell && kEnableClamshell == kIOPMEnableClamshell && kSetValue == kIOPMSetValue &&
              kSetAcAdaptorConnected == kIOPMSetACAdaptorConnected, "Policy.h's IOPM message values");

extern "C" {
// The kernel's sysctl by name (bsd/kern/kern_newsysctl.c).
int kernel_sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);
// Post-mortem breadcrumb: 1 started, 2 running.
volatile int32_t sm8750_policy_stage = 0;
}

namespace {

struct Args {
  uint32_t level, lid;
};
Args gArgs;

uint32_t clampArg(uint32_t v, uint32_t lo, uint32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

void readArgs()
{
  gArgs.level = clampArg(bootArg("sm8750-policy", 0), 0, 2);
  gArgs.lid = bootArg("sm8750-policy-lid", 0);
}

void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  erhai_log::vlogf("Sm8750Policy: ", fmt, ap);
  va_end(ap);
}

uint64_t nowMs()
{
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000;
}

// A line for the first 64 events of a kind, then every 16th.
bool logged(uint32_t n) { return n <= 64 || n % 16 == 0; }

IOService *copyByClass(const char *name)
{
  OSDictionary *match = IOService::serviceMatching(name);
  if (!match) return nullptr;
  IOService *s = IOService::copyMatchingService(match);
  match->release();
  return s;
}

int numberProperty(IOService *s, const char *key)
{
  if (!s) return -1;
  OSObject *o = s->copyProperty(key);
  int r = -1;
  if (OSNumber *n = OSDynamicCast(OSNumber, o)) r = int(n->unsigned32BitValue());
  else if (OSBoolean *b = OSDynamicCast(OSBoolean, o)) r = b->isTrue() ? 1 : 0;
  OSSafeReleaseNULL(o);
  return r;
}

// ---------------------------------------------------------------------------------------------------------------- sysctls
volatile uint32_t gLpm;                 // machdep.sm8750_policy_lpm
IOLock *gStatusLock;
char gStatus[640] = "starting\n";
void kickFromSysctl();

int sysctlStatus(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
  char buf[sizeof gStatus];
  IOLockLock(gStatusLock);
  strlcpy(buf, gStatus, sizeof buf);
  IOLockUnlock(gStatusLock);
  return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

int sysctlLpm(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
  int v = int(__atomic_load_n(&gLpm, __ATOMIC_ACQUIRE));
  const int err = sysctl_handle_int(oidp, &v, 0, req);
  if (err || !req->newptr) return err;
  if (v != 0 && v != 1) return EINVAL;
  __atomic_store_n(&gLpm, uint32_t(v), __ATOMIC_RELEASE);
  kickFromSysctl();
  return 0;
}

// machdep.sm8750_policy (read only) and machdep.sm8750_policy_lpm (root writes), registered at start. Filled in at run time rather
// than by SYSCTL_OID's static initializer: its parent and handler are signed pointers on arm64e.
struct sysctl_oid gOidStatus, gOidLpm;

}  // namespace

SYSCTL_DECL(_machdep);

namespace {
void fillOid(struct sysctl_oid &o, const char *name, int kind, int (*handler)(struct sysctl_oid *, void *, int, struct sysctl_req *),
             const char *fmt, const char *descr)
{
  o.oid_parent = &sysctl__machdep_children;
  o.oid_number = OID_AUTO;
  o.oid_kind = kind | CTLFLAG_OID2;
  o.oid_arg1 = nullptr;
  o.oid_arg2 = 0;
  o.oid_name = name;
  o.oid_handler = handler;
  o.oid_fmt = fmt;
  o.oid_descr = descr;
  o.oid_version = SYSCTL_OID_VERSION;
  o.oid_refcnt = 0;
}
}  // namespace

class Sm8750Policy;
static Sm8750Policy *gPolicy;

// ---------------------------------------------------------------------------------------------------------------- the service
class Sm8750Policy : public IOService {
  OSDeclareDefaultStructors(Sm8750Policy)

 public:
  IOService *probe(IOService *provider, SInt32 *score) override;
  bool start(IOService *provider) override;
  IOReturn callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2, void *param3,
                                void *param4) override;
  enum : uint32_t { kKeyboard = 1, kPower = 2, kLpm = 4, kRoot = 8, kService = 16, kDisplay = 32 };   // what woke the thread (log)
  void kick(uint32_t bits);

 private:
  enum : uintptr_t { kRefKeyboard = 1, kRefPower = 2, kRefOther = 3, kRefDisplay = 4 };

  static void threadMain(void *self, wait_result_t);
  static bool published(void *target, void *ref, IOService *service, IONotifier *notifier);
  static IOReturn interest(void *target, void *ref, UInt32 type, IOService *provider, void *arg, vm_size_t size);
  static IOReturn rootInterest(void *target, void *ref, UInt32 type, IOService *provider, void *arg, vm_size_t size);
  static IOReturn wakeDate(OSObject *target, const OSSymbol *type, OSObject *value, uintptr_t);
  void run();
  void adoptDisplay(IOService *service);
  IOService *copyDisplay(bool *marked);
  Inputs gather();
  bool perform(const Actions &a, const Inputs &in, bool fromThread, const erhaitouch::WakeGrant *grant = nullptr);
  Result call(const char *service, const char *function, uint32_t value, uint32_t client = 0);
  void describe(const Inputs &in, const View &v);
  void publishView(const View &v, const Inputs &in);

  Config fConfig;
  Engine fEngine{Config()};
  IOLock *fLock = nullptr;
  OSObject *fWakeDates = nullptr;   // the root domain's handle
  uint32_t fPending = 0;
  IOService *fKeyboard = nullptr, *fPowerSource = nullptr;   // retained once found
  // NativeGopDisplay (the panel's): retained once found, its messages listened to; one with sm8750-display-power-messages replaces
  // one without (D6's second instance shares the class and publishes no display power). Under fDisplayLock, which no handler takes.
  IOLock *fDisplayLock = nullptr;
  IOService *fDisplay = nullptr;
  IONotifier *fDisplayInterest = nullptr;
  bool fDisplayMarked = false;
  volatile uint32_t fDisplayMessages = 0;   // sm8750-display-power messages received
  bool fDisplayPollLogged = false;
  volatile uint32_t fStatusRises = 0, fRootClamshell = 0, fRootClamshellSeen = 0;
  uint32_t fStatusRisesSeen = 0;
  bool fSleepOn = false;
  uint32_t fWakeMask = 0;
  // Counters.
  uint32_t fInputChanges = 0, fRootSent = 0, fUserActive = 0, fProfileCalls = 0, fGpuCalls = 0, fKeys = 0, fKbdWakes = 0, fChanges = 0;
  Inputs fLast;
  bool fHaveLast = false;
  View fLastView;
  bool fHaveView = false;
  bool fProfileMissingLogged = false, fGpuMissingLogged = false;
};

OSDefineMetaClassAndStructors(Sm8750Policy, IOService)

namespace {
void kickFromSysctl()
{
  if (gPolicy) gPolicy->kick(Sm8750Policy::kLpm);
}
}

IOService *Sm8750Policy::probe(IOService *provider, SInt32 *score)
{
  readArgs();
  if (!gArgs.level || !OSDynamicCast(IOPlatformExpertDevice, provider)) return nullptr;
  return IOService::probe(provider, score);
}

IOReturn Sm8750Policy::wakeDate(OSObject *, const OSSymbol *, OSObject *value, uintptr_t)
{
  OSData *data = OSDynamicCast(OSData, value);
  if (!data || data->getLength() != sizeof(IOPMCalendarStruct)) return kIOReturnBadArgument;
  const auto *c = static_cast<const IOPMCalendarStruct *>(data->getBytesNoCopy());
  const uint32_t utc = sm8750policy::wakeSecond(c->year, c->month, c->day, c->hour, c->minute, c->second);
  sm8750_sleep_alarm(utc);
  if (utc) note("wake scheduled: %u-%02u-%02u %02u:%02u:%02u UTC", unsigned(c->year), c->month, c->day, c->hour, c->minute, c->second);
  else note("no wake scheduled");
  return kIOReturnSuccess;
}

bool Sm8750Policy::start(IOService *provider)
{
  if (!IOService::start(provider)) return false;
  fLock = IOLockAlloc();
  fDisplayLock = IOLockAlloc();
  gStatusLock = IOLockAlloc();
  if (!fLock || !fDisplayLock || !gStatusLock) {
    note("FAILED: no lock");
    return false;
  }
  fConfig.act = gArgs.level >= 2;
  fConfig.lid = gArgs.lid != 0;
  fEngine = Engine(fConfig);
  char sleep[640] = {};   // the kernel's string is at most 512 bytes
  size_t len = sizeof sleep - 1;
  const int err = kernel_sysctlbyname("machdep.sm8750_sleep", sleep, &len, nullptr, 0);
  parseSleep(err ? nullptr : sleep, &fSleepOn, &fWakeMask);
  note("start: sm8750-policy=%u (%s), cover %s, Power Saver GPU ceiling %u MHz, keyboard wake hold-off %u ms",
       gArgs.level, fConfig.act ? "acting" : "decisions only: nothing sent",
       fConfig.lid ? "acted on" : "not acted on (sm8750-policy-lid=0)", kPowerSaverGpuKhz / 1000, kHoldoffMs);
  const char *const state = fSleepOn ? "on" : "off (sm8750-sleep=1 turns it on)";
  const char *const wakeKey = fWakeMask & kWakePowerKey ? "power key" : "-";
  const char *const wakeLid = fWakeMask & kWakeLid ? ", cover open" : ", NO cover-open wake";
  const char *const wakeKbd = fWakeMask & kWakeKeyboard ? ", keyboard" : "";
  if (err)
    note("system sleep: machdep.sm8750_sleep unreadable (error %d): taken as no sleep, the cover only locks", err);
  else
    note("system sleep: %s, wake mask %#x (%s%s%s); machdep.sm8750_sleep: %.120s", state, fWakeMask, wakeKey, wakeLid, wakeKbd, sleep);
  gPolicy = this;
  fillOid(gOidStatus, "sm8750_policy", CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, sysctlStatus, "A",
          "Sm8750Policy: inputs, decisions and counters");
  fillOid(gOidLpm, "sm8750_policy_lpm", CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, sysctlLpm, "I",
          "Sm8750Policy: macOS Low Power Mode (0/1), mirrored by erhai-thermald");
  sysctl_register_oid(&gOidStatus);
  sysctl_register_oid(&gOidLpm);
  setProperty("sm8750-policy", gArgs.level, 32);
  // The services watched: their appearance (now or later) is an event; the board's keyboard, the power source and NativeGopDisplay are also
  // listened to (each change of theirs a message: no polling).
  static const char *const kWatched[] = {SM8750_KEYBOARD_SERVICE, "IOPMPowerSource", "NativeGopDisplay", "Sm8750Thermal", "Sm8750Gpu"};
  for (unsigned i = 0; i < sizeof kWatched / sizeof kWatched[0]; ++i) {
    OSDictionary *match = i == 0 ? IOService::nameMatching(kWatched[i]) : IOService::serviceMatching(kWatched[i]);
    if (!match) continue;
    const uintptr_t ref = i == 0 ? kRefKeyboard : i == 1 ? kRefPower : i == 2 ? kRefDisplay : kRefOther;
    IOService::addMatchingNotification(gIOPublishNotification, match, &Sm8750Policy::published, this, reinterpret_cast<void *>(ref));
    match->release();
  }
  if (IOPMrootDomain *root = getPMRootDomain()) {
    root->registerInterest(gIOGeneralInterest, &Sm8750Policy::rootInterest, this, nullptr);
    // The system's own maintenance wakes have other keys: not served, a sleeping tablet stays asleep for them.
    const OSSymbol *settings[] = {OSSymbol::withCString(kIOPMSettingAutoWakeCalendarKey), nullptr};
    const IOReturn r = root->registerPMSettingController(settings, &Sm8750Policy::wakeDate, this, 0, &fWakeDates);
    if (r != kIOReturnSuccess) note("scheduled wakes: not registered (%#x)", r);
    OSSafeReleaseNULL(settings[0]);
  }
  registerService();
  kick(kService);   // the first turn, whatever is published yet
  thread_t t = nullptr;
  if (kernel_thread_start(&Sm8750Policy::threadMain, this, &t) != KERN_SUCCESS) {
    note("FAILED: no thread");
    return true;
  }
  thread_deallocate(t);
  sm8750_policy_stage = 1;
  return true;
}

void Sm8750Policy::kick(uint32_t bits)
{
  IOLockLock(fLock);
  fPending |= bits;
  IOLockWakeup(fLock, &fPending, false);
  IOLockUnlock(fLock);
}

bool Sm8750Policy::published(void *target, void *ref, IOService *service, IONotifier *)
{
  Sm8750Policy *self = static_cast<Sm8750Policy *>(target);
  const uintptr_t which = reinterpret_cast<uintptr_t>(ref);
  if (which == kRefDisplay) {
    self->adoptDisplay(service);
    self->kick(kDisplay);
    return true;
  }
  IOService **slot = which == kRefKeyboard ? &self->fKeyboard : which == kRefPower ? &self->fPowerSource : nullptr;
  if (slot && !*slot) {
    service->retain();
    if (__atomic_exchange_n(slot, service, __ATOMIC_ACQ_REL)) service->release();
    else service->registerInterest(gIOGeneralInterest, &Sm8750Policy::interest, self, ref);
    note("watching %s (%s)", service->getMetaClass()->getClassName(), which == kRefKeyboard ? "the cover" : "the power source");
  }
  self->kick(which == kRefKeyboard ? kKeyboard : which == kRefPower ? kPower : kService);
  return true;
}

IOReturn Sm8750Policy::interest(void *target, void *ref, UInt32 type, IOService *provider, void *arg, vm_size_t)
{
  Sm8750Policy *self = static_cast<Sm8750Policy *>(target);
  if (reinterpret_cast<uintptr_t>(ref) == kRefKeyboard && type == kIOMessageServicePropertyChange) {
    // ErhaiKeyboard sets the property, then messages its name: a rising gpio95 is counted here, so a quick 0 -> 1 -> 0 between two
    // turns of the thread is not lost.
    const char *name = static_cast<const char *>(arg);
    if (name && !strcmp(name, "erhai-keyboard-status") && numberProperty(provider, "erhai-keyboard-status") == 1)
      __atomic_add_fetch(&self->fStatusRises, 1u, __ATOMIC_ACQ_REL);
    self->kick(kKeyboard);
    return kIOReturnSuccess;
  }
  if (reinterpret_cast<uintptr_t>(ref) == kRefDisplay && type == kIOMessageServicePropertyChange) {
    // NativeGopDisplay, inside its gated power change: the property is already set; only counted and the thread woken.
    const char *name = static_cast<const char *>(arg);
    if (name && !strcmp(name, "sm8750-display-power")) {
      __atomic_add_fetch(&self->fDisplayMessages, 1u, __ATOMIC_ACQ_REL);
      self->kick(kDisplay);
    }
    return kIOReturnSuccess;
  }
  if (reinterpret_cast<uintptr_t>(ref) == kRefPower && type == kIOPMMessageBatteryStatusHasChanged) {
    self->kick(kPower);
    return kIOReturnSuccess;
  }
  return kIOReturnUnsupported;
}

IOReturn Sm8750Policy::rootInterest(void *target, void *, UInt32 type, IOService *, void *arg, vm_size_t)
{
  Sm8750Policy *self = static_cast<Sm8750Policy *>(target);
  if (type == kIOPMMessageClamshellStateChange) {
    __atomic_store_n(&self->fRootClamshell, uint32_t(uintptr_t(arg)) & (kClamshellStateBit | kClamshellSleepBit), __ATOMIC_RELEASE);
    __atomic_add_fetch(&self->fRootClamshellSeen, 1u, __ATOMIC_ACQ_REL);
    self->kick(kRoot);
    return kIOReturnSuccess;
  }
  if (type == kIOMessageSystemHasPoweredOn) {
    self->kick(kRoot);   // after a wake: everything read again
    return kIOReturnSuccess;
  }
  return kIOReturnUnsupported;
}

// A NativeGopDisplay published (or found by class): kept when the slot is empty, or when it says it messages its display power and
// the one kept does not (D6's second instance shares the class). Its interest is registered before the first read of the property,
// so no change between the two is lost.
void Sm8750Policy::adoptDisplay(IOService *service)
{
  if (!service) return;
  const bool marked = numberProperty(service, kDisplayMessagesKey) == 1;
  IOLockLock(fDisplayLock);
  if (service == fDisplay || (fDisplay && (fDisplayMarked || !marked))) {
    IOLockUnlock(fDisplayLock);
    return;
  }
  IOService *old = fDisplay;
  IONotifier *oldInterest = fDisplayInterest;
  service->retain();
  fDisplay = service;
  fDisplayMarked = marked;
  fDisplayInterest = service->registerInterest(gIOGeneralInterest, &Sm8750Policy::interest, this, reinterpret_cast<void *>(kRefDisplay));
  IOLockUnlock(fDisplayLock);
  if (oldInterest) oldInterest->remove();
  OSSafeReleaseNULL(old);
  if (marked)
    note("watching NativeGopDisplay (the display power: a message per change, no tick)");
  else
    note("watching NativeGopDisplay (the display power; it publishes no %s: until one of its messages is seen it is read every 5 s "
         "while a keyboard wake could come)", kDisplayMessagesKey);
}

IOService *Sm8750Policy::copyDisplay(bool *marked)
{
  IOLockLock(fDisplayLock);
  IOService *d = fDisplay;
  if (d) d->retain();
  *marked = fDisplayMarked;
  IOLockUnlock(fDisplayLock);
  return d;
}

// Every input, fresh. Cheap: a few registry property reads.
Inputs Sm8750Policy::gather()
{
  Inputs in;
  IOService *kb = __atomic_load_n(&fKeyboard, __ATOMIC_ACQUIRE);
  in.attached = numberProperty(kb, "erhai-keyboard-attached") == 1;
  IOService *ps = __atomic_load_n(&fPowerSource, __ATOMIC_ACQUIRE);
  const int ext = numberProperty(ps, "ExternalConnected");
  in.power = ext < 0 ? Power::unknown : ext ? Power::external : Power::battery;
  bool marked = false;
  IOService *display = copyDisplay(&marked);
  if (!display) {   // (the publish notification normally finds it first)
    if (IOService *d = copyByClass("NativeGopDisplay")) {
      adoptDisplay(d);
      d->release();
      display = copyDisplay(&marked);
    }
  }
  const int on = numberProperty(display, "sm8750-display-power");
  OSSafeReleaseNULL(display);
  in.screen = on < 0 ? Screen::unknown : on ? Screen::on : Screen::off;
  in.displayEvents = displayEvents(marked, __atomic_load_n(&fDisplayMessages, __ATOMIC_ACQUIRE));
  in.sleepOn = fSleepOn;
  in.wakeMask = fWakeMask;
  // Read the lid after display discovery. The policy decision sees this sample plus any
  // revocation delivered before the grant check, not a later property change still in flight.
  const int hall = numberProperty(kb, "erhai-keyboard-hall");
  in.lid = hall < 0 ? Lid::unknown : hall ? Lid::open : Lid::closed;
  in.lpm = __atomic_load_n(&gLpm, __ATOMIC_ACQUIRE) != 0;
  return in;
}

// Sm8750Thermal's / Sm8750Gpu's platform function: taken, the service absent (not published yet, or inert), or no such function.
Result Sm8750Policy::call(const char *service, const char *function, uint32_t value, uint32_t client)
{
  IOService *s = copyByClass(service);
  if (!s) return Result::absent;
  const IOReturn r = s->callPlatformFunction(function, false, reinterpret_cast<void *>(uintptr_t(value)),
                                             reinterpret_cast<void *>(uintptr_t(client)), nullptr, nullptr);
  s->release();
  return r == kIOReturnSuccess ? Result::taken : Result::unsupported;
}

bool Sm8750Policy::perform(const Actions &a, const Inputs &in, bool fromThread, const erhaitouch::WakeGrant *grant)
{
  IOPMrootDomain *root = getPMRootDomain();
  const char *would = fConfig.act ? "" : "would send ";
  for (unsigned i = 0; i < a.n; ++i) {
    const sm8750policy::Action &x = a.a[i];
    switch (x.kind) {
      case Kind::root:
        __atomic_add_fetch(&fRootSent, 1u, __ATOMIC_RELAXED);
        if (fConfig.act && root) root->receivePowerNotification(x.value);
        note("root domain: %s%s (%s)", would, rootName(x.value), x.why);
        break;
      case Kind::userActive:
        // ErhaiKeyboard.cpp publishes the lid before notifying us. After the
        // root lookup check both the property and any revocation already delivered.
        if (grant && (!root || numberProperty(__atomic_load_n(&fKeyboard, __ATOMIC_ACQUIRE), "erhai-keyboard-hall") != 1 ||
                      !grant->valid())) return false;
        if (fConfig.act && root) root->requestUserActive(this, x.why);
        __atomic_add_fetch(&fUserActive, 1u, __ATOMIC_RELAXED);
        note("root domain: %s (%s)", !fConfig.act ? "would request user active" :
             root ? "user active requested" : "user active unavailable", x.why);
        break;
      case Kind::thermalProfile: {
        ++fProfileCalls;
        const Result r = fConfig.act ? call("Sm8750Thermal", "sm8750-thermal-profile", x.value) : Result::taken;
        if (fromThread) fEngine.profileDone(x.value, r);
        if (r == Result::unsupported && !fProfileMissingLogged) {
          fProfileMissingLogged = true;
          note("Sm8750Thermal does not take \"sm8750-thermal-profile\": Low Power Mode changes the GPU ceiling only");
        } else if (r == Result::absent) {
          note("Sm8750Thermal profile %u (%s): no Sm8750Thermal service yet", x.value, x.why);
        } else if (r == Result::taken) {
          note("Sm8750Thermal: %sprofile %u (%s)", would, x.value, x.why);
        }
        break;
      }
      case Kind::gpuCeiling: {
        ++fGpuCalls;
        const Result r = fConfig.act ? call("Sm8750Gpu", "sm8750-gpu-ceiling", x.value, kGpuClientPolicy) : Result::taken;
        if (r == Result::taken)
          note("Sm8750Gpu: %sGPU ceiling %u MHz (%s)", would, x.value / 1000, x.why);
        else if (!fGpuMissingLogged) {
          fGpuMissingLogged = true;
          note("Sm8750Gpu: GPU ceiling %u MHz not taken (%s): asked again when Sm8750Gpu is published",
               x.value / 1000, r == Result::absent ? "no Sm8750Gpu service: inert without sm8750-gpu=2" : "no \"sm8750-gpu-ceiling\"");
        }
        if (fromThread) fEngine.gpuDone(x.value, r);
        break;
      }
    }
  }
  (void)in;
  return true;
}

void Sm8750Policy::describe(const Inputs &in, const View &v)
{
  IOLockLock(gStatusLock);
  snprintf(gStatus, sizeof gStatus,
           "level %u (%s); cover %s, %sattached; %s; display %s; Low Power Mode %u; sleep %s, wake mask %#x; close: %s "
           "(%s); profile %s (%s); GPU ceiling %u MHz (written %u); keyboard wake %u, latch %u; sent: root %u, user-active %u, "
           "profile %u, gpu %u; power keys %u, keyboard wakes %u, input changes %u; display messages %u (%s), tick %u ms\n",
           gArgs.level, fConfig.act ? "acting" : "decisions only", lidName(in.lid), in.attached ? "" : "not ", powerName(in.power),
           screenName(in.screen), in.lpm ? 1u : 0u, in.sleepOn ? "on" : "off", in.wakeMask,
           closeName(v.close), v.closeWhy, profileName(v.profile), v.profileWhy, v.gpuKhz / 1000, fEngine.gpuWritten() / 1000,
           v.keyboardWake ? 1u : 0u, v.keyboardLatch ? 1u : 0u, __atomic_load_n(&fRootSent, __ATOMIC_RELAXED),
           __atomic_load_n(&fUserActive, __ATOMIC_RELAXED), fProfileCalls, fGpuCalls, __atomic_load_n(&fKeys, __ATOMIC_RELAXED),
           fKbdWakes, fInputChanges, __atomic_load_n(&fDisplayMessages, __ATOMIC_ACQUIRE),
           in.displayEvents ? "events" : "polled", fEngine.tickMs(in));
  IOLockUnlock(gStatusLock);
}

void Sm8750Policy::publishView(const View &v, const Inputs &in)
{
  const bool first = !fHaveView;
  struct { const char *key; uint64_t now, before; } numbers[] = {
    {"sm8750-policy-gpu-khz", v.gpuKhz, fLastView.gpuKhz},
    {"sm8750-policy-keyboard-wake", v.keyboardWake, fLastView.keyboardWake},
    {"sm8750-policy-keyboard-latch", v.keyboardLatch, fLastView.keyboardLatch},
    {"sm8750-policy-lpm", in.lpm, fLast.lpm},
  };
  bool changed = false;
  for (auto &n : numbers)
    if (first || n.now != n.before) {
      setProperty(n.key, n.now, 32);
      changed = true;
    }
  if (first || v.close != fLastView.close) {
    setProperty("sm8750-policy-close", closeName(v.close));
    changed = true;
  }
  if (first || v.profile != fLastView.profile) {
    setProperty("sm8750-policy-profile", v.profile == Profile::saver ? "saver" : "balanced");
    changed = true;
  }
  fLastView = v;
  fHaveView = true;
  if (changed) {
    setProperty("sm8750-policy-changes", uint64_t(++fChanges), 32);
    messageClients(kIOMessageServicePropertyChange, const_cast<char *>("sm8750-policy"));
  }
}

void Sm8750Policy::threadMain(void *self, wait_result_t) { static_cast<Sm8750Policy *>(self)->run(); }

void Sm8750Policy::run()
{
  sm8750_policy_stage = 2;
  uint32_t tick = 0, clamshellSeen = 0;
  for (;;) {
    IOLockLock(fLock);
    while (!fPending) {
      if (!tick) {
        IOLockSleep(fLock, &fPending, THREAD_UNINT);
        continue;
      }
      uint64_t deadline = 0;
      clock_interval_to_deadline(tick, kMillisecondScale, &deadline);
      if (IOLockSleepDeadline(fLock, &fPending, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) break;
    }
    const uint32_t bits = fPending;
    fPending = 0;
    IOLockUnlock(fLock);

    const uint64_t now = nowMs();
    const Inputs in = gather();
    const bool inputsChanged = !fHaveLast || in.lid != fLast.lid || in.attached != fLast.attached || in.power != fLast.power ||
                               in.screen != fLast.screen || in.lpm != fLast.lpm;
    if (inputsChanged && logged(++fInputChanges))
      note("inputs: cover %s%s, %s, display %s, Low Power Mode %s (change %u)", lidName(in.lid),
           in.lid == Lid::unknown ? "" : in.attached ? " (attached)" : " (no cover attached)", powerName(in.power), screenName(in.screen),
           in.lpm ? "on" : "off", fInputChanges);
    const Actions a = fEngine.step(in, now);
    perform(a, in, true);
    // gpio95 rising since the last turn: a display wake if the rules allow it.
    const uint32_t rises = __atomic_load_n(&fStatusRises, __ATOMIC_ACQUIRE);
    if (rises != fStatusRisesSeen) {
      fStatusRisesSeen = rises;
      Actions out;
      const char *why = "";
      const bool wake = fEngine.keyboardRise(in, now, out, &why);
      if (wake) ++fKbdWakes;
      if (wake || logged(rises)) note("keyboard: gpio95 rising (%u): %s", rises, why);
      perform(out, in, true);
    }
    const uint32_t seen = __atomic_load_n(&fRootClamshellSeen, __ATOMIC_ACQUIRE);
    if (seen != clamshellSeen) {
      clamshellSeen = seen;
      const uint32_t s = __atomic_load_n(&fRootClamshell, __ATOMIC_ACQUIRE);
      if (logged(seen))
        note("root domain says: clamshell %s, closing %s", s & kClamshellStateBit ? "closed" : "open",
             s & kClamshellSleepBit ? "sleeps" : "does not sleep");
    }
    const View v = view(fConfig, in, fEngine.seenOpen());
    if (inputsChanged || !fHaveView || v.close != fLastView.close || v.profile != fLastView.profile)
      if (logged(fInputChanges))
        note("decision: closing the cover: %s (%s); profile %s (%s); GPU ceiling %u MHz; keyboard wake %s, latch %s", closeName(v.close),
             v.closeWhy, profileName(v.profile), v.profileWhy, v.gpuKhz / 1000, v.keyboardWake ? "on" : "off",
             v.keyboardLatch ? "on" : "off");
    publishView(v, in);
    describe(in, v);
    fLast = in;
    fHaveLast = true;
    tick = fEngine.tickMs(in);
    if (tick && !fDisplayPollLogged) {
      fDisplayPollLogged = true;   // once a boot
      note("keyboard wake: NativeGopDisplay sends no display-power messages (%s): its sm8750-display-power is read every %u ms while "
           "the cover is open and attached (the fallback of an older KC)",
           __atomic_load_n(&fDisplay, __ATOMIC_ACQUIRE) ? "no sm8750-display-power-messages, none seen" : "not found yet",
           Engine::kTickMs);
    }
    (void)bits;
  }
}

IOReturn Sm8750Policy::callPlatformFunction(const OSSymbol *functionName, bool waitForFunction, void *param1, void *param2,
                                           void *param3, void *param4)
{
  if (functionName && functionName->isEqualTo("sm8750-policy-power-key")) {
    const Inputs in = gather();
    Actions out;
    const char *why = "";
    const uint32_t held = uint32_t(uintptr_t(param1));
    const Key k = fEngine.powerKey(in, held, out, &why);
    const uint32_t n = __atomic_add_fetch(&fKeys, 1u, __ATOMIC_ACQ_REL);
    if (logged(n))
      note("power key: short press (%u ms), display %s: %s%s", held, screenName(in.screen), why,
           k == Key::passThrough ? " (macOS's HID Power usage)" : "");
    perform(out, in, false);
    return k == Key::passThrough ? kIOReturnUnsupported : kIOReturnSuccess;
  }
  if (functionName && functionName->isEqualTo("sm8750-policy-touch-wake")) {
    auto *grant = static_cast<erhaitouch::WakeGrant *>(param2);
    IOService *kb = __atomic_load_n(&fKeyboard, __ATOMIC_ACQUIRE);
    Inputs in;
    Actions out;
    if (!kb || kb != param1 || !touchWake(fConfig, grant, [this] { return gather(); }, in, out) ||
        kb->isInactive())
      return kIOReturnNotReady;
    if (!grant) return getPMRootDomain() ? kIOReturnSuccess : kIOReturnNotReady;
    return perform(out, in, false, grant) ? kIOReturnSuccess : kIOReturnNotReady;
  }
  if (functionName && functionName->isEqualTo("sm8750-policy-keyboard-wake")) {
    const Inputs in = gather();
    const View v = view(fConfig, in, false);
    if (param1) *static_cast<bool *>(param1) = fConfig.act && v.keyboardLatch;
    if (param2) *static_cast<bool *>(param2) = fConfig.act && v.keyboardWake;
    return kIOReturnSuccess;
  }
  return IOService::callPlatformFunction(functionName, waitForFunction, param1, param2, param3, param4);
}
