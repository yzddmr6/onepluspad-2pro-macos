/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Optional, default-off experimental Awinic ADSP speaker path. When enabled (boot
 * argument or privileged property erhai-speaker-adsp=1), the next speaker open tries
 * an AudioReach graph that carries the Awinic COPP and RX modules and sends the
 * public AWDSP enable parameter; if any step fails, playback falls back to the
 * default graph in the same open. Software tuning stays active in every state, and
 * no vendor firmware, ACDB or SKTune payload is embedded or redistributed.
 * Host-tested. */
#ifndef ERHAI_AUDIO_SPEAKER_ADSP_H
#define ERHAI_AUDIO_SPEAKER_ADSP_H

#include <stdint.h>
#include "Sm8750AudioReach.h"

/* Public identifiers from the aw882xx Linux driver; the factory ColorOS graph uses
 * the same instance ids for its RX and COPP modules. */
static const uint32_t kErhaiAdspAwCoppModule = AR_MOD_AW_COPP;
static const uint32_t kErhaiAdspAwRxModule = AR_MOD_AW_RX;
static const uint32_t kErhaiAdspAwCoppIid = AR_IID_SPK_AW_COPP;
static const uint32_t kErhaiAdspAwRxIid = AR_IID_SPK_AW_RX;
static const uint32_t kErhaiAdspAwDspEnableParam = AR_AW_PARAM_AWDSP_ENABLE;
static const uint32_t kErhaiAdspAwSktuneParam = AR_AW_PARAM_SKTUNE;

enum ErhaiAdspState {
    kErhaiAdspOff = 0,
    kErhaiAdspIdle,      /* enabled: the next speaker graph open tries the Awinic graph */
    kErhaiAdspTrying,    /* the Awinic graph open, configuration, prepare or start is in flight */
    kErhaiAdspActive,    /* the Awinic graph is up for the current speaker open */
    kErhaiAdspRefused,   /* the Awinic graph failed; the default graph took over for the software path */
};

class ErhaiSpeakerAdsp {
public:
    static const char *stateName(int state)
    {
        switch (state) {
        case kErhaiAdspOff: return "off";
        case kErhaiAdspIdle: return "experimental: waiting for the speaker graph";
        case kErhaiAdspTrying: return "experimental: opening Awinic graph";
        case kErhaiAdspActive: return "experimental: Awinic graph active, software tuning active";
        case kErhaiAdspRefused: return "experimental: unavailable, default graph and software tuning active";
        }
        return "off";
    }

    void configure(int arg)
    {
        experimental_ = arg == 1;
        reset();
    }
    bool experimental() const { return experimental_; }
    bool wantsGraph() const { return experimental_ && state_ == kErhaiAdspIdle; }
    bool trying() const { return state_ == kErhaiAdspTrying; }
    int state() const { return state_; }
    uint32_t status() const { return status_; }
    const char *name() const { return stateName(state_); }
    void reset()
    {
        state_ = experimental_ ? kErhaiAdspIdle : kErhaiAdspOff;
        status_ = 0;
    }
    void beginGraph()
    {
        state_ = kErhaiAdspTrying;
        status_ = 0;
    }
    void graphStarted()
    {
        if (state_ == kErhaiAdspTrying)
            state_ = kErhaiAdspActive;
    }
    void graphFailed(uint32_t status)
    {
        state_ = kErhaiAdspRefused;
        status_ = status;
    }
    /* A normal close of the Awinic graph: let the next open try it again. */
    void release()
    {
        if (state_ == kErhaiAdspActive || state_ == kErhaiAdspTrying) {
            state_ = kErhaiAdspIdle;
            status_ = 0;
        }
    }

private:
    bool experimental_ = false;
    int state_ = kErhaiAdspOff;
    uint32_t status_ = 0;
};

#endif
