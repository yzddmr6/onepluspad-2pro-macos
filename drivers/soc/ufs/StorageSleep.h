// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

// The UFS root hold covers queue admission and every writable Data child.
// The child enters Frozen only after closing its I/O gate and syncing Data.
// Taking Frozen -> ParentOff excludes a racing thaw until hostResume succeeds.
struct StorageSleep {
  enum DataState { Writable, Frozen, ParentOff };
  bool managed = false, owned = false;
  DataState child = Frozen;

  template<class Acquire> bool active(Acquire acquire) {
    if (managed && !owned) owned = acquire();
    return !managed || owned;
  }
  void freezeData() {
    DataState expected = Writable;
    __atomic_compare_exchange_n(&child, &expected, Frozen, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  }
  bool thawData() {
    DataState expected = Frozen;
    return !managed || __atomic_compare_exchange_n(&child, &expected, Writable, false,
                                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || expected == Writable;
  }
  bool ready() const { return !managed || __atomic_load_n(&child, __ATOMIC_ACQUIRE) != Writable; }
  void resumed() {
    DataState expected = ParentOff;
    __atomic_compare_exchange_n(&child, &expected, Frozen, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  }
  template<class Suspend, class Release> bool suspend(Suspend stop, Release release) {
    if (managed) {
      DataState expected = Frozen;
      if (!__atomic_compare_exchange_n(&child, &expected, ParentOff, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)
          && expected != ParentOff) return false;
    }
    if (!stop()) { resumed(); return false; }
    if (owned) { release(); owned = false; }
    return true;
  }
};
