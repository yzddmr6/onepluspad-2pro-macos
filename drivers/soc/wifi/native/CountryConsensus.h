// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include <stdint.h>

namespace erhai_regulatory {

enum class CountryStatus : uint8_t { Unknown, Known };

struct CountrySnapshot {
  CountryStatus status = CountryStatus::Unknown;
  char alpha2[3] = {};
  uint8_t valid_phy_mask = 0;
};

inline bool assignedCountry(char first, char second)
{
  // ISO 3166-1 assignments from the public-domain tzdb iso3166.tab.
  // Each row lists the assigned second letters for one first letter, A to Z.
  constexpr const char *suffixes[26] = {
    "DEFGILMOQRSTUWXZ",        // A
    "ABDEFGHIJLMNOQRSTVWYZ",  // B
    "ACDFGHIKLMNORUVWXYZ",    // C
    "EJKMOZ",                 // D
    "CEGHRST",                // E
    "IJKMOR",                 // F
    "ABDEFGHILMNPQRSTUWY",    // G
    "KMNRTU",                 // H
    "DELMNOQRST",             // I
    "EMOP",                   // J
    "EGHIMNPRWYZ",            // K
    "ABCIKRSTUVY",            // L
    "ACDEFGHKLMNOPQRSTUVWXYZ", // M
    "ACEFGILOPRUZ",           // N
    "M",                      // O
    "AEFGHKLMNRSTWY",         // P
    "A",                      // Q
    "EOSUW",                  // R
    "ABCDEGHIJKLMNORSTVXYZ",  // S
    "CDFGHJKLMNORTVWZ",       // T
    "AGMSYZ",                 // U
    "ACEGINU",                // V
    "FS",                     // W
    "",                       // X
    "ET",                     // Y
    "AMW",                    // Z
  };
  if (first < 'A' || first > 'Z') return false;
  for (const char *candidate = suffixes[first - 'A']; *candidate; ++candidate) {
    if (*candidate == second) return true;
  }
  return false;
}

class CountryConsensus {
  // One radio worker owns lifecycle and event order. Readers may sample from
  // other threads. The worker discards events from the retired transport.
  static constexpr uint64_t kRadioOn = UINT64_C(1) << 32;
  static constexpr uint64_t kCountryMask = 0xffff;
  static constexpr uint32_t kFirmwarePass = 0;
  static_assert(__atomic_always_lock_free(sizeof(uint64_t), nullptr));
  alignas(8) uint64_t state_ = 0;

public:
  CountryConsensus() = default;
  CountryConsensus(const CountryConsensus &) = delete;
  CountryConsensus &operator=(const CountryConsensus &) = delete;

  void beginRadioSession() { __atomic_store_n(&state_, kRadioOn, __ATOMIC_RELEASE); }
  void endRadioSession() { __atomic_store_n(&state_, 0, __ATOMIC_RELEASE); }

  void observe(uint32_t phyCount, uint32_t rawPhy, uint32_t status, char first, char second)
  {
    const uint64_t before = __atomic_load_n(&state_, __ATOMIC_RELAXED);
    if (!(before & kRadioOn)) return;
    if (phyCount != 2 || rawPhy >= 2) {
      __atomic_store_n(&state_, kRadioOn, __ATOMIC_RELEASE);
      return;
    }

    uint64_t country = 0;
    if (status == kFirmwarePass && assignedCountry(first, second))
      country = (uint64_t(first) << 8) | uint64_t(second);
    const uint32_t shift = rawPhy * 16;
    const uint64_t after = (before & ~(kCountryMask << shift)) | (country << shift);
    __atomic_store_n(&state_, after, __ATOMIC_RELEASE);
  }

  CountrySnapshot snapshot() const
  {
    const uint64_t state = __atomic_load_n(&state_, __ATOMIC_ACQUIRE);
    const uint16_t phy0 = state & kCountryMask;
    const uint16_t phy1 = (state >> 16) & kCountryMask;
    const auto validPhyMask = uint8_t((phy0 ? 1u : 0u) | (phy1 ? 2u : 0u));
    if (!phy0 || phy0 != phy1) return {CountryStatus::Unknown, {}, validPhyMask};
    return {CountryStatus::Known, {char(phy0 >> 8), char(phy0 & 0xff), '\0'}, validPhyMask};
  }
};

}  // namespace erhai_regulatory
