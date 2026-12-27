# ModicumFM stability

Which parts of ModicumFM can run away (output growing without limit, or turning into NaN), under what
conditions, and what is planned about it. Reviewed 2026-12-27 at `ed9ae30`. The open work is in
[MILESTONES.md](MILESTONES.md), section "Stability".

## Summary

- **Fixed: the low-pass could run away.** Closing the cutoff quickly made a loud burst, and moving it fast and deep could reach NaN. Both are gone with the filter that replaced it on 2026-12-27.
- No other runaway was found.
- A NaN, if one ever arose, would stay until the host reactivates the plugin.

"Unstable" here means a pole outside the unit circle, a feedback loop with gain above 1, or state that
grows although every fixed setting is stable. "Measured" means the project's own source was compiled and run;
"by reading" means it was not.

## The low-pass while its cutoff moves (fixed)

Until 2026-12-27 `src/Module/ButterLow4.hpp` was two direct-form biquads. At any fixed cutoff a control can reach they
were stable; the trouble was what their state meant. It held past outputs, so a new cutoff read it as something else:

- **Closing the cutoff quickly** turned it into a large, slow ramp, and the DC blocker turned that into a long offset.
- **Moving the cutoff fast and deep**, over and over, pumped energy in until the output was NaN. Every fixed setting was
  stable, so checking the poles couldn't show it.

Nothing in ModicumFM puts an LFO on the cutoff, so the runaway was shown by sweeping the engine's cutoff parameter. Host
automation, pressure or timbre would have to move that fast to cause it. The burst needed only a quick close.

A 20 Hz lower limit on the cutoff shortened the burst and ended the long offsets, but didn't stop the runaway.

### The replacement

`ButterLow4` is now two state-variable stages, whose state is each stage's own band-pass and low-pass value. At a fixed
cutoff it sounds the same: its response matches the biquads' to within `float` rounding. While the cutoff moves fast at high
resonance it sounds different, usually quieter. It costs about 1 ns more per sample per channel. The 20 Hz limit stays, a
NaN cutoff becomes 20 Hz, and the knob's range is unchanged, so its bottom 1.5 octaves sound the same.

Measured through the whole voice at 48 and 192 kHz, moving the engine's cutoff parameter. "Fast sweeps" are 16 to 128 Hz, 4
and 8 octaves deep, at Q 2, 5 and 20:

| Closing, worst case at Q 20, as a multiple of the note | 0.9.5's filter | With a 20 Hz floor | Now |
|---|---|---|---|
| Knob, one step | 20.7 | 19.4 | 1.13 |
| Knob, over 100 ms | 13.1 | 8.6 | 1.47 |
| Cutoff to -14 in 10 ms | 19.2 | 12.7 | 1.04 |
| Knob, one step: left after 1 s | 17.0 | 1.3 | 0.04 |
| Fast sweeps that reached NaN, of 144 | 13 | 13 | 0 |

The old filter's figures are limited by the output clipping.

`test/pm_lpf_test.cpp` checks all of this, and fails on both older versions.

## The chorus feedback loop

Feedback goes up to 0.99 round a 4 kHz low-pass and a modulated delay line. The delay's interpolator never exceeds a
gain of 1 for a fixed delay (measured: 1.000000). A moving delay can break that rule, so the loop was run for 30 s at
feedback 0.99, delays of 5 and 30 ms, and modulation from 0.3 to 1000 Hz: it peaked at 5.3 for full-scale noise and died
away every time. The run used the same delay line and filter classes, from PolygraphModularUnified's copy.

## NaN stays in the output stage

`src/Module/FinalModule.cpp` has a DC blocker (stable, pole about 10 Hz) and a limiter. The limiter bounds
large values, but NaN passes through it. The DC blocker comes first and keeps what it is given: an infinity turns
into NaN there one sample later, and a NaN never leaves. The module has
no reset procedure. One bad voice therefore silences or corrupts the whole instrument until the host
deactivates and reactivates the plugin, which rebuilds the voices. By reading; with the new
low-pass, no setting was found that produces a NaN here.

## Every recursive part

| Part | Verdict | Why |
|---|---|---|
| Low-pass (`LPFilterModule`) | Stable since 2026-12-27 | See above |
| Chorus feedback | Stable | See above |
| FM operator feedback | Bounded | Feeds a bounded waveform's phase |
| Final DC blocker and limiter | Stable, but keeps NaN | See above |
| Slew limiters | Stable | Bounded steps toward the target. With glide off a NaN is stored, and stays if glide is then turned on (by reading) |

## Fixes proposed

1. `FinalModule`: treat a non-finite input as 0 and clear the DC blocker's state; add a reset procedure that clears it too.
2. `SlewModule`: with glide off, don't store a non-finite input.

## Unit tests proposed

1. Chorus: feedback 0.99, delays 5 and 30 ms, modulation 0.3 to 1000 Hz, dies away after the input stops.
2. Operator feedback at maximum on all operators stays within a fixed bound.
3. Non-finite input: feed `FinalModule` NaN and infinity, then a sine; the output is finite throughout and the sine comes back.

## Limits of this review

- Sweeps sample the settings; they don't prove every combination safe.
- The builds were Apple clang on arm64. Rounding, and so the exact notes that fail, can differ with another
  compiler, with fused multiply-add, or on x86.
- The FM operators were checked by reading.
