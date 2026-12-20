# std::radio

Module file `stdlib/std/radio.mla`

Software-defined radio receive-chain primitives adapted from mlavaisala. The
module accepts complex baseband samples from a receiver, file or synthetic
signal. It uses separate `ptr<f32>` buffers for in-phase (I) and quadrature (Q)
samples. Frequencies and sample rates are expressed in Hz and counts refer to
complex samples.

## Demodulation and I/Q operations

- `convert_u8_iq(raw, sample_count, out_i, out_q)` converts interleaved unsigned
  8-bit I/Q to floats in the range [-1, 1]. The input contains twice as many
  bytes as complex samples.
- `block_power(in_i, in_q, count) -> f64` returns the mean squared magnitude.
- `power_db(ratio) -> f64` converts a power ratio to decibels with a -200 dB floor.
- `nco::new(rate_hz, frequency_hz)` creates a numerically controlled oscillator.
  `mix(i, q, count)` shifts the frequency in place by `-frequency_hz`.
  `set_frequency(frequency_hz)` retunes while preserving oscillator phase.
- `fm_demodulator::new(rate_hz)` creates a quadrature FM discriminator.
  `process(i, q, count, out)` returns instantaneous frequency in Hz, including
  any carrier offset. The initial reference sample is I=1, Q=0. The previous
  sample is retained across blocks. Unaliased frequency lies within half the
  sample rate.
- `am_demodulate(i, q, count, out)` returns the envelope magnitude of each
  sample, including the DC carrier amplitude.

```mla
mod std::radio;
use std::radio::*;

fn main() -> i32 {
    var i: fixedarray<f32, 4> = { 1.0f, 0.0f, -1.0f, 0.0f };
    var q: fixedarray<f32, 4> = { 0.0f, 1.0f, 0.0f, -1.0f };
    var out: fixedarray<f32, 4>;
    var fm: fm_demodulator = fm_demodulator::new(48000.0);
    unsafe {
        fm.process(&mut i[0], &mut q[0], 4, &mut out[0]);
        let frequency: f32 = out[1];
        println!("frequency = {} Hz", frequency);
        am_demodulate(&mut i[0], &mut q[0], 4, &mut out[0]);
        let amplitude: f32 = out[1];
        println!("amplitude = {}", amplitude);
    }
    return 0;
}
```

## Channel filtering

- `design_lowpass(coeffs, taps, cutoff)` designs a unity-gain Blackman-windowed
  sinc low-pass FIR. Supply at least three taps and a normalized cutoff in
  (0, 0.5).
- `fir_decimator::new(taps, factor, rate_hz, cutoff_hz) -> result<fir_decimator, str8>`
  creates a complex FIR filter with integer decimation. `process(i, q, count,
  out_i, out_q) -> i64` returns the output sample count. Each output buffer needs
  capacity for `count / factor + 1` samples. Filter history and decimation phase
  persist across calls.
- `biquad::lowpass(rate_hz, cutoff_hz)` and
  `biquad::highpass(rate_hz, cutoff_hz)` create second-order Butterworth filters.
  `process(samples, count)` filters real-valued samples in place. Use positive
  finite sample rates and cutoff frequencies between zero and Nyquist.

## Spectrum and carrier search

- `fft_in_place(re, im, n)` performs an unnormalized forward radix-2 FFT on
  parallel real and imaginary arrays. `n` must be a positive power of two.
- `carrier_search::new(size, frames_needed) -> result<carrier_search, str8>`
  allocates a Hann-windowed FFT accumulator. The FFT size must be a power of
  two, at least 16, and the frame count must be positive.
- `feed(i, q, count)` accumulates complete frames until `ready()` is true.
  Partial frames persist across calls. `reset()` starts a fresh accumulation.
- `analyze(rate_hz, center_hz, span_hz, dc_exclude_hz, min_snr_db) -> carrier_estimate`
  searches the span from `center_hz - span_hz` to `center_hz + span_hz`, relative
  to the tuned frequency. It excludes bins within the specified DC interval.
  The result contains `found`, `offset_hz`, `snr_db` (peak-to-median bin power),
  and `noise_density` (estimated power per Hz). At least eight eligible bins
  are required for noise estimation.

## Buffer and workspace lifetime

Provide valid, nonoverlapping I/Q and output buffers, each large enough for the
specified operation. Sample processing is allocation-free. The FIR and carrier
search constructors allocate zero-initialized workspaces and return an error
on invalid parameters or allocation failure. Each successful workspace has a
single owner. Pass it by reference, and call its `release()` method when done.
