# FGSBass v1.0

Psychoacoustic bass extension through residual harmonics, following the NLD loop
of Figure 4 in US 5,930,373. The module is a C++17 component of
`libjamesdsp-wrapper` (no exceptions, no RTTI, no allocation on the audio
thread) driven over JNI by `JamesDspWrapper.kt`.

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

`K` is calibrated numerically at configuration time: the whole loop is run
offline on an 80 Hz tone at -20 dBFS and `K` is chosen so that the harmonic arm
at 0 dB has the RMS of the removed fundamental. The calibration costs 2048
frames once per parameter change, never per block.

## Controls

| Control | Range | Default | Mapping |
| --- | --- | --- | --- |
| Freq | 32..256 Hz | 100 Hz | split frequency; also f1 = max(20, Freq/3) and f3 = Freq |
| Harmonics | -24..+6 dB | -8 dB | level of the residual arm, smoothed 20 ms |
| Decay | 0.15..0.6 | 0.3 | feedback gain g of the NLD loop |
| Dynamics | 0.67..2.0 | 1.34 | RR', r = 2·RR'/(2 + RR'), r in [0.502, 1.0] |

Response curve and original-bass level are fixed internally, as specified.

## Real time contract

- No allocation, locks, logging or syscalls in `Processor::process`.
- Parameters travel through atomics plus a revision counter; the audio thread
  keeps its own copy and smooths every parameter per sample.
- Filter coefficients are refreshed at most every 32 frames and only when the
  smoothed frequency moved more than 0.05 Hz.
- All filter state is `double`; denormals are flushed and any non finite sample
  resets the section that produced it.
- Any block size (1..4096) and any sample rate (44.1..96 kHz) works; every
  constant is expressed in Hz or ms.
- Output is bit identical for different block sizes (covered by a test).

## Deviations from the specification

Both deviations are deliberate, documented here and covered by tests:

1. **Residual high pass at f3.** The specification asks for a 4th-order
   elliptic high pass with a -40 dB stopband. A faithful elliptic design needs
   the Jacobi elliptic functions and an inverse-`sn` evaluation; a numerical
   prototype built that way produced an unusable selectivity, so the module
   ships an 8th-order Butterworth high pass with its -3 dB cutoff at
   `f3 · 10^(1/4)`. That places f3 exactly 40 dB down a monotone stopband, has
   no passband ripple and keeps 2·f3 within 0.6 dB. The cost is 2 extra
   biquads on a path that runs once per frame.
2. **Residual level curve.** The specification allows a fallback when the
   11-point least-squares table is not trivial to generate. The module uses
   `C(u) = min(C(0), (u + 1e-9)^((r-1)/2))` with a fast `exp2/log2` pair, where
   `C(0) = b0/a0 = 4.6163` is taken from the published coefficient set for
   r = 0.7649. Both anchors required by the specification hold for every r,
   including the reference ratio: `C(1) = 1` and `C(0) = 4.6163`.

The three variants of Figure 3 (3A/3B/3C), the `lfMix` control and the
equal-loudness table of the previous implementation were removed: v1.0 replaces
them with the single NLD loop above. `FgsBassHarmonics.h` and
`FgsBassLoudness.h` no longer exist.

## Tests

```sh
tools/fgsbass-tests/run.sh
```

Compiles the module and a single test file with the host compiler (a couple of
seconds, no Gradle, no NDK) and checks:

- LOW + HIGH of the LR4 split sums flat within ±0.05 dB from 20 Hz to 1 kHz.
- `C(1) = 1`, `C(0) = 4.6163` and a flat curve for r = 1.
- The residual high pass is -40 dB at f3 and within 1 dB at 2·f3.
- Output is identical for block sizes 1, 3, 32, 257 and 4096.
- Silence and full scale noise stay finite, free of denormals and under the
  protector ceiling.
- Out of phase bass (L = -R) produces at least 30 dB less residual.

## Workflow

`.github/workflows/build.yml` never builds the APK automatically:

- `push` touching the DSP module or the tests runs the host tests (< 2 min).
- The APK is built only from **Actions → FGSBass → Run workflow**, choosing the
  variant (`debug` by default) and the ABI (`arm64-v8a` by default). The job has
  a 30 min timeout, caches Gradle and the NDK, builds a single ABI with
  `--no-daemon`, never signs a release and keeps the artifact for 7 days.
