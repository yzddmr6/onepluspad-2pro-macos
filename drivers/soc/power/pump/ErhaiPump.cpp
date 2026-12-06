// SPDX-License-Identifier: BSD-2-Clause-Patent
// The charge pump driver. One kernel thread at the highest fixed priority owns the SUPERVOOC session of the two
// SC8547A (PumpSession.h), the three software I2C buses (TimedI2c.h: one per pump and the D+/D- switch's) and the
// primary pump's interrupt line; the charge model in ErhaiPower drives the session through PumpLink.h. The session's
// interrupt handler runs with interrupts masked on the thread's CPU, so the I2C of one frame is never interrupted.
// Hardware reference: linux-sm8750 923afcd8b90b809a1a2925408b03434fe92df3ce, drivers/power/supply/sc8547a.c (the
// threaded interrupt, the suspend), drivers/usb/typec/mux/wcd939x-usbss.c (wcd939x_usbss_dpdm_switch_fast_charge and
// the paged register map), drivers/pinctrl/qcom/pinctrl-sm8750.c and arch/arm64/boot/dts/qcom/sm8750-erhai.dts.
// This driver is the only writer of the WCD939x USB subsystem. Anything else that is to change its switches (the SBU
// or DisplayPort routing) goes through an export of this driver, so the paged accesses and the refusal while
// DisplayPort holds the switch stay in one place.
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <machine/machine_routines.h>
#include <mach/thread_act.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <mach/thread_policy.h>
#include <sys/random.h>
#include <PianoIrq.h>
#include "PumpSession.h"
#include "PumpLink.h"
#include "TimedI2c.h"
#include "ErhaiPumpBoard.h"
#include "PumpRegisters.h"
#include "ErhaiUsbss.h"
#include "UsbssSwitch.h"

// PianoThermal: the last good reading of a connector thermistor by its name, with its uptime in ms; 0 or negative.
extern "C" int piano_thermal_connector(const char *name, int32_t *milliC, uint64_t *atMs);

namespace erhaipump {
namespace {
using erhaipower::PumpFeed;
using erhaipower::PumpPower;

// TLMM CTL (pinctrl-sm8750.c PINGROUP): pull 1:0, function 5:2, drive strength 8:6, output enable 9,
// eGPIO present 11, eGPIO apps enable 12. IO: input level bit 0, output value bit 1.
constexpr uint32_t kCtlPullUp = 3, kCtlFunction = 0xfu << 2, kCtlConfig = 0x3ffu, kCtlOutputEnable = 1u << 9,
                   kCtlEgpioPresent = 1u << 11, kCtlEgpioEnable = 1u << 12;
constexpr uint8_t kRxDataDone = 0x02;     // the RX status byte (0x2f) of the primary
constexpr uint64_t kConnectorMaxAgeMs = 3000;     // PianoThermal reads the thermistors about once a second
constexpr uint32_t kStretchNs = 1000000;          // a clock held low this long ends the transfer
constexpr uint32_t kSleepAckUs = 5000000;         // the answer to a sleep notification comes within this
constexpr uint64_t kSleepRetryMs = 1100;          // a failed stop is over once the pumps' 1 s watchdog ran out
constexpr uint32_t kTelemetryMs = 1000;
// Bounded wait for wcd939x_usbss_switch_update over 100 kHz I2C (~15 transfers + 50 us settling).
constexpr uint64_t kDpReqTimeoutMs = 500;
// The highest fixed priority a kernel thread gets: the kernel task's base (BASEPRI_KERNEL 81) plus this importance
// reaches its maximum, MAXPRI_KERNEL 95 (thread_policy.c thread_recompute_priority clamps there).
constexpr integer_t kImportance = 95 - 81;

uint64_t uptimeMs()
{
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
uint64_t ticks(uint64_t ns)
{
    uint64_t t;
    nanoseconds_to_absolutetime(ns, &t);
    return t;
}
// Each minimum gets two ticks more: one for the truncation of the conversion, one for a counter read that lags its
// edge.
I2cTiming timing(const uint32_t (&ns)[8])
{
    uint64_t t[8];
    for (unsigned i = 0; i < 8; ++i) t[i] = ticks(ns[i]) + 2;
    return {t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], ticks(kStretchNs)};
}

struct Gpio {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *regs = nullptr;
    unsigned number = 0;
    uint32_t ctl = 0, io = 0;   // as found when the pin was taken

    bool open(unsigned n)
    {
        if (map) return true;
        IODeviceMemory *memory = IODeviceMemory::withRange(kTlmm + n * 0x1000ULL, 4096);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        OSSafeReleaseNULL(memory);
        if (!map) return false;
        regs = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        number = n;
        return true;
    }
    void snapshot()
    {
        ctl = regs[0];
        io = regs[1];
    }
    // The island TLMM owns an eGPIO pin while its apps enable bit is clear.
    bool island() const { return (ctl & kCtlEgpioPresent) && !(ctl & kCtlEgpioEnable); }
    bool high() const { return regs[1] & 1; }
    // Strongly ordered memory and a barrier: the write has reached the pin when this returns.
    void write(unsigned word, uint32_t value)
    {
        regs[word] = value;
        __builtin_arm_dsb(0xf);
    }
    void close()
    {
        OSSafeReleaseNULL(map);
        regs = nullptr;
    }
};

// GPIO function, input with the pull-up: an open-drain line released high; output enable pulls it low. A pin the
// island TLMM can own (eGPIO) is driven by the apps TLMM only with its apps enable bit set, which is what the Linux
// pin controller does when it muxes such a pin (pinctrl-msm.c msm_pinmux_set_mux); give() puts the bit back as found.
uint32_t released(uint32_t ctl)
{
    ctl = (ctl & ~(kCtlFunction | kCtlOutputEnable | 3u)) | kCtlPullUp;
    return ctl & kCtlEgpioPresent ? ctl | kCtlEgpioEnable : ctl;
}

// One software I2C bus on two TLMM pins, taken for the life of the driver.
struct Bus {
    Gpio sda, scl;
    TimedI2c io;
    uint32_t sdaFree = 0, sclFree = 0;
    bool taken = false;
    unsigned idle = 0;       // after take(): bit 0 SDA high, bit 1 SCL high
    uint32_t errors = 0;     // failed transfers
    int last = 0;            // the last transfer's result

    bool map(const unsigned pins[2]) { return sda.open(pins[0]) && scl.open(pins[1]); }
    void take(const I2cTiming &timing)
    {
        sda.snapshot();
        scl.snapshot();
        sdaFree = released(sda.ctl);
        sclFree = released(scl.ctl);
        sda.write(0, sdaFree);
        sda.write(1, 0);
        scl.write(0, sclFree);
        scl.write(1, 0);
        taken = true;
        io.configure({this,
            [](void *ctx, bool release) {
                auto *b = static_cast<Bus *>(ctx);
                b->sda.write(0, release ? b->sdaFree : b->sdaFree | kCtlOutputEnable);
            },
            [](void *ctx, bool release) {
                auto *b = static_cast<Bus *>(ctx);
                b->scl.write(0, release ? b->sclFree : b->sclFree | kCtlOutputEnable);
            },
            [](void *ctx) { return static_cast<Bus *>(ctx)->sda.high(); },
            [](void *ctx) { return static_cast<Bus *>(ctx)->scl.high(); },
            [](void *) { return mach_absolute_time(); }}, timing);
        IODelay(10);   // the pull-up raises a released line well within this
        idle = (sda.high() ? 1 : 0) | (scl.high() ? 2 : 0);
    }
    void give()
    {
        if (!taken) return;
        Gpio *const pins[] = {&sda, &scl};
        const uint32_t free[] = {sdaFree, sclFree};
        for (unsigned i = 0; i < 2; ++i) {
            pins[i]->write(0, free[i]);
            pins[i]->write(1, pins[i]->io & 2);
            pins[i]->write(0, pins[i]->ctl);
        }
        taken = false;
    }
    int count(int result)
    {
        last = result;
        if (result) ++errors;
        return result;
    }
    int read(uint8_t address, uint8_t reg, uint8_t *data, unsigned n)
    {
        return count(io.writeRead(address, &reg, 1, data, n));
    }
    int write(uint8_t address, const uint8_t *bytes, unsigned n) { return count(io.write(address, bytes, n)); }
};

struct Props {
    OSDictionary *dict = OSDictionary::withCapacity(40);
    ~Props() { OSSafeReleaseNULL(dict); }
    void num(const char *key, uint64_t value, unsigned bits = 32)
    {
        OSNumber *n = OSNumber::withNumber(value, bits);
        if (dict && n) dict->setObject(key, n);
        OSSafeReleaseNULL(n);
    }
    void text(const char *key, const char *value)
    {
        OSString *s = OSString::withCString(value);
        if (dict && s) dict->setObject(key, s);
        OSSafeReleaseNULL(s);
    }
    void flag(const char *key, bool value)
    {
        if (dict) dict->setObject(key, value ? kOSBooleanTrue : kOSBooleanFalse);
    }
    void put(const char *key, Props &child)
    {
        if (dict && child.dict) dict->setObject(key, child.dict);
    }
    void publish(IOService *service, const char *key)
    {
        if (dict) service->setProperty(key, dict);
    }
};

// Pin ownership as found: CTL, its function number and eGPIO bits (bit 0 present, bit 1 apps enable).
void describe(Props &p, const Bus &b)
{
    const Gpio *pins[] = {&b.sda, &b.scl};
    const char *names[][3] = {{"sda-gpio", "sda-function", "sda-egpio"}, {"scl-gpio", "scl-function", "scl-egpio"}};
    for (unsigned i = 0; i < 2; ++i) {
        p.num(names[i][0], pins[i]->number);
        p.num(names[i][1], (pins[i]->ctl & kCtlFunction) >> 2);
        p.num(names[i][2], (pins[i]->ctl >> 11) & 3);
    }
    p.num("sda-ctl", b.sda.ctl);
    p.num("scl-ctl", b.scl.ctl);
    p.num("idle-lines", b.idle);
}

int scaled(const sc8547a::Adc &a, const uint8_t d[2])
{
    return int((uint32_t(d[0] & a.highMask) << 8 | d[1]) * a.num / a.den);
}

// What PumpSession publishes; compared as a whole, so it is built from zero every time.
struct Telemetry {
    bool ready, ppsReady, held, irqLive;
    uint8_t end;
    bool responded, delivering, needsBuckOff, buckReady, blocked, faulted;
    const char *lastExit, *lastRetry;
    uint32_t exits, code, rehandshakes, rxErrors, txErrors, missedAsks, attachment;
    int32_t model, ibus[2], vbusMv, vbatMv, connectorMc[2], connectorResult[2];
    uint64_t frames, framesOver1Ms;
    uint32_t maxFrameUs, maxGapMs, i2cErrors[3];
};
}  // namespace
}  // namespace erhaipump

using namespace erhaipump;

class ErhaiPump : public IOService {
    OSDeclareDefaultStructors(ErhaiPump)
    // The pump thread's, once it runs.
    Bus pumps[2], usbss;
    Gpio irqGpio;
    pianoirq::tlmm::Pin irqPin{};
    pianoirq::Waiter own{};
    volatile uint32_t *word = nullptr;   // the thread's wake-up word: the pin's while it has one
    Session *session = nullptr;
    bool ready = false, irqAttached = false, switchPresent = false, held = false;
    bool usable = false;         // a session of either kind can open: SUPERVOOC (ready) or PPS (the primary pump)
    PumpStatus status{};
    uint8_t activeKind = PumpWant::Svooc;
    uint32_t attachment = 0;     // of the last step()
    uint64_t random = 0;
    // Telemetry taps.
    int32_t ibus[2] = {}, vbusMv = 0, vbatMv = 0, connectorMc[2] = {}, connectorResult[2] = {kENODATA, kENODATA};
    uint64_t frames = 0, framesOver1Ms = 0, lastFrameMs = 0;
    uint32_t maxFrameUs = 0, maxGapMs = 0;
    Telemetry published{};
    uint64_t publishedAt = 0;
    bool publishPending = false;
    // Shared with the other threads, under lock.
    IOLock *lock = nullptr;
    bool quit = false, finished = false, threadStarted = false;
    bool modelWoke = false;        // ErhaiPower changed its want
    bool dpReqBusy = false, dpReqPending = false, dpReqDone = false;
    bool dpReqDp = false, dpReqUsb = false;
    uint8_t dpReqOrientation = 0;
    int dpReqResult = 0;
    void *sleepRef = nullptr;      // a sleep notification waiting for the thread's answer
    uint32_t sleepMessage = 0;
    bool resumed = false;          // the system did not sleep after all, or woke
    IONotifier *sleepNotifier = nullptr;

    static void entry(void *self, wait_result_t) { static_cast<ErhaiPump *>(self)->run(); }
    static void wakeEntry(void *self);
    static IOReturn sleepEntry(void *target, void *, UInt32 type, IOService *, void *argument, vm_size_t);
    void kick() { pianoirq::kick(__atomic_load_n(&word, __ATOMIC_ACQUIRE)); }
    void run();
    void setUp();
    void tearDown();
    void probeBus(Bus &b, const unsigned pins[2], const I2cTiming &t, Props &p);
    bool frame(uint64_t wokeAt);
    void sleepRequest(uint64_t now, uint64_t &retryAt);
    void telemetry(uint64_t now);
    void publishTelemetry(const Telemetry &t);
    void sleepUntil(uint32_t seen, uint64_t deadline);
    Hardware hardware();
    // Hardware.
    int pumpRead(unsigned chip, uint8_t reg, uint8_t *data, unsigned n);
    int pumpWrite(unsigned chip, const uint8_t *bytes, unsigned n);
    int switchPage(uint16_t reg);
    int switchRead(uint16_t reg, uint8_t *value);
    int switchWrite(uint16_t reg, uint8_t value);
    usbss::UsbssIo usbssIo();
    int routeDpdm(bool pump);
    void handleDpRequest();
    void failPendingDp(int err, bool enterHold = false);
    int connectorTemp(unsigned which, int *mc);
public:
    int setDpMode(bool dp, bool usb, uint8_t orientation);
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
};
OSDefineMetaClassAndStructors(ErhaiPump, IOService)

// ---- the session's hardware ----

int ErhaiPump::pumpRead(unsigned chip, uint8_t reg, uint8_t *data, unsigned n)
{
    return pumps[chip & 1].read(kPumpAddress, reg, data, n);
}
int ErhaiPump::pumpWrite(unsigned chip, const uint8_t *bytes, unsigned n)
{
    return pumps[chip & 1].write(kPumpAddress, bytes, n);
}

// regmap's paged range of the WCD939x (selector 0x00, 0x100-byte window, no cache): the selector is read before
// each access and written when it differs.
int ErhaiPump::switchPage(uint16_t reg)
{
    uint8_t page = 0;
    int ret = usbss.read(kUsbssAddress, usbss::kPageSelect, &page, 1);
    if (!ret && page != uint8_t(reg >> 8)) {
        const uint8_t tx[] = {usbss::kPageSelect, uint8_t(reg >> 8)};
        ret = usbss.write(kUsbssAddress, tx, sizeof tx);
    }
    return ret;
}
int ErhaiPump::switchRead(uint16_t reg, uint8_t *value)
{
    const int ret = switchPage(reg);
    return ret ? ret : usbss.read(kUsbssAddress, uint8_t(reg), value, 1);
}
int ErhaiPump::switchWrite(uint16_t reg, uint8_t value)
{
    const int ret = switchPage(reg);
    const uint8_t tx[] = {uint8_t(reg), value};
    return ret ? ret : usbss.write(kUsbssAddress, tx, sizeof tx);
}

// Global pointer to the active WCD939x-USBSS owner, drained before tearDown() frees the bus or lock.
static ErhaiPump *gUsbssOwner = nullptr;
static uint32_t gUsbssCalls = 0;

usbss::UsbssIo ErhaiPump::usbssIo()
{
    return {this,
        [](void *ctx, uint16_t reg, uint8_t *value) {
            return static_cast<ErhaiPump *>(ctx)->switchRead(reg, value);
        },
        [](void *ctx, uint16_t reg, uint8_t value) {
            return static_cast<ErhaiPump *>(ctx)->switchWrite(reg, value);
        },
        [](void *, uint32_t us) {
            // wcd939x-usbss.c switch off (35 us) / on (15 us) settling delay.
            IODelay(us);
        }};
}

// wcd939x_usbss_dpdm_switch_fast_charge. While DisplayPort holds the switch the pump route is refused and the way
// back writes nothing (a DisplayPort sink is never a VOOC adapter).
int ErhaiPump::routeDpdm(bool pump)
{
    return usbss::routeDpdm(usbssIo(), pump);
}

void ErhaiPump::failPendingDp(int err, bool enterHold)
{
    IOLockLock(lock);
    if (enterHold) held = true;
    if (dpReqPending) {
        dpReqPending = false;
        dpReqBusy = false;
        dpReqResult = err;
        dpReqDone = true;
        IOLockWakeup(lock, &dpReqDone, false);
    }
    IOLockUnlock(lock);
}

void ErhaiPump::handleDpRequest()
{
    IOLockLock(lock);
    if (!dpReqPending) {
        IOLockUnlock(lock);
        return;
    }
    const bool dp = dpReqDp, usb = dpReqUsb;
    const uint8_t orientation = dpReqOrientation;
    dpReqPending = false;
    IOLockUnlock(lock);

    const bool supervoocActive = status.end == PumpStatus::Running && activeKind == PumpWant::Svooc;
    const int ret = !switchPresent ? usbss::kErrNoDev
                    : held         ? usbss::kErrBusy
                                   : usbss::applyDpMode(usbssIo(), dp, usb, orientation, supervoocActive);

    IOLockLock(lock);
    dpReqResult = ret;
    dpReqDone = true;
    dpReqBusy = false;
    IOLockWakeup(lock, &dpReqDone, false);
    IOLockUnlock(lock);
}

int ErhaiPump::setDpMode(bool dp, bool usb, uint8_t orientation)
{
    if (orientation > 1) return usbss::kErrInval;
    IOLockLock(lock);
    if (quit || finished || !switchPresent) {
        IOLockUnlock(lock);
        return usbss::kErrNoDev;
    }
    if (held || dpReqBusy) {
        IOLockUnlock(lock);
        return usbss::kErrBusy;
    }
    dpReqDp = dp;
    dpReqUsb = usb;
    dpReqOrientation = orientation;
    dpReqDone = false;
    dpReqBusy = true;
    dpReqPending = true;
    IOLockUnlock(lock);
    kick();

    const uint64_t deadline = mach_absolute_time() + ticks(kDpReqTimeoutMs * 1000000ULL);
    IOLockLock(lock);
    while (!dpReqDone) {
        const int wait = IOLockSleepDeadline(lock, &dpReqDone, deadline, THREAD_UNINT);
        if (wait == THREAD_TIMED_OUT && !dpReqDone) {
            if (dpReqPending) {
                dpReqPending = false;
                dpReqBusy = false;
                dpReqDone = true;
            }
            IOLockUnlock(lock);
            return usbss::kErrTimedOut;
        }
    }
    const int ret = dpReqResult;
    IOLockUnlock(lock);
    return ret;
}

extern "C" int erhai_usbss_set_dp_mode(bool dp, bool usb, uint8_t orientation)
{
    __atomic_add_fetch(&gUsbssCalls, 1, __ATOMIC_ACQ_REL);
    ErhaiPump *owner = __atomic_load_n(&gUsbssOwner, __ATOMIC_ACQUIRE);
    const int ret = owner ? owner->setDpMode(dp, usb, orientation) : usbss::kErrNoDev;
    __atomic_sub_fetch(&gUsbssCalls, 1, __ATOMIC_RELEASE);
    return ret;
}

int ErhaiPump::connectorTemp(unsigned which, int *mc)
{
    int32_t milliC = 0;
    uint64_t at = 0;
    int ret = piano_thermal_connector(kConnectors[which & 1], &milliC, &at);
    if (!ret && uptimeMs() > at + kConnectorMaxAgeMs) ret = kENODATA;
    connectorResult[which & 1] = ret;
    if (!ret) *mc = connectorMc[which & 1] = milliC;
    return ret;
}

Hardware ErhaiPump::hardware()
{
    return {this,
        [](void *ctx, unsigned chip, uint8_t reg, uint8_t *value) {
            return static_cast<ErhaiPump *>(ctx)->pumpRead(chip, reg, value, 1);
        },
        [](void *ctx, unsigned chip, uint8_t reg, uint8_t value) {
            const uint8_t tx[] = {reg, value};
            return static_cast<ErhaiPump *>(ctx)->pumpWrite(chip, tx, sizeof tx);
        },
        [](void *ctx, unsigned chip, uint8_t reg, uint16_t *value) {
            auto *self = static_cast<ErhaiPump *>(ctx);
            uint8_t d[2];
            const int ret = self->pumpRead(chip, reg, d, 2);
            if (ret) return ret;
            *value = uint16_t(d[0] | d[1] << 8);
            // Telemetry: the pump-side readings and the frames, as the session reads them.
            if (reg == sc8547a::kIbus.reg) self->ibus[chip & 1] = scaled(sc8547a::kIbus, d);
            else if (chip == 0 && reg == sc8547a::kVbus.reg) self->vbusMv = scaled(sc8547a::kVbus, d);
            else if (chip == 0 && reg == sc8547a::kVbat.reg) self->vbatMv = scaled(sc8547a::kVbat, d);
            else if (chip == 0 && reg == sc8547a::kRxBuffer && (d[1] & kRxDataDone)) {
                const uint64_t now = uptimeMs();
                ++self->frames;
                if (self->lastFrameMs && now - self->lastFrameMs > self->maxGapMs)
                    self->maxGapMs = uint32_t(now - self->lastFrameMs);
                self->lastFrameMs = now;
            }
            return 0;
        },
        [](void *ctx, unsigned chip, uint8_t reg, uint16_t value) {
            const uint8_t tx[] = {reg, uint8_t(value), uint8_t(value >> 8)};
            return static_cast<ErhaiPump *>(ctx)->pumpWrite(chip, tx, sizeof tx);
        },
        [](void *ctx, bool pump) { return static_cast<ErhaiPump *>(ctx)->routeDpdm(pump); },
        [](void *ctx, unsigned which, int *mc) { return static_cast<ErhaiPump *>(ctx)->connectorTemp(which, mc); },
        [](void *) { return uptimeMs(); },
        // Drawn before the frame path from the kernel's generator; read_random is not called with interrupts masked.
        [](void *ctx) {
            auto *self = static_cast<ErhaiPump *>(ctx);
            const uint16_t v = uint16_t(self->random);
            self->random = self->random >> 16 | self->random << 48;
            return v;
        }};
}

// ---- the thread ----

void ErhaiPump::probeBus(Bus &b, const unsigned pins[2], const I2cTiming &t, Props &p)
{
    if (!b.map(pins)) {
        p.text("refused", "TLMM page does not map");
        return;
    }
    b.take(t);
    describe(p, b);
}

void ErhaiPump::setUp()
{
    Props probe, primary, secondary, sw, irq;
    const I2cTiming fast = timing(kFastModeNs);
    probeBus(pumps[0], kPumpPins[0], fast, primary);
    probeBus(pumps[1], kPumpPins[1], fast, secondary);
    // i2c3 has no clock-frequency in the device tree: the Linux GENI driver runs it at 100 kHz.
    probeBus(usbss, kUsbssPins, timing(kStandardModeNs), sw);

    // The interrupt line: sm8750-erhai.dts pps_cp_irq_default (function gpio, bias-pull-up, drive-strength 2, input).
    if (irqGpio.open(kIrqGpio)) {
        irqGpio.snapshot();
        irq.num("gpio", kIrqGpio);
        irq.num("ctl-found", irqGpio.ctl);
        if (irqGpio.island()) irq.text("refused", "pin owned by the island TLMM (eGPIO)");
        else {
            irqGpio.write(0, (irqGpio.ctl & ~kCtlConfig) | kCtlPullUp);
            char why[160] = {};
            irqAttached = irqPin.open("ErhaiPump", kIrqGpio, reinterpret_cast<uintptr_t>(irqGpio.regs),
                                      pianoirq::tlmm::Trigger::falling, why, sizeof why);
            if (irqAttached) __atomic_store_n(&word, &irqPin.s->gen[irqPin.slot], __ATOMIC_RELEASE);
            else irq.text("why", why);
        }
    } else irq.text("refused", "TLMM page does not map");
    irq.flag("attached", irqAttached);

    // The switch answers on its page selector. D+/D- found on the pump (a session cut short) go back to the SoC.
    if (usbss.taken) {
        uint8_t enable = 0, select = 0;
        switchPresent = !switchRead(usbss::kSwitchEnable, &enable) && !switchRead(usbss::kSwitchSelect0, &select);
        if (switchPresent) {
            const unsigned dnl = (select >> 4) & 3, dpr = (select >> 2) & 3;
            const bool on = (enable & usbss::kSwitchDpdmOn) == usbss::kSwitchDpdmOn;
            sw.num("enable", enable);
            sw.num("select", select);
            sw.text("dpdm", !on                    ? "switches off"
                            : dnl == 1 && dpr == 1 ? "soc"
                            : dnl == 2 && dpr == 2 ? "pump"
                                                   : "other");
            if (on && dnl == 2 && dpr == 2) sw.num("returned", uint64_t(int64_t(routeDpdm(false))), 64);
        }
    }
    sw.flag("ack", switchPresent);

    const bool pumpsMapped = pumps[0].taken && pumps[1].taken;
    if (pumpsMapped) {
        session = new Session(hardware(), kSessionConfig);
        ready = session && session->probe(irqAttached, switchPresent);
        // The first report says whether the primary pump answered: a PPS session needs nothing else.
        if (session) status = session->step(Input{}).status;
    }
    usable = ready || status.ppsReady;
    // Only a SUPERVOOC session needs the interrupt; without one the line stays latched-not-enabled.
    if (ready) {
        irqPin.clear();
        irqPin.arm();
    }
    status.ready = ready;
    Bus *const buses[] = {&pumps[0], &pumps[1], &usbss};
    Props *const props[] = {&primary, &secondary, &sw};
    for (unsigned i = 0; i < 3; ++i) {
        props[i]->num("errors", buses[i]->errors);
        props[i]->num("last", uint64_t(int64_t(buses[i]->last)), 64);
    }
    probe.put("primary", primary);
    probe.put("secondary", secondary);
    probe.put("switch", sw);
    probe.put("irq", irq);
    probe.flag("ready", ready);
    probe.flag("ppsReady", status.ppsReady);
    probe.publish(this, "PumpProbe");
    IOLog("ErhaiPump: %s (pumps %s, interrupt %s, switch %s)\n",
          ready ? "ready" : status.ppsReady ? "ready for PPS only" : "not ready",
          pumpsMapped ? (session ? "probed" : "no memory") : "unmapped", irqAttached ? "attached" : "none",
          switchPresent ? "present" : "absent");
}

// The session's interrupt handler for one falling edge, with interrupts masked on this CPU: no lock, no allocation,
// no sleep in there. wokeAt is when the thread woke for it.
bool ErhaiPump::frame(uint64_t wokeAt)
{
    read_random(&random, sizeof random);
    uint64_t ns;
    absolutetime_to_nanoseconds(wokeAt, &ns);
    const boolean_t enabled = ml_set_interrupts_enabled(FALSE);
    const bool stepNow = session->irq(ns / 1000000);
    const uint64_t done = mach_absolute_time();
    ml_set_interrupts_enabled(enabled);
    absolutetime_to_nanoseconds(done - wokeAt, &ns);
    if (ns / 1000 > maxFrameUs) maxFrameUs = uint32_t(ns / 1000);
    if (ns > 1000000) ++framesOver1Ms;
    return stepNow;
}

// A sleep notification with the session's answer: an open session is suspended (sc8547a_suspend) before the system
// may sleep; without one the pumps are off already. A suspend that cannot stop the pumps yet vetoes a sleep that can
// be vetoed; one that cannot is answered after one more try once the pumps' watchdog stopped them. Until the system
// wakes or stays awake nothing runs.
void ErhaiPump::sleepRequest(uint64_t now, uint64_t &retryAt)
{
    IOLockLock(lock);
    void *ref = sleepRef;
    const uint32_t message = sleepMessage;
    IOLockUnlock(lock);
    if (!ref) {
        retryAt = 0;
        return;
    }
    if (retryAt && now < retryAt) return;
    const int ret = usable && status.end == PumpStatus::Running ? session->suspend() : 0;
    if (ret && message == kIOMessageSystemWillSleep && !retryAt) {
        retryAt = now + kSleepRetryMs;
        return;
    }
    IOLockLock(lock);
    if (sleepRef == ref) sleepRef = nullptr;
    IOLockUnlock(lock);
    retryAt = 0;
    if (ret && message == kIOMessageCanSystemSleep) {
        vetoSleepWakeNotification(ref);
        return;
    }
    failPendingDp(usbss::kErrBusy, true);
    if (irqAttached) irqPin.mask();
    acknowledgeSleepWakeNotification(ref);
}

IOReturn ErhaiPump::sleepEntry(void *target, void *, UInt32 type, IOService *, void *argument, vm_size_t)
{
    auto *self = static_cast<ErhaiPump *>(target);
    auto *note = static_cast<IOPowerStateChangeNotification *>(argument);
    switch (type) {
    case kIOMessageCanSystemSleep:
    case kIOMessageSystemWillSleep:
        IOLockLock(self->lock);
        self->sleepRef = note->powerRef;
        self->sleepMessage = type;
        IOLockUnlock(self->lock);
        note->returnValue = kSleepAckUs;
        self->kick();
        break;
    case kIOMessageSystemWillNotSleep:
    case kIOMessageSystemWillPowerOn:
    case kIOMessageSystemHasPoweredOn:
        IOLockLock(self->lock);
        self->resumed = true;
        IOLockUnlock(self->lock);
        self->kick();
        break;
    default:
        break;
    }
    return kIOReturnSuccess;
}

// ErhaiPower's worker, when the model's want changed.
void ErhaiPump::wakeEntry(void *target)
{
    auto *self = static_cast<ErhaiPump *>(target);
    IOLockLock(self->lock);
    self->modelWoke = true;
    IOLockUnlock(self->lock);
    self->kick();
}

// Sleeps until the word moves past `seen` or the deadline (absolute time, 0: none) passes.
void ErhaiPump::sleepUntil(uint32_t seen, uint64_t deadline)
{
    event_t event = reinterpret_cast<event_t>(const_cast<uint32_t *>(word));
    if (pianoirq::generation(word) != seen) return;
    if (deadline) assert_wait_deadline(event, THREAD_UNINT, deadline);
    else assert_wait(event, THREAD_UNINT);
    if (pianoirq::generation(word) != seen) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        return;
    }
    thread_block(THREAD_CONTINUE_NULL);
}

void ErhaiPump::publishTelemetry(const Telemetry &t)
{
    Props p;
    p.flag("Ready", t.ready);
    p.flag("PpsReady", t.ppsReady);
    p.flag("SleepHeld", t.held);
    p.flag("InterruptLive", t.irqLive);
    p.num("End", t.end);   // PumpStatus::End: 0 running, 1 idle, 2 declined, 3 tail, 4 failed
    p.flag("Responded", t.responded);
    p.flag("Delivering", t.delivering);
    p.flag("NeedsBuckOff", t.needsBuckOff);
    p.flag("BuckReady", t.buckReady);
    p.flag("Blocked", t.blocked);
    p.flag("Faulted", t.faulted);
    if (t.lastExit) p.text("LastExit", t.lastExit);
    if (t.lastRetry) p.text("LastRetry", t.lastRetry);
    p.num("Exits", t.exits);
    p.num("RequestCode", t.code);
    if (t.model >= 0) p.num("AdapterModel", uint32_t(t.model));
    p.num("IbusPrimaryMA", uint64_t(int64_t(t.ibus[0])), 64);
    p.num("IbusSecondaryMA", uint64_t(int64_t(t.ibus[1])), 64);
    p.num("VbusMV", uint64_t(int64_t(t.vbusMv)), 64);
    p.num("VbatMV", uint64_t(int64_t(t.vbatMv)), 64);
    p.num("Frames", t.frames, 64);
    p.num("RxErrors", t.rxErrors);
    p.num("TxErrors", t.txErrors);
    p.num("MissedAsks", t.missedAsks);
    p.num("Rehandshakes", t.rehandshakes);
    p.num("MaxFrameGapMS", t.maxGapMs);
    p.num("MaxFrameUS", t.maxFrameUs);
    p.num("FramesOver1MS", t.framesOver1Ms, 64);
    const char *names[][2] = {{"BatteryConnectorMC", "BatteryConnectorResult"},
                              {"UsbConnectorMC", "UsbConnectorResult"}};
    for (unsigned i = 0; i < 2; ++i) {
        if (!t.connectorResult[i]) p.num(names[i][0], uint64_t(int64_t(t.connectorMc[i])), 64);
        p.num(names[i][1], uint64_t(int64_t(t.connectorResult[i])), 64);
    }
    p.num("Attachment", t.attachment);
    p.num("I2CErrorsPrimary", t.i2cErrors[0]);
    p.num("I2CErrorsSecondary", t.i2cErrors[1]);
    p.num("I2CErrorsSwitch", t.i2cErrors[2]);
    p.publish(this, "PumpSession");
}

void ErhaiPump::telemetry(uint64_t now)
{
    Telemetry t;
    bzero(&t, sizeof t);
    t.ready = status.ready;
    t.ppsReady = status.ppsReady;
    t.held = held;
    t.irqLive = irqPin.live();
    t.end = status.end;
    t.responded = status.responded;
    t.delivering = status.delivering;
    t.needsBuckOff = status.needsBuckOff;
    t.buckReady = status.buckReady;
    t.blocked = status.blocked;
    t.faulted = status.faulted;
    if (session) {
        t.lastExit = session->lastExit;
        t.lastRetry = session->lastRetry;
        t.exits = session->exits;
        t.code = session->requestCode();
        t.rehandshakes = session->rehandshakes;
        t.rxErrors = session->rxErrors;
        t.txErrors = session->txErrors;
        t.missedAsks = session->missedAsks;
        t.model = session->model();
    }
    t.ibus[0] = ibus[0];
    t.ibus[1] = ibus[1];
    t.vbusMv = vbusMv;
    t.vbatMv = vbatMv;
    for (unsigned i = 0; i < 2; ++i) {
        t.connectorMc[i] = connectorMc[i];
        t.connectorResult[i] = connectorResult[i];
    }
    t.frames = frames;
    t.framesOver1Ms = framesOver1Ms;
    t.maxFrameUs = maxFrameUs;
    t.maxGapMs = maxGapMs;
    t.i2cErrors[0] = pumps[0].errors;
    t.i2cErrors[1] = pumps[1].errors;
    t.i2cErrors[2] = usbss.errors;
    t.attachment = attachment;
    publishPending = !publishedAt || memcmp(&t, &published, sizeof t) != 0;
    if (!publishPending || now < publishedAt + kTelemetryMs) return;
    publishTelemetry(t);
    published = t;
    publishedAt = now;
    publishPending = false;
    // The adapter details while the pump holds the input: the rating of a SUPERVOOC model or of the PPS source
    // (its APDO's highest voltage times the source limit); unknown, the adapter power is VBUS x IBUS.
    const PumpPower power = {status.delivering && vbusMv > 0 ? uint32_t(vbusMv) : 0,
                             status.delivering && ibus[0] + ibus[1] > 0 ? uint32_t(ibus[0] + ibus[1]) : 0,
                             status.delivering && session ? session->adapterWatts() : 0};
    erhai_power_pump_power(&power);
}

void ErhaiPump::run()
{
    setUp();
    if (switchPresent) __atomic_store_n(&gUsbssOwner, this, __ATOMIC_RELEASE);
    erhai_power_pump_attach(wakeEntry, this);
    sleepNotifier = registerSleepWakeInterest(sleepEntry, this);
    PumpFeed feed = {};
    bool stepDue = true;
    uint64_t nextAt = 0;         // absolute time of the next step(), 0 none
    uint64_t sleepRetryAt = 0;   // uptime ms
    for (;;) {
        const uint32_t seen = pianoirq::generation(word);
        const uint64_t wokeAt = mach_absolute_time();
        IOLockLock(lock);
        const bool leaving = quit, resume = resumed && held;
        resumed = false;
        if (resume) held = false;
        if (modelWoke) stepDue = true;
        modelWoke = false;
        IOLockUnlock(lock);
        if (leaving) break;
        if (resume) {
            if (ready) irqPin.arm();
            stepDue = true;
        }
        // The frame: the latch is cleared and the line enabled again before the handler runs, so an edge during
        // it is not lost.
        if (ready && !held && irqPin.latched()) {
            irqPin.clear();
            irqPin.arm();
            if (frame(wokeAt)) stepDue = true;
        }
        sleepRequest(uptimeMs(), sleepRetryAt);
        if (!held) handleDpRequest();
        erhai_power_pump_sync(&status, false, &feed);
        if (usable && !held && (stepDue || (nextAt && mach_absolute_time() >= nextAt))) {
            Input in;
            in.want = feed.want;
            in.gauge = {feed.gaugeKnown, feed.soc, feed.temp, feed.mv, feed.ma, feed.gaugeAgeMs};
            in.fastChgType = feed.fastChgType;
            in.realType = feed.realType;
            in.irqPendingSinceMs = irqPin.latched() ? uptimeMs() : 0;
            read_random(&random, sizeof random);
            const Output out = session->step(in);
            activeKind = in.want.kind;
            attachment = in.want.attachment;
            stepDue = false;
            nextAt = out.nextMs == Session::kIdle ? 0 : mach_absolute_time() + ticks(uint64_t(out.nextMs) * 1000000);
            if (out.status.end != PumpStatus::Running) lastFrameMs = 0;   // frame gaps within one session only
            // The report goes over at once; ErhaiPower runs the model when it changed or the session asks.
            status = out.status;
            erhai_power_pump_sync(&status, out.recheck, &feed);
        }
        telemetry(uptimeMs());
        if (usable && !held && stepDue) continue;
        uint64_t deadline = held ? 0 : nextAt;
        const uint64_t nowAbs = mach_absolute_time(), nowMs = uptimeMs();
        auto sooner = [&](uint64_t atMs) {
            const uint64_t at = nowAbs + ticks((atMs > nowMs ? atMs - nowMs : 0) * 1000000);
            if (!deadline || at < deadline) deadline = at;
        };
        if (publishPending) sooner(publishedAt + kTelemetryMs);
        if (sleepRetryAt) sooner(sleepRetryAt);
        sleepUntil(seen, deadline);
    }
    if (sleepNotifier) {
        sleepNotifier->remove();
        sleepNotifier = nullptr;
    }
    __atomic_store_n(&gUsbssOwner, nullptr, __ATOMIC_RELEASE);
    failPendingDp(usbss::kErrNoDev);
    // Drain any in-flight erhai_usbss_set_dp_mode caller before tearDown() releases the I2C bus and lock.
    while (__atomic_load_n(&gUsbssCalls, __ATOMIC_ACQUIRE) != 0) IOSleep(1);
    tearDown();
    IOLockLock(lock);
    finished = true;
    IOLockWakeup(lock, &finished, false);
    IOLockUnlock(lock);
}

// The session closes first, as on a detach: a new attachment without a session stops the pumps and returns D+/D-
// (a stop that is not acknowledged is retried once the pumps' own watchdog stopped them). Until then the model keeps
// the last report, so it does not let the buck draw while the pumps may still run (serial_stop's order). Then the
// model loses the pump, and the lines go back as found.
void ErhaiPump::tearDown()
{
    if (usable) {
        Input in;
        in.want.attachment = attachment + 1;
        for (unsigned i = 0; i < 4; ++i) {
            const Output out = session->step(in);
            if (out.status.end != PumpStatus::Running) break;
            IOSleep(out.nextMs < kSleepRetryMs ? (out.nextMs ? out.nextMs : 1) : uint32_t(kSleepRetryMs));
        }
    }
    status = {};
    PumpFeed feed = {};
    erhai_power_pump_sync(&status, true, &feed);
    erhai_power_pump_detach();
    const PumpPower none = {0, 0, 0};
    erhai_power_pump_power(&none);
    if (irqAttached) irqPin.mask();
    irqPin.ok = false;
    Bus *const buses[] = {&pumps[0], &pumps[1], &usbss};
    for (Bus *b : buses) {
        b->give();
        b->sda.close();
        b->scl.close();
    }
    if (irqGpio.regs) irqGpio.write(0, irqGpio.ctl);
    irqGpio.close();
}

bool ErhaiPump::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    lock = IOLockAlloc();
    if (!lock) return false;
    word = &own.gen;
    thread_t thread = nullptr;
    if (kernel_thread_start(entry, this, &thread) != KERN_SUCCESS) return false;
    threadStarted = true;
    // Fixed priority (no timeshare decay), then the highest a kernel thread gets.
    thread_extended_policy_data_t fixed = {FALSE};
    thread_precedence_policy_data_t precedence = {kImportance};
    const kern_return_t a = thread_policy_set(thread, THREAD_EXTENDED_POLICY,
                                              reinterpret_cast<thread_policy_t>(&fixed), THREAD_EXTENDED_POLICY_COUNT);
    const kern_return_t b = thread_policy_set(thread, THREAD_PRECEDENCE_POLICY,
                                              reinterpret_cast<thread_policy_t>(&precedence),
                                              THREAD_PRECEDENCE_POLICY_COUNT);
    thread_set_thread_name(thread, "ErhaiPump");
    thread_deallocate(thread);
    Props p;
    p.text("Policy", "fixed");
    p.num("Importance", uint64_t(kImportance));
    p.num("ExtendedResult", uint32_t(a));
    p.num("PrecedenceResult", uint32_t(b));
    p.publish(this, "PumpThread");
    registerService();
    return true;
}

void ErhaiPump::stop(IOService *provider)
{
    if (threadStarted) {
        IOLockLock(lock);
        quit = true;
        IOLockUnlock(lock);
        kick();
        IOLockLock(lock);
        while (!finished) IOLockSleep(lock, &finished, THREAD_UNINT);
        void *ref = sleepRef;
        sleepRef = nullptr;
        IOLockUnlock(lock);
        if (ref) acknowledgeSleepWakeNotification(ref);
        threadStarted = false;
    }
    IOService::stop(provider);
}

void ErhaiPump::free()
{
    if (session) {
        delete session;
        session = nullptr;
    }
    if (lock) {
        IOLockFree(lock);
        lock = nullptr;
    }
    IOService::free();
}
