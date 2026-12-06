/*
 * FGSBass - real time safe filter primitives.
 *
 * Every primitive here is allocation free, branch predictable and hardened
 * against the three classic real time DSP failure modes:
 *
 *   1. NaN / Inf propagation      - detected through the IEEE-754 bit pattern
 *                                   (survives -ffast-math, which this project
 *                                   enables globally).
 *   2. Denormal numbers           - flushed explicitly, because FTZ is not
 *                                   guaranteed on every ABI.
 *   3. State corruption           - any non finite sample resets the section
 *                                   that produced it instead of poisoning it.
 *
 * Structural filters (crossover, mid high pass, harmonic low pass) are TPT
 * state variable filters: they keep the very low corner frequencies of this
 * module well conditioned at every supported sample rate. The Linkwitz-Riley
 * 4th-order split is two cascaded Butterworth sections per branch, the only
 * topology whose low and high outputs sum flat.
 *
 * The residual high pass at f3 is a real 4th-order elliptic (Cauer) high pass,
 * 0.5 dB passband ripple, 44 dB stopband attenuation at f3. Its analog
 * prototype is a set of constants (two transmission zeros and two pole pairs);
 * the bilinear transform with prewarping at f3 runs at design time, so no
 * Jacobi elliptic function is evaluated on the audio thread. See
 * docs/fgsbass.md for the verification of the response.
 */

#ifndef FGSBASS_FILTERS_H
#define FGSBASS_FILTERS_H

#include <cmath>
#include <cstdint>
#include <cstring>

namespace fgsbass {
namespace dsp {

constexpr double kPi = 3.14159265358979323846;
/** Anything below this magnitude is treated as denormal noise. */
constexpr double kDenormalFloor = 1.0e-30;
/** Q of a single 2nd-order Butterworth section (1/sqrt(2)). */
constexpr double kButterworthQ = 0.70710678118654752;

/** Returns true when the value is neither NaN nor +/-Inf, using the bit pattern. */
inline bool isFinite(double value)
{
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return ((bits >> 52) & 0x7ffu) != 0x7ffu;
}

inline bool isFinite(float value)
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return (bits & 0x7f800000u) != 0x7f800000u;
}

/** Flushes denormals so recursive filters cannot fall into slow subnormal maths. */
inline double flushDenormal(double value)
{
    return (value < kDenormalFloor && value > -kDenormalFloor) ? 0.0 : value;
}

inline double clampDouble(double value, double minimum, double maximum)
{
    if (!isFinite(value))
        return minimum;
    if (value < minimum)
        return minimum;
    if (value > maximum)
        return maximum;
    return value;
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

/** Clamps, flushes denormals and replaces non finite values with silence. */
inline double sanitize(double value, double limit)
{
    if (!isFinite(value))
        return 0.0;
    if (value > limit)
        return limit;
    if (value < -limit)
        return -limit;
    return flushDenormal(value);
}

inline float sanitizeFloat(float value, float limit)
{
    if (!isFinite(value))
        return 0.0f;
    if (value > limit)
        return limit;
    if (value < -limit)
        return -limit;
    return static_cast<float>(flushDenormal(static_cast<double>(value)));
}

inline double dbToLinear(double db)
{
    if (!isFinite(db) || db <= -120.0)
        return 0.0;
    return std::pow(10.0, clampDouble(db, -120.0, 24.0) * 0.05);
}

/** One pole smoother with a time constant in milliseconds. */
struct OnePole {
    double value = 0.0;
    double coefficient = 1.0;

    void prepare(double sampleRate, double timeMs)
    {
        if (!isFinite(sampleRate) || sampleRate < 1000.0)
            sampleRate = 48000.0;
        const double seconds = clampDouble(timeMs, 0.05, 5000.0) * 0.001;
        coefficient = clampDouble(1.0 - std::exp(-1.0 / (seconds * sampleRate)), 1.0e-6, 1.0);
    }

    void snap(double target) { value = target; }
    double current() const { return value; }

    double next(double target)
    {
        value += coefficient * (target - value);
        value = flushDenormal(value);
        return value;
    }
};

/**
 * Topology preserving state variable filter (Zavalishin).
 *
 * One state update serves both outputs, so a Linkwitz-Riley branch shares its
 * coefficients and stays stable when the cutoff moves at block rate.
 */
struct Svf {
    double g = 0.0;
    double k = 1.0;
    double a1 = 1.0;
    double a2 = 0.0;
    double a3 = 0.0;
    double ic1 = 0.0;
    double ic2 = 0.0;

    void design(double sampleRate, double frequencyHz, double q)
    {
        if (!isFinite(sampleRate) || sampleRate < 1000.0)
            sampleRate = 48000.0;
        const double frequency = clampDouble(frequencyHz, 5.0, sampleRate * 0.45);
        const double quality = clampDouble(q, 0.1, 10.0);

        g = std::tan(kPi * frequency / sampleRate);
        k = 1.0 / quality;
        a1 = 1.0 / (1.0 + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;

        if (!isFinite(g) || !isFinite(a1) || !isFinite(a2) || !isFinite(a3)) {
            g = 0.0;
            k = 1.0;
            a1 = 1.0;
            a2 = 0.0;
            a3 = 0.0;
        }
    }

    void reset()
    {
        ic1 = 0.0;
        ic2 = 0.0;
    }

    double processLow(double input)
    {
        double low = 0.0;
        double high = 0.0;
        tick(input, low, high);
        return low;
    }

    double processHigh(double input)
    {
        double low = 0.0;
        double high = 0.0;
        tick(input, low, high);
        return high;
    }

private:
    void tick(double input, double& low, double& high)
    {
        const double v3 = input - ic2;
        const double v1 = a1 * ic1 + a2 * v3;
        const double v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0 * v1 - ic1;
        ic2 = 2.0 * v2 - ic2;

        low = v2;
        high = input - k * v1 - v2;

        if (!isFinite(low) || !isFinite(high) || !isFinite(ic1) || !isFinite(ic2)) {
            reset();
            low = 0.0;
            high = 0.0;
            return;
        }

        ic1 = flushDenormal(ic1);
        ic2 = flushDenormal(ic2);
    }
};

/**
 * Linkwitz-Riley 4th order crossover: two cascaded 2nd-order Butterworth
 * sections (Q = 1/sqrt(2)) per branch. Low and high outputs are -6 dB at the
 * crossover and phase aligned, so their sum is magnitude flat.
 */
struct Lr4Split {
    Svf lowFirst;
    Svf lowSecond;
    Svf highFirst;
    Svf highSecond;

    void design(double sampleRate, double frequencyHz)
    {
        lowFirst.design(sampleRate, frequencyHz, kButterworthQ);
        lowSecond.design(sampleRate, frequencyHz, kButterworthQ);
        highFirst.design(sampleRate, frequencyHz, kButterworthQ);
        highSecond.design(sampleRate, frequencyHz, kButterworthQ);
    }

    void reset()
    {
        lowFirst.reset();
        lowSecond.reset();
        highFirst.reset();
        highSecond.reset();
    }

    void process(double input, double& low, double& high)
    {
        low = lowSecond.processLow(lowFirst.processLow(input));
        high = highSecond.processHigh(highFirst.processHigh(input));
    }
};

/** First order high pass used as the 5 Hz DC blocker in front of the split. */
struct DcBlocker {
    double pole = 0.999;
    double previousInput = 0.0;
    double previousOutput = 0.0;

    void design(double sampleRate, double cornerHz = 5.0)
    {
        if (!isFinite(sampleRate) || sampleRate < 1000.0)
            sampleRate = 48000.0;
        pole = clampDouble(std::exp(-2.0 * kPi * cornerHz / sampleRate), 0.9, 0.99999);
        reset();
    }

    void reset()
    {
        previousInput = 0.0;
        previousOutput = 0.0;
    }

    double process(double input)
    {
        const double output = input - previousInput + pole * previousOutput;
        previousInput = input;
        previousOutput = flushDenormal(output);

        if (!isFinite(output) || !isFinite(previousOutput)) {
            reset();
            return 0.0;
        }
        return output;
    }
};

/** Transposed direct form II biquad with double precision state. */
struct Biquad {
    double b0 = 1.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a1 = 0.0;
    double a2 = 0.0;
    double z1 = 0.0;
    double z2 = 0.0;

    void reset()
    {
        z1 = 0.0;
        z2 = 0.0;
    }

    double process(double input)
    {
        const double output = b0 * input + z1;
        z1 = b1 * input - a1 * output + z2;
        z2 = b2 * input - a2 * output;

        if (!isFinite(output) || !isFinite(z1) || !isFinite(z2)) {
            reset();
            return 0.0;
        }

        z1 = flushDenormal(z1);
        z2 = flushDenormal(z2);
        return output;
    }

    /** 2nd-order high pass (RBJ audio EQ cookbook). */
    void designHighPass(double sampleRate, double frequencyHz, double q)
    {
        if (!isFinite(sampleRate) || sampleRate < 1000.0)
            sampleRate = 48000.0;
        const double frequency = clampDouble(frequencyHz, 1.0, sampleRate * 0.45);
        const double quality = clampDouble(q, 0.1, 20.0);

        const double omega = 2.0 * kPi * frequency / sampleRate;
        const double alpha = std::sin(omega) / (2.0 * quality);
        const double cosOmega = std::cos(omega);
        const double a0 = 1.0 + alpha;

        if (!isFinite(a0) || std::fabs(a0) < 1.0e-12) {
            b0 = 1.0;
            b1 = b2 = a1 = a2 = 0.0;
            reset();
            return;
        }

        b0 = (1.0 + cosOmega) * 0.5 / a0;
        b1 = -(1.0 + cosOmega) / a0;
        b2 = b0;
        a1 = -2.0 * cosOmega / a0;
        a2 = (1.0 - alpha) / a0;
    }
};

/**
 * Residual high pass of the NLD loop: 4th-order elliptic high pass.
 *
 * Analog prototype (normalised so that its stopband edge sits at 1 rad/s):
 * order 4, passband ripple 0.5 dB, stopband attenuation 44 dB. f3 is the
 * stopband edge, so it is 44 dB down (4 dB of margin over the 40 dB
 * requirement) while 2 f3 stays within 0.1 dB of unity. The prototype is
 * fixed, so only the bilinear
 * transform with prewarping at f3 is evaluated at design time. Response and
 * pole stability were verified numerically at 44.1, 48 and 96 kHz.
 */
class ResidualHighPass {
public:
    static constexpr int kOrder = 4;
    static constexpr int kSections = kOrder / 2;
    static constexpr double kStopbandAttenuationDb = 44.0;
    static constexpr double kPassbandRippleDb = 0.5;

    void design(double sampleRate, double stopbandEdgeHz)
    {
        if (!isFinite(sampleRate) || sampleRate < 1000.0)
            sampleRate = 48000.0;
        const double edge = clampDouble(stopbandEdgeHz, 10.0, sampleRate * 0.4);
        const double tangent = std::tan(kPi * edge / sampleRate);
        const double gamma = (tangent > 1.0e-9) ? kAnalogStopbandEdge / tangent : 0.0;

        designSection(sections_[0], gamma, 0.23151977206869037,
                      -0.13511821057313461, 0.9608911243018009);
        designSection(sections_[1], gamma, 0.52383683824910476,
                      -1.0464779122398995, 1.1145373761298971);
    }

    void reset()
    {
        for (int section = 0; section < kSections; ++section)
            sections_[section].reset();
    }

    double process(double input)
    {
        double value = input;
        for (int section = 0; section < kSections; ++section)
            value = sections_[section].process(value);
        return sanitize(value, 8.0);
    }

private:
    /** Analog stopband edge of the prototype, where |H| = -44 dB. */
    static constexpr double kAnalogStopbandEdge = 0.559730241000719;
    /** sqrt(k) of the prototype, split evenly over the two sections. */
    static constexpr double kSectionGain = 0.97162795157710613;

    static void designSection(Biquad& section, double gamma, double zeroRad, double poleReal,
                              double poleImag)
    {
        const double a = gamma * gamma;
        const double e = zeroRad * zeroRad;
        const double c = poleReal * poleReal + poleImag * poleImag;
        const double b = -2.0 * poleReal;
        const double denominator = a + b * gamma + c;

        if (!isFinite(denominator) || std::fabs(denominator) < 1.0e-9) {
            section.b0 = 1.0;
            section.b1 = 0.0;
            section.b2 = 0.0;
            section.a1 = 0.0;
            section.a2 = 0.0;
            section.reset();
            return;
        }

        section.b0 = kSectionGain * (a + e) / denominator;
        section.b1 = kSectionGain * 2.0 * (e - a) / denominator;
        section.b2 = section.b0;
        section.a1 = 2.0 * (c - a) / denominator;
        section.a2 = (a - b * gamma + c) / denominator;

        if (!isFinite(section.b0) || !isFinite(section.b1) || !isFinite(section.a1) ||
            !isFinite(section.a2)) {
            section.b0 = 1.0;
            section.b1 = 0.0;
            section.b2 = 0.0;
            section.a1 = 0.0;
            section.a2 = 0.0;
        }
        section.reset();
    }

    Biquad sections_[kSections];
};

/**
 * Look-ahead peak protector.
 *
 * 1 ms look-ahead, -0.5 dBFS ceiling, 60 ms release and a quadratic soft knee.
 * The applied gain is the sliding minimum of the per-sample targets over the
 * look-ahead window, so the ceiling is guaranteed for every sample; the rise
 * back to unity is smoothed with the release time. Disabled it is a bit exact
 * pass-through with zero latency.
 */
class PeakLimiter {
public:
    static constexpr double kCeilingLinear = 0.9440608762859234; // -0.5 dBFS
    static constexpr int kCapacity = 256;

    void prepare(double sampleRate, bool enabled)
    {
        if (!isFinite(sampleRate) || sampleRate < 1000.0)
            sampleRate = 48000.0;

        enabled_ = enabled;
        lookahead_ = static_cast<int>(clampDouble(sampleRate * 0.001, 1.0, kCapacity - 2));
        releaseCoefficient_ = clampDouble(1.0 - std::exp(-1.0 / (0.060 * sampleRate)),
                                          1.0e-6, 1.0);
        kneeStart_ = kCeilingLinear * std::pow(10.0, -2.0 / 20.0); // 2 dB knee
        reset();
    }

    void reset()
    {
        for (int i = 0; i < kCapacity; ++i) {
            left_[i] = 0.0;
            right_[i] = 0.0;
            targets_[i] = 1.0;
        }
        counter_ = 0;
        head_ = 0;
        count_ = 0;
        gain_ = 1.0;
    }

    bool isEnabled() const { return enabled_; }

    void processFrame(double& left, double& right)
    {
        if (!enabled_)
            return;

        const int slot = static_cast<int>(counter_ % kCapacity);
        left_[slot] = left;
        right_[slot] = right;

        const double peak = std::fmax(std::fabs(left), std::fabs(right));
        double target = 1.0;

        if (peak > kneeStart_) {
            const double ratio = kCeilingLinear / peak;
            if (peak >= kCeilingLinear) {
                target = ratio;
            }
            else {
                const double t = (peak - kneeStart_) / (kCeilingLinear - kneeStart_);
                target = 1.0 - t * t * (1.0 - ratio);
            }
        }
        targets_[slot] = target;

        // Monotonic queue of targets: the front is the minimum of the window.
        while (count_ > 0) {
            const int back = static_cast<int>(queue_[(head_ + count_ - 1) % kCapacity] % kCapacity);
            if (targets_[back] >= target)
                --count_;
            else
                break;
        }
        queue_[(head_ + count_) % kCapacity] = counter_;
        ++count_;

        while (count_ > 0 && queue_[head_] < counter_ - static_cast<long long>(lookahead_)) {
            head_ = (head_ + 1) % kCapacity;
            --count_;
        }

        const double windowMinimum = count_ > 0
            ? targets_[static_cast<int>(queue_[head_] % kCapacity)]
            : 1.0;

        if (windowMinimum < gain_)
            gain_ = windowMinimum; // instant: the window already spans the look-ahead
        else
            gain_ += (windowMinimum - gain_) * releaseCoefficient_;
        gain_ = clampDouble(gain_, 0.0, 1.0);

        if (counter_ < static_cast<long long>(lookahead_)) {
            left = 0.0;
            right = 0.0;
        }
        else {
            const int read = static_cast<int>((counter_ - lookahead_) % kCapacity);
            left = sanitize(left_[read] * gain_, 4.0);
            right = sanitize(right_[read] * gain_, 4.0);
        }

        ++counter_;
    }

private:
    double left_[kCapacity] = {};
    double right_[kCapacity] = {};
    double targets_[kCapacity] = {};
    long long queue_[kCapacity] = {};
    long long counter_ = 0;
    int head_ = 0;
    int count_ = 0;
    int lookahead_ = 48;
    bool enabled_ = true;
    double gain_ = 1.0;
    double releaseCoefficient_ = 0.001;
    double kneeStart_ = 0.75;
};

} // namespace dsp
} // namespace fgsbass

#endif // FGSBASS_FILTERS_H
