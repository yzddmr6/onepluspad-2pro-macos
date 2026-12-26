/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Bass-forward software speaker tuning (v5) for the built-in four-channel (FL FR LS RS)
 * output. Every channel gets the same full-band chain: 55 Hz high-pass and 18 kHz
 * low-pass protection, a +6 dB low shelf at 150 Hz for fuller low end, a -1.5 dB
 * 450 Hz cut for less boxiness, a +1.5 dB 2.8 kHz presence lift, and a -3 dB 9 kHz
 * high shelf for smoother treble. A parallel 160 Hz low-pass adds extra bass at low
 * volume (up to about +2.6 dB, quadratic fade to zero at 80 % raw volume) for
 * loudness compensation. Dynamics stay punchy: soft-knee 5-band MBDRC above
 * -10 dBFS at 1.5:1, a high-ceiling (0.85) long-term thermal/RMS fold-back and a
 * peak limiter with inter-sample midpoint detection. Everything runs in the driver's
 * PCM fill path; no ADSP tuning modules or System volume changes are involved.
 * Host-tested. */
#ifndef ERHAI_AUDIO_SPEAKER_TUNING_H
#define ERHAI_AUDIO_SPEAKER_TUNING_H

#include <stdint.h>
#include <string.h>

static const float kErhaiLimCeiling = 0.98f;        /* peak ceiling about -0.18 dBFS */
static const float kErhaiLimAttack = 0.04f;         /* ~0.5 ms at 48 kHz */
static const float kErhaiLimRelease = 0.00042f;     /* ~50 ms at 48 kHz */
static const float kErhaiMbThreshold = 0.31622777f; /* -10 dBFS: keeps punch, acts on loud peaks only */
static const float kErhaiMbRatio = 1.5f;
static const float kErhaiMbKnee = 2.0f;             /* 6 dB soft-knee width */
static const float kErhaiMbAttack = 0.00416f;       /* ~5 ms */
static const float kErhaiMbRelease = 0.000208f;     /* ~100 ms */
/* Long-term thermal/RMS protection: a high ceiling so only sustained near-full-scale
 * playback is folded back; ordinary music and volume changes pass unchanged. */
static const float kErhaiThermalCeiling = 0.85f;    /* about -1.4 dBFS amplitude */
static const float kErhaiThermalAttack = 0.00042f;  /* ~50 ms */
static const float kErhaiThermalRelease = 0.00002f; /* ~1 s */
static const unsigned kErhaiFadeFrames = 480;        /* 10 ms de-pop ramp at each start */

struct ErhaiBiquad {
    float b0, b1, b2, a1, a2;
    float z1, z2;

    void reset()
    {
        z1 = 0.0f;
        z2 = 0.0f;
    }
    void set(const float c[5])
    {
        b0 = c[0]; b1 = c[1]; b2 = c[2]; a1 = c[3]; a2 = c[4];
    }
    inline float process(float x)
    {
        const float y = b0 * x + z1;
        float n1 = b1 * x - a1 * y + z2;
        float n2 = b2 * x - a2 * y;
        /* Flush denormals while silent so the kernel audio thread never pays
         * subnormal arithmetic penalties on the feedback states. */
        if (n1 > -1e-20f && n1 < 1e-20f)
            n1 = 0.0f;
        if (n2 > -1e-20f && n2 < 1e-20f)
            n2 = 0.0f;
        z1 = n1;
        z2 = n2;
        return y;
    }
};

class ErhaiSpeakerTuning {
public:
    ErhaiSpeakerTuning() { reset(); }

    /* Called per speaker period with the 0..100 raw volume; below 80 % the parallel
     * low-pass adds extra bass (quadratic fade, up to about +2.6 dB at zero). */
    void setVolumePercent(int percent)
    {
        if (percent < 0)
            percent = 0;
        if (percent > 100)
            percent = 100;
        const float t = percent < 80 ? float(80 - percent) * (1.0f / 80.0f) : 0.0f;
        bassTarget_ = t * t * 0.42f;
    }

    void reset()
    {
        for (unsigned ch = 0; ch < 4; ++ch) {
            for (unsigned i = 0; i < 6; ++i)
                eq_[ch][i].reset();
            for (unsigned s = 0; s < 4; ++s) {
                low_[ch][s].reset();
                high_[ch][s].reset();
            }
            bass_[ch].reset();
            bass_extra_[ch] = 0.0f;
            for (unsigned b = 0; b < 5; ++b) {
                comp_env_[ch][b] = 0.0f;
                comp_gain_[ch][b] = 1.0f;
            }
            lim_gain_[ch] = 1.0f;
            prev_[ch] = 0.0f;
            thermal_env_[ch] = 0.0f;
            thermal_gain_[ch] = 1.0f;
            fade_[ch] = 0;
        }
        load();
    }

    inline int16_t process(unsigned ch, int16_t sample)
    {
        if (ch >= 4)
            return sample;
        float x = float(sample) * (1.0f / 32768.0f);
        x = eq_[ch][0].process(x);
        x = eq_[ch][1].process(x);
        x = eq_[ch][2].process(x);
        x = eq_[ch][3].process(x);
        x = eq_[ch][4].process(x);
        x = eq_[ch][5].process(x);
        /* Volume-dependent low-end compensation: add a fraction of the 160 Hz
         * low-passed signal, smoothed so volume moves never click. */
        bass_extra_[ch] += (bassTarget_ - bass_extra_[ch]) * 0.001f;
        x += bass_[ch].process(x) * bass_extra_[ch];
        x = mb_(&low_[ch][0], &low_[ch][1], &low_[ch][2], &low_[ch][3],
                &high_[ch][0], &high_[ch][1], &high_[ch][2], &high_[ch][3],
                &comp_env_[ch][0], &comp_gain_[ch][0], x);
        /* Long-term thermal / average-power protection before the fast peak limiter. */
        float ax = x < 0.0f ? -x : x;
        thermal_env_[ch] += (ax - thermal_env_[ch]) * (ax > thermal_env_[ch] ? kErhaiThermalAttack : kErhaiThermalRelease);
        float thermalTarget = 1.0f;
        if (thermal_env_[ch] > kErhaiThermalCeiling)
            thermalTarget = kErhaiThermalCeiling / thermal_env_[ch];
        const float tc = thermalTarget < thermal_gain_[ch] ? kErhaiThermalAttack : kErhaiThermalRelease;
        thermal_gain_[ch] += (thermalTarget - thermal_gain_[ch]) * tc;
        x *= thermal_gain_[ch];
        /* Output peak limiter, ceiling about -0.18 dBFS, also watching the linear
         * midpoint between adjacent samples for inter-sample overs. */
        const float prev = prev_[ch];
        prev_[ch] = x;
        float a = x < 0.0f ? -x : x;
        const float mid = (prev + x) * 0.5f;
        const float am = mid < 0.0f ? -mid : mid;
        if (am > a)
            a = am;
        float target = 1.0f;
        if (a > kErhaiLimCeiling)
            target = kErhaiLimCeiling / a;
        const float c = target < lim_gain_[ch] ? kErhaiLimAttack : kErhaiLimRelease;
        lim_gain_[ch] += (target - lim_gain_[ch]) * c;
        x *= lim_gain_[ch];
        if (fade_[ch] < kErhaiFadeFrames) {
            ++fade_[ch];
            x *= float(fade_[ch]) / float(kErhaiFadeFrames);
        }
        float y = x * 32768.0f;
        if (y > 32767.0f)
            y = 32767.0f;
        else if (y < -32768.0f)
            y = -32768.0f;
        return int16_t(y);
    }

private:
    ErhaiBiquad eq_[4][6];
    ErhaiBiquad bass_[4];
    ErhaiBiquad low_[4][4];
    ErhaiBiquad high_[4][4];
    float comp_env_[4][5];
    float comp_gain_[4][5];
    float bass_extra_[4];
    float bassTarget_ = 0.0f;
    float thermal_env_[4];
    float thermal_gain_[4];
    float lim_gain_[4];
    float prev_[4];
    unsigned fade_[4];

    void load()
    {
        /* 55 Hz high-pass and 18 kHz low-pass protection; +6 dB low shelf at 150 Hz
         * (Q/S 0.9), -1.5 dB @ 450 Hz Q1.2 (de-box), +1.5 dB @ 2.8 kHz Q1.0
         * (presence), -3 dB high shelf at 9 kHz (S 0.8); 160 Hz low-pass for the
         * volume-dependent bass compensation. */
        static const float hp55[5] = { 0.994922133f, -1.989844265f, 0.994922133f, -1.989818481f, 0.989870050f };
        static const float lp18000[5] = { 0.569035593f, 1.138071187f, 0.569035593f, 0.942809041f, 0.333333333f };
        static const float lowshelf150[5] = { 1.005099941f, -1.975196712f, 0.970634703f, -1.975330875f, 0.975600480f };
        static const float peq450[5] = { 0.995869106f, -1.944531185f, 0.952040514f, -1.944531185f, 0.947909620f };
        static const float peq2800[5] = { 1.026608963f, -1.603592542f, 0.691071160f, -1.603592542f, 0.717680123f };
        static const float highshelf9000[5] = { 0.809910338f, -0.283263376f, 0.113799422f, -0.532224243f, 0.172670626f };
        static const float basslp160[5] = { 0.000108058f, 0.000216116f, 0.000108058f, -1.970382898f, 0.970815131f };
        for (unsigned ch = 0; ch < 4; ++ch) {
            eq_[ch][0].set(hp55);
            eq_[ch][1].set(lp18000);
            eq_[ch][2].set(lowshelf150);
            eq_[ch][3].set(peq450);
            eq_[ch][4].set(peq2800);
            eq_[ch][5].set(highshelf9000);
            bass_[ch].set(basslp160);
            for (unsigned s = 0; s < 4; ++s) {
                low_[ch][s].set(xoverCoeff(s, false));
                high_[ch][s].set(xoverCoeff(s, true));
            }
        }
    }

    /* Split a detector copy into 5 bands (250/500/1000/2000 Hz crossovers) and
     * derive a soft-knee gain per band toward the -10 dBFS / 1.5:1 curve. The gains
     * are blended by band magnitude and applied to the original sample, so the
     * audio path has no crossover phase/nulling artifacts and stays unity-gain
     * below the threshold. */
    static inline float bandGain(float env, float *envState, float *gainState)
    {
        if (env > *envState)
            *envState += (env - *envState) * kErhaiMbAttack;
        else
            *envState += (env - *envState) * kErhaiMbRelease;
        const float e = *envState;
        float target = 1.0f;
        if (e > kErhaiMbThreshold) {
            const float compressed = (kErhaiMbThreshold + (e - kErhaiMbThreshold) / kErhaiMbRatio) / e;
            if (e >= kErhaiMbThreshold * kErhaiMbKnee) {
                target = compressed;
            } else {
                const float span = kErhaiMbThreshold * (kErhaiMbKnee - 1.0f);
                target = 1.0f + (compressed - 1.0f) * (e - kErhaiMbThreshold) / span;
            }
        }
        if (target < *gainState)
            *gainState += (target - *gainState) * kErhaiMbAttack;
        else
            *gainState += (target - *gainState) * kErhaiMbRelease;
        return *gainState;
    }

    static inline float mb_(ErhaiBiquad *l0, ErhaiBiquad *l1, ErhaiBiquad *l2, ErhaiBiquad *l3,
                            ErhaiBiquad *h0, ErhaiBiquad *h1, ErhaiBiquad *h2, ErhaiBiquad *h3,
                            float *env, float *gain, float x)
    {
        const float lo0 = l0->process(x), hi0 = h0->process(x);
        const float lo1 = l1->process(hi0), hi1 = h1->process(hi0);
        const float lo2 = l2->process(hi1), hi2 = h2->process(hi1);
        const float lo3 = l3->process(hi2), hi3 = h3->process(hi2);
        const float bands[5] = { lo0, lo1, lo2, lo3, hi3 };
        float weight = 0.0f, weighted = 0.0f;
        for (unsigned b = 0; b < 5; ++b) {
            const float a = bands[b] < 0.0f ? -bands[b] : bands[b];
            const float g = bandGain(a, &env[b], &gain[b]);
            weight += a;
            weighted += a * g;
        }
        const float g = weight > 1e-12f ? weighted / weight : 1.0f;
        return x * g;
    }

    static const float *xoverCoeff(unsigned split, bool highPass);
};

static inline const float *erhai_tuning_xover(unsigned split, bool highPass)
{
    static const float low[4][5] = {
        { 0.000261653f, 0.000523305f, 0.000261653f, -1.953727949f, 0.954774560f },
        { 0.001023218f, 0.002046435f, 0.001023218f, -1.907501626f, 0.911594496f },
        { 0.003916127f, 0.007832253f, 0.003916127f, -1.815341082f, 0.831005589f },
        { 0.014401440f, 0.028802881f, 0.014401440f, -1.632993161f, 0.690598923f },
    };
    static const float high[4][5] = {
        { 0.977125627f, -1.954251254f, 0.977125627f, -1.953727949f, 0.954774560f },
        { 0.954774031f, -1.909548061f, 0.954774031f, -1.907501626f, 0.911594496f },
        { 0.911586668f, -1.823173336f, 0.911586668f, -1.815341082f, 0.831005589f },
        { 0.830898021f, -1.661796042f, 0.830898021f, -1.632993161f, 0.690598923f },
    };
    return highPass ? high[split < 4 ? split : 3] : low[split < 4 ? split : 3];
}

inline const float *ErhaiSpeakerTuning::xoverCoeff(unsigned split, bool highPass)
{
    return erhai_tuning_xover(split, highPass);
}

#endif
