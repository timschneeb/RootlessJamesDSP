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
 * C(0) of the reference curve: b0 / a0 of the published coefficient set for
 * r = 0.7649 (b0 = 0.02355287194791, a0 = 0.00510207976355).
 */
constexpr double kCurveSaturation = 0.02355287194791 / 0.00510207976355;

/** Reference point of the loudness calibration: 80 Hz at -20 dBFS. */
constexpr double kReferenceToneHz = 80.0;
constexpr double kCalibrationLevelDb = -20.0;
constexpr int kCalibrationFrames = 2048;
constexpr int kCalibrationSettleFrames = kCalibrationFrames / 4;

/** Smoothing time constants, in milliseconds. */
constexpr double kFaderSmoothingMs = 20.0;
constexpr double kControlSmoothingMs = 25.0;
constexpr double kCurveFastMs = 1.5;
constexpr double kCurveSlowMs = 6.0;

/** Absolute internal safety ceiling, the limiter decides the real peak. */
constexpr double kOutputSafetyLimit = 4.0;

/** Coefficient refresh deadband, in hertz. */
constexpr double kFrequencyDeadbandHz = 0.05;

inline double fastLog2(double value)
{
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));

    const int exponent = static_cast<int>((bits >> 52) & 0x7ffu) - 1023;
    bits = (bits & 0x000fffffffffffffull) | 0x3ff0000000000000ull;

    double mantissa = 0.0;
    std::memcpy(&mantissa, &bits, sizeof(mantissa)); // [1, 2)

    const double y = (mantissa - 1.0) / (mantissa + 1.0);
    const double y2 = y * y;
    // 2/ln(2) * (y + y^3/3 + y^5/5), error < 1e-4 for y in [-1/3, 1/3].
    const double mantissaLog = 2.8853900817779268 * y * (1.0 + y2 * (0.3333333333333333 +
                                                                     y2 * 0.2));
    return static_cast<double>(exponent) + mantissaLog;
}

inline double fastExp2(double value)
{
    const double shifted = dsp::clampDouble(value, -60.0, 60.0) + 1023.0;
    const double floored = std::floor(shifted);
    const double fraction = shifted - floored;

    const std::uint64_t exponentBits = static_cast<std::uint64_t>(floored) << 52;
    double scale = 1.0;
    std::memcpy(&scale, &exponentBits, sizeof(scale));

    // 2^f for f in [0, 1), Taylor series of exp(f ln 2) up to f^4.
    const double poly = 1.0 + fraction * (0.6931471805599453 +
                                          fraction * (0.2402265069591007 +
                                                      fraction * (0.0555041086648216 +
                                                                  fraction * 0.0096181291076285)));
    return scale * poly;
}

/** C(u) before the two-pole smoothing, with the fast pow approximation. */
inline double rawGainCurve(double power, double exponent)
{
    const double u = (power > 0.0 ? power : 0.0) + 1.0e-9;
    const double value = fastExp2(exponent * fastLog2(u));
    return value < kCurveSaturation ? value : kCurveSaturation;
}

} // namespace

double Processor::gainCurve(double residualPower, double expansionRatio)
{
    const double ratio = dsp::clampDouble(expansionRatio, 0.5, 1.0);
    return rawGainCurve(residualPower, (ratio - 1.0) * 0.5);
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
    harmonicsGainDb_.store(clampValue(harmonicsGainDb, kMinHarmonicsGainDb, kMaxHarmonicsGainDb),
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
    parameters_.harmonicsGainDb = clampValue(harmonicsGainDb_.load(std::memory_order_relaxed),
                                             kMinHarmonicsGainDb, kMaxHarmonicsGainDb);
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
    const double exponent = (static_cast<double>(expansionRatioFromDynamics(
                                 parameters_.dynamics)) - 1.0) * 0.5;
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

    for (int frame = 0; frame < kCalibrationFrames; ++frame) {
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
        const double curve = rawGainCurve(residual * residual, exponent);

        const double feedbackTarget = curve * decay * feedbackFilter.processHigh(loopInput);
        feedback = dsp::clampDouble(kFeedbackClip * std::tanh(feedbackTarget / kFeedbackClip),
                                    -kFeedbackClip, kFeedbackClip);

        const double arm = harmonicFilter.processLow(curve * residual);
        if (frame >= kCalibrationSettleFrames && dsp::isFinite(arm))
            sum += arm * arm;
    }

    const int measuredFrames = kCalibrationFrames - kCalibrationSettleFrames;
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
    const double exponent = (expansionRatio - 1.0) * 0.5;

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

    const double curve = rawGainCurve(residual * residual, exponent);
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
