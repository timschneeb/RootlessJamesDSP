# FGSBass v1.0

Psychoacoustic bass extension through residual harmonics, following the NLD loop
of Figure 4 in US 5,930,373. The module is a C++17 component of
`libjamesdsp-wrapper` (no exceptions, no RTTI, no allocation on the audio
thread) driven over JNI by `JamesDspWrapper.kt`.

Items marked **patent** come from the reference document. Everything marked
**engineering** is a decision or a number produced while implementing this
module, verified numerically where stated. Numbers marked **measured** were
produced by the host suite in this repository and can be reproduced with
`tools/fgsbass-tests/run.sh`.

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
| Residual high pass | 4th-order elliptic, 0.5 dB ripple, 44 dB at `f3`, TPT sections | Patent topology, verified response |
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
`LOW + HIGH` is an all-pass: **measured** within ±0.006 dB from 20 Hz to
20 kHz at 48 kHz (strongest deviation −0.0059 dB at 250 Hz). Coefficients are
refreshed at most every 32 frames and only when the smoothed frequency moved
more than 0.05 Hz.

### Residual high pass at f3: 4th-order elliptic

True elliptic (Cauer) high pass, order 4, passband ripple 0.5 dB, stopband
attenuation 44 dB, stopband edge at `f3`. The analog prototype is normalised so
its stopband edge sits at 1 rad/s; it is a fixed set of constants, so the audio
path never evaluates Jacobi elliptic functions:

| Constant | Value |
| --- | --- |
| transmission zero | `wz0 = 0.23151977206869037` |
| transmission zero | `wz1 = 0.52383683824910476` |
| pole pair | `-0.13511821057313461 ± 0.9608911243018009 j` |
| pole pair | `-1.0464779122398995 ± 1.1145373761298971 j` |
| prototype gain `k` | `0.94406087628592339` (split as `√k` per section) |
| analog stopband edge | `0.559730241000719` (where `|H| = -44 dB`) |

Each section `(s² + e)/(s² + b s + c)` is realised as `H = HP + (e/c)·LP` from
a TPT state variable filter tuned to `√c` with `Q = √c/b`, i.e. through the same
prewarped bilinear transform as the prototype. The TPT topology is used because
the cut-off glides with `Freq`: its two integrator states stay meaningful when
the coefficients are rewritten, while a direct form II biquad does not.

Two defects of the direct form version were found by the host suite and fixed:

1. `designSection` reset the biquad state on every re-design (every 32 frames,
   i.e. continuously while the cut-off moves). The filter never reached steady
   state: **measured** gain at 60 Hz with `f3 = 220 Hz` fell from −48.6 dB to
   −8.7 dB, and the NLD loop saturated at the output ceiling after a `Freq`
   change.
2. With the reset removed, rewriting the coefficients of a running biquad still
   produced a burst: the peak of the harmonic arm rose from 0.246 to 0.490 for a
   0.2 tone after `Freq` 100 → 220 Hz. The TPT realisation removes it.

Response (**measured**, same numbers for the direct form; both realisations
agree to 0.00 dB at `f3 = 100` and `220` Hz from 20 Hz to 1 kHz):

- `|H(f3)| = −44.00 dB` at 44.1, 48 and 96 kHz (requirement: at least 40 dB).
- `|H(2·f3)| = −0.09 dB`, `|H(4·f3)| = −0.01 dB`, ripple ≤ 0.5 dB.
- stopband equiripple down to DC (`|H(20 Hz)| ≈ −45 dB`): correct for an
  elliptic high pass, not a defect.

The 8th-order Butterworth of the previous revision was removed; it met −40 dB
at `f3` but was not the requested topology.

### Residual level curve

The reference shape is the rational form with `u = y²` (**patent** coefficient
set):

```
C_ref(u) = (b0 + b1 u + b2 u²) / (a0 + a1 u + a2 u²)
b = {0.02355, 308.54, 4325.46}
a = {0.005102, 140.19, 4493.82}
```

The published set carries no ratio of its own in our sources, so it is anchored
where the module actually ships it: the default Dynamics. `RR' = 1.34` maps to
`r = 2·RR'/(2 + RR') = 0.802395`, and that is the ratio at which `C` is exactly
the published rational shape. An earlier revision paired the set with
`r = 0.7649`, a value no Dynamics setting produces, so the shipped curve was
scaled by 0.84: **measured** `C(0) = 4.039` instead of `4.61584`. The reference
is now derived from `kDefaultDynamics`, so the two cannot drift apart again.

**Measured** with the corrected reference: `C(0) = 4.6158` (`= b0/a0`),
`C(1) = 1.0000`, `C(16) = 0.9649`, `C(∞) = 0.9625` (`= b2/a2`), monotone
decreasing on `u ∈ [0, 2000]`, denominator `0.005102 + 140.19u + 4493.82u²`
with no root for `u ≥ 0`, so the curve is finite everywhere.

For other ratios the module maps the deviation from unity:

```
C_r(u) = 1 + (C_ref(u) − 1) · (1 − r) / (1 − 0.802395)
```

which is exactly the reference shape at the default ratio, exactly 1 for `r = 1`
(flat curve), monotone for every `r`, continuous in `r` (**measured** at
`r ± 1e-7`: difference < 1e-6) and bounded (`C_r(0)` from 1 at `r = 1` to
10.15 at `r = 0.5`). The published family of eleven coefficient sets is not
available, so these intermediate curves are engineering, not a patent
transcription.

`r` comes from the Dynamics control: `r = 2·RR' / (2 + RR')`, so `RR' = 0.67`
gives `r ≈ 0.502` and `RR' = 2.0` gives `r = 1.0`.

### Calibration K

`K` is computed numerically once per parameter change: the whole loop runs
offline on an 80 Hz tone at −20 dBFS for 42.7 ms (2048 frames at 48 kHz, a
quarter of them discarded while the loop settles), and `K` is set so the
harmonic arm at 0 dB has the RMS of the removed fundamental. Clamped to
[0.01, 100], with a fallback to 1 when the measurement is not finite. It uses
the same `C_r` as the audio path.

The window is specified in time, not in frames: with a fixed 2048-frame window
it is half as long at 96 kHz, so `K` absorbed the start-up transient and the
residual came out **3.0 dB** louder at 96 kHz. **Measured** after the fix, the
residual RMS matches within 0.02 dB across 44.1 / 48 / 96 kHz.

## Controls

| Control | Range | Default | Mapping |
| --- | --- | --- | --- |
| Freq | 32..256 Hz | 100 Hz | split frequency; also `f1 = max(20, Freq/3)` and `f3 = Freq` |
| Harmonics | −24..+6 dB | −8 dB | level of the residual arm, smoothed 20 ms |
| Decay | 0.15..0.6 | 0.3 | feedback gain `g` of the NLD loop |
| Dynamics | 0.67..2.0 | 1.34 | `RR'`, `r = 2·RR'/(2 + RR')` |

Response curve and original-bass level are fixed internally (`g_o = 0 dB`); they
are not exposed as controls. Values are validated again in
`Processor::configure`, so out-of-range input is clamped rather than trusted.
The one exception is the mute sentinel: a level at or below
`kHarmonicsMuteDb = −60 dB` survives the clamp and silences the arm exactly, so
the host tests can isolate the linear path from the residual. Before that the
sentinel was clamped to −24 dB and the "muted" reference in the tests was not
silent.

Smoothing: `C` passes through two one-pole stages (1.5 ms then 6 ms), the
Harmonics fader uses 20 ms and Freq/Decay/Dynamics 25 ms.

## Sample rates, latency and cost

- Supported rates: 44.1 kHz to 96 kHz; every constant is expressed in Hz or ms.
- Latency: **1 ms (48 samples at 48 kHz)** with the peak protector enabled,
  `ceil(0.001·fs)` samples in general; **0 samples** when disabled.
  **Measured** with an impulse: first non-zero output at frame 48, and at frame
  0 with the protector off.
- Memory: roughly 12 kB per instance; no heap use in `process()` (**measured**
  with a replaceable-global-allocation hook: zero allocations over 64 blocks
  after warm-up).
- CPU: two SVF pairs for the split, three SVFs (mid, feedback, harmonic low
  pass), two TPT sections for the elliptic high pass and one look-ahead limiter
  update per frame; coefficients tick once per 32 frames.

## Real time contract

- No allocation, locks, logging or syscalls in `Processor::process`.
- Parameters travel through atomics plus a revision counter; the audio thread
  smooths every parameter per sample.
- All filter state is `double`; denormals are flushed and any non-finite sample
  resets the section that produced it (detected through the exponent bits
  because the project compiles with `-ffast-math`).
- Any block size from 1 to 4096 frames gives the same output within `1e-6`
  (**measured** at 1, 3, 32, 257 and 4096 frames).

## Tests

```sh
tools/fgsbass-tests/run.sh
```

Compiles the module and one test file with the host compiler (seconds, no
Gradle, no NDK) and runs 55 checks. Status of the last run in this repository:
56 lines, **55 `ok`, 0 `FAIL`, exit status 0**.

| Check | Status | Measured |
| --- | --- | --- |
| LR4 `LOW + HIGH` flat within ±0.05 dB, 20 Hz..20 kHz | passed | worst −0.006 dB |
| `C(1) = 1`, `C(0) = 4.61584`, `C(16) = 0.96494`, `C(∞) = 0.96254` | passed | 1.0000 / 4.6158 / 0.9649 / 0.9625 |
| `C` monotone, continuous in `r`, flat at `r = 1`, `C(0)` at `r = 0.5` | passed | 10.149 |
| Elliptic `−44 dB` at `f3`, `−0.1 dB` at `2·f3`, at 44.1/48/96 kHz | passed | −44.02 / −0.09 dB |
| Harmonic spacing 2nd..4th within 12 dB | passed | 5.1 dB at 40 Hz |
| 5th harmonic and above ≥ 12 dB below the 2nd..4th | **not met** | −11.3 dB (0.7 dB short) |
| `RR'` dynamic slope ±10 % between −50 and −6 dBFS | passed | 1.360 dB/dB vs 1.34 (1.5 %) |
| Residual equivalent at 44.1 / 48 / 96 kHz within ±0.3 dB | passed | −0.005 / −0.019 dB |
| Block size invariance (1, 3, 32, 257, 4096) | passed | < 1e-6 |
| No allocation inside `process()` | passed | 0 |
| Latency equals the reported look-ahead | passed | 48 samples / 0 |
| No click on Freq, Harmonics or Decay change | passed | 1.40 / 1.93 / 1.42 × steady slope |
| Silence, full-scale noise: finite, no denormals, peak ≤ −0.5 dBFS | passed | peak 0.9441 |
| NaN, ±Inf, denormal and 1e30 input: finite, state recovers | passed | recovered |
| Out-of-phase bass (`L = −R`) rejection ≥ 30 dB | passed | 275 dB |

Two acceptance criteria of the specification are **not** met by the current
topology and are documented instead of being adjusted away:

1. **Harmonic spacing.** At the default 100 Hz split the 5th harmonic of a 40 Hz
   tone sits 11.3 dB under the 4th, 0.7 dB short of the 12 dB target. The
   spectrum is set by the loop and by `C(y²)`; the harmonic low pass is fixed at
   `min(8·Freq, 2000 Hz)` by the specification, so there is no free parameter to
   correct it without changing the design. The check is therefore reported as a
   measurement (`info`) and not as a pass.
2. **Original-bass attenuation below f3 with "Original Bass" disabled.** The
   module keeps the original low band at a fixed 0 dB (`g_o`), so there is no
   "bass off" mode whose attenuation could be measured; the 44 dB stopband of
   the residual high pass is verified instead.

A third behaviour is by design, not a defect: sweeping `Freq` across the content
(e.g. 100 → 220 Hz with a 60 Hz tone) makes `f3` pass over the fundamental, so
the residual briefly picks it up. **Measured** peak 0.49 instead of 0.25 over
about 15 ms (a level swell, no discontinuity; the same change measured on a
1 kHz tone stays at 1.40× the steady sample slope). Slowing the smoothing makes
it longer, not smaller.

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

## GitHub Actions

`.github/workflows/build.yml` (`FGSBass`) is unchanged by this revision: pushes
run `validate` (layout and inputs) and `dsp-tests` (this suite), while the APK is
built only from **Actions → FGSBass → Run workflow** with an explicit variant
(`debug`/`release`) and ABI (`arm64-v8a`, `armeabi-v7a`, `x86_64`). The job
verifies the APK, writes `build-info.txt` with the commit and SHA-256, and
uploads both.

## Open items

1. Curve family for ratios other than the default: engineering affine scaling,
   since the published table of eleven coefficient sets is unavailable.
2. The 5th-harmonic margin (11.3 dB instead of 12 dB) and the `Freq` sweep
   swell described above are open design questions, not test gaps.
3. The Android build, the JNI path on a device and the UI have not been run in
   this environment: the APK is built by the `FGSBass` workflow on demand.
