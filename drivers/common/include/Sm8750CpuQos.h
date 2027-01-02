// SPDX-License-Identifier: BSD-2-Clause-Patent
// CPU exit-latency QoS hold while UFS commands are in flight.
// Mirrors Linux ufs-qcom's dev_pm_qos vote: keeps CPUs in WFI while I/O is active so
// interrupt-driven completions do not pay deep idle exit latencies (ret 129 us, cl5 1983 us),
// then releases the hold after a short idle linger so idle power is preserved.
//
// Port:
//   uint64_t now();
//   uint64_t ticks(uint32_t us);
//   int hold(uint32_t limitUs);     // < 0 if unavailable
//   void release(int handle);
//   bool wanted();                  // true while interrupt-mode commands are active
//   void arm(uint64_t delayTicks);  // one-shot timer calling sm8750CpuQosTimer
//   void cancel();                  // cancel armed timer (quiesce / suspend)
//   void lock();
//   void unlock();
#pragma once
#include <stdint.h>

static constexpr uint32_t kSm8750CpuQosLimitUs = 44U;      // < ret's 129 us exit -> WFI only while active
static constexpr uint32_t kSm8750CpuQosLingerUs = 3000U;   // 3 ms idle linger: spans I/O bursts while freeing CPUs for deep sleep

struct Sm8750CpuQos {
  uint32_t limitUs = kSm8750CpuQosLimitUs;
  uint32_t lingerUs = kSm8750CpuQosLingerUs;
  uint32_t inflight = 0;
  uint64_t lastIdle = 0;
  int handle = -1;
  bool armed = false;
  bool quiesced = false;
};

template <class Port>
static inline void sm8750CpuQosTakeLocked (Port &port, Sm8750CpuQos &q)
{
  if (q.quiesced || __atomic_load_n (&q.handle, __ATOMIC_SEQ_CST) >= 0 || !q.limitUs || !port.wanted ()) return;
  const int h = port.hold (q.limitUs);
  if (h < 0) return;
  __atomic_store_n (&q.handle, h, __ATOMIC_SEQ_CST);
  // The last end may have come before the handle was there to see: nobody else would arm the timer.
  if (!__atomic_load_n (&q.inflight, __ATOMIC_SEQ_CST) && !__atomic_exchange_n (&q.armed, true, __ATOMIC_SEQ_CST))
    port.arm (port.ticks (q.lingerUs));
}

template <class Port>
static inline void sm8750CpuQosGiveLocked (Port &port, Sm8750CpuQos &q)
{
  const int h = __atomic_load_n (&q.handle, __ATOMIC_SEQ_CST);
  if (h < 0) return;
  __atomic_store_n (&q.handle, -1, __ATOMIC_SEQ_CST);
  port.release (h);
}

// Command entered flight (thread context). Fast path: one atomic add + one atomic load.
template <class Port>
static inline void sm8750CpuQosBegin (Port &port, Sm8750CpuQos &q)
{
  __atomic_add_fetch (&q.inflight, 1U, __ATOMIC_SEQ_CST);
  if (__atomic_load_n (&q.handle, __ATOMIC_SEQ_CST) >= 0 || !__atomic_load_n (&q.limitUs, __ATOMIC_RELAXED)) return;
  port.lock ();
  if (__atomic_load_n (&q.inflight, __ATOMIC_SEQ_CST) > 0) sm8750CpuQosTakeLocked (port, q);
  port.unlock ();
}

// Command left flight (thread context). Last one arms the one-shot linger timer.
template <class Port>
static inline void sm8750CpuQosEnd (Port &port, Sm8750CpuQos &q)
{
  if (__atomic_sub_fetch (&q.inflight, 1U, __ATOMIC_SEQ_CST)) return;
  __atomic_store_n (&q.lastIdle, port.now (), __ATOMIC_SEQ_CST);
  if (__atomic_load_n (&q.handle, __ATOMIC_SEQ_CST) < 0) return;
  if (!__atomic_exchange_n (&q.armed, true, __ATOMIC_SEQ_CST)) port.arm (port.ticks (q.lingerUs));
}

// One-shot linger timer: release once idle for lingerUs, else re-arm for remaining window.
template <class Port>
static inline void sm8750CpuQosTimer (Port &port, Sm8750CpuQos &q)
{
  uint64_t rearmDelay = 0;
  port.lock ();
  __atomic_store_n (&q.armed, false, __ATOMIC_SEQ_CST);
  const uint64_t now = port.now (), linger = port.ticks (q.lingerUs);
  if (__atomic_load_n (&q.handle, __ATOMIC_SEQ_CST) >= 0 && !__atomic_load_n (&q.inflight, __ATOMIC_SEQ_CST)) {
    const uint64_t idle = __atomic_load_n (&q.lastIdle, __ATOMIC_SEQ_CST);
    if (now >= idle && now - idle >= linger) {
      sm8750CpuQosGiveLocked (port, q);
      if (!q.quiesced && __atomic_load_n (&q.inflight, __ATOMIC_SEQ_CST)) sm8750CpuQosTakeLocked (port, q);
    } else {
      rearmDelay = (idle > now) ? linger : (idle + linger - now);
      __atomic_store_n (&q.armed, true, __ATOMIC_SEQ_CST);
    }
  }
  port.unlock ();
  if (rearmDelay) port.arm (rearmDelay);
}

// Release immediately and suppress new holds during system sleep.
template <class Port>
static inline void sm8750CpuQosQuiesce (Port &port, Sm8750CpuQos &q)
{
  port.lock ();
  q.quiesced = true;
  sm8750CpuQosGiveLocked (port, q);
  port.unlock ();
  port.cancel ();
  // After the cancel: an end that saw the handle before may just have armed the timer.
  __atomic_store_n (&q.armed, false, __ATOMIC_SEQ_CST);
}

// Allow holds again after resume.
template <class Port>
static inline void sm8750CpuQosResume (Port &port, Sm8750CpuQos &q)
{
  port.lock ();
  q.quiesced = false;
  if (__atomic_load_n (&q.inflight, __ATOMIC_SEQ_CST)) sm8750CpuQosTakeLocked (port, q);
  port.unlock ();
}

// Burst gate for storage DDR peak bandwidth votes: 547 MHz LPDDR5X already covers isolated 4 KB idle ops;
// promote to peak UFS DDR bandwidth once a hold sees concurrent (inflight >= 2) or sustained (>= 4 ops) traffic.
static constexpr uint32_t kSm8750UfsBwBurstOps = 4U;

struct Sm8750UfsBwGate {
  uint32_t opsInHold = 0;
  bool voted = false;
};

static inline void sm8750UfsBwOnHoldLocked (Sm8750UfsBwGate &g)
{
  __atomic_store_n (&g.opsInHold, 0U, __ATOMIC_RELAXED);
  __atomic_store_n (&g.voted, false, __ATOMIC_RELAXED);
}

template <class BwOff>
static inline void sm8750UfsBwOnReleaseLocked (Sm8750UfsBwGate &g, BwOff &&bwOff)
{
  const bool wasVoted = __atomic_exchange_n (&g.voted, false, __ATOMIC_ACQ_REL);
  __atomic_store_n (&g.opsInHold, 0U, __ATOMIC_RELAXED);
  if (wasVoted) bwOff ();
}

template <class Port, class BwOn>
static inline void sm8750UfsBwMaybePromote (Port &port, const Sm8750CpuQos &q, Sm8750UfsBwGate &g, BwOn &&bwOn)
{
  if (__atomic_load_n (&g.voted, __ATOMIC_ACQUIRE)) return;
  const uint32_t ops = __atomic_add_fetch (&g.opsInHold, 1U, __ATOMIC_RELAXED);
  const uint32_t inflight = __atomic_load_n (&q.inflight, __ATOMIC_RELAXED);
  if (inflight < 2U && ops < kSm8750UfsBwBurstOps) return;
  port.lock ();
  if (__atomic_load_n (&q.handle, __ATOMIC_ACQUIRE) >= 0 && !__atomic_load_n (&g.voted, __ATOMIC_RELAXED)) {
    __atomic_store_n (&g.voted, true, __ATOMIC_RELEASE);
    bwOn ();
  }
  port.unlock ();
}
