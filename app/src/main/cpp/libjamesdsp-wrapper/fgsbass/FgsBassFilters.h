/*
 * FGSBass - real time safe filter primitives.
 *
 * Every primitive in this header is allocation free, branch predictable and
 * hardened against the three classic real time DSP failure modes:
 *
 *   1. NaN / Inf propagation      - detected through the IEEE-754 bit pattern
 *                                   (survives -ffast-math / -ffinite-math-only,
 *                                   which the project enables globally).
 *   2. Denormal numbers           - flushed explicitly, because FTZ is not
 *                                   guaranteed on all ABIs.
 *   3. State corruption           - any non finite sample resets the filter
 *                                   instead of poisoning it forever.
 *
 * The processor builds a Linkwitz-Riley 4th-order crossover by cascading two
 * 2nd-order Butterworth sections (Q = 1/sqrt(2)) in each branch. The LP and HP
 * branches have -6 dB magnitude at Fc and matching phase, so their unity-gain
 * sum is flat. A single 2nd-order Butterworth LP/HP pair is not this topology.
 */

#ifndef FGSBASS_FILTERS_H
#define FGSBASS_FILTERS_H

#include <cmath>
#include <cstring>

namespace fgsbass {
namespace dsp {

/** Anything below this magnitude is treated as denormal noise. */
constexpr float kDenormalFloor = 1.0e-25f;

/** Returns true when the value is neither NaN nor +/-Inf, using only the bit pattern. */
inline bool isFinite(float value)
{
    unsigned int bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return (bits & 0x7f800000u) != 0x7f800000u;
}

/** Flushes denormals so recursive filters cannot fall into slow subnormal maths. */
inline float flushDenormal(float value)
{
    return (value < kDenormalFloor && value > -kDenormalFloor) ? 0.0f : value;
}

/** Clamps, flushes denormals and replaces non finite values with silence. */
inline float sanitize(float value, float limit)
{
    if (!isFinite(value))
        return 0.0f;
    if (value > limit)
        return limit;
    if (value < -limit)
        return -limit;
    return flushDenormal(value);
}

/** Converts decibels to a linear amplitude, saturating at the silence floor. */
inline float dbToLinear(float db)
{
    if (!isFinite(db))
        return 0.0f;
    if (db <= -120.0f)
        return 0.0f;
    if (db >= 24.0f)
        db = 24.0f;
    return std::pow(10.0f, db * 0.05f);
}

/** Converts a linear amplitude to decibels, with a defined silence floor. */
inline float linearToDb(float linear)
{
    const float magnitude = std::fabs(linear);
    if (!isFinite(magnitude) || magnitude < 1.0e-12f)
        return -120.0f;
    return 20.0f * std::log10(magnitude);
}

inline float clampFloat(float value, float minimum, float maximum)
{
    if (!isFinite(value))
        return minimum;
    if (value < minimum)
        return minimum;
    if (value > maximum)
        return maximum;
    return value;
}

/**
 * Two pole biquad in transposed direct form II.
 *
 * Transposed DF-II is used instead of DF-I because it keeps the internal state
 * at the same order of magnitude as the signal, which matters for the very low
 * corner frequencies used by FGSBass (40 Hz at 48 kHz gives poles close to the
 * unit circle).
 */
struct Biquad {
    float b0 = 1.0f;
    float b1 = 0.0f;
    float b2 = 0.0f;
    float a1 = 0.0f;
    float a2 = 0.0f;
    float z1 = 0.0f;
    float z2 = 0.0f;

    void reset()
    {
        z1 = 0.0f;
        z2 = 0.0f;
    }

    /** Second order low pass (RBJ audio EQ cookbook), Q in the usual 0.5..1.5 range. */
    void setLowPass(float sampleRate, float frequency, float q)
    {
        configure(sampleRate, frequency, q, true);
    }

    /** Second order high pass (RBJ audio EQ cookbook). */
    void setHighPass(float sampleRate, float frequency, float q)
    {
        configure(sampleRate, frequency, q, false);
    }

    /** Copies the coefficients of another section, keeping this section's state. */
    void copyCoefficientsFrom(const Biquad& other)
    {
        b0 = other.b0;
        b1 = other.b1;
        b2 = other.b2;
        a1 = other.a1;
        a2 = other.a2;
    }

    float process(float input)
    {
        const float output = b0 * input + z1;
        z1 = b1 * input - a1 * output + z2;
        z2 = b2 * input - a2 * output;

        if (!isFinite(output) || !isFinite(z1) || !isFinite(z2)) {
            reset();
            return 0.0f;
        }

        z1 = flushDenormal(z1);
        z2 = flushDenormal(z2);
        return output;
    }

private:
    void configure(float sampleRate, float frequency, float q, bool lowPass)
    {
        if (!isFinite(sampleRate) || sampleRate < 1000.0f)
            sampleRate = 48000.0f;
        if (!isFinite(frequency))
            frequency = kMinCrossoverHz;

        // Keep the corner frequency well below Nyquist: a biquad whose pole
        // approaches the unit circle loses precision quickly.
        const float maximum = sampleRate * 0.45f;
        if (frequency < 5.0f)
            frequency = 5.0f;
        if (frequency > maximum)
            frequency = maximum;
        if (!isFinite(q) || q < 0.1f)
            q = 0.1f;
        if (q > 10.0f)
            q = 10.0f;

        const float omega = 6.28318530718f * frequency / sampleRate;
        const float sinOmega = std::sin(omega);
        const float cosOmega = std::cos(omega);
        const float alpha = sinOmega / (2.0f * q);

        const float a0 = 1.0f + alpha;
        if (!isFinite(a0) || std::fabs(a0) < 1.0e-9f) {
            // Degenerate design: fall back to a transparent section.
            b0 = 1.0f;
            b1 = b2 = a1 = a2 = 0.0f;
            reset();
            return;
        }

        const float b0Raw = lowPass ? (1.0f - cosOmega) * 0.5f : (1.0f + cosOmega) * 0.5f;
        const float b1Raw = lowPass ? (1.0f - cosOmega) : -(1.0f + cosOmega);
        const float b2Raw = b0Raw;

        b0 = b0Raw / a0;
        b1 = b1Raw / a0;
        b2 = b2Raw / a0;
        a1 = (-2.0f * cosOmega) / a0;
        a2 = (1.0f - alpha) / a0;
    }
};

/**
 * First order DC blocker.
 *
 * Rectifying a signal produces a large DC component. Removing it is mandatory:
 * DC is inaudible but burns headroom and would be amplified by the harmonics
 * gain, which could damage a speaker through pure cone offset.
 */
struct DcBlocker {
    float pole = 0.999f;
    float previousInput = 0.0f;
    float previousOutput = 0.0f;

    void prepare(float sampleRate, float cornerHz = 5.0f)
    {
        if (!isFinite(sampleRate) || sampleRate < 1000.0f)
            sampleRate = 48000.0f;
        pole = std::exp(-6.28318530718f * cornerHz / sampleRate);
        if (!isFinite(pole) || pole < 0.9f || pole > 0.99999f)
            pole = 0.999f;
        reset();
    }

    void reset()
    {
        previousInput = 0.0f;
        previousOutput = 0.0f;
    }

    float process(float input)
    {
        const float output = input - previousInput + pole * previousOutput;
        previousInput = input;
        previousOutput = flushDenormal(output);

        if (!isFinite(output) || !isFinite(previousOutput)) {
            reset();
            return 0.0f;
        }
        return output;
    }
};

/**
 * Block based RMS level detector with asymmetric attack/release smoothing.
 *
 * The detector operates on the mean square of a block (a few milliseconds),
 * which is perceptually adequate for bass material and cheap enough to run per
 * block instead of per sample.
 */
class LevelDetector {
public:
    void prepare(float sampleRate, float attackMs, float releaseMs)
    {
        if (!isFinite(sampleRate) || sampleRate < 1000.0f)
            sampleRate = 48000.0f;
        attackCoefficient = timeConstant(sampleRate, attackMs);
        releaseCoefficient = timeConstant(sampleRate, releaseMs);
        reset();
    }

    void reset()
    {
        meanSquare = 0.0f;
    }

    /** Accumulates one channel of a block. */
    void process(const float* samples, int count)
    {
        if (count <= 0)
            return;

        double sum = 0.0;
        for (int i = 0; i < count; ++i) {
            const float sample = isFinite(samples[i]) ? samples[i] : 0.0f;
            sum += static_cast<double>(sample) * static_cast<double>(sample);
        }

        const float blockMeanSquare = static_cast<float>(sum / static_cast<double>(count));
        if (!isFinite(blockMeanSquare) || blockMeanSquare < 0.0f) {
            meanSquare = 0.0f;
            return;
        }

        const float coefficient =
            blockMeanSquare > meanSquare ? attackCoefficient : releaseCoefficient;
        meanSquare += coefficient * (blockMeanSquare - meanSquare);
        meanSquare = flushDenormal(meanSquare);
    }

    /** Smoothed level in dBFS, floored at -120 dB. */
    float levelDb() const
    {
        return linearToDb(std::sqrt(meanSquare));
    }

private:
    static float timeConstant(float sampleRate, float milliseconds)
    {
        if (!isFinite(milliseconds) || milliseconds <= 0.0f)
            milliseconds = 1.0f;
        const float seconds = milliseconds * 0.001f;
        const float coefficient = 1.0f - std::exp(-1.0f / (seconds * sampleRate));
        return clampFloat(coefficient, 1.0e-4f, 1.0f);
    }

    float attackCoefficient = 0.5f;
    float releaseCoefficient = 0.01f;
    float meanSquare = 0.0f;
};

} // namespace dsp
} // namespace fgsbass

#endif // FGSBASS_FILTERS_H
