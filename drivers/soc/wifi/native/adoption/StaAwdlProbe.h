// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sanitized AWDL virtual-interface creation probe for the native IO80211InfraProtocol leaf
// (--sta-awdl-cap-probe):
//   - Pairs with CARD_CAPABILITIES bit 32 (CAP_AWDL = 32, capabilities[4] & 0x01) in StaAnswers.h.
//   - Disassembly of host 26C5035r /usr/libexec/wifip2pd (0x10004b8f8..0x10004ba30) proves bit 32 is the
//     sole capability gate before Apple80211RawSet(94 /* VIRTUAL_IF_CREATE */, len=0x20, role=6).
//   - Stock kernel setVIRTUAL_IF_CREATE (0xfffffe000a5f5e70) validates len==0x20, tries routeIoctlToWcl(94)
//     (returns 0xe082280f), and dispatches via apple80211setVIRTUAL_IF_CREATE (0xfffffe000a5cbdc4) to
//     IO80211InfraProtocol slot 576 (0x1200, PAC 0x1d1f) = setVIRTUAL_IF_CREATE(apple80211_virt_if_create_data*).
//   - This probe records ONLY sanitized numeric metadata (call counts, version, role, MAC non-zero/local
//     booleans, and bounded bsdName length — NEVER MAC bytes or string contents) and returns
//     kIOReturnUnsupported (0xe00002c7), which wifip2pd handles cleanly via Swift error throw without
//     touching PianoWifi's active radio or creating any half-initialized virtual interface.
//
// Zero static __DATA/__bss footprint: State lives as an instance member on ErhaiAppleInfraInterface and
// is serialized on demand in serializeProperties() as PianoAppleWifiAwdlProbe.
#pragma once

#if defined(KERNEL) || defined(__APPLE__)
#include <IOKit/IOReturn.h>
#else
#include <stdint.h>
using IOReturn = int32_t;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr IOReturn kIOReturnBadArgument = static_cast<IOReturn>(0xe00002c2u);
constexpr IOReturn kIOReturnUnsupported = static_cast<IOReturn>(0xe00002c7u);
#endif
#include <stddef.h>
#include <stdint.h>
#if defined(KERNEL)
#include "../infra/AwDlFactoryRequest.h"
#else
#include "AwDlFactoryRequest.h"
#endif

namespace erhai_sta_awdl_probe {

constexpr uint32_t kCommandVirtualIfCreate = 94;
constexpr uint32_t kExpectedVersion = 1;
constexpr uint32_t kRoleAwdl = 6;

struct State {
  uint32_t calls;
  uint32_t nullReq;
  uint32_t badVer;
  uint32_t awdlRole;
  uint32_t otherRole;
  uint32_t lastVer;
  uint32_t lastRole;
  uint8_t lastMacNz;
  uint8_t lastMacLocal;
  uint8_t lastBsdLen;
#if defined(ERHAI_STA_AWDL_CREATE)
  uint32_t sched;
  uint32_t already;
  uint32_t active;
  uint32_t bsdUp;
  uint32_t failStage;
  uint32_t failRc;
  uint32_t macSet;
  uint32_t protoCalls;
  uint32_t txDrop;
  uint32_t createFlag;  // 0=idle, 1=scheduled/active
#endif
#if defined(ERHAI_STA_AWDL_RADIO)
  uint32_t vifState;
  uint32_t vifStateNull;
#endif
};

inline IOReturn observeCreate(State &s, const apple80211_virt_if_create_data *req)
{
  __atomic_fetch_add(&s.calls, 1u, __ATOMIC_RELAXED);
  if (!req) {
    __atomic_fetch_add(&s.nullReq, 1u, __ATOMIC_RELAXED);
    return kIOReturnUnsupported;
  }
  const uint32_t ver = req->version;
  const uint32_t role = req->role;
#if defined(ERHAI_STA_AWDL_CREATE)
  // Live answers12-awdl proved wifip2pd sends version=0, role=6 with a random local MAC and empty bsdName.
  if (ver > kExpectedVersion) __atomic_fetch_add(&s.badVer, 1u, __ATOMIC_RELAXED);
#else
  if (ver != kExpectedVersion) __atomic_fetch_add(&s.badVer, 1u, __ATOMIC_RELAXED);
#endif
  if (role == kRoleAwdl) __atomic_fetch_add(&s.awdlRole, 1u, __ATOMIC_RELAXED);
  else __atomic_fetch_add(&s.otherRole, 1u, __ATOMIC_RELAXED);

  uint8_t acc = 0;
  for (size_t i = 0; i < 6; ++i) acc |= req->mac[i];
  const uint8_t macNz = acc != 0 ? 1u : 0u;
  const uint8_t macLocal = (macNz && ((req->mac[0] & 3u) == 2u)) ? 1u : 0u;
  uint8_t bsdLen = 0;
  while (bsdLen < sizeof req->bsdName && req->bsdName[bsdLen] != 0) ++bsdLen;

  __atomic_store_n(&s.lastVer, ver, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastRole, role, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastMacNz, macNz, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastMacLocal, macLocal, __ATOMIC_RELAXED);
  __atomic_store_n(&s.lastBsdLen, bsdLen, __ATOMIC_RELAXED);
  return kIOReturnUnsupported;
}

#if defined(ERHAI_STA_AWDL_CREATE)
inline IOReturn acceptCreateRequest(State &s, const apple80211_virt_if_create_data *req,
                                    uint8_t outMac[6], bool &shouldSchedule)
{
  shouldSchedule = false;
  observeCreate(s, req);
  if (!req || req->version > kExpectedVersion || req->role != kRoleAwdl) return kIOReturnUnsupported;
  uint8_t acc = 0;
  for (size_t i = 0; i < 6; ++i) {
    outMac[i] = req->mac[i];
    acc |= req->mac[i];
  }
  if (acc == 0) return kIOReturnBadArgument;
  uint32_t expected = 0;
  if (__atomic_compare_exchange_n(&s.createFlag, &expected, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    __atomic_fetch_add(&s.sched, 1u, __ATOMIC_RELAXED);
    shouldSchedule = true;
  } else {
    __atomic_fetch_add(&s.already, 1u, __ATOMIC_RELAXED);
  }
  return kIOReturnSuccess;
}

inline void noteCreateFailed(State &s, uint32_t stage, IOReturn rc)
{
  __atomic_store_n(&s.failStage, stage, __ATOMIC_RELAXED);
  __atomic_store_n(&s.failRc, uint32_t(rc), __ATOMIC_RELAXED);
  __atomic_store_n(&s.createFlag, 0u, __ATOMIC_RELEASE);
}

inline void noteCreateActive(State &s)
{
  __atomic_store_n(&s.active, 1u, __ATOMIC_RELEASE);
}

inline void noteBsdUp(State &s)
{
  __atomic_store_n(&s.bsdUp, 1u, __ATOMIC_RELEASE);
}
#endif

#if defined(ERHAI_STA_AWDL_RADIO)
inline IOReturn observeVifState(State &s, const void *arg)
{
  if (!arg) {
    __atomic_fetch_add(&s.vifStateNull, 1u, __ATOMIC_RELAXED);
    return kIOReturnBadArgument;
  }
  __atomic_fetch_add(&s.vifState, 1u, __ATOMIC_RELAXED);
  return kIOReturnSuccess;
}
#endif

template <typename Formatter>
inline void formatStatusWith(const State &s, Formatter &&fmt)
{
#if defined(ERHAI_STA_AWDL_RADIO)
  fmt("calls=%u null=%u bad_ver=%u awdl_role=%u other_role=%u last_ver=%u last_role=%u mac_nz=%u mac_local=%u bsd_len=%u "
      "sched=%u already=%u active=%u bsd_up=%u fail_stage=%u fail_rc=0x%x mac_set=%u proto=%u tx_drop=%u vif_state=%u",
      __atomic_load_n(&s.calls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.nullReq, __ATOMIC_RELAXED),
      __atomic_load_n(&s.badVer, __ATOMIC_RELAXED),
      __atomic_load_n(&s.awdlRole, __ATOMIC_RELAXED),
      __atomic_load_n(&s.otherRole, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastVer, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastRole, __ATOMIC_RELAXED),
      unsigned(__atomic_load_n(&s.lastMacNz, __ATOMIC_RELAXED)),
      unsigned(__atomic_load_n(&s.lastMacLocal, __ATOMIC_RELAXED)),
      unsigned(__atomic_load_n(&s.lastBsdLen, __ATOMIC_RELAXED)),
      __atomic_load_n(&s.sched, __ATOMIC_RELAXED),
      __atomic_load_n(&s.already, __ATOMIC_RELAXED),
      __atomic_load_n(&s.active, __ATOMIC_RELAXED),
      __atomic_load_n(&s.bsdUp, __ATOMIC_RELAXED),
      __atomic_load_n(&s.failStage, __ATOMIC_RELAXED),
      __atomic_load_n(&s.failRc, __ATOMIC_RELAXED),
      __atomic_load_n(&s.macSet, __ATOMIC_RELAXED),
      __atomic_load_n(&s.protoCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.txDrop, __ATOMIC_RELAXED),
      __atomic_load_n(&s.vifState, __ATOMIC_RELAXED));
#elif defined(ERHAI_STA_AWDL_CREATE)
  fmt("calls=%u null=%u bad_ver=%u awdl_role=%u other_role=%u last_ver=%u last_role=%u mac_nz=%u mac_local=%u bsd_len=%u "
      "sched=%u already=%u active=%u bsd_up=%u fail_stage=%u fail_rc=0x%x mac_set=%u proto=%u tx_drop=%u",
      __atomic_load_n(&s.calls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.nullReq, __ATOMIC_RELAXED),
      __atomic_load_n(&s.badVer, __ATOMIC_RELAXED),
      __atomic_load_n(&s.awdlRole, __ATOMIC_RELAXED),
      __atomic_load_n(&s.otherRole, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastVer, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastRole, __ATOMIC_RELAXED),
      unsigned(__atomic_load_n(&s.lastMacNz, __ATOMIC_RELAXED)),
      unsigned(__atomic_load_n(&s.lastMacLocal, __ATOMIC_RELAXED)),
      unsigned(__atomic_load_n(&s.lastBsdLen, __ATOMIC_RELAXED)),
      __atomic_load_n(&s.sched, __ATOMIC_RELAXED),
      __atomic_load_n(&s.already, __ATOMIC_RELAXED),
      __atomic_load_n(&s.active, __ATOMIC_RELAXED),
      __atomic_load_n(&s.bsdUp, __ATOMIC_RELAXED),
      __atomic_load_n(&s.failStage, __ATOMIC_RELAXED),
      __atomic_load_n(&s.failRc, __ATOMIC_RELAXED),
      __atomic_load_n(&s.macSet, __ATOMIC_RELAXED),
      __atomic_load_n(&s.protoCalls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.txDrop, __ATOMIC_RELAXED));
#else
  fmt("calls=%u null=%u bad_ver=%u awdl_role=%u other_role=%u last_ver=%u last_role=%u mac_nz=%u mac_local=%u bsd_len=%u",
      __atomic_load_n(&s.calls, __ATOMIC_RELAXED),
      __atomic_load_n(&s.nullReq, __ATOMIC_RELAXED),
      __atomic_load_n(&s.badVer, __ATOMIC_RELAXED),
      __atomic_load_n(&s.awdlRole, __ATOMIC_RELAXED),
      __atomic_load_n(&s.otherRole, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastVer, __ATOMIC_RELAXED),
      __atomic_load_n(&s.lastRole, __ATOMIC_RELAXED),
      unsigned(__atomic_load_n(&s.lastMacNz, __ATOMIC_RELAXED)),
      unsigned(__atomic_load_n(&s.lastMacLocal, __ATOMIC_RELAXED)),
      unsigned(__atomic_load_n(&s.lastBsdLen, __ATOMIC_RELAXED)));
#endif
}

}  // namespace erhai_sta_awdl_probe
