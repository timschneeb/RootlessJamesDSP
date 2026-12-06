/*
 * FGSBass v1.0 - host side unit tests of the DSP core.
 *
 * Builds and runs in a couple of seconds without any Android dependency:
 *
 *   tools/fgsbass-tests/run.sh
 *
 * Covered contract points:
 *   1. LOW + HIGH of the LR4 split sums to unity within +/-0.05 dB.
 *   2. The residual level curve follows the rational reference shape.
 *   3. The processor output is invariant to the block size.
 *   4. Silence and full scale noise never produce NaN, Inf or denormals.
 *   5. Out of phase bass (L = -R) produces at least 30 dB less residual.
 *   6. The elliptic residual high pass attenuates f3 by 42 dB or more and
 *      passes 2 f3 and 4 f3, at 44.1, 48 and 96 kHz.
 */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "FgsBassProcessor.h"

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
    const double frequencies[] = {20.0, 40.0, 60.0, 80.0, 100.0, 125.0, 160.0, 250.0, 1000.0};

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
    const double referenceRatio = 2.0 * 1.34 / (2.0 + 1.34); // 0.7649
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

    const double strongest = fgsbass::Processor::gainCurve(0.0, 0.5);
    expect(std::fabs(strongest - 8.690) <= 0.02, "r = 0.5 scales the reference deviation",
           strongest, 8.690);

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

} // namespace

int main()
{
    std::printf("FGSBass v1.0 host tests\n");
    testCrossoverFlatness();
    testGainCurve();
    testResidualHighPass();
    testBlockSizeInvariance();
    testSanity();
    testAntiPhaseRejection();

    if (g_failures == 0) {
        std::printf("all checks passed\n");
        return 0;
    }

    std::printf("%d check(s) failed\n", g_failures);
    return 1;
}
