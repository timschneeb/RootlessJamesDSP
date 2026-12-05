/*
 * FGSBass - residual harmonic generator.
 *
 * US 5,930,373 Figure 3 splits the input into LFSignal and HFSignal, then
 * derives RHSignal from LFSignal through a memoryless non linearity and a band
 * limiting stage. The non linearity determines which harmonics appear:
 *
 *   full wave rectification   even harmonics + DC, no fundamental
 *                             (the perceived pitch moves one octave up, which is
 *                             exactly the "missing fundamental" effect used for
 *                             bass extension)
 *   half wave rectification   fundamental + all harmonics + DC; the fundamental
 *                             is removed again by the residual high pass
 *   soft clipping (tanh)      odd harmonics, close to magnetic saturation
 *   cubic polynomial          third harmonic dominant, gentle slope
 *
 * The result is always band limited: a DC blocker removes the rectification
 * offset, a high pass at the crossover removes any leaked fundamental (it would
 * otherwise simply double the excursion) and a low pass at ~10x the crossover
 * removes high order harmonics that sound harsh and are easily localised.
 */

#ifndef FGSBASS_HARMONICS_H
#define FGSBASS_HARMONICS_H

#include <cmath>

#include "FgsBassFilters.h"

namespace fgsbass {
namespace dsp {

/** Available non linear shaping curves. */
enum class Shaper : int {
    FullWaveRectifier = 0,
    HalfWaveRectifier = 1,
    SoftClip = 2,
    CubicPolynomial = 3,
};

/**
 * Generates the residual harmonic signal of one channel.
 *
 * One instance per audio channel: every stage is stateful, sharing instances
 * between channels would collapse the stereo image.
 */
class HarmonicGenerator {
public:
    /** Drive of the soft clip curve, chosen so that typical bass levels stay in its linear region. */
    static constexpr float kSoftClipDrive = 1.8f;

    void prepare(float sampleRate, float crossoverHz)
    {
        if (!isFinite(sampleRate) || sampleRate < 1000.0f)
            sampleRate = 48000.0f;
        if (!isFinite(crossoverHz) || crossoverHz < 20.0f)
            crossoverHz = 90.0f;

        // Remove the fundamental and everything below the split point. 1.05x
        // keeps a safety margin against coefficient rounding at low sample rates.
        const float fundamentalGuard = crossoverHz * 1.05f;
        // Harmonics above ~10x the fundamental carry little pitch information and
        // a lot of harshness, additionally limited below Nyquist.
        const float upperLimit = std::fmin(crossoverHz * 10.0f, sampleRate * 0.42f);

        dcBlocker.prepare(sampleRate, 5.0f);
        residualHighPass.setHighPass(sampleRate, fundamentalGuard, 0.70710678f);
        residualLowPass.setLowPass(sampleRate, upperLimit, 0.70710678f);
        this->crossoverHz = crossoverHz;
        this->sampleRate = sampleRate;
    }

    void reset()
    {
        dcBlocker.reset();
        residualHighPass.reset();
        residualLowPass.reset();
    }

    void setShaper(Shaper shaper)
    {
        this->shaper = shaper;
    }

    /** Generates one residual sample from one low frequency sample. */
    float process(float lowFrequencySample)
    {
        float shaped = shape(lowFrequencySample);
        shaped = dcBlocker.process(shaped);
        shaped = residualHighPass.process(shaped);
        shaped = residualLowPass.process(shaped);
        return sanitize(shaped, 4.0f);
    }

    float getCrossoverHz() const
    {
        return crossoverHz;
    }

    bool needsPrepare(float sampleRate, float crossoverHz) const
    {
        return this->sampleRate != sampleRate || this->crossoverHz != crossoverHz;
    }

private:
    float shape(float input) const
    {
        const float sample = clampFloat(input, -4.0f, 4.0f);

        switch (shaper) {
            case Shaper::FullWaveRectifier:
                return std::fabs(sample);
            case Shaper::HalfWaveRectifier:
                return sample > 0.0f ? sample : 0.0f;
            case Shaper::SoftClip: {
                // Normalised tanh: unity slope around zero, saturating at +/-1.
                return std::tanh(kSoftClipDrive * sample) / std::tanh(kSoftClipDrive);
            }
            case Shaper::CubicPolynomial:
                // Odd polynomial, naturally band limited to the third harmonic.
                return sample * sample * sample * 0.5f + sample * 0.5f;
            default:
                return std::fabs(sample);
        }
    }

    Shaper shaper = Shaper::FullWaveRectifier;
    DcBlocker dcBlocker;
    Biquad residualHighPass;
    Biquad residualLowPass;
    float sampleRate = 0.0f;
    float crossoverHz = 0.0f;
};

} // namespace dsp
} // namespace fgsbass

#endif // FGSBASS_HARMONICS_H
