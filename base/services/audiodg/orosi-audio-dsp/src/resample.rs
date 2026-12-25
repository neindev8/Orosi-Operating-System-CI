// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Conversion between sample rates
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! A windowed-sinc filter bank (Blackman-Harris window). The position is kept as an exact fraction, so there is no drift.
//! The work for each output frame is fixed when the converter is made.

use crate::{zeroed, Refused, MAX_CHANNELS};
use alloc::vec::Vec;
use core::f64::consts::PI;

const ZERO_CROSSINGS: usize = 32;
const PHASES: usize = 256;
/// Values that are summed side by side, so that the compiler can use vector instructions.
const LANES: usize = 8;
/// Largest ratio when the rate goes down, because the filter grows with it. Upwards the work is always the same.
pub const MAX_RATIO: u32 = 48;

pub struct Resampler {
    channels: usize,
    taps: usize,
    /// PHASES + 1 rows of `taps` weights
    bank: Vec<f32>,
    /// for each channel the last `taps` samples, stored twice so that a window is always contiguous
    history: Vec<f32>,
    /// weights for the present position
    weights: Vec<f32>,
    head: usize,
    half: usize,
    /// output rate and input rate without their common divisor
    out_rate: u32,
    in_rate: u32,
    /// position between two input frames, in units of 1 / out_rate
    frac: u32,
    /// input frames to take before the next output frame
    need: u32,
}

impl Resampler {
    /// `Unsupported` for a rate of 0, a ratio above the limit or a bad channel count.
    pub fn new(in_rate: u32, out_rate: u32, channels: usize) -> Result<Self, Refused> {
        if in_rate == 0 || out_rate == 0 || !(1..=MAX_CHANNELS).contains(&channels) || in_rate > out_rate.saturating_mul(MAX_RATIO) {
            return Err(Refused::Unsupported);
        }
        let g = gcd(in_rate, out_rate);
        let (i, o) = (in_rate / g, out_rate / g);
        // when the rate goes down, the filter gets longer and cuts lower, so that nothing folds back
        let stretch = (f64::from(i) / f64::from(o)).max(1.0);
        let half = (ZERO_CROSSINGS as f64 * stretch) as usize + 1;
        let taps = (2 * half).next_multiple_of(LANES);
        let mut bank: Vec<f32> = zeroed((PHASES + 1) * taps)?;
        for (p, row) in bank.chunks_exact_mut(taps).enumerate() {
            let shift = p as f64 / PHASES as f64;
            let w = |t: usize| kernel((t as f64 - (half as f64 - 1.0) - shift) / stretch);
            let sum: f64 = (0..taps).map(w).sum();
            row.iter_mut().enumerate().for_each(|(t, v)| *v = (w(t) / sum) as f32);
        }
        Ok(Self { channels, taps, bank, history: zeroed(2 * taps * channels)?, weights: zeroed(taps)?, head: 0, half, out_rate: o, in_rate: i, frac: 0, need: 1 })
    }

    /// Memory this converter holds. The table grows with the ratio when the rate goes down, up to 3 MB.
    pub fn bytes(&self) -> usize {
        size_of::<f32>() * (self.bank.capacity() + self.history.capacity() + self.weights.capacity())
    }

    /// At least the input frames that go into each output frame.
    pub fn most_taps(in_rate: u32, out_rate: u32) -> u64 {
        let half = in_rate.max(out_rate).saturating_mul(ZERO_CROSSINGS as u32).div_ceil(out_rate.max(1)).saturating_add(1);
        // rounded up to whole lanes
        u64::from(half.saturating_mul(2).saturating_add(LANES as u32 - 1) & !(LANES as u32 - 1))
    }

    /// At least the memory that a converter for these rates will hold.
    pub fn most_bytes(in_rate: u32, out_rate: u32, channels: usize) -> u64 {
        let taps = Self::most_taps(in_rate, out_rate);
        let rows = (channels as u64).saturating_mul(2).saturating_add(PHASES as u64 + 2);
        taps.saturating_mul(rows).saturating_mul(size_of::<f32>() as u64)
    }

    /// Input frames by which the output is late.
    pub fn delay_frames(&self) -> usize {
        self.taps - self.half
    }

    /// Input frames that must be given to get `out` output frames now.
    pub fn input_needed(&self, out: usize) -> usize {
        if out == 0 {
            return 0;
        }
        let later = (u64::from(self.frac) + (out as u64 - 1) * u64::from(self.in_rate)) / u64::from(self.out_rate);
        (u64::from(self.need) + later) as usize
    }

    /// Forgets old sound, for example after a reset of the stream.
    pub fn clear(&mut self) {
        self.history.fill(0.0);
        self.frac = 0;
        self.need = 1;
    }

    /// Returns input frames used and output frames made. Stops when either slice is used up.
    pub fn process(&mut self, src: &[f32], dst: &mut [f32]) -> (usize, usize) {
        let mut input = src.chunks_exact(self.channels);
        let (mut used, mut made) = (0, 0);
        for out in dst.chunks_exact_mut(self.channels) {
            while self.need > 0 {
                let Some(f) = input.next() else { return (used, made) };
                self.push(f);
                self.need -= 1;
                used += 1;
            }
            self.frame(out);
            made += 1;
            let next = u64::from(self.frac) + u64::from(self.in_rate);
            self.need = (next / u64::from(self.out_rate)) as u32;
            self.frac = (next % u64::from(self.out_rate)) as u32;
        }
        (used, made)
    }

    fn push(&mut self, f: &[f32]) {
        for (line, v) in self.history.chunks_exact_mut(2 * self.taps).zip(f) {
            line[self.head] = *v;
            line[self.head + self.taps] = *v;
        }
        self.head = (self.head + 1) % self.taps;
    }

    fn frame(&mut self, out: &mut [f32]) {
        let pos = u64::from(self.frac) * PHASES as u64;
        let phase = (pos / u64::from(self.out_rate)) as usize;
        let blend = (pos % u64::from(self.out_rate)) as f32 / self.out_rate as f32;
        let rows = &self.bank[phase * self.taps..(phase + 2) * self.taps];
        let (low, high) = rows.split_at(self.taps);
        for ((w, l), h) in self.weights.iter_mut().zip(low).zip(high) {
            *w = l + (h - l) * blend;
        }
        for (o, line) in out.iter_mut().zip(self.history.chunks_exact(2 * self.taps)) {
            *o = dot(&line[self.head..self.head + self.taps], &self.weights);
        }
    }
}

/// Both slices hold a multiple of LANES values.
fn dot(a: &[f32], b: &[f32]) -> f32 {
    let mut sum = [0.0f32; LANES];
    for (a, b) in a.chunks_exact(LANES).zip(b.chunks_exact(LANES)) {
        for i in 0..LANES {
            sum[i] += a[i] * b[i];
        }
    }
    sum.iter().sum()
}

fn gcd(mut a: u32, mut b: u32) -> u32 {
    while b != 0 {
        (a, b) = (b, a % b);
    }
    a
}

/// Sinc with its cut-off a little below half the rate, under the window.
fn kernel(x: f64) -> f64 {
    const CUTOFF: f64 = 0.92;
    let edge = ZERO_CROSSINGS as f64;
    if x <= -edge || x >= edge {
        return 0.0;
    }
    let s = if x == 0.0 { 1.0 } else { sin(PI * CUTOFF * x) / (PI * CUTOFF * x) };
    let t = PI * (x / edge + 1.0);
    let window = 0.35875 - 0.48829 * cos(t) + 0.14128 * cos(2.0 * t) - 0.01168 * cos(3.0 * t);
    s * window
}

fn cos(x: f64) -> f64 {
    sin(x + PI / 2.0)
}

/// core has no sine. Reduces to a quarter wave and sums the series, exact to about 1e-15 there.
fn sin(x: f64) -> f64 {
    let turns = x / PI;
    let k = (if turns < 0.0 { turns - 0.5 } else { turns + 0.5 }) as i64;
    let r = x - k as f64 * PI;
    let (mut term, mut sum) = (r, r);
    for n in 1..12 {
        let d = f64::from(2 * n * (2 * n + 1));
        term *= -r * r / d;
        sum += term;
    }
    if k % 2 == 0 { sum } else { -sum }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tone(rate: u32, freq: f64, frames: usize) -> Vec<f32> {
        (0..frames).map(|n| (0.5 * (2.0 * PI * freq * n as f64 / f64::from(rate)).sin()) as f32).collect()
    }

    /// Level of everything that is not the wanted tone, relative to it, in dB.
    fn noise_db(y: &[f32], rate: u32, freq: f64) -> (f64, f64) {
        let w = 2.0 * PI * freq / f64::from(rate);
        let n = y.len() as f64;
        // least squares for s * sin + c * cos, because the block does not hold a whole number of waves
        let (mut ys, mut yc, mut ss, mut cc, mut sc) = (0.0, 0.0, 0.0, 0.0, 0.0);
        for (i, v) in y.iter().enumerate() {
            let (p, q) = (w * i as f64).sin_cos();
            ys += f64::from(*v) * p;
            yc += f64::from(*v) * q;
            ss += p * p;
            cc += q * q;
            sc += p * q;
        }
        let det = ss * cc - sc * sc;
        let (s, c) = ((ys * cc - yc * sc) / det, (yc * ss - ys * sc) / det);
        let rest: f64 = y.iter().enumerate().map(|(i, v)| (f64::from(*v) - s * (w * i as f64).sin() - c * (w * i as f64).cos()).powi(2)).sum::<f64>() / n;
        let level = (s * s + c * c).sqrt();
        (level, 10.0 * (rest / (level * level / 2.0)).log10())
    }

    fn run(i: u32, o: u32, src: &[f32]) -> Vec<f32> {
        let mut r = Resampler::new(i, o, 1).unwrap();
        let mut dst = std::vec![0.0; (src.len() as u64 * u64::from(o) / u64::from(i)) as usize + 2];
        let (used, made) = r.process(src, &mut dst);
        assert_eq!(used, src.len());
        dst.truncate(made);
        dst
    }

    #[test]
    fn own_sine_matches() {
        for n in -4000..4000 {
            let x = f64::from(n) * 0.0137;
            assert!((sin(x) - x.sin()).abs() < 1e-12, "{x}");
        }
    }

    #[test]
    fn tones_keep_level_and_stay_clean() {
        for (i, o) in [(44100, 48000), (48000, 44100), (22050, 48000), (8000, 48000), (96000, 48000), (192000, 48000), (11025, 44100)] {
            for f in [100.0, 1000.0, 0.75 * f64::from(i.min(o)) / 2.0] {
                let y = run(i, o, &tone(i, f, i as usize / 2));
                let settled = &y[y.len() / 4..];
                let (level, noise) = noise_db(settled, o, f);
                std::println!("{i} to {o}, {f} Hz: level {level:.5}, noise {noise:.1} dB");
                assert!((level - 0.5).abs() < 0.001, "{i} to {o}, {f} Hz: level {level}");
                assert!(noise < -80.0, "{i} to {o}, {f} Hz: noise {noise} dB");
            }
        }
    }

    #[test]
    fn tones_the_output_cannot_hold_disappear() {
        let y = run(96000, 44100, &tone(96000, 30000.0, 48000));
        let top = y[2000..].iter().fold(0.0f32, |m, v| m.max(v.abs()));
        assert!(top < 0.0001, "{top}");
    }

    #[test]
    fn frame_counts_are_exact_over_a_long_time() {
        let mut r = Resampler::new(44100, 48000, 1).unwrap();
        let (src, mut dst) = ([0.0; 441], [0.0; 481]);
        let mut made = 0;
        for _ in 0..6000 {
            let (used, m) = r.process(&src, &mut dst);
            assert_eq!(used, 441);
            made += m;
        }
        assert_eq!(made, 480 * 6000);
    }

    #[test]
    fn block_size_does_not_change_the_result() {
        let src = tone(44100, 997.0, 5000);
        let whole = run(44100, 48000, &src);
        let mut r = Resampler::new(44100, 48000, 1).unwrap();
        let (mut out, mut at, mut size) = (Vec::new(), 0, 1);
        while at < src.len() {
            let mut d = [0.0; 37];
            let (used, made) = r.process(&src[at..(at + size).min(src.len())], &mut d);
            at += used;
            out.extend_from_slice(&d[..made]);
            size = size % 61 + 1;
        }
        assert_eq!(out[..], whole[..out.len()]);
        assert!(whole.len() - out.len() <= 1);
    }

    #[test]
    fn asked_input_is_exactly_enough() {
        for (i, o) in [(44100, 48000), (48000, 44100), (8000, 384000), (384000, 8000), (100, 48000), (100, 384000), (48000, 48000)] {
            let mut r = Resampler::new(i, o, 2).unwrap();
            for out in [1usize, 480, 7, 0, 441, 3] {
                let need = r.input_needed(out);
                let mut d = std::vec![0.0; out * 2];
                assert_eq!(r.process(&std::vec![0.1; need * 2], &mut d), (need, out), "{i} to {o}, {out}");
            }
        }
    }

    #[test]
    fn channels_stay_apart() {
        let mut r = Resampler::new(44100, 48000, 2).unwrap();
        let src: Vec<f32> = tone(44100, 500.0, 2000).iter().flat_map(|v| [*v, 0.0]).collect();
        let mut d = std::vec![0.0; 4400];
        let (_, made) = r.process(&src, &mut d);
        assert!(d[..made * 2].chunks(2).all(|f| f[1] == 0.0));
        assert!(d[..made * 2].chunks(2).any(|f| f[0] > 0.4));
    }

    #[test]
    fn bad_rates_are_refused() {
        for (i, o, c) in [(0, 48000, 2), (48000, 0, 2), (48001, 1000, 2), (48000, 48000, 0), (48000, 48000, 9), (u32::MAX, 1, 1)] {
            assert!(Resampler::new(i, o, c).is_err(), "{i} {o} {c}");
        }
    }
}
