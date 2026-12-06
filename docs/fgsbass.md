# FGSBass v1.0

Psychoacoustic bass extension through residual harmonics, following the NLD loop
of Figure 4 in US 5,930,373. The module is a C++17 component of
`libjamesdsp-wrapper` (no exceptions, no RTTI, no allocation on the audio
thread) driven over JNI by `JamesDspWrapper.kt`.

Everything in this document marked **engineering** is a decision or a number
produced while implementing this module; only the items explicitly marked
**patent** come from the reference document. The coefficient sets of the
reference curve are quoted as published; no other formula here is claimed to be
a literal transcription of the patent.

## Signal flow

```
L,R ──► DC block (HPF 1st order, 5 Hz)
    ──► LR4 crossover @ Freq, two Butterworth 2nd-order TPT-SVF per branch
    ──► LOW_L, LOW_R, HIGH_L, HIGH_R

M   = (LOW_L + LOW_R) / 2
M  ──► HPF2 @ f1 = max(20 Hz, Freq / 3)

s[n]  = M[n] · (1 + fb[n-1])
y[n]  = HPF_4(f3 = Freq)(s[n])                  -40 dB at f3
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
| Residual high pass | 8th-order Butterworth, −40 dB at `f3` | **Deviation** from the elliptic 4th-order prototype, see below |
| Level curve | `C(u)` with `u = y²` | **Deviation** from the rational polynomial, see below |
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
frequency moved more than 0.05 Hz, which is what keeps a slider drag free of
zipper noise.

### Residual high pass at f3

The specification asks for a 4th-order elliptic high pass with ≥40 dB at `f3`.
An elliptic design needs the Jacobi elliptic functions and an inverse-`sn`
evaluation; the numerical prototype built that way produced an unusable
selectivity (`k ≈ 0.078` instead of ≈0.6, flat response at +21 dB), so it was
discarded. The shipped filter is an 8th-order Butterworth high pass whose
−3 dB cutoff sits at `f3 · 10^(1/4)` (**engineering**), which puts `f3` exactly
40 dB down a monotone stopband, has no passband ripple and keeps `2·f3` within
0.6 dB. The cost is 2 extra biquads on a path that runs once per frame. The
elliptic response remains an open item, not a claimed feature.

### Residual level curve

The specification gives `C(u) = (b0 + b1 u + b2 u²) / (a0 + a1 u + a2 u²)` with
`u = y²` and the coefficient sets for `r = 0.7649` (**patent**):

```
b = {0.02355, 308.54, 4325.46}
a = {0.005102, 140.19, 4493.82}
```

Those coefficients are used only to fix the two anchors: `C(0) = b0/a0 =
4.6163` and `C(1) = 1`. The rational form itself is not used because the
specification asks for a least-squares table over 11 ratios between 0.5 and 1.0
with ±0.5 dB accuracy, and that table is not published. The module therefore
uses the power law `C(u) = min(C(0), (u + 1e-9)^((r−1)/2))` (**engineering**),
evaluated with the fast `log2`/`exp2` pair, which reproduces both anchors for
every `r` and is monotone and finite on the whole range. Sections 3.4 and 3.5
of the specification are met in behaviour (anchors and monotonicity), not in
the exact formula.

`r` comes from the Dynamics control: `r = 2·RR' / (2 + RR')`, so `RR' = 0.67`
gives `r ≈ 0.502` and `RR' = 2.0` gives `r = 1.0` (a flat curve).

### Calibration K

`K` is computed numerically once per parameter change: the whole loop runs
offline on an 80 Hz tone at −20 dBFS for 2048 frames (512 frames of settling
discarded), and `K` is set so the harmonic arm at 0 dB has the RMS of the
removed fundamental. The result is clamped to [0.01, 100] and falls back to 1
if the measurement is not finite. The cost is 2048 frames on the control
thread, never on the audio thread.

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
Harmonics fader uses 20 ms and Freq/Decay/Dynamics 25 ms. Every control is
slewed per sample, so a slider jump cannot produce a click.

## Sample rates, latency and cost

- Supported rates: 44.1 kHz to 96 kHz. Every constant is expressed in Hz or ms;
  no coefficient list is hard-coded for 48 kHz.
- Latency: **1 ms (48 samples at 48 kHz)** while the peak protector is enabled,
  `ceil(0.001·fs)` samples in general; **0 samples** when it is disabled, which
  is a bit-exact pass-through. The protector is part of the module, so the
  module's real latency is the look-ahead length; it is not zero and is not
  reported as zero.
- The module is inserted before the libjamesdsp chain over JNI and its output
  then passes through the engine's own limiter (`JLimiterSetCoefficients`).
  The two stages are not redundant at the same point: the module ceiling is
  −0.5 dBFS and it protects the residual boost before the engine effects,
  while the engine limiter is user configurable. This is a deliberate
  engineering choice; see "Open items".
- Memory: one `Processor` instance is roughly 12 kB (the limiter owns 3 × 256
  doubles plus a 256-entry index queue); no heap use in `process()`.
- CPU: per frame, two SVF pairs for the split, one SVF for the mid high pass,
  one for the feedback high pass, one for the harmonic low pass, four biquads
  for the residual high pass and one look-ahead limiter update. All state is
  `double`; the coefficient tick runs once per 32 frames.

## Real time contract

- No allocation, locks, logging or syscalls in `Processor::process`.
- Parameters travel through atomics plus a revision counter; the audio thread
  keeps its own copy and smooths every parameter per sample.
- All filter state is `double`; denormals are flushed and any non-finite sample
  resets the section that produced it. Non-finite detection reads the IEEE-754
  exponent bits because the project compiles with `-ffast-math`.
- Any block size from 1 to 4096 frames gives the same output within `1e-6`.
- Channel counts above 2 are clamped; mono input is duplicated only for the
  peak protector decision, the residual stays mono.

## Android integration

| Layer | Location |
| --- | --- |
| DSP core | `app/src/main/cpp/libjamesdsp-wrapper/fgsbass/` |
| JNI | `JamesDspWrapper.cpp`: `setFgsBass(jlong, jboolean, jfloat ×4)`, applied before `dsp->process*` |
| Wrapper state | `JamesDspWrapper.h`, `fgsbass::Processor* fgsbass`, owned per instance |
| Kotlin bridge | `interop/JamesDspWrapper.kt` (`external fun setFgsBass`) |
| Engines | `JamesDspBaseEngine.kt` (reads the namespace), `JamesDspLocalEngine.kt` (calls JNI), `JamesDspRemoteEngine.kt` (`supportsFgsBass = false`: the system effect has no such stage) |
| Preferences | `res/xml/dsp_fgsbass_preferences.xml`, keys in `res/values/keys.xml`, texts in `strings.xml` |
| Defaults | `utils/Constants.kt`, kept in sync with the XML `defaultValue`s |

Preferences are read inside the `dsp_fgsbass` namespace only when the engine
supports FGSBass; sample-rate changes are forwarded with
`JamesDspWrapper_setSamplingRate` so the split never drifts. The processor is
created bypassed in `alloc()` and released in `free()`.

## Tests

```sh
tools/fgsbass-tests/run.sh
```

Compiles the module and one test file with the host compiler (a couple of
seconds, no Gradle, no NDK). Last local run: all checks green.

| Check | Status |
| --- | --- |
| LR4 `LOW + HIGH` flat within ±0.05 dB, 20 Hz..1 kHz | implemented, passing |
| `C(1) = 1`, `C(0) = 4.6163`, flat curve for `r = 1` | implemented, passing |
| Residual high pass −40 dB at `f3`, within 1 dB at `2·f3` | implemented, passing (−40.0 / −0.6 dB) |
| Block size invariance (1, 3, 32, 257, 4096) | implemented, passing (`≤1e-6`, not bit exact) |
| Silence, full-scale noise: finite, no denormals, peak ≤ −0.5 dBFS | implemented, passing |
| Out-of-phase bass (`L = −R`) rejection ≥ 30 dB | implemented, passing |
| Harmonic spacing 2nd..4th within 12 dB, 5th ≥ 12 dB lower | **pending**: needs an FFT test that was not run |
| `RR'` slope within ±10% | **pending**: needs a level sweep measurement |
| 44.1 / 48 / 96 kHz equivalence within ±0.3 dB | **pending**: suite runs at 48 kHz only |
| Zero allocation inside `process()` | **pending**: needs an allocation hook (code is allocation free by inspection) |
| Measured latency equals reported 1 ms | **pending**: needs an impulse measurement |
| No discontinuity when a control changes | **pending**: needs a spectral click test |

## GitHub Actions

`.github/workflows/build.yml` (`FGSBass`) never builds the APK automatically.

- `push` touching the DSP module, its Android integration or the tests runs
  `validate` (layout and inputs) and `dsp-tests` (`run.sh`, < 2 min).
- The APK is built only from **Actions → FGSBass → Run workflow**, choosing the
  variant (`debug` by default) and the ABI (`arm64-v8a` by default).
- The `apk` job needs both previous jobs, sets up JDK 17 and the Android SDK,
  caches Gradle and the NDK, builds with `--no-daemon` and
  `-Pandroid.injected.build.abi`, and runs `assembleRootlessFull<Debug|Release>`.
- After the build it verifies that an APK exists, writes `build-info.txt`
  (commit, ref, run URL, variant, ABI, size and SHA-256 per APK) into the job
  summary and uploads it inside the artifact. The Gradle log is uploaded only
  when the build fails.
- Permissions are `contents: read`, the timeout is 30 min for the build, and
  `concurrency` cancels a superseded run of the same ref.
- The workflow does not sign a release build beyond the project's own
  `signingConfigs.getByName("debug")`; no secret is used or required.

## Open items

1. Elliptic 4th-order residual high pass (see above): the shipped 8th-order
   Butterworth meets the −40 dB requirement but is not the requested topology.
2. Least-squares 11-point curve table: replaced by the power law documented
   above; the rational polynomial form of the specification is not used.
3. The host suite does not yet cover harmonic spacing, `RR'` slope, the three
   sample rates, allocation, latency and click-freedom; those are listed as
   pending instead of claimed.
4. The Android build, the JNI path on a device and the UI have not been run in
   this environment; the first `workflow_dispatch` run is the real check.
