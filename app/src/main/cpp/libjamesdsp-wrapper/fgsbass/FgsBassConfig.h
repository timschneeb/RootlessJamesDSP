/*
 * FGSBass v1.0 - psychoacoustic bass extension through residual harmonics.
 *
 * Public configuration contract shared by the JNI bridge and the DSP core.
 * The signal flow follows Figure 4 of US 5,930,373 ("Method and apparatus for
 * enhancing the bass response of an audio signal"): a low band is derived with
 * a Linkwitz-Riley 4th-order crossover, its mid signal feeds a non-linear
 * device (NLD) closed loop, and the generated residual is added back through a
 * level curve and a harmonic low pass.
 *
 * The module exposes exactly four user controls:
 *
 *   Freq       32 .. 256 Hz   low/high split; also fixes f1 (mid high pass) and
 *                             f3 (residual high pass)
 *   Harmonics -24 .. +6 dB    level of the generated residual
 *   Decay     0.15 .. 0.6     feedback gain g of the NLD loop
 *   Dynamics  0.67 .. 2.0     residual ratio RR'; r = 2 RR' / (2 + RR')
 *
 * Response curve and original-bass level are fixed internally, as specified.
 * All values are validated by Processor::configure(); out of range input is
 * clamped, never trusted.
 */

#ifndef FGSBASS_CONFIG_H
#define FGSBASS_CONFIG_H

namespace fgsbass {

/** Lowest permitted crossover frequency, in hertz. */
constexpr float kMinFrequencyHz = 32.0f;
/** Highest permitted crossover frequency, in hertz. */
constexpr float kMaxFrequencyHz = 256.0f;
/** Factory default crossover frequency, in hertz. */
constexpr float kDefaultFrequencyHz = 100.0f;

/** Lowest permitted harmonic level, in dB. */
constexpr float kMinHarmonicsGainDb = -24.0f;
/** Highest permitted harmonic level, in dB. */
constexpr float kMaxHarmonicsGainDb = 6.0f;
/** Factory default harmonic level, in dB. */
constexpr float kDefaultHarmonicsGainDb = -8.0f;

/** Level at or below which the harmonic arm is considered muted (test hook). */
constexpr float kHarmonicsMuteDb = -60.0f;

/** Lowest permitted feedback gain of the NLD loop. */
constexpr float kMinDecay = 0.15f;
/** Highest permitted feedback gain of the NLD loop. */
constexpr float kMaxDecay = 0.6f;
/** Factory default feedback gain. */
constexpr float kDefaultDecay = 0.3f;

/** Lowest permitted residual ratio RR'. */
constexpr float kMinDynamics = 0.67f;
/** Highest permitted residual ratio RR'. */
constexpr float kMaxDynamics = 2.0f;
/** Factory default residual ratio RR'. */
constexpr float kDefaultDynamics = 1.34f;

inline float clampValue(float value, float minimum, float maximum)
{
    if (!(value == value))
        return minimum;
    if (value < minimum)
        return minimum;
    if (value > maximum)
        return maximum;
    return value;
}

/**
 * Maps the user facing Dynamics control (RR') onto the expansion ratio r used
 * by the residual level curve: r = 2 RR' / (2 + RR').
 *
 * RR' = 0.67 gives r ~ 0.502 and RR' = 2.0 gives r = 1.0, which is exactly the
 * 0.5 .. 1.0 range of the reference curve family.
 */
inline float expansionRatioFromDynamics(float dynamics)
{
    const float rr = clampValue(dynamics, kMinDynamics, kMaxDynamics);
    return 2.0f * rr / (2.0f + rr);
}

/** Snapshot of the user facing configuration. */
struct Parameters {
    bool enabled = false;
    float frequencyHz = kDefaultFrequencyHz;
    float harmonicsGainDb = kDefaultHarmonicsGainDb;
    float decay = kDefaultDecay;
    float dynamics = kDefaultDynamics;
    bool peakProtector = true;
};

} // namespace fgsbass

#endif // FGSBASS_CONFIG_H
