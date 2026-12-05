/*
 * FGSBass - equal loudness model.
 *
 * The residual harmonics only work when their perceived level tracks the
 * perceived level of the low frequency band. A plain RMS comparison would
 * overdrive the harmonics: at 40 Hz the human ear is roughly 15 dB less
 * sensitive than at 1 kHz, so a -20 dBFS bass note is perceived as much quieter
 * than a -20 dBFS 1 kHz tone.
 *
 * This model uses the 60 phon contour of ISO 226:2003 as a lookup table and
 * interpolates it in log frequency. Only relative weighting matters here, so
 * the table is normalised at 1 kHz: weight(f) = spl(1000 Hz) - spl(f), which is
 * <= 0 for bass frequencies (they need more SPL to sound equally loud).
 */

#ifndef FGSBASS_LOUDNESS_H
#define FGSBASS_LOUDNESS_H

#include <cmath>

#include "FgsBassFilters.h"

namespace fgsbass {
namespace dsp {

class LoudnessModel {
public:
    /**
     * Equal loudness weight of a single frequency relative to 1 kHz, in dB.
     * A value of -15 dB means "this band is perceived 15 dB quieter than a
     * 1 kHz band with the same level".
     */
    static float weightDb(float frequencyHz)
    {
        const int lastIndex = kTableSize - 1;

        if (!isFinite(frequencyHz) || frequencyHz <= kFrequencyHz[0])
            return kReferenceSpl - kSpl60Phon[0];
        if (frequencyHz >= kFrequencyHz[lastIndex])
            return kReferenceSpl - kSpl60Phon[lastIndex];

        const float position = std::log10(frequencyHz);
        for (int i = 0; i < lastIndex; ++i) {
            const float upper = std::log10(kFrequencyHz[i + 1]);
            if (position <= upper) {
                const float lower = std::log10(kFrequencyHz[i]);
                const float span = upper - lower;
                const float t = span > 1.0e-6f ? (position - lower) / span : 0.0f;
                const float spl = kSpl60Phon[i] + t * (kSpl60Phon[i + 1] - kSpl60Phon[i]);
                return kReferenceSpl - spl;
            }
        }
        return kReferenceSpl - kSpl60Phon[lastIndex];
    }

    /**
     * Average equal loudness weight of a band, sampled geometrically so that
     * octave-wide bands are not dominated by their upper end.
     */
    static float bandWeightDb(float lowHz, float highHz)
    {
        if (!isFinite(lowHz) || lowHz < 10.0f)
            lowHz = 10.0f;
        if (!isFinite(highHz) || highHz <= lowHz)
            highHz = lowHz * 1.5f;

        constexpr int kSamples = 9;
        const float logLow = std::log10(lowHz);
        const float logHigh = std::log10(highHz);

        float sum = 0.0f;
        for (int i = 0; i < kSamples; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kSamples - 1);
            sum += weightDb(std::pow(10.0f, logLow + t * (logHigh - logLow)));
        }
        return sum / static_cast<float>(kSamples);
    }

private:
    static constexpr int kTableSize = 18;
    /** ISO 226:2003 contour points, 20 Hz .. 1 kHz. */
    static constexpr float kFrequencyHz[kTableSize] = {
        20.0f, 25.0f, 31.5f, 40.0f, 50.0f, 63.0f, 80.0f, 100.0f, 125.0f,
        160.0f, 200.0f, 250.0f, 315.0f, 400.0f, 500.0f, 630.0f, 800.0f, 1000.0f,
    };
    /** Sound pressure level of the 60 phon contour at those frequencies, dB SPL. */
    static constexpr float kSpl60Phon[kTableSize] = {
        96.0f, 89.0f, 83.0f, 78.0f, 74.0f, 71.0f, 68.7f, 67.0f, 65.5f,
        64.5f, 64.0f, 63.5f, 63.0f, 62.7f, 62.5f, 62.5f, 62.5f, 62.5f,
    };
    static constexpr float kReferenceSpl = 62.5f;
};

} // namespace dsp
} // namespace fgsbass

#endif // FGSBASS_LOUDNESS_H
