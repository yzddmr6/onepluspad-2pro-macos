// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "GopScale.h"
#include <cstdio>
using namespace gopcompose;
static unsigned failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
int main()
{
  const Rect whole = panelRect(3392, 2400);
  const BaseGeometry geometry{panelRect(3876, 2742), whole};
  Pipeline pipe;
  int image;
  SwapLayers swap;
  swap.mask = 1;
  swap.surface[0] = &image;
  swap.geometry = geometry;
  LayerChange change;
  Job frame = pipe.swapJob(swap, true, 42, true, &change);
  PanelState panel;
  CHECK(verdict(frame, false, kRefreshUncovered, false, false) == Verdict::Unfinished);
  pipe.swapDone(false);  // original swap completes after the GPU timeout
  Job retry;
  CHECK(pipe.retryJob(true, &retry) && retry.refresh && !retry.flip);
  CHECK(verdict(retry, true, kRefreshUncovered, false, false) == Verdict::Unfinished);
  CHECK(verdict(retry, true, kRefreshUncovered, false, true) == Verdict::Draw);
  auto recover = gopscale::plan(panel, retry, geometry, Rect{}, whole, true, true, true, false);
  CHECK(recover.draw.tryFlip && !recover.alreadyScanning);
  commitJob(panel, recover.draw, true, Rect{});
  CHECK(panel.flipped);
  auto idle = gopscale::plan(panel, retry, geometry, Rect{}, whole, true, true, false, false);
  CHECK(idle.alreadyScanning && !idle.draw.tryFlip && !idle.draw.count);
  auto newer = gopscale::plan(panel, retry, geometry, Rect{}, whole, true, true, true, false);
  CHECK(!newer.alreadyScanning && newer.draw.tryFlip); // previous frame still scanning; newest frame needs retry
  auto off = gopscale::plan(PanelState{}, retry, geometry, Rect{}, whole, true, false, true, false);
  CHECK(!off.draw.tryFlip && !off.alreadyScanning);  // no CPU scaling fallback
  auto partial = geometry;
  partial.destination.w /= 2;
  CHECK(!gopscale::plan(PanelState{}, retry, partial, Rect{}, whole, true, true, true, false).draw.tryFlip);
  auto native = gopscale::plan(PanelState{}, frame, {whole, whole}, Rect{}, whole, false, true, false, false);
  CHECK(native.draw.tryFlip);
  CHECK(gopscale::identity({whole, whole}, 3392, 2400, 3392, 2400));
  CHECK(gopscale::identity({whole, whole}, 3424, 2416, 3392, 2400)); // backing padding is not scaling
  auto crop = whole;
  crop.x = 16;
  CHECK(!gopscale::identity({crop, whole}, 3424, 2416, 3392, 2400)); // CPU fallback cannot ignore a source offset
  CHECK(!gopscale::identity(geometry, 3876, 2742, 3392, 2400));
  std::printf("scaled retry, idle and fence policy: %u failure(s)\n", failures);
  return failures ? 1 : 0;
}
