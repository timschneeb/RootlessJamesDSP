/*
 * FGSBass - psychoacoustic bass extension processor (US 5,930,373, Figure 3).
 *
 * Signal flow, per channel:
 *
 *   x ──► splitLow (LR2 LP)  ──► LFSignal ──────────────► lfMix ─┐
 *    └──► splitHigh (LR2 HP) ──► HFSignal ───────────────────────┤
 *                                                               ├──► y
 *         LFSignal ──► HarmonicGenerator ──► RHSignal ──► G(t) ──┘
 *                          ▲
 *      LFSignal/RHSignal ──┴──► LoudnessModel + control law (3A/3B/3C)
 *
 * Design rules enforced by this class:
 *
 *  - No allocation, no locks and no system calls on the audio thread. User
 *    parameters travel through atomics and are folded into the DSP state at the
 *    next block boundary.
 *  - The per-sample gain ramp is interpolated inside a block, so moving a slider
 *    never produces a click or a zipper artefact.
 *  - The residual is level limited before it is summed, and the output is
 *    sanitised (NaN/Inf/denormal) with a hard safety ceiling. The application
 *    limiter downstream still performs the final, musical peak control.
 *  - Left and right channels share one gain (linked detection), which keeps the
 *    stereo image stable and avoids pumping between channels.
 */

#ifndef FGSBASS_PROCESSOR_H
#define FGSBASS_PROCESSOR_H

#include <atomic>

#include "FgsBassConfig.h"
#include "FgsBassFilters.h"
#include "FgsBassHarmonics.h"
#include "FgsBassLoudness.h"

namespace fgsbass {

class Processor {
public:
    /** Maximum number of audio channels handled by one instance. */
    static constexpr int kMaxChannels = 2;
    /** Maximum number of frames processed per internal block. */
    static constexpr int kMaxBlockFrames = 128;

    Processor() = default;
    ~Processor() = default;

    Processor(const Processor&) = delete;
    Processor& operator=(const Processor&) = delete;

    /** Sets the sample rate; safe to call from any thread. */
    void setSampleRate(float sampleRate);

    /**
     * Applies a complete configuration. Called from the JNI control thread;
     * the DSP state is refreshed at the next block boundary.
     *
     * @param enabled              bypass when zero
     * @param mode                 0 = 3A, 1 = 3B, 2 = 3C (clamped)
     * @param crossoverHz          low/high split frequency, clamped to 40..160 Hz
     * @param lfMix                amount of original low band kept, 0..1
     * @param harmonicsGainDb      nominal residual level, -12..18 dB
     * @param loudnessSensitivity  0..1, how strongly the loudness model corrects
     */
    void configure(bool enabled, int mode, float crossoverHz, float lfMix,
                   float harmonicsGainDb, float loudnessSensitivity);

    /**
     * Processes interleaved float samples in place.
     *
     * The buffer is expected to be normalised to roughly +/-1.0. Values beyond
     * the internal safety ceiling are clamped, never wrapped.
     */
    void process(float* interleaved, int frames, int channels);

    /** True when the processor is configured to do any work. */
    bool isEnabled() const;

private:
    struct ChannelState {
        // Two cascaded Butterworth biquads per branch form a 4th-order
        // Linkwitz-Riley crossover. Both branches are -6 dB at Fc and
        // phase-aligned when recombined.
        dsp::Biquad splitLow;
        dsp::Biquad splitLow2;
        dsp::Biquad splitHigh;
        dsp::Biquad splitHigh2;
        dsp::HarmonicGenerator harmonics;
        dsp::LevelDetector lfDetector;
        dsp::LevelDetector residualDetector;
    };

    void updateDspState(float sampleRate, int channels, unsigned int revision);
    float computeTargetGainDb(float lfLevelDb, float residualLevelDb) const;
    static dsp::Shaper shaperForMode(Mode mode);

    // --- Parameters shared with the control thread -------------------------
    std::atomic<int> enabled_{0};
    std::atomic<int> mode_{static_cast<int>(Mode::FullWaveResidual)};
    std::atomic<float> crossoverHz_{90.0f};
    std::atomic<float> lfMix_{0.35f};
    std::atomic<float> harmonicsGainDb_{6.0f};
    std::atomic<float> loudnessSensitivity_{0.5f};
    std::atomic<unsigned int> revision_{1u};
    std::atomic<float> requestedSampleRate_{48000.0f};

    // --- Audio thread only -------------------------------------------------
    Parameters parameters_{};
    ChannelState channels_[kMaxChannels]{};
    float activeSampleRate_ = 0.0f;
    int activeChannels_ = 0;
    unsigned int activeRevision_ = 0;
    float lfWeightDb_ = 0.0f;
    float residualWeightDb_ = 0.0f;
    float smoothedGainDb_ = -90.0f;
    float previousGainLinear_ = 0.0f;
    float attackCoefficient_ = 0.5f;
    float releaseCoefficient_ = 0.05f;

    // Deinterleaved block scratch space (fixed, allocation free).
    float lfScratch_[kMaxChannels][kMaxBlockFrames]{};
    float hfScratch_[kMaxChannels][kMaxBlockFrames]{};
    float residualScratch_[kMaxChannels][kMaxBlockFrames]{};
};

} // namespace fgsbass

#endif // FGSBASS_PROCESSOR_H
