// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Adding streams together
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! A volume change is spread over one block, because a jump in the middle of a wave is heard as a click.

use crate::format::usable_or_zero;

/// The most channels a stream can have.
pub const VOLUMES: usize = 8;
/// One factor from 0 to 1 for each channel of a stream. Those of channels that it does not have mean nothing.
pub type Volumes = [f32; VOLUMES];

/// Volumes of one stream, moving from the last block's values to the new ones.
#[derive(Clone, Copy, Debug)]
pub struct Gain {
    now: Volumes,
    target: Volumes,
}

impl Gain {
    pub fn full() -> Self {
        Self { now: [1.0; VOLUMES], target: [1.0; VOLUMES] }
    }

    /// Accepts 0 to 1. Anything else, NaN included, is refused and changes nothing.
    pub fn set(&mut self, v: Volumes) -> bool {
        let ok = v.iter().all(|v| (0.0..=1.0).contains(v));
        if ok {
            // below -200 dB it is silence, and the products stay far from the smallest numbers, which are slow
            self.target = v.map(|v| if v < 1e-10 { 0.0 } else { v });
        }
        ok
    }

    /// Nothing is heard yet, so there is nothing to move from.
    pub fn arrive(&mut self) {
        self.now = self.target;
    }

    /// `samples` holds whole frames of `channels` samples.
    pub fn apply(&mut self, samples: &mut [f32], channels: usize) {
        let (Some(now), Some(target)) = (self.now.get(..channels), self.target.get(..channels)) else { return };
        if channels == 0 {
            return;
        }
        if now == target {
            if now.iter().all(|g| *g == 1.0) {
                return;
            }
            for frame in samples.chunks_exact_mut(channels) {
                frame.iter_mut().zip(now).for_each(|(s, g)| *s *= *g);
            }
            return;
        }
        let part = 1.0 / (samples.len() / channels).max(1) as f32;
        for (i, frame) in samples.chunks_exact_mut(channels).enumerate() {
            let t = part * (i + 1) as f32;
            frame.iter_mut().zip(now.iter().zip(target)).for_each(|(s, (now, target))| *s *= now + (target - now) * t);
        }
        if samples.len() >= channels {
            self.arrive();
        }
    }
}

/// Adds `src` to `acc`. The shorter one decides.
pub fn add(acc: &mut [f32], src: &[f32]) {
    acc.iter_mut().zip(src).for_each(|(a, s)| *a += *s);
}

/// Largest absolute value, for level meters.
pub fn peak(samples: &[f32]) -> f32 {
    samples.iter().fold(0.0, |m, v| m.max(usable_or_zero(*v).abs()))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn volumes(left: f32, right: f32) -> Volumes {
        [left, right, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0]
    }

    #[test]
    fn full_volume_changes_nothing() {
        let src = [0.1, -0.2, 0.3, -0.4];
        let mut b = src;
        Gain::full().apply(&mut b, 2);
        assert_eq!(b, src);
    }

    #[test]
    fn streams_add_up_above_full_scale() {
        let mut acc = [0.0; 2];
        for _ in 0..3 {
            add(&mut acc, &[0.75; 2]);
        }
        assert_eq!(acc, [2.25; 2]);
    }

    #[test]
    fn each_channel_moves_evenly_and_arrives() {
        let mut g = Gain::full();
        assert!(g.set(volumes(0.0, 0.5)));
        let mut b = [1.0; 8];
        g.apply(&mut b, 2);
        assert_eq!(b, [0.75, 0.875, 0.5, 0.75, 0.25, 0.625, 0.0, 0.5]);
        let mut b = [1.0; 4];
        g.apply(&mut b, 2);
        assert_eq!(b, [0.0, 0.5, 0.0, 0.5]);
    }

    #[test]
    fn a_stream_that_is_not_heard_yet_begins_with_its_volume() {
        let mut g = Gain::full();
        assert!(g.set(volumes(0.0, 0.5)));
        g.arrive();
        let mut b = [1.0; 2];
        g.apply(&mut b, 2);
        assert_eq!(b, [0.0, 0.5]);
    }

    #[test]
    fn bad_volumes_are_refused() {
        let mut g = Gain::full();
        assert!(g.set([0.5; 8]));
        g.arrive();
        for v in [f32::NAN, f32::INFINITY, -0.1, 1.1] {
            assert!(!g.set(volumes(0.1, v)));
        }
        for channels in 1..=8 {
            let mut b = [1.0; 8];
            g.apply(&mut b[..channels], channels);
            assert!(b[..channels].iter().all(|v| *v == 0.5));
        }
        // more channels than there can be, or none
        let mut b = [1.0; 9];
        g.apply(&mut b, 9);
        g.apply(&mut b, 0);
        assert_eq!(b, [1.0; 9]);
    }

    #[test]
    fn peak_ignores_bad_values() {
        assert_eq!(peak(&[0.1, -0.6, f32::NAN, f32::INFINITY]), 0.6);
    }
}
