/*
 * FGSBass v1.0 - psychoacoustic bass extension processor (US 5,930,373, Fig. 4).
 *
 * Signal flow, per frame:
 *
 *   L,R ─► DC blocker 5 Hz ─► LR4 split @ Freq ─► LOW_L/LOW_R, HIGH_L/HIGH_R
 *
 *   M      = (LOW_L + LOW_R) / 2
 *   M      = HPF2(M, f1 = max(20 Hz, Freq / 3))
 *
 *   s[n]   = M[n] * (1 + fb[n-1])
 *   y[n]   = HPFelliptic4(s[n], f3 = Freq)          (stopband -44 dB)
 *   C[n]   = curve(y[n]^2)                          (r = 2 RR' / (2 + RR'))
 *   fb[n]  = clip(C[n] * g * HPF2(s[n], f1), +/-2)  (soft clip)
 *   arm[n] = C[n] * y[n] -> LPF2(min(8 Freq, 2 kHz))
 *   H[n]   = K * fader * arm[n]                     (K = 0 dB loudness calibration)
 *
 *   out_c  = HIGH_c + LOW_c + H
 *
 * Design rules enforced by this class:
 *
 *  - No allocation, locks, logging or system calls on the audio thread. The
 *    parameters travel through atomics and a revision counter; the audio thread
 *    folds them into its own copy and smooths every one of them.
 *  - Coefficients are refreshed at most every 32 frames and only when the
 *    smoothed crossover has actually moved, so a static setting costs nothing.
 *  - All filter state is double precision, denormals are flushed and any non
 *    finite sample resets the section that produced it.
 *  - Any block size from 1 to 4096 frames and any sample rate from 44.1 to
 *    96 kHz is supported: every time constant is expressed in Hz or ms.
 */

#ifndef FGSBASS_PROCESSOR_H
#define FGSBASS_PROCESSOR_H

#include <atomic>

#include "FgsBassConfig.h"
#include "FgsBassFilters.h"

namespace fgsbass {

class Processor {
public:
    /** Maximum number of audio channels handled by one instance. */
    static constexpr int kMaxChannels = 2;
    /** Frames between two coefficient refreshes. */
    static constexpr int kCoefficientBlockFrames = 32;

    Processor() = default;
    ~Processor() = default;

    Processor(const Processor&) = delete;
    Processor& operator=(const Processor&) = delete;

    /** Sets the sample rate; safe to call from any thread. */
    void setSampleRate(float sampleRate);

    /**
     * Applies a complete configuration. Called from the JNI control thread; the
     * audio thread picks it up at the next process() call.
     *
     * @param enabled          bypass when false
     * @param frequencyHz      crossover frequency, clamped to 32..256 Hz
     * @param harmonicsGainDb  residual level, clamped to -24..+6 dB
     * @param decay            NLD feedback gain, clamped to 0.15..0.6
     * @param dynamics         residual ratio RR', clamped to 0.67..2.0
     * @param peakProtector    enables the look-ahead peak protector
     */
    void configure(bool enabled, float frequencyHz, float harmonicsGainDb, float decay,
                   float dynamics, bool peakProtector = true);

    /** Processes interleaved float samples in place, any channel count up to 2. */
    void process(float* interleaved, int frames, int channels);

    /** True when the processor is configured to do any work. */
    bool isEnabled() const;

    /**
     * Residual level curve C(u) with u = y^2, for the given expansion ratio r.
     *
     * For r = r_ref = 2 RR'_default / (2 + RR'_default) = 0.802395, the ratio the
     * default Dynamics setting reaches, this is exactly the published rational
     * form (b0 + b1 u + b2 u^2) / (a0 + a1 u + a2 u^2): C(0) = 4.61584, C(1) = 1,
     * C(inf) = 0.96254. Other ratios scale the deviation from unity, so
     * C_r(1) = 1 always and r = 1 is a flat curve. Exposed for the host tests.
     */
    static double gainCurve(double residualPower, double expansionRatio);

    /** Loudness calibration constant K applied to the harmonic arm at 0 dB. */
    double loudnessCalibration() const { return calibrationGain_; }

private:
    struct ChannelState {
        dsp::DcBlocker dc;
        dsp::Lr4Split split;
    };

    void updateDspState(float sampleRate, int channels, unsigned int revision);
    void designCoefficients();
    void tickCoefficients();
    void processFrame(float* frame, int channels);
    void resetArm();
    void recomputeCalibration();

    // --- Parameters shared with the control thread -------------------------
    std::atomic<int> enabled_{0};
    std::atomic<float> frequencyHz_{kDefaultFrequencyHz};
    std::atomic<float> harmonicsGainDb_{kDefaultHarmonicsGainDb};
    std::atomic<float> decay_{kDefaultDecay};
    std::atomic<float> dynamics_{kDefaultDynamics};
    std::atomic<int> peakProtector_{1};
    std::atomic<unsigned int> revision_{1u};
    std::atomic<float> requestedSampleRate_{48000.0f};

    // --- Audio thread only -------------------------------------------------
    Parameters parameters_{};
    ChannelState channels_[kMaxChannels]{};

    dsp::Svf midHighPass_{};
    dsp::Svf feedbackHighPass_{};
    dsp::Svf harmonicLowPass_{};
    dsp::ResidualHighPass residualHighPass_{};
    dsp::PeakLimiter limiter_{};

    dsp::OnePole frequencySmoother_{};
    dsp::OnePole harmonicsSmoother_{};
    dsp::OnePole decaySmoother_{};
    dsp::OnePole dynamicsSmoother_{};
    dsp::OnePole curveSmootherFast_{};
    dsp::OnePole curveSmootherSlow_{};

    double feedbackSample_ = 0.0;
    double calibrationGain_ = 1.0;
    bool calibrationDirty_ = true;
    bool armActive_ = false;
    bool coefficientsValid_ = false;
    float activeSampleRate_ = 0.0f;
    int activeChannels_ = 0;
    unsigned int activeRevision_ = 0;
    int coefficientCounter_ = 0;
    double designedFrequency_ = -1.0;
};

} // namespace fgsbass

#endif // FGSBASS_PROCESSOR_H
