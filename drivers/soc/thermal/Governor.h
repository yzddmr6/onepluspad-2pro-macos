// SPDX-License-Identifier: BSD-2-Clause-Patent
// CPU demand of an SCMI performance domain.
//
// The cores of a domain share one clock, so the domain must run fast enough
// for the most demanding task on any of its cores. Busy time per core over a
// sampling window loses a task that moves between cores: a thread that never
// stops running but hops between two cores leaves each of them partly idle,
// and the window says neither core needs the clock. The demand has to follow
// the task. The scheduler reports every context switch to the performance
// controller (sched_perfcontrol csw), with the thread's own controller state;
// from those on-core intervals each thread keeps a utilisation that travels
// with it, as Linux PELT does (kernel/sched/pelt.c): geometric decay with a
// 32 ms half-life, running time adds, waiting and sleeping time decays.
// A core's task demand is the utilisation of the thread on it, or of the last
// one when it idles, and the most any thread had when it left that core since
// the previous sample. The window busy time is kept beside it for its quicker
// rise: the governor takes the larger of the two.
#pragma once
#include <stdint.h>
#include "Scmi.h"

namespace pianothermal::governor {

constexpr unsigned kFracBits = 30;
constexpr uint64_t kOneFrac = uint64_t(1) << kFracBits;
constexpr uint32_t kUtilOne = 1u << 20;   // thread utilisation 1.0
constexpr uint32_t kSlotOne = 1u << 10;   // per-core snapshot 1.0

// 2^(-k/32), 2^(-k/1024) and 2^(-k/32768) in Q30, k = 0..31.
constexpr uint32_t kHalf32[32] = {
  1073741824, 1050733751, 1028218693, 1006186087, 984625594, 963527098, 942880699, 922676710,
  902905651, 883558244, 864625413, 846098274, 827968132, 810226483, 792865000, 775875538,
  759250125, 742980960, 727060411, 711481005, 696235434, 681316545, 666717336, 652430958,
  638450708, 624770026, 611382493, 598281827, 585461881, 572916640, 560640218, 548626854};
constexpr uint32_t kHalf1024[32] = {
  1073741824, 1073015252, 1072289173, 1071563584, 1070838486, 1070113879, 1069389763, 1068666136,
  1067942999, 1067220351, 1066498193, 1065776523, 1065055341, 1064334647, 1063614442, 1062894723,
  1062175491, 1061456746, 1060738488, 1060020715, 1059303428, 1058586627, 1057870310, 1057154479,
  1056439131, 1055724268, 1055009888, 1054295992, 1053582579, 1052869649, 1052157201, 1051445235};
constexpr uint32_t kHalf32768[32] = {
  1073741824, 1073719111, 1073696399, 1073673687, 1073650976, 1073628265, 1073605554, 1073582844,
  1073560135, 1073537426, 1073514718, 1073492010, 1073469302, 1073446595, 1073423888, 1073401182,
  1073378477, 1073355772, 1073333067, 1073310363, 1073287659, 1073264956, 1073242253, 1073219551,
  1073196849, 1073174148, 1073151447, 1073128747, 1073106047, 1073083348, 1073060649, 1073037950};

// What remains after dt of something that halves every halfLife (same units), in Q30.
inline uint64_t remains(uint64_t dt, uint64_t halfLife)
{
  if (!halfLife) return 0;
  uint64_t halvings = dt / halfLife;
  if (halvings >= kFracBits) return 0;
  uint64_t step = ((dt - halvings * halfLife) * 32768 + halfLife / 2) / halfLife;
  if (step >= 32768) { step = 0; ++halvings; }
  uint64_t f = kHalf32[step >> 10];
  f = (f * kHalf1024[(step >> 5) & 31] + kOneFrac / 2) >> kFracBits;
  f = (f * kHalf32768[step & 31] + kOneFrac / 2) >> kFracBits;
  return f >> halvings;
}

inline uint32_t grow(uint32_t util, uint32_t one, uint64_t f)
{
  return one - uint32_t((uint64_t(one - util) * f + kOneFrac / 2) >> kFracBits);
}
inline uint32_t fade(uint32_t util, uint64_t f)
{
  return uint32_t((uint64_t(util) * f + kOneFrac / 2) >> kFracBits);
}
inline uint32_t moveToward(uint32_t util, uint32_t target, uint64_t f)
{
  const uint64_t num = uint64_t(util) * f + uint64_t(target) * (kOneFrac - f) + kOneFrac / 2;
  return uint32_t(num >> kFracBits);
}

// Hardware rate limit matching Linux drivers/cpufreq/scmi-cpufreq.c + drivers/cpufreq/cpufreq.c
// cpufreq_policy_transition_delay_us(): SCMI domain rate_limit_us if nonzero, else 1.5x max-OPP
// transition latency (defaulting to CPUFREQ_DEFAULT_TRANSITION_LATENCY_NS = 1000 us).
constexpr uint32_t kDefaultLatencyUs = 1000;
inline uint32_t rateLimitUs(const scmi::Domain &dom)
{
  if (dom.rateLimitUs) return dom.rateLimitUs;
  const uint32_t latUs = (dom.count && dom.levels[dom.count - 1].latencyUs)
                             ? dom.levels[dom.count - 1].latencyUs
                             : kDefaultLatencyUs;
  const uint32_t delayUs = latUs + (latUs >> 1);
  return delayUs ? delayUs : kDefaultLatencyUs;
}

// Kept in the thread's perfcontrol state (<= 64 B); only the core switching the thread touches it.
struct ThreadLoad {
  uint64_t stamp;    // last update; 0 before the first switch seen
  uint32_t util;     // wall-clock PELT, kUtilOne = always running
  uint32_t fiUtil;   // frequency-invariant PELT (kernel/sched/pelt.c), kUtilOne = 100% at max OPP
  uint32_t fiEst;    // UTIL_EST EWMA of fiUtil (kernel/sched/fair.c util_est_update)
  uint32_t pad;
};

// One core. slot/fiSlot = (stamp - base) << 12 | running << 11 | utilisation in kSlotOne units.
struct CoreLoad {
  uint64_t slot;
  uint64_t fiSlot;
  uint32_t peak;       // kSlotOne units
  uint32_t idleCalls;  // incremented when entering idle (sugov_hold_freq)
};

constexpr unsigned kTargetPermille = 800, kBoostPermille = 900;

class Tracker {
 public:
  static constexpr unsigned kCores = 64;
  uint64_t halfLife = 0;   // timestamp units
  uint64_t base = 0;       // a timestamp before the first switch
  CoreLoad cores[kCores]{};

  // A switch on core `cpu` at `now`; nullptr for the idle thread.
  void contextSwitch(unsigned cpu, uint64_t now, ThreadLoad *off, ThreadLoad *on,
                     uint32_t curKhz = 0, uint32_t maxKhz = 0)
  {
    if (cpu >= kCores) return;
    CoreLoad &core = cores[cpu];
    const uint32_t scale =
        (maxKhz && curKhz) ? (curKhz >= maxKhz ? kUtilOne : uint32_t(uint64_t(kUtilOne) * curKhz / maxKhz))
                           : kUtilOne;
    uint32_t leftWall = 0, leftFi = 0;
    if (off) {
      if (off->stamp && now > off->stamp) {
        const uint64_t f = remains(now - off->stamp, halfLife);
        off->util = grow(off->util, kUtilOne, f);
        off->fiUtil = moveToward(off->fiUtil, scale, f);
      }
      off->stamp = now;
      if (off->fiUtil >= off->fiEst) {
        off->fiEst = off->fiUtil;
      } else {
        const uint32_t diff = off->fiEst - off->fiUtil;
        if (diff >= kUtilOne / 100) off->fiEst -= diff >> 2;
      }
      leftWall = off->util >> 10;
      leftFi = off->fiUtil >> 10;
      uint32_t seen = __atomic_load_n(&core.peak, __ATOMIC_RELAXED);
      while (leftWall > seen &&
             !__atomic_compare_exchange_n(&core.peak, &seen, leftWall, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
      }
    }
    const uint64_t since = now > base ? now - base : 0;
    uint64_t slot = since << 12 | leftWall;
    uint64_t fiSlot = since << 12 | leftFi;
    if (on) {
      if (!on->stamp) {
        // Linux post_init_entity_util_avg (kernel/sched/fair.c): new thread starts at half capacity.
        on->util = kUtilOne / 2;
        on->fiUtil = kUtilOne / 2;
      } else if (now > on->stamp) {
        const uint64_t f = remains(now - on->stamp, halfLife);
        on->util = fade(on->util, f);
        on->fiUtil = fade(on->fiUtil, f);
      }
      on->stamp = now;
      const uint32_t activeFi = on->fiEst > on->fiUtil ? on->fiEst : on->fiUtil;
      slot = since << 12 | 1u << 11 | (on->util >> 10);
      fiSlot = since << 12 | 1u << 11 | (activeFi >> 10);
    } else {
      __atomic_fetch_add(&core.idleCalls, 1u, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&core.slot, slot, __ATOMIC_RELAXED);
    __atomic_store_n(&core.fiSlot, fiSlot, __ATOMIC_RELAXED);
  }

  uint32_t idleCount(unsigned cpu) const
  {
    return cpu < kCores ? __atomic_load_n(&cores[cpu].idleCalls, __ATOMIC_RELAXED) : 0;
  }

  // The core's task demand at `now`, kSlotOne units; starts the next peak window.
  uint32_t sample(unsigned cpu, uint64_t now)
  {
    if (cpu >= kCores) return 0;
    CoreLoad &core = cores[cpu];
    const uint64_t slot = __atomic_load_n(&core.slot, __ATOMIC_RELAXED);
    const uint32_t peak = __atomic_exchange_n(&core.peak, 0, __ATOMIC_RELAXED);
    const uint64_t stamp = base + (slot >> 12);
    const uint32_t util = uint32_t(slot & 2047);
    const uint64_t f = now > stamp ? remains(now - stamp, halfLife) : kOneFrac;
    const uint32_t current = (slot >> 11 & 1) ? grow(util, kSlotOne, f) : fade(util, f);
    return current > peak ? current : peak;
  }

  // Non-destructive per-core frequency request at `now` matching schedutil's max(util_avg, util_est)
  // with 25% headroom (get_next_freq) and saturation jump.
  uint32_t liveKhz(unsigned cpu, uint64_t now, uint32_t curKhz, uint32_t maxKhz) const
  {
    if (cpu >= kCores || !maxKhz) return 0;
    const CoreLoad &core = cores[cpu];
    const uint64_t slot = __atomic_load_n(&core.slot, __ATOMIC_RELAXED);
    const uint64_t fiSlot = __atomic_load_n(&core.fiSlot, __ATOMIC_RELAXED);

    const uint64_t wStamp = base + (slot >> 12);
    const uint32_t wUtil0 = uint32_t(slot & 2047);
    const uint64_t wf = now > wStamp ? remains(now - wStamp, halfLife) : kOneFrac;
    const uint32_t wall = (slot >> 11 & 1) ? grow(wUtil0, kSlotOne, wf) : fade(wUtil0, wf);
    if (wall * 1000u >= kBoostPermille * kSlotOne) return maxKhz;

    const uint32_t effCur = curKhz ? curKhz : maxKhz;
    const uint32_t wallKhz = uint32_t(uint64_t(effCur) * wall * 1000u / (uint64_t(kTargetPermille) * kSlotOne));

    const uint64_t fStamp = base + (fiSlot >> 12);
    const uint32_t fUtil0 = uint32_t(fiSlot & 2047);
    const uint64_t ff = now > fStamp ? remains(now - fStamp, halfLife) : kOneFrac;
    uint32_t fi = 0;
    if (fiSlot >> 11 & 1) {
      const uint32_t scaleSlot =
          curKhz ? (curKhz >= maxKhz ? kSlotOne : uint32_t(uint64_t(kSlotOne) * curKhz / maxKhz)) : kSlotOne;
      const uint32_t moved = moveToward(fUtil0, scaleSlot, ff);
      fi = moved > fUtil0 ? moved : fUtil0;
    } else {
      fi = fade(fUtil0, ff);
    }
    const uint32_t fiKhz = uint32_t(uint64_t(maxKhz) * fi * 1000u / (uint64_t(kTargetPermille) * kSlotOne));
    const uint32_t req = wallKhz > fiKhz ? wallKhz : fiKhz;
    return req > maxKhz ? maxKhz : req;
  }

  // Max requested frequency across all cores in a shared-clock domain (sugov_next_freq_shared).
  uint32_t domainDemandKhz(uint64_t coreMask, uint64_t now, uint32_t curKhz, uint32_t maxKhz) const
  {
    uint32_t peak = 0;
    for (uint64_t m = coreMask; m; m &= m - 1) {
      const unsigned cpu = unsigned(__builtin_ctzll(m));
      const uint32_t req = liveKhz(cpu, now, curKhz, maxKhz);
      if (req > peak) peak = req;
    }
    return peak;
  }
};

// The level for a load (permille of the current level's time); 25% headroom as Linux schedutil,
// a saturated domain goes straight to its fastest level.
inline unsigned loadLevel(const scmi::Domain &dom, unsigned current, unsigned permille)
{
  if (!dom.count) return 0;
  if (permille >= kBoostPermille || current >= dom.count) return dom.count - 1;
  return scmi::slowestAtLeast(dom, uint32_t(uint64_t(dom.levels[current].khz) * permille / kTargetPermille));
}

// Per-domain lock-free schedutil state shared between IRQ-disabled csw callbacks and IOWorkLoop.
struct SchedutilDomain {
  uint64_t rateLimitAbs = 0;
  uint64_t lastUpdate = 0;
  uint32_t nextLevel = 0;
  uint32_t pending = 0;
  uint32_t savedIdle[Tracker::kCores]{};

  bool shouldUpdate(uint64_t now) const
  {
    const uint64_t prev = __atomic_load_n(&lastUpdate, __ATOMIC_ACQUIRE);
    return !prev || (now >= prev && now - prev >= rateLimitAbs);
  }

  // sugov_hold_freq: maintain current OPP when reducing frequency without an intervening idle.
  bool holdFreq(unsigned cpu, uint32_t idleNow)
  {
    if (cpu >= Tracker::kCores) return false;
    const uint32_t prev = __atomic_exchange_n(&savedIdle[cpu], idleNow, __ATOMIC_RELAXED);
    return idleNow == prev;
  }

  // Commit a new target level if rate limit allows; returns true iff workloop needs a wakeup (0 -> 1).
  bool commitTarget(uint64_t now, unsigned target, bool *changed = nullptr)
  {
    if (changed) *changed = false;
    uint64_t prev = __atomic_load_n(&lastUpdate, __ATOMIC_ACQUIRE);
    if (prev && (now < prev || now - prev < rateLimitAbs)) return false;
    if (target == __atomic_load_n(&nextLevel, __ATOMIC_ACQUIRE)) return false;
    if (!__atomic_compare_exchange_n(&lastUpdate, &prev, now, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
      return false;
    __atomic_store_n(&nextLevel, uint32_t(target), __ATOMIC_RELEASE);
    if (changed) *changed = true;
    return __atomic_exchange_n(&pending, 1u, __ATOMIC_SEQ_CST) == 0;
  }

  // Clear pending BEFORE reading nextLevel (matching sugov_work) so a concurrent csw is never lost.
  bool takePending(unsigned &target)
  {
    if (__atomic_exchange_n(&pending, 0u, __ATOMIC_SEQ_CST) == 0) return false;
    target = __atomic_load_n(&nextLevel, __ATOMIC_ACQUIRE);
    return true;
  }
};

}  // namespace pianothermal::governor
