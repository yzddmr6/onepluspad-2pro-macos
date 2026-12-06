// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the production SPI 174 lifecycle with an interrupt paused in MMIO.
#include <atomic>
#include <cassert>
#include <cstdint>
#include <future>
#include "VideoHw.h"
using namespace pianovideo;
using event_t = uintptr_t;
using IOReturn = int;
constexpr int THREAD_AWAKENED = 0, THREAD_UNINT = 0, FALSE = 0;
constexpr int THREAD_CONTINUE_NULL = 0, kIOReturnSuccess = 0;
struct KernelHw {};
template<class Hw> struct Bringup {
    unsigned watchdogSeen = 0, quarantineReason = 0;
    bool firstHfi = true;
    struct { bool pasUnloaded = false; } pst;
    struct { bool controllerReadable() const { return true; } } power;
};
unsigned attaches, mmio;
std::atomic<bool> line, pauseRead;
std::promise<void> enteredRead, allowRead, enteredDrain;
std::atomic<unsigned> wakeGeneration;
thread_local unsigned beforeWait;
void note(const char *, ...) {}
void dsb() {}
uintptr_t pageVa(uint64_t address) { return address & ~uintptr_t(4095); }
uint32_t rd32(uintptr_t) {
    if (pauseRead.exchange(false)) { enteredRead.set_value(); allowRead.get_future().wait(); }
    ++mmio;
    return 0;
}
void wr32(uintptr_t, uint32_t) { ++mmio; }
void armcpu_spi_set_enabled(unsigned, bool enable) { line = enable; }
IOReturn armcpu_spi_attach(unsigned, bool, void (*)(void *), void *, uint32_t *rb, uint64_t *) {
    ++attaches; *rb = 3; return 0;
}
void thread_wakeup_prim(event_t, int, int) {
    wakeGeneration.fetch_add(1); wakeGeneration.notify_all();
}
void assert_wait(event_t, int) {
    beforeWait = wakeGeneration.load();
    enteredDrain.set_value();
}
void thread_block(int) { wakeGeneration.wait(beforeWait); }
int current_thread() { return 0; }
void clear_wait(int, int) {}
#include "video-irq.inc"

int main() {
    Bringup<KernelHw> core;
    irisIrqEnable();
    assert(attaches == 1 && line);
    pauseRead = true;
    auto interrupt = std::async(std::launch::async, irisPrimaryIrq, nullptr);
    enteredRead.get_future().wait();
    auto drain = std::async(std::launch::async, [&] { irisIrqDisable(core); });
    enteredDrain.get_future().wait();
    assert(!line && drain.wait_for(std::chrono::seconds(0)) != std::future_status::ready);
    allowRead.set_value();
    interrupt.get();
    drain.get();
    auto quiesced = mmio;
    irisPrimaryIrq(nullptr);
    assert(mmio == quiesced && !line);
    irisIrqEnable();
    assert(attaches == 1 && line);
    gIrisIrq.watchdog = kWrapperIntrA2hWd;
    irisIrqDisable(core);
    assert(core.watchdogSeen == kWrapperIntrA2hWd && !line);
}
