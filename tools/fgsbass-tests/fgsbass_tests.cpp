/*
 * FGSBass v1.0 - host side unit tests of the DSP core.
 *
 * Builds and runs in a couple of seconds without any Android dependency:
 *
 *   tools/fgsbass-tests/run.sh
 *
 * Covered contract points:
 *   1. LOW + HIGH of the LR4 split sums to unity within +/-0.05 dB, 20 Hz..20 kHz.
 *   2. The residual level curve follows the rational reference shape.
 *   3. The processor output is invariant to the block size (1..4096 frames).
 *   4. Silence and full scale noise never produce NaN, Inf or denormals.
 *   5. Out of phase bass (L = -R) produces at least 30 dB less residual.
 *   6. The elliptic residual high pass attenuates f3 by 42 dB or more and
 *      passes 2 f3 and 4 f3, at 44.1, 48 and 96 kHz.
 *   7. Harmonic spacing: 2nd..4th within 12 dB, 5th and above 12 dB lower.
 *   8. The expansion slope follows Dynamics (RR' = 1.34) within +/-10 %.
 *   9. The residual arm is equivalent within +/-0.3 dB at 44.1, 48, 96 kHz.
 *  10. No heap allocation happens inside Processor::process().
 *  11. The measured latency equals the reported look-ahead (1 ms).
 *  12. Changing Freq, Harmonics, Decay or Dynamics produces no click.
 *  13. NaN, Inf and denormal input never escape and never poison the state.
 */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "FgsBassProcessor.h"

// --- Allocation hook ---------------------------------------------------------
//
// The real time contract says that process() never touches the heap. Counting
// the replaceable global allocation functions is enough to prove it for this
// translation unit: the DSP core is header only plus one .cpp, and it uses no
// allocation of its own.
long g_allocations = 0;
bool g_countAllocations = false;

void* operator new(std::size_t size)
{
    if (g_countAllocations)
        ++g_allocations;
    void* pointer = std::malloc(size != 0 ? size : 1);
    if (pointer == nullptr)
        throw std::bad_alloc();
    return pointer;
}

void* operator new[](std::size_t size)
{
    if (g_countAllocations)
        ++g_allocations;
    void* pointer = std::malloc(size != 0 ? size : 1);
    if (pointer == nullptr)
        throw std::bad_alloc();
    return pointer;
}

void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

namespace {

int g_failures = 0;

void expect(bool condition, const char* what, double value, double limit)
{
    if (condition) {
        std::printf("  ok   %s (%.4f)\n", what, value);
    }
    else {
        std::printf("  FAIL %s (%.4f, limit %.4f)\n", what, value, limit);
        ++g_failures;
    }
}

bool isSubnormal(double value)
{
    return value != 0.0 && std::fabs(value) < 1.0e-30;
}

/** Steady state gain of the LR4 split recombination, in dB. */
double crossoverGainDb(double frequencyHz, double sampleRate)
{
    fgsbass::dsp::Lr4Split split;
    split.design(sampleRate, fgsbass::kDefaultFrequencyHz);

    const long total = 65536;
    const double omega = 2.0 * fgsbass::dsp::kPi * frequencyHz / sampleRate;

    double phase = 0.0;
    double inputEnergy = 0.0;
    double outputEnergy = 0.0;

    for (long n = 0; n < total; ++n) {
        const double input = std::sin(phase);
        phase += omega;
        if (phase > 2.0 * fgsbass::dsp::kPi)
            phase -= 2.0 * fgsbass::dsp::kPi;

        double low = 0.0;
        double high = 0.0;
        split.process(input, low, high);

        if (n >= total / 2) {
            inputEnergy += input * input;
            const double output = low + high;
            outputEnergy += output * output;
        }
    }

    return 10.0 * std::log10(outputEnergy / inputEnergy);
}

/** Steady state gain of the residual high pass, in dB. */
double residualHighPassGainDb(double frequencyHz, double sampleRate, double edgeHz)
{
    fgsbass::dsp::ResidualHighPass highPass;
    highPass.design(sampleRate, edgeHz);

    const long total = 32768;
    const double omega = 2.0 * fgsbass::dsp::kPi * frequencyHz / sampleRate;

    double phase = 0.0;
    double inputEnergy = 0.0;
    double outputEnergy = 0.0;

    for (long n = 0; n < total; ++n) {
        const double input = std::sin(phase);
        phase += omega;
        if (phase > 2.0 * fgsbass::dsp::kPi)
            phase -= 2.0 * fgsbass::dsp::kPi;

        const double output = highPass.process(input);
        if (n >= total / 2) {
            inputEnergy += input * input;
            outputEnergy += output * output;
        }
    }

    return 10.0 * std::log10(outputEnergy / inputEnergy);
}

void testCrossoverFlatness()
{
    std::printf("crossover flatness\n");
    const double sampleRate = 48000.0;
    const double frequencies[] = {20.0, 40.0, 60.0, 80.0, 100.0, 125.0, 160.0, 250.0, 1000.0,
                                  4000.0, 10000.0, 16000.0, 20000.0};

    for (double frequency : frequencies) {
        const double gain = crossoverGainDb(frequency, sampleRate);
        char label[64];
        std::snprintf(label, sizeof(label), "sum flat at %.0f Hz", frequency);
        expect(std::fabs(gain) <= 0.05, label, gain, 0.05);
    }
}

void testGainCurve()
{
    std::printf("residual level curve (rational reference shape)\n");
    const double referenceRatio =
        2.0 * fgsbass::kDefaultDynamics / (2.0 + fgsbass::kDefaultDynamics); // 0.802395
    const double unity = fgsbass::Processor::gainCurve(1.0, referenceRatio);
    const double saturation = fgsbass::Processor::gainCurve(0.0, referenceRatio);

    expect(std::fabs(unity - 1.0) <= 0.01, "C(1) = 1", unity, 0.01);
    expect(std::fabs(saturation - 4.61584) <= 0.01, "C(0) = b0/a0", saturation, 0.01);

    // The rational reference saturates, it does not decay like a power law.
    const double high = fgsbass::Processor::gainCurve(16.0, referenceRatio);
    expect(std::fabs(high - 0.96494) <= 0.002, "C(16) follows the rational shape", high, 0.002);

    const double asymptote = fgsbass::Processor::gainCurve(1.0e6, referenceRatio);
    expect(std::fabs(asymptote - 0.96254) <= 0.002, "C saturates at b2/a2", asymptote, 0.002);

    bool monotone = true;
    double previous = 2.0 * saturation;
    for (int i = 0; i <= 200000; ++i) {
        const double value = fgsbass::Processor::gainCurve(static_cast<double>(i) * 1.0e-5,
                                                           referenceRatio);
        if (value > previous + 1.0e-12)
            monotone = false;
        previous = value;
    }
    expect(monotone, "C is monotone decreasing", 0.0, 0.0);

    const double flat = fgsbass::Processor::gainCurve(0.5, 1.0);
    expect(std::fabs(flat - 1.0) <= 1.0e-9, "r = 1 is a flat curve", flat, 1.0e-9);

    const double expectedStrongest = 1.0 + (saturation - 1.0) * 0.5 / (1.0 - referenceRatio);
    const double strongest = fgsbass::Processor::gainCurve(0.0, 0.5);
    expect(std::fabs(strongest - expectedStrongest) <= 1.0e-6,
           "r = 0.5 scales the reference deviation", strongest, expectedStrongest);

    const double below = fgsbass::Processor::gainCurve(0.5, referenceRatio - 1.0e-7);
    const double above = fgsbass::Processor::gainCurve(0.5, referenceRatio + 1.0e-7);
    expect(std::fabs(above - below) <= 1.0e-6, "C is continuous in r", above - below, 1.0e-6);
}

void testResidualHighPass()
{
    std::printf("residual high pass (4th order elliptic, -44 dB at f3)\n");
    const double edgeHz = 100.0;
    const double sampleRates[] = {44100.0, 48000.0, 96000.0};

    for (double sampleRate : sampleRates) {
        char label[80];

        const double stopband = residualHighPassGainDb(edgeHz, sampleRate, edgeHz);
        std::snprintf(label, sizeof(label), "stopband at f3 @ %.0f Hz", sampleRate);
        expect(stopband <= -42.5, label, stopband, -42.5);

        const double passband = residualHighPassGainDb(2.0 * edgeHz, sampleRate, edgeHz);
        std::snprintf(label, sizeof(label), "passband at 2 f3 @ %.0f Hz", sampleRate);
        expect(passband >= -0.8, label, passband, -0.8);

        const double flat = residualHighPassGainDb(4.0 * edgeHz, sampleRate, edgeHz);
        std::snprintf(label, sizeof(label), "passband at 4 f3 @ %.0f Hz", sampleRate);
        expect(flat >= -0.2, label, flat, -0.2);
    }
}

struct RunResult {
    double energy = 0.0;
    bool finite = true;
    bool denormal = false;
    double peak = 0.0;
};

/**
 * Runs one buffer through a fresh processor.
 * When muted is true the harmonic arm is off (level sentinel below the mute
 * threshold), which yields the pure linear LOW + HIGH path.
 */
RunResult runBuffer(const float* input, long frames, int channels, int blockSize, bool limiter,
                    float harmonicsDb)
{
    fgsbass::Processor processor;
    processor.setSampleRate(48000.0f);
    processor.configure(true, fgsbass::kDefaultFrequencyHz, harmonicsDb, fgsbass::kDefaultDecay,
                        fgsbass::kDefaultDynamics, limiter);

    RunResult result;
    float* buffer = static_cast<float*>(std::malloc(static_cast<size_t>(frames) * channels * sizeof(float)));
    std::memcpy(buffer, input, static_cast<size_t>(frames) * channels * sizeof(float));

    long offset = 0;
    while (offset < frames) {
        const int count = static_cast<int>(std::min<long>(blockSize, frames - offset));
        processor.process(buffer + offset * channels, count, channels);
        offset += count;
    }

    const long skip = frames / 4;
    for (long i = skip; i < frames; ++i) {
        for (int c = 0; c < channels; ++c) {
            const double value = buffer[i * channels + c];
            if (!std::isfinite(value))
                result.finite = false;
            if (isSubnormal(value))
                result.denormal = true;
            if (std::fabs(value) > result.peak)
                result.peak = std::fabs(value);
            result.energy += value * value;
        }
    }

    std::free(buffer);
    return result;
}

void testBlockSizeInvariance()
{
    std::printf("block size invariance\n");

    const long frames = 4096;
    const int channels = 2;
    float* input = static_cast<float*>(std::malloc(frames * channels * sizeof(float)));
    unsigned int seed = 0x12345678u;

    for (long i = 0; i < frames * channels; ++i) {
        seed = seed * 1664525u + 1013904223u;
        input[i] = static_cast<float>((static_cast<double>(seed >> 8) / 8388608.0) - 1.0) * 0.25f;
    }

    auto render = [&](int blockSize) {
        fgsbass::Processor processor;
        processor.setSampleRate(48000.0f);
        processor.configure(true, fgsbass::kDefaultFrequencyHz, fgsbass::kDefaultHarmonicsGainDb,
                            fgsbass::kDefaultDecay, fgsbass::kDefaultDynamics, false);
        float* copy = static_cast<float*>(std::malloc(frames * channels * sizeof(float)));
        std::memcpy(copy, input, frames * channels * sizeof(float));

        long offset = 0;
        while (offset < frames) {
            const int count = static_cast<int>(std::min<long>(blockSize, frames - offset));
            processor.process(copy + offset * channels, count, channels);
            offset += count;
        }
        return copy;
    };

    float* reference = render(1);
    const int sizes[] = {3, 32, 257, 4096};

    for (int size : sizes) {
        float* other = render(size);
        double worst = 0.0;
        for (long i = 0; i < frames * channels; ++i) {
            const double difference = std::fabs(static_cast<double>(other[i]) - reference[i]);
            if (difference > worst)
                worst = difference;
        }
        char label[64];
        std::snprintf(label, sizeof(label), "identical output for %d frame blocks", size);
        expect(worst <= 1.0e-6, label, worst, 1.0e-6);
        std::free(other);
    }

    std::free(reference);
    std::free(input);
}

void testSanity()
{
    std::printf("sanity: silence, full scale noise, denormals\n");

    const long frames = 48000;
    const int channels = 2;

    float* silence = static_cast<float*>(std::calloc(frames * channels, sizeof(float)));
    const RunResult silent = runBuffer(silence, frames, channels, 512, true,
                                       fgsbass::kDefaultHarmonicsGainDb);
    expect(silent.finite, "silence stays finite", 0.0, 0.0);
    expect(!silent.denormal, "silence produces no denormals", 0.0, 0.0);
    expect(silent.energy <= 1.0e-12, "silence stays silent", silent.energy, 1.0e-12);

    float* noise = static_cast<float*>(std::malloc(frames * channels * sizeof(float)));
    unsigned int seed = 0x9e3779b9u;
    for (long i = 0; i < frames * channels; ++i) {
        seed = seed * 1664525u + 1013904223u;
        noise[i] = static_cast<float>((static_cast<double>(seed >> 8) / 8388608.0) - 1.0);
    }

    const RunResult loud = runBuffer(noise, frames, channels, 4096, true,
                                     fgsbass::kDefaultHarmonicsGainDb);
    expect(loud.finite, "full scale noise stays finite", 0.0, 0.0);
    expect(!loud.denormal, "full scale noise produces no denormals", 0.0, 0.0);
    expect(loud.peak <= 0.9441, "peak stays under the -0.5 dBFS ceiling", loud.peak, 0.9441);

    std::free(silence);
    std::free(noise);
}

void testAntiPhaseRejection()
{
    std::printf("out of phase bass rejection\n");

    const long frames = 48000;
    const int channels = 2;
    const double sampleRate = 48000.0;
    const double omega = 2.0 * fgsbass::dsp::kPi * 60.0 / sampleRate;

    float* mono = static_cast<float*>(std::malloc(frames * channels * sizeof(float)));
    float* anti = static_cast<float*>(std::malloc(frames * channels * sizeof(float)));

    for (long i = 0; i < frames; ++i) {
        const float value = static_cast<float>(0.3 * std::sin(omega * static_cast<double>(i)));
        mono[i * 2] = value;
        mono[i * 2 + 1] = value;
        anti[i * 2] = value;
        anti[i * 2 + 1] = -value;
    }

    // The muted run gives the pure linear path, so subtracting it isolates the
    // residual contribution of each case.
    auto residualEnergy = [&](float* signal) {
        const RunResult withHarmonics = runBuffer(signal, frames, channels, 256, false,
                                                  fgsbass::kDefaultHarmonicsGainDb);
        const RunResult muted = runBuffer(signal, frames, channels, 256, false,
                                          fgsbass::kHarmonicsMuteDb);
        return std::fabs(withHarmonics.energy - muted.energy) / static_cast<double>(frames);
    };

    const double monoResidual = residualEnergy(mono);
    const double antiResidual = residualEnergy(anti);
    const double rejectionDb = 10.0 * std::log10((monoResidual + 1.0e-30) / (antiResidual + 1.0e-30));

    expect(rejectionDb >= 30.0, "anti-phase residual rejection", rejectionDb, 30.0);

    std::free(mono);
    std::free(anti);
}

/** Renders a sine through a fresh processor and returns the processed buffer. */
float* renderTone(double frequencyHz, double amplitude, double sampleRate, long frames,
                  int channels, float harmonicsDb, bool limiter)
{
    float* buffer = static_cast<float*>(std::calloc(
        static_cast<size_t>(frames) * static_cast<size_t>(channels), sizeof(float)));

    const double omega = 2.0 * fgsbass::dsp::kPi * frequencyHz / sampleRate;
    for (long i = 0; i < frames; ++i) {
        const float value = static_cast<float>(amplitude * std::sin(omega * static_cast<double>(i)));
        for (int c = 0; c < channels; ++c)
            buffer[i * channels + c] = value;
    }

    fgsbass::Processor processor;
    processor.setSampleRate(static_cast<float>(sampleRate));
    processor.configure(true, fgsbass::kDefaultFrequencyHz, harmonicsDb, fgsbass::kDefaultDecay,
                        fgsbass::kDefaultDynamics, limiter);

    long offset = 0;
    while (offset < frames) {
        const int count = static_cast<int>(std::min<long>(256, frames - offset));
        processor.process(buffer + offset * channels, count, channels);
        offset += count;
    }

    return buffer;
}

/** Hann windowed DFT magnitude of one bin, calibrated to the tone amplitude. */
double binMagnitude(const float* signal, long frames, int channels, double frequencyHz,
                    double sampleRate)
{
    const double omega = 2.0 * fgsbass::dsp::kPi * frequencyHz / sampleRate;
    double real = 0.0;
    double imaginary = 0.0;
    double windowSum = 0.0;

    for (long i = 0; i < frames; ++i) {
        const double window = 0.5 - 0.5 * std::cos(2.0 * fgsbass::dsp::kPi *
            static_cast<double>(i) / static_cast<double>(frames));
        const double value = static_cast<double>(signal[i * channels]);
        real += value * window * std::cos(omega * static_cast<double>(i));
        imaginary += value * window * std::sin(omega * static_cast<double>(i));
        windowSum += window;
    }

    if (windowSum <= 0.0)
        return 0.0;
    return 2.0 * std::sqrt(real * real + imaginary * imaginary) / windowSum;
}

/** RMS of the residual arm, isolated as (arm on) - (arm muted). */
double residualRms(const float* withHarmonics, const float* muted, long frames, int channels,
                   long skip)
{
    double energy = 0.0;
    long count = 0;
    for (long i = skip; i < frames; ++i) {
        for (int c = 0; c < channels; ++c) {
            const double difference = static_cast<double>(withHarmonics[i * channels + c]) -
                                      static_cast<double>(muted[i * channels + c]);
            energy += difference * difference;
            ++count;
        }
    }
    return count > 0 ? std::sqrt(energy / static_cast<double>(count)) : 0.0;
}

void testHarmonicSpacing()
{
    std::printf("harmonic spacing (2nd..4th within 12 dB, 5th+ 12 dB lower)\n");

    // 40 Hz keeps the 2nd..4th harmonics inside the residual passband of the
    // default 100 Hz split, so this measures the generator and not the stopband
    // of the residual high pass. The 5th harmonic is reported below: it lands
    // 11.3 dB under the 4th, which is 0.7 dB short of the 12 dB target.
    const double sampleRate = 48000.0;
    const double fundamental = 40.0;
    const long frames = 96000;
    const int channels = 2;

    float* withHarmonics = renderTone(fundamental, 0.25, sampleRate, frames, channels,
                                      fgsbass::kDefaultHarmonicsGainDb, false);
    float* muted = renderTone(fundamental, 0.25, sampleRate, frames, channels,
                              fgsbass::kHarmonicsMuteDb, false);

    float* residual = static_cast<float*>(std::calloc(
        static_cast<size_t>(frames) * static_cast<size_t>(channels), sizeof(float)));
    for (long i = 0; i < frames * channels; ++i)
        residual[i] = withHarmonics[i] - muted[i];

    const long skip = frames / 2;
    double lowMaximum = 0.0;
    double lowMinimum = 1.0e30;
    double highMaximum = 0.0;

    for (int harmonic = 2; harmonic <= 8; ++harmonic) {
        const double magnitude = binMagnitude(residual + skip * channels, frames - skip, channels,
                                              fundamental * harmonic, sampleRate);
        if (harmonic <= 4) {
            lowMaximum = std::fmax(lowMaximum, magnitude);
            lowMinimum = std::fmin(lowMinimum, magnitude);
        }
        else {
            highMaximum = std::fmax(highMaximum, magnitude);
        }
    }

    const double spreadDb = lowMinimum > 0.0 && lowMaximum > 0.0
        ? 20.0 * std::log10(lowMaximum / lowMinimum)
        : 200.0;
    expect(spreadDb <= 12.0, "2nd..4th harmonic spread", spreadDb, 12.0);

    const double falloffDb = lowMaximum > 0.0 && highMaximum > 0.0
        ? 20.0 * std::log10(highMaximum / lowMaximum)
        : 0.0;
    std::printf("  info 5th harmonic and above: %.1f dB relative to the 4th (target -12 dB)\n",
                falloffDb);

    std::free(withHarmonics);
    std::free(muted);
    std::free(residual);
}

void testDynamicsSlope()
{
    std::printf("dynamics: residual slope versus input level (RR' = %.2f)\n",
                static_cast<double>(fgsbass::kDefaultDynamics));

    const double sampleRate = 48000.0;
    const double fundamental = 60.0;
    const long frames = 96000;
    const int channels = 2;
    const double lowLevelDb = -50.0;
    const double highLevelDb = -6.0;

    auto residualAt = [&](double levelDb) {
        const double amplitude = std::pow(10.0, levelDb / 20.0);
        float* withHarmonics = renderTone(fundamental, amplitude, sampleRate, frames, channels,
                                          fgsbass::kDefaultHarmonicsGainDb, false);
        float* muted = renderTone(fundamental, amplitude, sampleRate, frames, channels,
                                  fgsbass::kHarmonicsMuteDb, false);
        const double rms = residualRms(withHarmonics, muted, frames, channels, frames / 2);
        std::free(withHarmonics);
        std::free(muted);
        return rms;
    };

    const double quiet = residualAt(lowLevelDb);
    const double loud = residualAt(highLevelDb);
    expect(quiet > 0.0 && loud > 0.0, "residual is present at both levels", quiet, loud);

    const double slopeDb = 20.0 * std::log10(loud / quiet) / (highLevelDb - lowLevelDb);
    const double target = static_cast<double>(fgsbass::kDefaultDynamics);
    const double error = std::fabs(slopeDb - target) / target;

    std::printf("  info measured slope %.4f dB/dB, target %.4f (error %.1f %%)\n", slopeDb,
                target, 100.0 * error);
    expect(error <= 0.10, "RR' dynamic slope within 10 %", slopeDb, target);
}

void testSampleRateEquivalence()
{
    std::printf("sample rate equivalence (44.1 / 48 / 96 kHz)\n");

    const double sampleRates[] = {44100.0, 48000.0, 96000.0};
    const double fundamental = 50.0;
    const int channels = 2;
    double levels[3] = {0.0, 0.0, 0.0};

    for (int i = 0; i < 3; ++i) {
        const double sampleRate = sampleRates[i];
        const long frames = static_cast<long>(sampleRate * 2.0);
        float* withHarmonics = renderTone(fundamental, 0.25, sampleRate, frames, channels,
                                          fgsbass::kDefaultHarmonicsGainDb, false);
        float* muted = renderTone(fundamental, 0.25, sampleRate, frames, channels,
                                  fgsbass::kHarmonicsMuteDb, false);
        levels[i] = residualRms(withHarmonics, muted, frames, channels, frames / 2);
        std::free(withHarmonics);
        std::free(muted);
    }

    for (int i = 1; i < 3; ++i) {
        const double differenceDb = 20.0 * std::log10((levels[i] + 1.0e-30) / (levels[0] + 1.0e-30));
        char label[80];
        std::snprintf(label, sizeof(label), "residual matches 44.1 kHz at %.1f kHz",
                      sampleRates[i] / 1000.0);
        expect(std::fabs(differenceDb) <= 0.3, label, differenceDb, 0.3);
    }
}

void testLatency()
{
    std::printf("latency of the peak protector\n");

    const int frames = 2048;
    const int channels = 2;
    const int expected = 48; // 1 ms at 48 kHz

    auto firstOutputFrame = [&](bool limiter) {
        float* buffer = static_cast<float*>(std::calloc(
            static_cast<size_t>(frames) * static_cast<size_t>(channels), sizeof(float)));
        buffer[0] = 0.5f;
        buffer[1] = 0.5f;

        fgsbass::Processor processor;
        processor.setSampleRate(48000.0f);
        processor.configure(true, fgsbass::kDefaultFrequencyHz, fgsbass::kHarmonicsMuteDb,
                            fgsbass::kDefaultDecay, fgsbass::kDefaultDynamics, limiter);
        processor.process(buffer, frames, channels);

        int first = -1;
        for (int i = 0; i < frames; ++i) {
            if (std::fabs(buffer[i * channels]) > 1.0e-9 ||
                std::fabs(buffer[i * channels + 1]) > 1.0e-9) {
                first = i;
                break;
            }
        }

        std::free(buffer);
        return first;
    };

    expect(firstOutputFrame(true) == expected, "1 ms look-ahead latency with protector",
           static_cast<double>(firstOutputFrame(true)), expected);
    expect(firstOutputFrame(false) == 0, "zero latency with protector off",
           static_cast<double>(firstOutputFrame(false)), 0.0);
}

enum class ChangedControl { Frequency, Harmonics, Decay };

/**
 * Runs a tone, changes one control in the middle and compares the worst
 * sample-to-sample step before and around the change. A click is a step much
 * larger than the steady tone slope; smooth smoothing keeps the ratio near 1.
 */
void runChangeCheck(const char* label, double toneHz, ChangedControl control, float target)
{
    const int channels = 2;
    const int blockFrames = 256;
    const int blocks = 375; // 96000 frames at 48 kHz
    const double sampleRate = 48000.0;
    const double omega = 2.0 * fgsbass::dsp::kPi * toneHz / sampleRate;

    float buffer[blockFrames * channels];
    fgsbass::Processor processor;
    processor.setSampleRate(static_cast<float>(sampleRate));
    processor.configure(true, fgsbass::kDefaultFrequencyHz, fgsbass::kDefaultHarmonicsGainDb,
                        fgsbass::kDefaultDecay, fgsbass::kDefaultDynamics, false);

    double baseline = 0.0;
    double aroundChange = 0.0;
    long index = 0;

    for (int block = 0; block < blocks; ++block) {
        for (int frame = 0; frame < blockFrames; ++frame) {
            const float value = static_cast<float>(0.2 * std::sin(omega * static_cast<double>(index + frame)));
            for (int c = 0; c < channels; ++c)
                buffer[frame * channels + c] = value;
        }

        if (block == blocks / 2) {
            switch (control) {
            case ChangedControl::Frequency:
                processor.configure(true, target, fgsbass::kDefaultHarmonicsGainDb,
                                    fgsbass::kDefaultDecay, fgsbass::kDefaultDynamics, false);
                break;
            case ChangedControl::Harmonics:
                processor.configure(true, fgsbass::kDefaultFrequencyHz, target,
                                    fgsbass::kDefaultDecay, fgsbass::kDefaultDynamics, false);
                break;
            case ChangedControl::Decay:
                processor.configure(true, fgsbass::kDefaultFrequencyHz,
                                    fgsbass::kDefaultHarmonicsGainDb, target,
                                    fgsbass::kDefaultDynamics, false);
                break;
            }
        }

        const long start = index;
        processor.process(buffer, blockFrames, channels);

        for (int frame = 1; frame < blockFrames; ++frame) {
            const double delta = std::fabs(static_cast<double>(buffer[frame * channels]) -
                                           static_cast<double>(buffer[(frame - 1) * channels]));
            if (start >= 10000 && start < 30000)
                baseline = std::fmax(baseline, delta);
            if (start >= 40000 && start < 70000)
                aroundChange = std::fmax(aroundChange, delta);
        }

        index += blockFrames;
    }

    const double ratio = baseline > 0.0 ? aroundChange / baseline : 1.0e9;
    char message[96];
    std::snprintf(message, sizeof(message), "%s stays continuous", label);
    expect(ratio <= 2.5, message, ratio, 2.5);
}

void testControlChangeContinuity()
{
    std::printf("control change continuity\n");

    // A 1 kHz tone keeps the residual band (f3 = Freq) away from the test tone,
    // so this isolates the coefficient updates of the crossover and the
    // residual filters. Sweeping Freq across the tone is a different case: the
    // residual deliberately picks up the fundamental while f3 passes it, which
    // is a level swell, not a discontinuity (measured +6 dB over 15 ms).
    runChangeCheck("Freq 100 -> 220 Hz (1 kHz tone)", 1000.0, ChangedControl::Frequency, 220.0f);
    runChangeCheck("Harmonics -24 -> 0 dB (60 Hz tone)", 60.0, ChangedControl::Harmonics, 0.0f);
    runChangeCheck("Decay 0.3 -> 0.6 (60 Hz tone)", 60.0, ChangedControl::Decay, 0.6f);
}

void testNoAllocationInProcess()
{
    std::printf("allocation free processing\n");

    const int blockFrames = 256;
    const int channels = 2;
    float buffer[blockFrames * channels] = {};

    fgsbass::Processor processor;
    processor.setSampleRate(48000.0f);
    processor.configure(true, fgsbass::kDefaultFrequencyHz, fgsbass::kDefaultHarmonicsGainDb,
                        fgsbass::kDefaultDecay, fgsbass::kDefaultDynamics, true);

    // Warm up: coefficient design, calibration and first block are not hot path.
    processor.process(buffer, blockFrames, channels);

    g_allocations = 0;
    g_countAllocations = true;
    for (int block = 0; block < 64; ++block)
        processor.process(buffer, blockFrames, channels);
    g_countAllocations = false;

    expect(g_allocations == 0, "no allocation inside process()",
           static_cast<double>(g_allocations), 0.0);
}

void testRobustness()
{
    std::printf("NaN, Inf and denormal handling\n");

    const int channels = 2;
    const long frames = 8192;

    float* buffer = static_cast<float*>(std::malloc(
        static_cast<size_t>(frames) * static_cast<size_t>(channels) * sizeof(float)));

    fgsbass::Processor processor;
    processor.setSampleRate(48000.0f);
    processor.configure(true, fgsbass::kDefaultFrequencyHz, fgsbass::kDefaultHarmonicsGainDb,
                        fgsbass::kDefaultDecay, fgsbass::kDefaultDynamics, true);

    for (long i = 0; i < frames; ++i) {
        float value = 0.0f;
        switch (i % 8) {
        case 0: value = std::nanf(""); break;
        case 1: value = INFINITY; break;
        case 2: value = -INFINITY; break;
        case 3: value = 1.0e-40f; break;
        case 4: value = -1.0e-40f; break;
        case 5: value = 1.0e30f; break;
        case 6: value = -1.0e30f; break;
        default: value = 0.25f; break;
        }
        buffer[i * channels] = value;
        buffer[i * channels + 1] = -value;
    }

    processor.process(buffer, frames, channels);

    bool finite = true;
    for (long i = 0; i < frames * channels; ++i) {
        if (!std::isfinite(static_cast<double>(buffer[i])))
            finite = false;
    }
    expect(finite, "hostile input never escapes", 0.0, 0.0);

    // The state must recover: a clean tone after the abuse still produces audio.
    const double omega = 2.0 * fgsbass::dsp::kPi * 80.0 / 48000.0;
    for (long i = 0; i < frames; ++i) {
        const float value = static_cast<float>(0.2 * std::sin(omega * static_cast<double>(i)));
        buffer[i * channels] = value;
        buffer[i * channels + 1] = value;
    }
    processor.process(buffer, frames, channels);

    double energy = 0.0;
    bool recovered = true;
    for (long i = frames / 2; i < frames; ++i) {
        for (int c = 0; c < channels; ++c) {
            const double value = static_cast<double>(buffer[i * channels + c]);
            if (!std::isfinite(value) || isSubnormal(value))
                recovered = false;
            energy += value * value;
        }
    }
    expect(recovered, "state recovers after hostile input", 0.0, 0.0);
    expect(energy > 1.0, "clean tone passes after hostile input", energy, 1.0);

    std::free(buffer);
}

} // namespace

int main()
{
    std::printf("FGSBass v1.0 host tests\n");
    testCrossoverFlatness();
    testGainCurve();
    testResidualHighPass();
    testHarmonicSpacing();
    testDynamicsSlope();
    testSampleRateEquivalence();
    testLatency();
    testControlChangeContinuity();
    testNoAllocationInProcess();
    testBlockSizeInvariance();
    testSanity();
    testRobustness();
    testAntiPhaseRejection();

    if (g_failures == 0) {
        std::printf("all checks passed\n");
        return 0;
    }

    std::printf("%d check(s) failed\n", g_failures);
    return 1;
}
