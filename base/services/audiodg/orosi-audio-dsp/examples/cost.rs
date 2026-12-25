// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Measures the time of one 10 ms period on the build machine
// COPYRIGHT:   Copyright 2026 Leeway Open Software

use orosi_audio_dsp::{channels::Matrix, format::{decode, encode, Sample}, mix::{add, Gain}, resample::Resampler};
use std::time::Instant;

/// Median and worst time in microseconds for `streams` streams of this format into 48 kHz stereo.
fn period(streams: usize, rate: u32, channels: usize) -> (f64, f64) {
    let map = Matrix::new(channels, 0, 2, 0).unwrap();
    let mut state: Vec<_> = (0..streams).map(|_| (Resampler::new(rate, 48000, channels).unwrap(), Gain::full())).collect();
    state.iter_mut().for_each(|(_, g)| assert!(g.set([0.5; 8])));
    let (mut a, mut b, mut c, mut acc, mut out) = (vec![0.0; 480 * 50 * channels], vec![0.0; 480 * channels], vec![0.0; 960], vec![0.0; 960], vec![0; 1920]);
    let raw: Vec<u8> = (0..480 * 50 * channels).flat_map(|v| ((v * 77) as i16).to_le_bytes()).collect();
    let mut times: Vec<f64> = (0..300)
        .map(|_| {
            let start = Instant::now();
            acc.fill(0.0);
            for (r, g) in &mut state {
                let n = if rate == 48000 { 480 } else { r.input_needed(480) } * channels;
                decode(Sample::S16, &raw[..n * 2], &mut a[..n]);
                let src = if rate == 48000 { &mut a[..n] } else { r.process(&a[..n], &mut b); &mut b[..] };
                g.apply(src, channels);
                map.apply(src, &mut c);
                add(&mut acc, &c);
            }
            encode(Sample::S16, &acc, &mut out);
            start.elapsed().as_secs_f64() * 1e6
        })
        .collect();
    std::hint::black_box(&out);
    times.sort_by(f64::total_cmp);
    (times[150], times[299])
}

fn main() {
    for (rate, channels) in [(48000, 2), (44100, 2), (96000, 2), (44100, 8), (384000, 8)] {
        for streams in [1, 8, 64] {
            let (median, worst) = period(streams, rate, channels);
            println!("{streams:3} streams, {rate:6} Hz, {channels} channels: median {median:8.1} us, worst {worst:8.1} us of 10000");
        }
    }
}
