# FGSBass v1.0

Psychoacoustic bass extension through residual harmonics, following the NLD loop
of Figure 4 in US 5,930,373. The module is a C++17 component of
`libjamesdsp-wrapper` (no exceptions, no RTTI, no allocation on the audio
thread) driven over JNI by `JamesDspWrapper.kt`.

Items marked **patent** come from the reference document. Everything marked
**engineering** is a decision or a number produced while implementing this
module, verified numerically where stated.

## Signal flow

```
L,R ──► DC block (HPF 1st order, 5 Hz)
    ──► LR4 crossover @ Freq, two Butterworth 2nd-order TPT-SVF per branch
    ──► LOW_L, LOW_R, HIGH_L, HIGH_R

M   = (LOW_L + LOW_R) / 2
M  ──► HPF2 @ f1 = max(20 Hz, Freq / 3)

s[n]  = M[n] · (1 + fb[n-1])
y[n]  = HPFelliptic4(f3 = Freq)(s[n])           44 dB down at f3
C[n]  = curve(y[n]²)                            r = 2·RR' / (2 + RR')
fb[n] = clip(C[n] · g · HPF2_f1(s[n]), ±2)      soft clip, tanh
arm   = C[n] · y[n] ──► LPF2 @ min(8·Freq, 2 kHz)
H     = K · 10^(Harmonics/20) · arm             K = loudness calibration

out_c = HIGH_c + LOW_c + H                      (g_o = 0 dB, mono H)
      ──► peak protector: 1 ms look-ahead, -0.5 dBFS, 60 ms release
```

The crossover, the mid extraction and the NLD loop are those of the patent
(**patent**). The stereo recombination is `out_c = HIGH_c + LOW_c + H`, so the
original low band keeps its inter-channel differences; only the generated
residual is mono.

## Blocks

| Block | Type | Notes |
| --- | --- | --- |
| DC blocker | 1st-order high pass, 5 Hz | Engineering: keeps subsonic content out of the loop |
| Crossover | LR4 = 2 × Butterworth 2nd order (TPT-SVF) per branch | Patent topology; low and high sum flat, no `input − LOW` shortcut |
| Mid extraction | `M = (LOW_L + LOW_R)/2`, then HPF2 at `f1` | Patent |
| Loop input | `s = M · (1 + fb)` | Patent |
| Residual high pass | 4th-order elliptic, 0.5 dB ripple, 44 dB at `f3` | Patent topology, verified response |
| Level curve | `C(u)` rational in `u = y²` | Patent reference shape, engineering family for the other ratios |
| Feedback filter | HPF2 (Butterworth) at `f1` | Patent |
| Feedback clip | `2·tanh(fb/2)`, hard bound ±2 | Patent bound, engineering soft knee |
| Harmonic low pass | 2nd-order Butterworth at `min(8·Freq, 2000 Hz)` | Patent |
| Calibration | `K` from an offline 80 Hz / −20 dBFS run | Patent reference point, engineering procedure |
| Peak protector | Look-ahead limiter, 1 ms / −0.5 dBFS / 60 ms | Engineering, see latency |

### Crossover

`Freq` ∈ [32, 256] Hz, default 100 Hz. Each branch is two cascaded TPT-SVFs
with `Q = 1/√2`; the low pass uses the `v2` output, the high pass
`input − k·v1 − v2`. Both outputs are −6 dB and phase aligned at `Freq`, so
`LOW + HIGH` is an all-pass within ±0.05 dB from 20 Hz to 1 kHz (tested).
Coefficients are refreshed at most every 32 frames and only when the smoothed
frequency moved more than 0.05 Hz.

### Residual high pass at f3: 4th-order elliptic

The filter is a true elliptic (Cauer) high pass, order 4, passband ripple
0.5 dB, stopband attenuation 44 dB, stopband edge at `f3`. The analog prototype
is normalised so its stopband edge sits at 1 rad/s; it is a fixed set of
constants, so the audio path never evaluates Jacobi elliptic functions:

| Constant | Value |
| --- | --- |
| transmission zero | `wz0 = 0.23151977206869037` |
| transmission zero | `wz1 = 0.52383683824910476` |
| pole pair | `-0.13511821057313461 ± 0.9608911243018009 j` |
| pole pair | `-1.0464779122398995 ± 1.1145373761298971 j` |
| prototype gain `k` | `0.94406087628592339` (split as `√k` per section) |
| analog stopband edge | `0.559730241000719` (where `|H| = -44 dB`) |

Each section is `(s² + wz²) / (s² + B s + C)`; the bilinear transform with
prewarping at `f3` (`γ = 0.559730241000719 / tan(π f3 / fs)`) gives the biquad
coefficients at design time, plus non-finite guards.

**Verified** by evaluating those exact coefficients (an independent numerical
model, not the C++ build) for `f3` ∈ {32, 44, 100, 180, 256} Hz and
`fs` ∈ {44100, 48000, 96000} Hz:

- `|H(f3)| = −44.000 dB` in every case (requirement: at least 40 dB).
- `|H(2·f3)| = −0.10 dB`, `|H(4·f3)| = −0.01 dB`, ripple ≤ 0.5 dB.
- all poles inside the unit circle, largest coefficient magnitude far from the
  double precision limit.

The 8th-order Butterworth of the previous revision was removed; it met −40 dB
at `f3` but was not the requested topology.

### Residual level curve

The reference shape is the rational form with `u = y²` (**patent** coefficient
set for `r = 0.7649`):

```
C_ref(u) = (b0 + b1 u + b2 u²) / (a0 + a1 u + a2 u²)
b = {0.02355, 308.54, 4325.46}
a = {0.005102, 140.19, 4493.82}
```

Audited numerically: `C(0) = b0/a0 = 4.61584`, `C(1) = 1.000002`,
`C(∞) = b2/a2 = 0.96254`, monotone decreasing on `u ≥ 0`, and the denominator
`0.005102 + 140.19u + 4493.82u²` has no root for `u ≥ 0`, so the curve is
finite and stable on the whole operational range. The earlier `exp2/log2` power
law `(u+1e-9)^((r−1)/2)` was removed after measurement: it decays to zero
while the reference saturates at 0.9625, so it differs by up to **+9.1 dB**
(1.17 dB at `u = 4`, 3.9 dB at `u = 64`) and its fast `log2/exp2` pair added a
~1e-4 relative error. No root finding, no `pow` remains on the audio path.

For other ratios the module maps the deviation from unity:

```
C_r(u) = 1 + (C_ref(u) − 1) · (1 − r) / (1 − 0.7649)
```

which is exactly the reference shape at `r = r_ref`, exactly 1 for `r = 1`
(flat curve), monotone for every `r`, continuous in `r` (evaluated at
`r_ref ± 1e-7`: difference < 1e-9) and bounded (`C_r(0)` from 1 to 8.69 as `r`
goes from 1.0 to 0.5). The published family of eleven coefficient sets is not
available, so these intermediate curves are engineering, not a patent
transcription.

`r` comes from the Dynamics control: `r = 2·RR' / (2 + RR')`, so `RR' = 0.67`
gives `r ≈ 0.502` and `RR' = 2.0` gives `r = 1.0`. Verified algebraically on
the endpoints; no error was found in the mapping itself. The slope of the
harmonic level against the fundamental level has **not** been measured, so the
`RR'` dynamic behaviour is not claimed as validated.

### Calibration K

`K` is computed numerically once per parameter change: the whole loop runs
offline on an 80 Hz tone at −20 dBFS for 2048 frames (512 frames of settling
discarded), and `K` is set so the harmonic arm at 0 dB has the RMS of the
removed fundamental. Clamped to [0.01, 100], with a fallback to 1 when the
measurement is not finite. It uses the same `C_r` as the audio path, so the
curve change above is reflected in the calibration.

## Controls

| Control | Range | Default | Mapping |
| --- | --- | --- | --- |
| Freq | 32..256 Hz | 100 Hz | split frequency; also `f1 = max(20, Freq/3)` and `f3 = Freq` |
| Harmonics | −24..+6 dB | −8 dB | level of the residual arm, smoothed 20 ms |
| Decay | 0.15..0.6 | 0.3 | feedback gain `g` of the NLD loop |
| Dynamics | 0.67..2.0 | 1.34 | `RR'`, `r = 2·RR'/(2 + RR')` |

Response curve and original-bass level are fixed internally (`g_o = 0 dB`);
they are not exposed as controls. Values are validated again in
`Processor::configure`, so out-of-range input is clamped rather than trusted.

Smoothing: `C` passes through two one-pole stages (1.5 ms then 6 ms), the
Harmonics fader uses 20 ms and Freq/Decay/Dynamics 25 ms.

## Sample rates, latency and cost

- Supported rates: 44.1 kHz to 96 kHz; every constant is expressed in Hz or ms.
- Latency: **1 ms (48 samples at 48 kHz)** with the peak protector enabled,
  `ceil(0.001·fs)` samples in general; **0 samples** when disabled.
- Memory: roughly 12 kB per instance; no heap use in `process()`.
- CPU: two SVF pairs for the split, three SVFs (mid, feedback, harmonic low
  pass), four biquads for the elliptic high pass and one look-ahead limiter
  update per frame; coefficients tick once per 32 frames.

## Real time contract

- No allocation, locks, logging or syscalls in `Processor::process`.
- Parameters travel through atomics plus a revision counter; the audio thread
  smooths every parameter per sample.
- All filter state is `double`; denormals are flushed and any non-finite sample
  resets the section that produced it (detected through the exponent bits
  because the project compiles with `-ffast-math`).
- Any block size from 1 to 4096 frames gives the same output within `1e-6`.

## Android integration

| Layer | Location |
| --- | --- |
| DSP core | `app/src/main/cpp/libjamesdsp-wrapper/fgsbass/` |
| JNI | `JamesDspWrapper.cpp`: `setFgsBass(jlong, jboolean, jfloat ×4)`, applied before `dsp->process*` |
| Wrapper state | `JamesDspWrapper.h`, `fgsbass::Processor* fgsbass`, owned per instance |
| Kotlin bridge | `interop/JamesDspWrapper.kt` (`external fun setFgsBass`) |
| Engines | `JamesDspBaseEngine.kt` (reads the namespace), `JamesDspLocalEngine.kt` (JNI), `JamesDspRemoteEngine.kt` (`supportsFgsBass = false`) |
| Preferences | `res/xml/dsp_fgsbass_preferences.xml`, keys in `res/values/keys.xml` |
| Defaults | `utils/Constants.kt`, kept in sync with the XML `defaultValue`s |

## Tests

```sh
tools/fgsbass-tests/run.sh
```

Compiles the module and one test file with the host compiler (seconds, no
Gradle, no NDK). Last local run before this revision: all checks green; the
updated assertions below have **not** been compiled or executed yet.

| Check | Status |
| --- | --- |
| LR4 `LOW + HIGH` flat within ±0.05 dB, 20 Hz..1 kHz | implemented, passed previously |
| `C(1) = 1`, `C(0) = 4.61584`, `C(16) = 0.96494`, `C(∞) = 0.96254` | added, not yet run |
| `C` monotone on `u ∈ [0, 2000]`, continuous in `r`, flat at `r = 1`, `C(0)` at `r = 0.5` | added, not yet run |
| Elliptic stopband ≤ −42.5 dB at `f3`, passband ≥ −0.8 dB at `2·f3` and ≥ −0.2 dB at `4·f3`, at 44.1/48/96 kHz | added, not yet run |
| Block size invariance (1, 3, 32, 257, 4096) | implemented, passed previously |
| Silence, full-scale noise: finite, no denormals, peak ≤ −0.5 dBFS | implemented, passed previously |
| Out-of-phase bass (`L = −R`) rejection ≥ 30 dB | implemented, passed previously |
| Harmonic spacing 2nd..4th within 12 dB, 5th ≥ 12 dB lower | **pending** |
| `RR'` dynamic slope ±10 % between −50 and −6 dBFS | **pending**: not measured |
| Zero allocation inside `process()` | **pending**: needs an allocation hook |
| Measured latency equals reported 1 ms | **pending**: needs an impulse measurement |
| No discontinuity when a control changes | **pending** |

## GitHub Actions

`.github/workflows/build.yml` (`FGSBass`) is unchanged by this revision: pushes
run `validate` + `dsp-tests`, the APK is built only from
**Actions → FGSBass → Run workflow** with an explicit variant and ABI.

## Open items

1. Curve family for ratios other than 0.7649: engineering interpolation, since
   the published table is unavailable.
2. The host suite does not yet cover harmonic spacing, the `RR'` slope, the
   allocation hook, latency and click-freedom; the new curve and filter
   assertions still need a real run in Actions.
3. The Android build, the JNI path on a device and the UI have not been run in
   this environment.
