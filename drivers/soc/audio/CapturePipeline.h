// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <IOKit/IOLib.h>
#include "AudioPcm.h"
#include "AudioSequence.h"
#include "Sm8750AdspContract.h"
class IOService;
namespace erhaicapture {
// The single adsp_apps worker owns graph state. Only the codec operation runs on a thread call.
bool initialize(IOService *service, IOLock *lock, Sm8750AdspChannel *channel, void (*notifyLocked)());
void bind(const Sm8750InputSink *sink);
void notifyUnavailable();
void requestLocked(bool input);
unsigned popLocked(int16_t *plain, int16_t *recorded, unsigned frames);
void controlLocked(int level, int mute);
bool needsStartLocked();
bool active();
bool commandPending();
bool usable();
void disconnect(bool down);
void reconnect();
void packet(const uint8_t *bytes, unsigned size, uint64_t rxTime, const ArAnswer &answer, int kind);
void advance(uint64_t now, bool allowCommand);
}
