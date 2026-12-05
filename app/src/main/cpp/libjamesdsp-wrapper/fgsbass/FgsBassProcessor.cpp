#include "FgsBassProcessor.h"

#include <algorithm>
#include <cmath>

namespace fgsbass {

namespace {

// --- Loudness / control law constants ---------------------------------------

/** Below this LF level the residual fades out: no bass, no harmonics. */
constexpr float kGateLfDb = -75.0f;
/** Gain applied when the gate is closed (audible silence, not a hard cut). */
constexpr float kSilenceGainDb = -90.0f;

/** LF level at which the loudness compensation is neutral, dBFS. */
constexpr float kReferenceLfDb = -24.0f;
/** Slope of the loudness compensation, dB of correction per dB of LF deficit. */
constexpr float kLoudnessCompensationSlope = 0.5f;
/** Positive ceiling of the loudness compensation, dB. */
constexpr float kMaxLoudnessCompensationDb = 12.0f;
/** Negative ceiling of the loudness compensation, dB. */
constexpr float kMinLoudnessCompensationDb = -6.0f;

/** 3B: how far the residual sits below the LF band to avoid masking artefacts. */
constexpr float kMaskingMarginDb = 3.0f;
/** 3C: target residual-to-LF energy ratio, dB. */
constexpr float kResidueRatioDb = -6.0f;

/** Bounds of the dynamically applied gain, dB. */
constexpr float kMinAppliedGainDb = -60.0f;
constexpr float kMaxAppliedGainDb = 18.0f;

/** Detector time constants: fast enough to track bass notes, slow enough to not pump. */
constexpr float kLfAttackMs = 10.0f;
constexpr float kLfReleaseMs = 120.0f;
constexpr float kResidualAttackMs = 10.0f;
constexpr float kResidualReleaseMs = 150.0f;

/** Memoryless gain smoothing. */
constexpr float kGainAttackMs = 8.0f;
constexpr float kGainReleaseMs = 180.0f;

/** The residual itself may never exceed this amplitude before summation. */
constexpr float kResidualLimit = 0.95f;
/** Absolute internal ceiling, slightly above full scale so the limiter decides. */
constexpr float kOutputLimit = 1.5f;

/** Band edges used to derive the equal loudness weights. */
constexpr float kLfBandLowHz = 30.0f;
constexpr float kLfBandHighRatio = 1.4f;
constexpr float kResidualBandHighRatio = 8.0f;
constexpr float kResidualBandHighMaxHz = 1200.0f;

float smoothingCoefficient(float sampleRate, int framesInBlock, float timeMs)
{
    const float seconds = static_cast<float>(framesInBlock) / sampleRate;
    const float tau = std::max(timeMs, 0.1f) * 0.001f;
    return dsp::clampFloat(1.0f - std::exp(-seconds / tau), 1.0e-4f, 1.0f);
}

} // namespace

void Processor::setSampleRate(float sampleRate)
{
    if (!dsp::isFinite(sampleRate) || sampleRate < 1000.0f)
        return;
    requestedSampleRate_.store(sampleRate, std::memory_order_relaxed);
    revision_.fetch_add(1u, std::memory_order_release);
}

void Processor::configure(bool enabled, int mode, float crossoverHz, float lfMix,
                          float harmonicsGainDb, float loudnessSensitivity)
{
    const int sanitizedMode = std::min(std::max(mode, 0), kModeCount - 1);

    enabled_.store(enabled ? 1 : 0, std::memory_order_relaxed);
    mode_.store(sanitizedMode, std::memory_order_relaxed);
    crossoverHz_.store(dsp::clampFloat(crossoverHz, kMinCrossoverHz, kMaxCrossoverHz),
                       std::memory_order_relaxed);
    lfMix_.store(dsp::clampFloat(lfMix, 0.0f, 1.0f), std::memory_order_relaxed);
    harmonicsGainDb_.store(dsp::clampFloat(harmonicsGainDb, kMinHarmonicsGainDb, kMaxHarmonicsGainDb),
                           std::memory_order_relaxed);
    loudnessSensitivity_.store(dsp::clampFloat(loudnessSensitivity, 0.0f, 1.0f),
                               std::memory_order_relaxed);
    revision_.fetch_add(1u, std::memory_order_release);
}

bool Processor::isEnabled() const
{
    return enabled_.load(std::memory_order_relaxed) != 0;
}

dsp::Shaper Processor::shaperForMode(Mode mode)
{
    switch (mode) {
        case Mode::FullWaveResidual:
            return dsp::Shaper::FullWaveRectifier;
        case Mode::FundamentalMatching:
            return dsp::Shaper::HalfWaveRectifier;
        case Mode::ResidueExpansion:
            return dsp::Shaper::SoftClip;
        default:
            return dsp::Shaper::FullWaveRectifier;
    }
}

void Processor::updateDspState(float sampleRate, int channels, unsigned int revision)
{
    parameters_.enabled = enabled_.load(std::memory_order_relaxed) != 0;
    parameters_.mode = static_cast<Mode>(
        std::min(std::max(mode_.load(std::memory_order_relaxed), 0), kModeCount - 1));
    parameters_.crossoverHz = dsp::clampFloat(
        crossoverHz_.load(std::memory_order_relaxed), kMinCrossoverHz, kMaxCrossoverHz);
    parameters_.lfMix = dsp::clampFloat(lfMix_.load(std::memory_order_relaxed), 0.0f, 1.0f);
    parameters_.harmonicsGainDb = dsp::clampFloat(
        harmonicsGainDb_.load(std::memory_order_relaxed), kMinHarmonicsGainDb, kMaxHarmonicsGainDb);
    parameters_.loudnessSensitivity = dsp::clampFloat(
        loudnessSensitivity_.load(std::memory_order_relaxed), 0.0f, 1.0f);

    activeSampleRate_ = sampleRate;
    activeChannels_ = channels;
    activeRevision_ = revision;

    const dsp::Shaper shaper = shaperForMode(parameters_.mode);

    for (int channel = 0; channel < kMaxChannels; ++channel) {
        ChannelState& state = channels_[channel];
        // Linkwitz-Riley 4th-order crossover: cascade two 2nd-order
        // Butterworth sections (Q = 1/sqrt(2)) in each branch. At Fc each
        // branch is -6 dB; the low/high branches have matching phase and sum
        // to a flat magnitude response when recombined at unity gain.
        constexpr float kButterworthQ = 0.70710678118f;
        state.splitLow.setLowPass(sampleRate, parameters_.crossoverHz, kButterworthQ);
        state.splitLow2.setLowPass(sampleRate, parameters_.crossoverHz, kButterworthQ);
        state.splitHigh.setHighPass(sampleRate, parameters_.crossoverHz, kButterworthQ);
        state.splitHigh2.setHighPass(sampleRate, parameters_.crossoverHz, kButterworthQ);
        state.harmonics.prepare(sampleRate, parameters_.crossoverHz);
        state.harmonics.setShaper(shaper);
        state.lfDetector.prepare(sampleRate, kLfAttackMs, kLfReleaseMs);
        state.residualDetector.prepare(sampleRate, kResidualAttackMs, kResidualReleaseMs);
    }

    lfWeightDb_ = dsp::LoudnessModel::bandWeightDb(
        kLfBandLowHz, parameters_.crossoverHz * kLfBandHighRatio);
    residualWeightDb_ = dsp::LoudnessModel::bandWeightDb(
        parameters_.crossoverHz,
        std::fmin(parameters_.crossoverHz * kResidualBandHighRatio, kResidualBandHighMaxHz));

    attackCoefficient_ = smoothingCoefficient(sampleRate, kMaxBlockFrames, kGainAttackMs);
    releaseCoefficient_ = smoothingCoefficient(sampleRate, kMaxBlockFrames, kGainReleaseMs);
    previousGainLinear_ = dsp::dbToLinear(smoothedGainDb_);
}

float Processor::computeTargetGainDb(float lfLevelDb, float residualLevelDb) const
{
    if (!dsp::isFinite(lfLevelDb) || lfLevelDb <= kGateLfDb)
        return kSilenceGainDb;

    // Perceived loudness (relative phon) of both bands.
    const float lfLoudness = lfLevelDb + lfWeightDb_;
    const float residualLoudness = residualLevelDb + residualWeightDb_;

    // Quiter LF material receives more harmonic support, louder material less:
    // this is the "loudness analysis" branch of Figure 3.
    const float compensation = dsp::clampFloat(
        (kReferenceLfDb - lfLevelDb) * kLoudnessCompensationSlope,
        kMinLoudnessCompensationDb,
        kMaxLoudnessCompensationDb) * parameters_.loudnessSensitivity;

    float targetDb = parameters_.harmonicsGainDb;

    switch (parameters_.mode) {
        case Mode::FullWaveResidual:
            // 3A: fixed harmonic level with loudness dependent correction.
            targetDb += compensation;
            break;

        case Mode::FundamentalMatching:
            // 3B: match the perceived level of the fundamental, sitting slightly
            // below it so the ear keeps using the original bass as the reference.
            targetDb += (lfLoudness - residualLoudness) - kMaskingMarginDb;
            break;

        case Mode::ResidueExpansion:
            // 3C: hold the residue expansion ratio (residual energy relative to
            // the LF energy) at a fixed, comfortable value.
            targetDb += (lfLoudness + kResidueRatioDb) - residualLoudness;
            break;

        default:
            targetDb += compensation;
            break;
    }

    return dsp::clampFloat(targetDb, kMinAppliedGainDb, kMaxAppliedGainDb);
}

void Processor::process(float* interleaved, int frames, int channels)
{
    if (interleaved == nullptr || frames <= 0)
        return;

    if (channels < 1)
        channels = 1;
    if (channels > kMaxChannels)
        channels = kMaxChannels;

    const float sampleRate = requestedSampleRate_.load(std::memory_order_relaxed);
    const unsigned int revision = revision_.load(std::memory_order_acquire);

    if (sampleRate != activeSampleRate_ || revision != activeRevision_ ||
        channels != activeChannels_) {
        updateDspState(sampleRate, channels, revision);
    }

    if (!parameters_.enabled) {
        // Park the smoother at silence so re-enabling fades in instead of jumping.
        smoothedGainDb_ = kSilenceGainDb;
        previousGainLinear_ = 0.0f;
        return;
    }

    const float lfMix = parameters_.lfMix;
    int offset = 0;

    while (offset < frames) {
        const int blockFrames = std::min(frames - offset, kMaxBlockFrames);
        // Recompute the smoothing coefficients for the real block size.
        attackCoefficient_ = smoothingCoefficient(sampleRate, blockFrames, kGainAttackMs);
        releaseCoefficient_ = smoothingCoefficient(sampleRate, blockFrames, kGainReleaseMs);

        // 1. Split, generate and detect, channel by channel.
        for (int channel = 0; channel < channels; ++channel) {
            ChannelState& state = channels_[channel];
            float* lf = lfScratch_[channel];
            float* hf = hfScratch_[channel];
            float* residual = residualScratch_[channel];

            for (int i = 0; i < blockFrames; ++i) {
                const int index = (offset + i) * channels + channel;
                const float input = dsp::sanitize(interleaved[index], 8.0f);

                const float lowBand = state.splitLow2.process(state.splitLow.process(input));
                const float highBand = state.splitHigh2.process(state.splitHigh.process(input));

                lf[i] = lowBand;
                hf[i] = highBand;
                residual[i] = state.harmonics.process(lowBand);
            }

            state.lfDetector.process(lf, blockFrames);
            state.residualDetector.process(residual, blockFrames);
        }

        // 2. Linked loudness measurement: one gain for all channels.
        float lfLevelDb = 0.0f;
        float residualLevelDb = 0.0f;
        for (int channel = 0; channel < channels; ++channel) {
            lfLevelDb += channels_[channel].lfDetector.levelDb();
            residualLevelDb += channels_[channel].residualDetector.levelDb();
        }
        lfLevelDb /= static_cast<float>(channels);
        residualLevelDb /= static_cast<float>(channels);

        // 3. Control law plus asymmetric smoothing.
        const float targetGainDb = computeTargetGainDb(lfLevelDb, residualLevelDb);
        const float coefficient = targetGainDb > smoothedGainDb_ ? attackCoefficient_ : releaseCoefficient_;
        smoothedGainDb_ += coefficient * (targetGainDb - smoothedGainDb_);
        smoothedGainDb_ = dsp::clampFloat(smoothedGainDb_, kSilenceGainDb, kMaxAppliedGainDb);

        const float startGain = previousGainLinear_;
        const float endGain = dsp::dbToLinear(smoothedGainDb_);
        const float gainStep = blockFrames > 0
            ? (endGain - startGain) / static_cast<float>(blockFrames)
            : 0.0f;

        // 4. Recombination: HFSignal + lfMix * LFSignal + G(t) * RHSignal.
        for (int i = 0; i < blockFrames; ++i) {
            const float gain = startGain + gainStep * static_cast<float>(i);
            for (int channel = 0; channel < channels; ++channel) {
                const float residual = dsp::clampFloat(
                    gain * residualScratch_[channel][i], -kResidualLimit, kResidualLimit);
                const float mixed = hfScratch_[channel][i] + lfMix * lfScratch_[channel][i];
                const int index = (offset + i) * channels + channel;
                interleaved[index] = dsp::sanitize(mixed + residual, kOutputLimit);
            }
        }

        previousGainLinear_ = endGain;
        offset += blockFrames;
    }
}

} // namespace fgsbass
