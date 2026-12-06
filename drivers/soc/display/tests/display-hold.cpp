// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host tests for display-hold watermark propagation across GopCompose::mergeJobs() / offer()
// and hold-drain / idle-no-fence semantics.

#include "GopCompose.h"

#include <cstdint>
#include <cstdio>

using namespace gopcompose;

static unsigned gChecks = 0;
static unsigned gFailures = 0;

#define CHECK(cond)                                                                                              \
  do {                                                                                                           \
    ++gChecks;                                                                                                   \
    if (!(cond)) {                                                                                               \
      ++gFailures;                                                                                               \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                       \
    }                                                                                                            \
  } while (0)

int main()
{
  const void *A = reinterpret_cast<const void *>(0x1000);
  const void *B = reinterpret_cast<const void *>(0x2000);
  const void *C = reinterpret_cast<const void *>(0x3000);

  // 1. mergeJobs preserves max(older.holdWatermark, newer.holdWatermark)
  {
    Job older;
    older.kind = Job::kFull;
    older.base = A;
    older.holdWatermark = 17;
    older.serial = 1;

    Job newer;
    newer.kind = Job::kFull;
    newer.base = B;
    newer.holdWatermark = 0; // newer swap saw idle display-hold, older still had pending ticket 17
    newer.serial = 2;

    const Job merged = mergeJobs(older, newer);
    CHECK(merged.base == B);
    CHECK(merged.serial == 2);
    CHECK(merged.holdWatermark == 17);
  }

  {
    Job older;
    older.kind = Job::kFull;
    older.base = A;
    older.holdWatermark = 17;
    older.serial = 1;

    Job newer;
    newer.kind = Job::kFull;
    newer.base = B;
    newer.holdWatermark = 25;
    newer.serial = 2;

    const Job merged = mergeJobs(older, newer);
    CHECK(merged.holdWatermark == 25);
  }

  {
    Job older;
    older.kind = Job::kFull;
    older.base = A;
    older.holdWatermark = 0;
    older.serial = 1;

    Job newer;
    newer.kind = Job::kCursor;
    newer.base = A;
    newer.holdWatermark = 42;
    newer.serial = 2;

    const Job merged = mergeJobs(older, newer);
    CHECK(merged.kind == Job::kFull);
    CHECK(merged.holdWatermark == 42);
  }

  // 2. offer() merging multiple queued swaps keeps the highest holdWatermark monotonically
  {
    Slot slot;
    Job displaced;

    Job j1;
    j1.kind = Job::kFull;
    j1.base = A;
    j1.holdWatermark = 100;
    j1.serial = 1;
    CHECK(offer(slot, j1, &displaced) == Offer::Taken);
    CHECK(slot.job.holdWatermark == 100);

    Job j2;
    j2.kind = Job::kFull;
    j2.base = B;
    j2.holdWatermark = 50;
    j2.serial = 2;
    CHECK(offer(slot, j2, &displaced) == Offer::Merged);
    CHECK(displaced.holdWatermark == 100);
    CHECK(slot.job.holdWatermark == 100);

    Job j3;
    j3.kind = Job::kFull;
    j3.base = C;
    j3.holdWatermark = 0;
    j3.serial = 3;
    CHECK(offer(slot, j3, &displaced) == Offer::Merged);
    CHECK(slot.job.base == C);
    CHECK(slot.job.holdWatermark == 100);

    // Refresh job never displaces a swap's job or its holdWatermark
    Job ref;
    ref.kind = Job::kFull;
    ref.refresh = true;
    ref.base = C;
    ref.holdWatermark = 0;
    ref.serial = 4;
    CHECK(offer(slot, ref, &displaced) == Offer::Dropped);
    CHECK(slot.job.holdWatermark == 100);
  }

  // 3. Default Job has holdWatermark == 0 (no hold wait on plain swaps/refreshes)
  {
    Job empty;
    CHECK(empty.holdWatermark == 0);
  }

  if (gFailures) {
    std::fprintf(stderr, "display-hold: %u failures in %u checks\n", gFailures, gChecks);
    return 1;
  }
  std::printf("display-hold: ok (%u checks, 0 failures)\n", gChecks);
  return 0;
}
