/*
 * FGSBass - psychoacoustic bass extension through residual harmonics.
 *
 * Public configuration contract shared by the JNI bridge and the DSP core.
 * The design follows the three variants of Figure 3 in US 5,930,373
 * ("Method and apparatus for enhancing the bass response of an audio signal").
 *
 *   Figure 3A - full-wave residual generation, fixed harmonic level with a
 *               loudness dependent correction.
 *   Figure 3B - fundamental/harmonic matching: the residual is scaled to the
 *               perceived loudness of the low frequency band, with a masking
 *               margin so it stays musical instead of harsh.
 *   Figure 3C - residue expansion ratio: the residual energy is kept at a
 *               controlled ratio of the low frequency energy.
 *
 * All values below are validated by Processor::configure(); out of range input
 * is clamped, never trusted.
 */

#ifndef FGSBASS_CONFIG_H
#define FGSBASS_CONFIG_H

namespace fgsbass {

/** Selectable processing variants. The integer values are part of the JNI contract. */
enum class Mode : int {
    /** US 5,930,373 Figure 3A: full-wave rectified residual harmonics. */
    FullWaveResidual = 0,
    /** US 5,930,373 Figure 3B: fundamental/harmonic loudness matching (masking aware). */
    FundamentalMatching = 1,
    /** US 5,930,373 Figure 3C: residue expansion ratio control. */
    ResidueExpansion = 2,
};

/** Number of variants exposed to the UI. */
constexpr int kModeCount = 3;

/** Lowest permitted low/high split frequency, in hertz. */
constexpr float kMinCrossoverHz = 40.0f;
/** Highest permitted low/high split frequency, in hertz. */
constexpr float kMaxCrossoverHz = 160.0f;

/** Lowest permitted level of the residual harmonics, in dB. */
constexpr float kMinHarmonicsGainDb = -12.0f;
/** Highest permitted level of the residual harmonics, in dB. */
constexpr float kMaxHarmonicsGainDb = 18.0f;

/**
 * Snapshot of the user facing configuration.
 *
 * A default constructed snapshot is a "bypass" configuration: the processor is
 * disabled and would be transparent if enabled by accident.
 */
struct Parameters {
    bool enabled = false;
    Mode mode = Mode::FullWaveResidual;
    float crossoverHz = 90.0f;
    /** Amount of the original low frequency band kept in the output, 0..1. */
    float lfMix = 0.35f;
    /** Nominal level of the generated harmonics, dB. */
    float harmonicsGainDb = 6.0f;
    /** How strongly the loudness model may correct the harmonic level, 0..1. */
    float loudnessSensitivity = 0.5f;
};

} // namespace fgsbass

#endif // FGSBASS_CONFIG_H
