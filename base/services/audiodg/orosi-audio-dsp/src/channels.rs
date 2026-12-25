// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Mapping between channel layouts
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! The weights for a stereo device were measured on Windows 11 (26100). For other devices they are our choice, after
//! broadcast practice (ITU-R BS.775: 0.7071 for centre and surround).

use crate::MAX_CHANNELS;

const HALF_POWER: f32 = core::f32::consts::FRAC_1_SQRT_2;
const FL: u32 = 0x1;
const FR: u32 = 0x2;
const FC: u32 = 0x4;
const LFE: u32 = 0x8;
const BL: u32 = 0x10;
const BR: u32 = 0x20;
const BC: u32 = 0x100;
const SL: u32 = 0x200;
const SR: u32 = 0x400;
const FLC: u32 = 0x40;
const FRC: u32 = 0x80;
/// Weights of other speakers for the near and the far one of two: cosine and sine of 31.5, 24 and 22.5 degrees.
const BACK: (f32, f32) = (0.8526, 0.5225);
const SIDE: (f32, f32) = (0.9135, 0.4067);
const NEAR_CENTRE: (f32, f32) = (0.9239, 0.3827);

/// One weight for each pair of output and input channel.
#[derive(Clone, Debug)]
pub struct Matrix {
    inputs: usize,
    outputs: usize,
    weight: [[f32; MAX_CHANNELS]; MAX_CHANNELS],
}

/// The usual speaker positions for a channel count, used when a format names none.
pub const fn default_mask(channels: usize) -> u32 {
    match channels {
        1 => FC,
        2 => FL | FR,
        3 => FL | FR | FC,
        4 => FL | FR | BL | BR,
        5 => FL | FR | FC | BL | BR,
        6 => FL | FR | FC | LFE | BL | BR,
        7 => FL | FR | FC | LFE | BC | SL | SR,
        8 => FL | FR | FC | LFE | BL | BR | SL | SR,
        _ => 0,
    }
}

/// Speaker position of channel `index`, or 0 if the mask names fewer channels.
fn speaker(mask: u32, index: usize) -> u32 {
    let mut left = mask;
    for _ in 0..index {
        left &= left.wrapping_sub(1);
    }
    left & left.wrapping_neg()
}

impl Matrix {
    /// `None` if a channel count is 0 or above the limit.
    pub fn new(inputs: usize, in_mask: u32, outputs: usize, out_mask: u32) -> Option<Self> {
        if !(1..=MAX_CHANNELS).contains(&inputs) || !(1..=MAX_CHANNELS).contains(&outputs) {
            return None;
        }
        let fits = |mask: u32, n: usize| mask.count_ones() as usize == n;
        let om = if fits(out_mask, outputs) { out_mask } else { default_mask(outputs) };
        let mut m = Self { inputs, outputs, weight: [[0.0; MAX_CHANNELS]; MAX_CHANNELS] };
        for i in 0..inputs {
            let s = if fits(in_mask, inputs) { speaker(in_mask, i) } else { 0 };
            if outputs == 1 {
                m.weight[0][i] = if s == LFE && inputs > 1 { 0.0 } else { 1.0 };
            } else if inputs == 1 && (s == 0 || s == FC) && om & (FL | FR) == FL | FR {
                m.put(om, FL, i, 1.0);
                m.put(om, FR, i, 1.0);
            } else if s == 0 || (inputs, outputs) == (2, 2) {
                // without a speaker for each channel they go straight through, and what is left over is not heard
                if let Some(row) = m.weight[..outputs].get_mut(i) {
                    row[i] = 1.0;
                }
            } else if !m.put(om, s, i, 1.0) {
                m.fold(om, s, i);
            }
        }
        m.level();
        if inputs > 2 && om == FL | FR && in_mask & (FC | LFE) == FC | LFE && fits(in_mask, inputs) {
            m.add_bass((in_mask & (LFE - 1)).count_ones() as usize);
        }
        Some(m)
    }

    /// The bass channel gets half the share that each of the others has on average. Without a centre it is not heard.
    fn add_bass(&mut self, input: usize) {
        let others = 2.0 * (self.inputs - 1) as f32;
        self.weight.iter_mut().flatten().for_each(|w| *w *= others / (others + 1.0));
        self.weight[..self.outputs].iter_mut().filter_map(|r| r.get_mut(input)).for_each(|w| *w = 1.0 / (others + 1.0));
    }

    fn put(&mut self, mask: u32, speaker_bit: u32, input: usize, w: f32) -> bool {
        if speaker_bit == 0 || mask & speaker_bit == 0 {
            return false;
        }
        let out = (mask & (speaker_bit - 1)).count_ones() as usize;
        match self.weight[..self.outputs].get_mut(out) {
            Some(row) => { row[input] += w; true }
            None => false,
        }
    }

    /// The output has no such speaker: send the sound to its neighbours.
    fn fold(&mut self, om: u32, s: u32, i: usize) {
        if om == FL | FR {
            let (left, right) = match s {
                BL => BACK,
                BR => (BACK.1, BACK.0),
                SL => SIDE,
                SR => (SIDE.1, SIDE.0),
                FLC => NEAR_CENTRE,
                FRC => (NEAR_CENTRE.1, NEAR_CENTRE.0),
                FC | BC => (HALF_POWER, HALF_POWER),
                _ => return,
            };
            self.put(om, FL, i, left);
            self.put(om, FR, i, right);
            return;
        }
        match s {
            FC => { self.put(om, FL, i, HALF_POWER); self.put(om, FR, i, HALF_POWER); }
            BL | SL => { let _ = self.put(om, if s == BL { SL } else { BL }, i, 1.0) || self.put(om, FL, i, HALF_POWER); }
            BR | SR => { let _ = self.put(om, if s == BR { SR } else { BR }, i, 1.0) || self.put(om, FR, i, HALF_POWER); }
            BC => {
                let _ = self.put(om, BL, i, HALF_POWER) && self.put(om, BR, i, HALF_POWER)
                    || self.put(om, FL, i, 0.5) && self.put(om, FR, i, 0.5);
            }
            LFE => {}
            _ => { let _ = self.put(om, FC, i, 1.0) || self.put(om, FL, i, HALF_POWER) && self.put(om, FR, i, HALF_POWER); }
        }
    }

    /// Scales everything together so that all inputs at full level give full level at the loudest output.
    fn level(&mut self) {
        let top = self.weight.iter().map(|r| r.iter().sum::<f32>()).fold(0.0, f32::max);
        if top > 0.0 {
            self.weight.iter_mut().flatten().for_each(|w| *w /= top);
        }
    }

    pub fn is_identity(&self) -> bool {
        self.inputs == self.outputs
            && (0..self.outputs).all(|o| (0..self.inputs).all(|i| self.weight[o][i] == if o == i { 1.0 } else { 0.0 }))
    }

    /// Converts whole frames and returns their number.
    pub fn apply(&self, src: &[f32], dst: &mut [f32]) -> usize {
        let mut n = 0;
        for (s, d) in src.chunks_exact(self.inputs).zip(dst.chunks_exact_mut(self.outputs)) {
            for (o, row) in d.iter_mut().zip(&self.weight) {
                *o = s.iter().zip(row).map(|(s, w)| s * w).sum();
            }
            n += 1;
        }
        n
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn map(i: usize, o: usize, src: &[f32]) -> std::vec::Vec<f32> {
        let mut d = std::vec![0.0; o];
        assert_eq!(Matrix::new(i, default_mask(i), o, default_mask(o)).unwrap().apply(src, &mut d), 1);
        d
    }

    #[test]
    fn same_layout_is_untouched() {
        for n in 1..=MAX_CHANNELS {
            assert!(Matrix::new(n, 0, n, 0).unwrap().is_identity(), "{n}");
        }
    }

    #[test]
    fn mono_and_stereo() {
        assert_eq!(map(1, 2, &[0.5]), [0.5, 0.5]);
        assert_eq!(map(2, 1, &[0.5, 0.25]), [0.375]);
        assert_eq!(map(2, 6, &[0.5, 0.25]), [0.5, 0.25, 0.0, 0.0, 0.0, 0.0]);
    }

    #[test]
    fn surround_to_stereo_keeps_sides_apart_and_never_exceeds_full_scale() {
        let left = map(6, 2, &[1.0, 0.0, 0.0, 0.0, 1.0, 0.0]);
        assert!(left[0] > 0.5 && left[1] < 0.2);
        for n in 3..=MAX_CHANNELS {
            for v in map(n, 2, &[1.0; MAX_CHANNELS][..n]) {
                assert!(v > 0.5 && v <= 1.0 + 1e-6, "{n}: {v}");
            }
        }
    }

    #[test]
    fn stereo_weights_are_those_measured_on_windows() {
        // channels, mask, channel, left, right as conv.c and conv2.c printed them on Windows 11
        let w11 = [
            (3, 0x7, 0, 0.586, 0.0), (3, 0x7, 2, 0.414, 0.414),
            (4, 0x33, 0, 0.421, 0.0), (4, 0x33, 2, 0.359, 0.220), (4, 0x33, 3, 0.220, 0.359),
            (5, 0x37, 1, 0.0, 0.324), (5, 0x37, 2, 0.229, 0.229), (5, 0x37, 4, 0.170, 0.277),
            (6, 0x3f, 0, 0.294545, 0.0), (6, 0x3f, 1, 0.0, 0.294545), (6, 0x3f, 2, 0.208182, 0.208182),
            (6, 0x3f, 3, 0.090909, 0.090909), (6, 0x3f, 4, 0.251818, 0.154545), (6, 0x3f, 5, 0.154545, 0.251818),
            (6, 0x60f, 4, 0.275, 0.122), (6, 0x60f, 5, 0.122, 0.275),
            (7, 0x70f, 0, 0.247385, 0.0), (7, 0x70f, 3, 0.076923, 0.076923), (7, 0x70f, 4, 0.174462, 0.174462), (7, 0x70f, 5, 0.226154, 0.100615),
            (8, 0x63f, 0, 0.211867, 0.0), (8, 0x63f, 3, 0.066667, 0.066667), (8, 0x63f, 4, 0.181067, 0.111067), (8, 0x63f, 6, 0.194133, 0.085867),
            (3, 0x13, 0, 0.540, 0.0), (3, 0x13, 2, 0.460, 0.282), (3, 0x23, 2, 0.282, 0.460), (3, 0x43, 2, 0.480, 0.199), (3, 0x83, 2, 0.199, 0.480),
            (3, 0x103, 2, 0.414, 0.414), (3, 0x203, 0, 0.523, 0.0), (3, 0x203, 2, 0.477, 0.213), (3, 0x403, 2, 0.213, 0.477),
            // bass without a centre, and speakers above the head
            (3, 0xb, 0, 1.0, 0.0), (3, 0xb, 2, 0.0, 0.0), (3, 0x803, 2, 0.0, 0.0), (3, 0x20003, 2, 0.0, 0.0), (3, 0x40003, 2, 0.0, 0.0),
            (1, 0x0, 0, 1.0, 1.0), (1, 0x4, 0, 1.0, 1.0), (1, 0x1, 0, 1.0, 0.0), (1, 0x2, 0, 0.0, 1.0), (1, 0x8, 0, 0.0, 0.0), (1, 0x10, 0, 1.0, 0.613),
            (2, 0x30, 0, 1.0, 0.0), (2, 0x600, 0, 1.0, 0.0), (2, 0xc, 0, 1.0, 0.0), (2, 0xc, 1, 0.0, 1.0),
            // a mask that does not fit the number of channels
            (6, 0x3, 0, 1.0, 0.0), (6, 0x3, 2, 0.0, 0.0), (6, 0x3, 4, 0.0, 0.0), (4, 0x7, 2, 0.0, 0.0), (4, 0x7, 3, 0.0, 0.0),
            (2, 0x3f, 0, 1.0, 0.0), (2, 0x3f, 1, 0.0, 1.0), (3, 0x8000_0000, 0, 1.0, 0.0), (3, 0x8000_0000, 2, 0.0, 0.0), (4, 0x0, 2, 0.0, 0.0), (8, 0x0, 1, 0.0, 1.0),
        ];
        for (n, mask, i, left, right) in w11 {
            let m = Matrix::new(n, mask, 2, 3).unwrap();
            let ours = (m.weight[0][i], m.weight[1][i]);
            assert!((ours.0 - left as f32).abs() < 0.0011 && (ours.1 - right as f32).abs() < 0.0011, "{n} channels, mask {mask:x}, {i}: {ours:?}");
        }
    }

    #[test]
    fn a_format_without_speakers_goes_straight_through() {
        let hear = |i: usize, o: usize, src: &[f32]| {
            let mut d = std::vec![0.0; o];
            assert_eq!(Matrix::new(i, 0, o, default_mask(o)).unwrap().apply(src, &mut d), 1);
            d
        };
        assert_eq!(hear(6, 2, &[0.1, 0.2, 0.3, 0.4, 0.5, 0.6]), [0.1, 0.2]);
        assert_eq!(hear(4, 6, &[0.1, 0.2, 0.3, 0.4]), [0.1, 0.2, 0.3, 0.4, 0.0, 0.0]);
        assert_eq!(hear(1, 2, &[0.5]), [0.5, 0.5]);
    }

    #[test]
    fn every_pair_works_and_only_the_bass_channel_may_disappear() {
        for i in 1..=MAX_CHANNELS {
            for o in 1..=MAX_CHANNELS {
                let m = Matrix::new(i, default_mask(i), o, default_mask(o)).unwrap();
                for c in 0..i {
                    let heard: f32 = (0..o).map(|r| m.weight[r][c]).sum();
                    assert!(heard > 0.0 || speaker(default_mask(i), c) == LFE, "{i} to {o}, channel {c}");
                }
            }
        }
    }

    #[test]
    fn bad_counts_are_refused_and_bad_masks_replaced() {
        assert!(Matrix::new(0, 0, 2, 0).is_none());
        assert!(Matrix::new(2, 0, 9, 0).is_none());
        assert!(Matrix::new(2, u32::MAX, 2, 0x4).unwrap().is_identity());
    }
}
