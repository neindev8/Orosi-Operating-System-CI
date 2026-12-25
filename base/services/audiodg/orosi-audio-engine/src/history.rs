// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Which stream frame is heard at a device position
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! The device plays later than the engine mixes, and an empty buffer puts silence between two parts of a stream.
//! So each period notes how far device and stream were, and the position is looked up there.

const ENTRIES: usize = 16;

#[derive(Clone, Copy, Default, Debug)]
struct Mark {
    /// device frames at the start and at the end of the part that holds sound of the stream
    device_from: u64,
    device_to: u64,
    stream_from: u64,
    stream_to: u64,
}

#[derive(Clone, Default, Debug)]
pub struct History {
    marks: [Mark; ENTRIES],
    next: usize,
    heard: u64,
}

impl History {
    /// Stream frames from..to were mixed into device frames from..to and will be heard `late` device frames after that.
    /// If that is long, neighbours become one entry, so that no entry is lost before it is heard.
    pub fn note(&mut self, device: (u64, u64), stream: (u64, u64), late: u64) {
        let device = (device.0 + late, device.1 + late);
        let last = (self.next + ENTRIES - 1) % ENTRIES;
        if let Some(m) = self.marks.get_mut(last) {
            if m.device_to == device.0 && m.stream_to == stream.0 && m.device_to - m.device_from < late / (ENTRIES as u64 / 2) {
                (m.device_to, m.stream_to) = (device.1, stream.1);
                return;
            }
        }
        if let Some(m) = self.marks.get_mut(self.next) {
            *m = Mark { device_from: device.0, device_to: device.1, stream_from: stream.0, stream_to: stream.1 };
        }
        self.next = (self.next + 1) % ENTRIES;
    }

    /// Frames of the stream that have been heard when the device has played `device` frames. Never goes back.
    pub fn heard(&mut self, device: u64) -> u64 {
        for m in &self.marks {
            let at = if device >= m.device_to {
                m.stream_to
            } else if device > m.device_from {
                let part = u128::from(m.stream_to - m.stream_from) * u128::from(device - m.device_from) / u128::from(m.device_to - m.device_from);
                m.stream_from + part as u64
            } else {
                continue;
            };
            self.heard = self.heard.max(at);
        }
        self.heard
    }

    pub fn clear(&mut self) {
        *self = Self::default();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn follows_the_device_and_stands_still_in_a_gap() {
        let mut h = History::default();
        h.note((1000, 1480), (0, 441), 0);
        h.note((1960, 2440), (441, 882), 0);
        assert_eq!([0, 1000, 1240, 1480, 1900, 1960, 2200, 2440, 9999].map(|d| h.heard(d)), [0, 0, 220, 441, 441, 441, 661, 882, 882]);
        assert_eq!(h.heard(1000), 882);
        h.clear();
        assert_eq!(h.heard(5000), 0);
    }

    #[test]
    fn a_long_delay_loses_nothing() {
        // one frame in every fourth period of 128 device frames, heard 16000 frames later
        let mut h = History::default();
        for n in 0..1000u64 {
            let (at, frame) = (n * 128, n / 4);
            h.note((at, at + 128), (frame, frame + u64::from(n % 4 == 3)), 16000);
            let heard = h.heard(at);
            let exact = at.saturating_sub(16000) / 512;
            assert!(heard.abs_diff(exact) <= 4, "{n}: {heard} {exact}");
        }
    }
}
