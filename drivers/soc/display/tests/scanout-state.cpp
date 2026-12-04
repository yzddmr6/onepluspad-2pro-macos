// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "DpuFlip.h"
#include <cstdio>
#include <map>
#include <vector>
using namespace pianodpu;
struct Hw {
  std::map<uint64_t, uint32_t> registers;
  std::vector<uint64_t> writes;
  uint32_t rd(uint64_t address) { return registers[address]; }
  void wr(uint64_t address, uint32_t value) { registers[address] = value; writes.push_back(address); }
  void barrier() {}
  unsigned scaleWrites() const {
    unsigned count = 0;
    for (auto address : writes)
      for (unsigned i = 0; i < 4; ++i)
        for (auto offset : scale::kRegs) count += address == kMdp + kPipes[i].base + offset;
    return count;
  }
  unsigned cursorWrites() const {
    unsigned count = 0;
    for (auto address : writes) {
      for (unsigned i = 0; i < 2; ++i)
        for (auto offset : cursor::kRegs) count += address == kMdp + kPipes[8 + i].base + offset;
      for (unsigned i = 0; i < 4; ++i)
        for (unsigned j = 0; j < 3; ++j) count += address == kMdp + kLmBase + kLmStride * i + lmStage(10) + 4 * j;
      count += address == kMdp + kCtlBase + kCtlPipeActive || address == kMdp + kCtlBase + kCtlFetchActive;
    }
    return count;
  }
};
static unsigned failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
int main()
{
  PianoDpuFlipRequest request{};
  request.size = sizeof request;
  request.version = kPianoDpuFlipVersion;
  request.format = flip::kFourccBgra;
  request.width = uint64_t(1) << 62; // width*4 must not wrap and validate a short row
  request.height = request.sourceWidth = request.sourceHeight = 1;
  request.rowBytes = 64;
  CHECK(flip::checkSurface(request).result == kPianoDpuFlipStride);
  CHECK(!pianoDpuFlipResultFits(16));
  CHECK(!pianoDpuFlipResultFits(offsetof(PianoDpuFlipRequest, result)));
  CHECK(pianoDpuFlipResultFits(offsetof(PianoDpuFlipRequest, result) + sizeof(uint32_t)));
  CHECK(flip::directSnapshot(flip::Target{}));
  flip::Target snapshot{0x10000000, 13568, true};
  CHECK(flip::directSnapshot(snapshot));
  snapshot.sourceWidth = 3876;
  CHECK(!flip::directSnapshot(snapshot));
  snapshot.sourceWidth = kPanelWidth;
  snapshot.cursor.base = 0x18000000;
  CHECK(!flip::directSnapshot(snapshot));

  Hw hw;
  flip::Flipper<Hw> flipper(hw);
  flipper.path.count = 4;
  flipper.path.ctl = 0;
  flipper.scaleReady = true;
  for (unsigned i = 0; i < 4; ++i) {
    auto &pipe = flipper.path.pipe[i];
    pipe.pipe = i;
    const uint64_t base = kMdp + kPipes[i].base;
    hw.registers[base + 0xa00] = 0x3004;
    hw.registers[base + kSrcSize] = hw.registers[base + kOutSize] = (kPanelHeight << 16) | (kPanelWidth / 4);
    hw.registers[base + kSrcXy] = i * (kPanelWidth / 4);
    CHECK(scale::capture(hw, base, flipper.scaling[i], kPanelWidth, kPanelHeight));
  }
  hw.registers[kMdp + kCtlBase + kCtlPipeActive] = hw.registers[kMdp + kCtlBase + kCtlFetchActive] = 0xf0000;
  for (unsigned i = 0; i < 4; ++i) {
    const auto base = kMdp + kLmBase + kLmStride * i;
    hw.registers[base + kLmOutSize] = (kPanelHeight << 16) | (kPanelWidth / 4);
    hw.registers[base + kLmOpMode] = (i & 1) ? 1u << 31 : 0;
    hw.registers[base + lmStage(10) + 4] = 0xc0c0;
  }
  CHECK(flipper.cursorState.capture(hw, 0, kMdp + kPipes[0].base));
  flip::Target frame{0x10000000, 15552, true, 0, 0, 3876, 2742};
  flipper.program(frame);
  CHECK(hw.scaleWrites() == 4 * scale::kCount);
  hw.writes.clear();
  frame.base += smmu::kSlotBytes;  // next backing buffer, identical display geometry
  flipper.program(frame);
  std::printf("same-geometry flip: %u scaler register writes\n", hw.scaleWrites());
  CHECK(hw.scaleWrites() == 0);
  CHECK(hw.cursorWrites() == 0);
  hw.writes.clear();
  frame.sourceWidth = 2714;
  frame.sourceHeight = 1920;
  flipper.program(frame);
  CHECK(hw.scaleWrites() == 4 * scale::kCount);
  hw.writes.clear();
  frame.cursor = {0x1c000000, 512, 0, 0, 128, 64, 10, 20};
  flipper.program(frame);
  CHECK(hw.cursorWrites() > 0 && hw.scaleWrites() == 0);
  hw.writes.clear();
  frame.base -= smmu::kSlotBytes;
  flipper.program(frame);
  CHECK(hw.cursorWrites() == 0 && hw.scaleWrites() == 0);
  hw.writes.clear();
  flipper.invalidateCleanEpochs(); // mode/power discontinuity invalidates programming too
  flipper.program(frame);
  CHECK(hw.scaleWrites() == 4 * scale::kCount);
  hw.writes.clear();
  CHECK(!flipper.current.surface); // no latch occurred: rollback must follow staged registers, not current
  flipper.program(flip::Target{});
  CHECK(hw.scaleWrites() == 4 * scale::kCount);
  for (unsigned i = 0; i < 4; ++i)
    for (unsigned j = 0; j < scale::kCount; ++j)
      CHECK(hw.rd(kMdp + kPipes[i].base + scale::kRegs[j]) == flipper.scaling[i].value[j]);
  for (unsigned i = 0; i < 2; ++i)
    for (unsigned j = 0; j < cursor::kCount; ++j)
      CHECK(hw.rd(kMdp + kPipes[8 + i].base + cursor::kRegs[j]) == flipper.cursorState.dma[i][j]);
  std::printf("scanout range, register cache and rollback: %u failure(s)\n", failures);
  return failures ? 1 : 0;
}
