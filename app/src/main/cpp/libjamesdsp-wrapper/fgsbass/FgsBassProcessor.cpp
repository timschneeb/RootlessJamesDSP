#include "FgsBassProcessor.h"

#include <cmath>
#include <cstdint>
#include <cstring>

namespace fgsbass {

namespace {

// --- Fixed internal design ---------------------------------------------------

/** Mid high pass f1 = max(20 Hz, Freq / 3). */
constexpr double kMidHighPassMinHz = 20.0;
constexpr double kMidHighPassRatio = 1.0 / 3.0;

/** Harmonic low pass sits at min(8 x Freq, 2 kHz). */
constexpr double kHarmonicLowPassRatio = 8.0;
constexpr double kHarmonicLowPassMaxHz = 2000.0;

/** Feedback is soft clipped to +/-2 before it re-enters the loop. */
constexpr double kFeedbackClip = 2.0;

/**
 * Reference coefficient set of the residual curve. The rational form
 * C(u) = (b0 + b1 u + b2 u^2) / (a0 + a1 u + a2 u^2) with u = y^2 is used
 * directly: C(0) = b0/a0 = 4.61584, C(1) = 1.000002 and C(inf) = b2/a2 =
 * 0.96254. The denominator has no root for u >= 0, so C is finite everywhere.
 *
 * The published set carries no ratio of its own in our sources, so it is
 * anchored where the module actually ships it: the default Dynamics setting.
 * RR' = 1.34 maps to r = 2 RR' / (2 + RR') = 0.802395, and that is the ratio at
 * which the curve is exactly the published rational shape. Deriving it from the
 * default instead of hard coding it keeps the two from drifting apart (an
 * earlier revision paired this set with r = 0.7649, which no Dynamics value
 * produces, so the default curve was silently scaled by 0.84 and C(0) measured
 * 4.039 instead of 4.61584).
 */
constexpr double kCurveB[3] = {0.02355, 308.54, 4325.46};
constexpr double kCurveA[3] = {0.005102, 140.19, 4493.82};
constexpr double kCurveReferenceRatio =
    2.0 * static_cast<double>(kDefaultDynamics) / (2.0 + static_cast<double>(kDefaultDynamics));

/** Reference point of the loudness calibration: 80 Hz at -20 dBFS. */
constexpr double kReferenceToneHz = 80.0;
constexpr double kCalibrationLevelDb = -20.0;
/**
 * The calibration run is specified in time, not in frames: 2048 frames at
 * 48 kHz. A fixed frame count would measure a shorter window at 96 kHz (the
 * loop time constants are in milliseconds), so K would include the start-up
 * transient and the residual came out 3 dB louder at 96 kHz than at 48 kHz.
 */
constexpr double kCalibrationSeconds = 2048.0 / 48000.0;
constexpr double kCalibrationSettleFraction = 0.25;

/** Smoothing time constants, in milliseconds. */
constexpr double kFaderSmoothingMs = 20.0;
constexpr double kControlSmoothingMs = 25.0;
constexpr double kCurveFastMs = 1.5;
constexpr double kCurveSlowMs = 6.0;

/** Absolute internal safety ceiling, the limiter decides the real peak. */
constexpr double kOutputSafetyLimit = 4.0;

/** Coefficient refresh deadband, in hertz. */
constexpr double kFrequencyDeadbandHz = 0.05;

/** Reference residual curve C(u) for r = 0.7649. */
inline double referenceCurveShape(double power)
{
    const double u = (power > 0.0) ? power : 0.0;
    const double numerator = kCurveB[0] + u * (kCurveB[1] + u * kCurveB[2]);
    const double denominator = kCurveA[0] + u * (kCurveA[1] + u * kCurveA[2]);

    if (!dsp::isFinite(numerator) || !dsp::isFinite(denominator) || denominator <= 1.0e-12)
        return 1.0;

    return numerator / denominator;
}

/**
 * C_r(u) = 1 + (C_ref(u) - 1) * (1 - r) / (1 - r_ref).
 *
 * Exactly the reference shape at r_ref, exactly unity for r = 1, continuous in
 * r and monotone because it is an affine map of a monotone shape. The family
 * for other ratios is engineering, not a published coefficient set; see
 * docs/fgsbass.md.
 */
inline double scaledCurve(double power, double expansionRatio)
{
    const double shape = referenceCurveShape(power);
    const double scale = (1.0 - expansionRatio) / (1.0 - kCurveReferenceRatio);
    return 1.0 + (shape - 1.0) * scale;
}

} // namespace

double Processor::gainCurve(double residualPower, double expansionRatio)
{
    const double ratio = dsp::clampDouble(expansionRatio, 0.5, 1.0);
    return scaledCurve(residualPower, ratio);
}

void Processor::setSampleRate(float sampleRate)
{
    if (!dsp::isFinite(sampleRate) || sampleRate < 1000.0f)
        return;
    requestedSampleRate_.store(sampleRate, std::memory_order_relaxed);
    revision_.fetch_add(1u, std::memory_order_release);
}

void Processor::configure(bool enabled, float frequencyHz, float harmonicsGainDb, float decay,
                          float dynamics, bool peakProtector)
{
    enabled_.store(enabled ? 1 : 0, std::memory_order_relaxed);
    frequencyHz_.store(clampValue(frequencyHz, kMinFrequencyHz, kMaxFrequencyHz),
                       std::memory_order_relaxed);
    // The mute sentinel sits below the control range and must survive the clamp,
    // otherwise "muted" silently becomes -24 dB and the host tests can no longer
    // isolate the linear path from the residual arm.
    harmonicsGainDb_.store(harmonicsGainDb <= kHarmonicsMuteDb
                               ? kHarmonicsMuteDb
                               : clampValue(harmonicsGainDb, kMinHarmonicsGainDb,
                                            kMaxHarmonicsGainDb),
                           std::memory_order_relaxed);
    decay_.store(clampValue(decay, kMinDecay, kMaxDecay), std::memory_order_relaxed);
    dynamics_.store(clampValue(dynamics, kMinDynamics, kMaxDynamics), std::memory_order_relaxed);
    peakProtector_.store(peakProtector ? 1 : 0, std::memory_order_relaxed);
    revision_.fetch_add(1u, std::memory_order_release);
}

bool Processor::isEnabled() const
{
    return enabled_.load(std::memory_order_relaxed) != 0;
}

void Processor::updateDspState(float sampleRate, int channels, unsigned int revision)
{
    const bool rateChanged = (sampleRate != activeSampleRate_) || (channels != activeChannels_);

    parameters_.enabled = enabled_.load(std::memory_order_relaxed) != 0;
    parameters_.frequencyHz = clampValue(frequencyHz_.load(std::memory_order_relaxed),
                                         kMinFrequencyHz, kMaxFrequencyHz);
    const float requestedHarmonics = harmonicsGainDb_.load(std::memory_order_relaxed);
    parameters_.harmonicsGainDb = requestedHarmonics <= kHarmonicsMuteDb
        ? kHarmonicsMuteDb
        : clampValue(requestedHarmonics, kMinHarmonicsGainDb, kMaxHarmonicsGainDb);
    parameters_.decay = clampValue(decay_.load(std::memory_order_relaxed), kMinDecay, kMaxDecay);
    parameters_.dynamics = clampValue(dynamics_.load(std::memory_order_relaxed), kMinDynamics,
                                      kMaxDynamics);
    parameters_.peakProtector = peakProtector_.load(std::memory_order_relaxed) != 0;

    activeSampleRate_ = sampleRate;
    activeChannels_ = channels;
    activeRevision_ = revision;

    const double sr = static_cast<double>(sampleRate);
    const double frequency = static_cast<double>(parameters_.frequencyHz);

    frequencySmoother_.prepare(sr, kControlSmoothingMs);
    harmonicsSmoother_.prepare(sr, kFaderSmoothingMs);
    decaySmoother_.prepare(sr, kControlSmoothingMs);
    dynamicsSmoother_.prepare(sr, kControlSmoothingMs);
    curveSmootherFast_.prepare(sr, kCurveFastMs);
    curveSmootherSlow_.prepare(sr, kCurveSlowMs);

    if (rateChanged || !coefficientsValid_) {
        frequencySmoother_.snap(frequency);
        harmonicsSmoother_.snap(static_cast<double>(parameters_.harmonicsGainDb));
        decaySmoother_.snap(static_cast<double>(parameters_.decay));
        dynamicsSmoother_.snap(static_cast<double>(parameters_.dynamics));
        curveSmootherFast_.snap(1.0);
        curveSmootherSlow_.snap(1.0);

        for (int channel = 0; channel < kMaxChannels; ++channel) {
            channels_[channel].dc.design(sr, 5.0);
            channels_[channel].split.reset();
            channels_[channel].split.design(sr, frequency);
        }

        midHighPass_.reset();
        feedbackHighPass_.reset();
        harmonicLowPass_.reset();
        residualHighPass_.reset();
        feedbackSample_ = 0.0;

        limiter_.prepare(sr, parameters_.peakProtector);

        designedFrequency_ = -1.0;
        coefficientCounter_ = 0;
    }
    else if (limiter_.isEnabled() != parameters_.peakProtector) {
        limiter_.prepare(sr, parameters_.peakProtector);
    }

    calibrationDirty_ = true;

    if (!parameters_.enabled)
        resetArm();
}

void Processor::resetArm()
{
    feedbackSample_ = 0.0;
    curveSmootherFast_.snap(1.0);
    curveSmootherSlow_.snap(1.0);
    midHighPass_.reset();
    feedbackHighPass_.reset();
    harmonicLowPass_.reset();
    residualHighPass_.reset();
    limiter_.reset();
    armActive_ = false;
}

void Processor::designCoefficients()
{
    const double sr = static_cast<double>(activeSampleRate_) > 0.0
        ? static_cast<double>(activeSampleRate_)
        : 48000.0;
    const double frequency = dsp::clampDouble(frequencySmoother_.current(),
                                              static_cast<double>(kMinFrequencyHz),
                                              static_cast<double>(kMaxFrequencyHz));
    const double midHz = std::fmax(kMidHighPassMinHz, frequency * kMidHighPassRatio);
    const double harmonicHz = std::fmin(kHarmonicLowPassRatio * frequency,
                                        kHarmonicLowPassMaxHz);

    const int channels = activeChannels_ > 0 ? activeChannels_ : kMaxChannels;
    for (int channel = 0; channel < channels; ++channel)
        channels_[channel].split.design(sr, frequency);

    midHighPass_.design(sr, midHz, dsp::kButterworthQ);
    feedbackHighPass_.design(sr, midHz, dsp::kButterworthQ);
    harmonicLowPass_.design(sr, harmonicHz, dsp::kButterworthQ);
    residualHighPass_.design(sr, frequency);

    designedFrequency_ = frequency;
    coefficientsValid_ = true;
}

void Processor::tickCoefficients()
{
    if (coefficientsValid_ && coefficientCounter_ < kCoefficientBlockFrames) {
        ++coefficientCounter_;
        return;
    }

    coefficientCounter_ = 1;

    const double frequency = frequencySmoother_.current();
    if (coefficientsValid_ && std::fabs(frequency - designedFrequency_) < kFrequencyDeadbandHz)
        return;

    designCoefficients();
}

void Processor::recomputeCalibration()
{
    const double sr = static_cast<double>(activeSampleRate_) > 0.0
        ? static_cast<double>(activeSampleRate_)
        : 48000.0;
    const double frequency = static_cast<double>(parameters_.frequencyHz);
    const double midHz = std::fmax(kMidHighPassMinHz, frequency * kMidHighPassRatio);
    const double harmonicHz = std::fmin(kHarmonicLowPassRatio * frequency,
                                        kHarmonicLowPassMaxHz);
    const double curveRatio = static_cast<double>(expansionRatioFromDynamics(parameters_.dynamics));
    const double decay = static_cast<double>(parameters_.decay);

    dsp::Lr4Split split;
    dsp::Svf midFilter;
    dsp::Svf feedbackFilter;
    dsp::Svf harmonicFilter;
    dsp::ResidualHighPass residualFilter;

    split.design(sr, frequency);
    midFilter.design(sr, midHz, dsp::kButterworthQ);
    feedbackFilter.design(sr, midHz, dsp::kButterworthQ);
    harmonicFilter.design(sr, harmonicHz, dsp::kButterworthQ);
    residualFilter.design(sr, frequency);

    const double amplitude = std::pow(10.0, kCalibrationLevelDb * 0.05);
    const double omega = 2.0 * dsp::kPi * kReferenceToneHz / sr;

    double phase = 0.0;
    double feedback = 0.0;
    double sum = 0.0;

    const int calibrationFrames = static_cast<int>(dsp::clampDouble(
        sr * kCalibrationSeconds, 256.0, 262144.0));
    const int settleFrames = static_cast<int>(
        dsp::clampDouble(calibrationFrames * kCalibrationSettleFraction, 64.0,
                         calibrationFrames * 0.5));

    for (int frame = 0; frame < calibrationFrames; ++frame) {
        const double input = amplitude * std::sin(phase);
        phase += omega;
        if (phase > 2.0 * dsp::kPi)
            phase -= 2.0 * dsp::kPi;

        double low = 0.0;
        double high = 0.0;
        split.process(input, low, high);

        const double mid = midFilter.processHigh(low);
        const double loopInput = mid * (1.0 + feedback);
        const double residual = residualFilter.process(loopInput);
        const double curve = scaledCurve(residual * residual, curveRatio);

        const double feedbackTarget = curve * decay * feedbackFilter.processHigh(loopInput);
        feedback = dsp::clampDouble(kFeedbackClip * std::tanh(feedbackTarget / kFeedbackClip),
                                    -kFeedbackClip, kFeedbackClip);

        const double arm = harmonicFilter.processLow(curve * residual);
        if (frame >= settleFrames && dsp::isFinite(arm))
            sum += arm * arm;
    }

    const int measuredFrames = calibrationFrames - settleFrames;
    const double rms = std::sqrt(sum / static_cast<double>(measuredFrames));
    const double referenceRms = amplitude / std::sqrt(2.0);

    calibrationGain_ = (dsp::isFinite(rms) && rms > 1.0e-7)
        ? dsp::clampDouble(referenceRms / rms, 0.01, 100.0)
        : 1.0;
    calibrationDirty_ = false;
}

void Processor::processFrame(float* frame, int channels)
{
    const double frequency = frequencySmoother_.next(static_cast<double>(parameters_.frequencyHz));
    (void)frequency;

    const double harmonicsDb = harmonicsSmoother_.next(
        parameters_.harmonicsGainDb <= kHarmonicsMuteDb
            ? -120.0
            : static_cast<double>(parameters_.harmonicsGainDb));
    const double decay = decaySmoother_.next(static_cast<double>(parameters_.decay));
    const double dynamics = dynamicsSmoother_.next(static_cast<double>(parameters_.dynamics));
    const double expansionRatio = 2.0 * dynamics / (2.0 + dynamics);

    double low[kMaxChannels] = {0.0, 0.0};
    double high[kMaxChannels] = {0.0, 0.0};

    for (int channel = 0; channel < channels; ++channel) {
        const double input = dsp::sanitize(static_cast<double>(frame[channel]), 8.0);
        const double cleaned = channels_[channel].dc.process(input);
        channels_[channel].split.process(cleaned, low[channel], high[channel]);
    }

    double mid = (channels == 1) ? low[0] : 0.5 * (low[0] + low[1]);
    mid = midHighPass_.processHigh(mid);

    const double loopInput = mid * (1.0 + feedbackSample_);
    const double residual = residualHighPass_.process(loopInput);

    const double curve = scaledCurve(residual * residual, expansionRatio);
    const double curveFast = curveSmootherFast_.next(curve);
    const double smoothedCurve = curveSmootherSlow_.next(curveFast);

    const double feedbackTarget = smoothedCurve * decay * feedbackHighPass_.processHigh(loopInput);
    feedbackSample_ = dsp::clampDouble(
        kFeedbackClip * std::tanh(feedbackTarget / kFeedbackClip), -kFeedbackClip, kFeedbackClip);
    if (!dsp::isFinite(feedbackSample_))
        feedbackSample_ = 0.0;

    const double armLow = harmonicLowPass_.processLow(smoothedCurve * residual);
    const double harmonics = calibrationGain_ * dsp::dbToLinear(harmonicsDb) * armLow;

    for (int channel = 0; channel < channels; ++channel)
        frame[channel] = high[channel] + low[channel] + harmonics;

    if (channels == 1) {
        double left = frame[0];
        double right = frame[0];
        limiter_.processFrame(left, right);
        frame[0] = left;
    }
    else {
        double left = frame[0];
        double right = frame[1];
        limiter_.processFrame(left, right);
        frame[0] = left;
        frame[1] = right;
    }

    for (int channel = 0; channel < channels; ++channel)
        frame[channel] = static_cast<float>(
            dsp::sanitize(static_cast<double>(frame[channel]), kOutputSafetyLimit));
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
        channels != activeChannels_)
        updateDspState(sampleRate, channels, revision);

    if (!parameters_.enabled) {
        if (armActive_)
            resetArm();
        return;
    }

    armActive_ = true;

    if (calibrationDirty_)
        recomputeCalibration();

    for (int frameIndex = 0; frameIndex < frames; ++frameIndex) {
        tickCoefficients();
        processFrame(interleaved + static_cast<long>(frameIndex) * channels, channels);
    }
}

} // namespace fgsbass
