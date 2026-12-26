/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "SpeakerTuning.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>

static unsigned gChecks;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #expr); std::exit(1); } ++gChecks; } while (0)

static void run_tone(ErhaiSpeakerTuning &t, unsigned ch, double hz, double amp, unsigned frames,
                     double *rms, double *peak)
{
    double sum = 0.0, mx = 0.0;
    unsigned count = 0;
    for (unsigned i = 0; i < frames; ++i) {
        const double s = std::sin(2.0 * M_PI * hz * double(i) / 48000.0);
        const int16_t out = t.process(ch, int16_t(std::lround(s * amp)));
        if (i > frames / 2) {
            sum += double(out) * double(out);
            const double a = std::fabs(double(out));
            if (a > mx)
                mx = a;
            ++count;
        }
    }
    if (rms)
        *rms = std::sqrt(sum / count);
    if (peak)
        *peak = mx;
}

static double run_tone_rms(ErhaiSpeakerTuning &t, unsigned ch, double hz, double amp, unsigned frames)
{
    double r = 0.0;
    run_tone(t, ch, hz, amp, frames, &r, nullptr);
    return r;
}

int main()
{
    ErhaiSpeakerTuning t;
    for (unsigned ch = 0; ch < 4; ++ch) {
        CHECK(t.process(ch, 0) == 0);
        CHECK(t.process(ch, 32767) >= 0);
    }
    t.reset();
    /* Every channel now passes low and mid frequencies (no 2.5 kHz crossover cut). */
    for (unsigned ch = 0; ch < 4; ++ch) {
        t.reset();
        const double low = run_tone_rms(t, ch, 100.0, 8000.0, 24000);
        t.reset();
        const double mid = run_tone_rms(t, ch, 1000.0, 8000.0, 24000);
        t.reset();
        const double high = run_tone_rms(t, ch, 5000.0, 8000.0, 24000);
        CHECK(low > 3000.0 && mid > 3000.0 && high > 3000.0);
        CHECK(low > mid * 1.3 && high > mid * 0.85);
    }
    /* Bass-forward shape: 100 Hz is lifted while 30 Hz stays protected; 20 kHz rolled off. */
    t.reset();
    const double rumble = run_tone_rms(t, 0, 30.0, 8000.0, 24000);
    t.reset();
    const double reference = run_tone_rms(t, 0, 1000.0, 8000.0, 24000);
    t.reset();
    const double top = run_tone_rms(t, 0, 20000.0, 8000.0, 24000);
    CHECK(rumble < reference * 0.7);
    CHECK(top < reference * 0.7);

    /* Presence lift around 2.8 kHz and smooth high-shelf roll-off above 9 kHz. */
    t.reset();
    const double presence = run_tone_rms(t, 1, 2800.0, 8000.0, 24000);
    t.reset();
    const double treble15k = run_tone_rms(t, 1, 15000.0, 8000.0, 24000);
    CHECK(presence > treble15k * 1.35);

    /* Low-volume loudness compensation adds extra low end below 80 % volume. */
    t.reset();
    ErhaiSpeakerTuning quiet, loud;
    quiet.reset();
    quiet.setVolumePercent(20);
    loud.reset();
    loud.setVolumePercent(100);
    const double quiet_bass = run_tone_rms(quiet, 0, 100.0, 8000.0, 24000);
    const double loud_bass = run_tone_rms(loud, 0, 100.0, 8000.0, 24000);
    CHECK(quiet_bass > loud_bass * 1.08);
    t.reset();

    /* Loudness-neutral at normal levels: a multi-tone keeps its level within about 1 dB. */
    t.reset();
    double in_sum = 0.0, out_sum = 0.0;
    for (unsigned i = 0; i < 24000; ++i) {
        const double tm = double(i) / 48000.0;
        const double s = (std::sin(2.0 * M_PI * 300.0 * tm) + std::sin(2.0 * M_PI * 1500.0 * tm) +
                          std::sin(2.0 * M_PI * 5000.0 * tm)) / 3.0 * 6000.0;
        const int16_t in = int16_t(std::lround(s));
        const int16_t out = t.process(1, in);
        if (i > 12000) {
            in_sum += double(in) * double(in);
            out_sum += double(out) * double(out);
        }
    }
    const double gain_db = 10.0 * std::log10(out_sum / in_sum);
    CHECK(gain_db > -1.5 && gain_db < 1.5);

    /* Raising the input level (the volume slider) raises the output monotonically. */
    double prev = 0.0;
    const double amps[] = { 1000.0, 2000.0, 4000.0, 8000.0 };
    for (double amp : amps) {
        t.reset();
        const double r = run_tone_rms(t, 2, 1000.0, amp, 24000);
        CHECK(r > prev * 1.15);
        prev = r;
    }

    /* Full-scale noise must stay finite and bounded. */
    t.reset();
    unsigned seed = 1;
    for (unsigned ch = 0; ch < 4; ++ch) {
        for (unsigned i = 0; i < 48000; ++i) {
            seed = seed * 1664525u + 1013904223u;
            const int16_t in = int16_t(seed >> 16);
            const int16_t out = t.process(ch, in);
            CHECK(out <= 32767 && out >= -32768);
        }
    }
    /* Sustained full-scale tone is protected but stays audible, not folded to silence. */
    t.reset();
    double late = 0.0;
    unsigned late_count = 0;
    for (unsigned i = 0; i < 96000; ++i) {
        const double s = std::sin(2.0 * M_PI * 1000.0 * double(i) / 48000.0);
        const int16_t out = t.process(2, int16_t(std::lround(s * 32000.0)));
        CHECK(out <= 32767 && out >= -32768);
        if (i >= 72000) {
            late += double(out) * double(out);
            ++late_count;
        }
    }
    const double late_rms = std::sqrt(late / late_count);
    CHECK(late_rms > 8000.0 && late_rms < 21000.0);

    /* Startup de-pop ramp: early window is clearly quieter than steady state. */
    t.reset();
    double early = 0.0, steady = 0.0;
    for (unsigned i = 0; i < 960; ++i) {
        const double s = std::sin(2.0 * M_PI * 1000.0 * double(i) / 48000.0);
        const int16_t out = t.process(2, int16_t(std::lround(s * 16000.0)));
        const double a = std::fabs(double(out));
        if (i < 100)
            early += a;
        else if (i >= 480 && i < 580)
            steady += a;
    }
    CHECK(steady > early * 2.0);
    t.reset();
    CHECK(t.process(0, 0) == 0);
    std::printf("speaker tuning host: %u checks (full-band EQ, soft-knee MBDRC, thermal/RMS, limiter, fade)\n", gChecks);
    return 0;
}
