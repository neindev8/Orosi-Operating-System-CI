// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     The program's side of one playback stream
// COPYRIGHT:   Copyright 2026 Leeway Open Software

use core::num::NonZeroU32;
use orosi_audio_proto::counter::{Fault, Writer};
use orosi_audio_proto::layout::{Heard, Pages};
use orosi_audio_proto::message::{Volumes, VOLUMES};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Problem {
    /// The engine, the device or the service is gone, or a value is there that cannot be right. A new stream is needed.
    Invalidated,
    /// More frames than there is room for.
    TooMany,
}

impl From<Fault> for Problem {
    fn from(_: Fault) -> Self {
        Self::Invalidated
    }
}

pub struct Playback<P> {
    pages: P,
    frame_bytes: usize,
    writer: Writer,
    running: bool,
    lost: bool,
    /// value of the counter at the last reset
    base: u64,
    /// what the program was told last
    told: Heard,
    /// the engine's last sign of life, and when it was seen
    sign: (u32, u64),
}

/// A running stream shows a new state every 10 ms. After this many milliseconds without one, the service is asked.
const QUIET: u64 = 1000;

impl<P: Pages> Playback<P> {
    pub fn new(pages: P, capacity: NonZeroU32, frame_bytes: u32) -> Self {
        Self { pages, frame_bytes: frame_bytes as usize, writer: Writer::new(capacity), running: false, lost: false, base: 0, told: Heard::default(), sign: (0, 0) }
    }

    pub fn is_running(&self) -> bool {
        self.running
    }

    pub fn started(&mut self, now: u64) {
        self.running = true;
        self.sign.1 = now;
    }

    pub fn stopped(&mut self) {
        self.running = false;
    }

    /// The service does not know this stream any more.
    pub fn lose(&mut self) {
        self.lost = true;
    }

    pub fn check(&self) -> Result<(), Problem> {
        if self.lost || !self.pages.playable() { Err(Problem::Invalidated) } else { Ok(()) }
    }

    /// Frames that the engine has not read yet.
    pub fn padding(&self) -> Result<u32, Problem> {
        self.check()?;
        Ok(self.writer.padding(self.pages.consumed())?)
    }

    /// All frames or none.
    pub fn write(&mut self, samples: &[u8]) -> Result<(), Problem> {
        self.check()?;
        let frames = samples.len().checked_div(self.frame_bytes).and_then(|n| u32::try_from(n).ok()).ok_or(Problem::TooMany)?;
        let span = self.writer.reserve(self.pages.consumed(), frames)?.ok_or(Problem::TooMany)?;
        let (first, second) = samples.split_at_checked((span.first as usize).saturating_mul(self.frame_bytes)).ok_or(Problem::TooMany)?;
        self.pages.copy((span.start as usize).saturating_mul(self.frame_bytes), first);
        self.pages.copy(0, second);
        // the samples are there before the engine hears of them
        let written = self.writer.commit(frames)?;
        self.pages.publish(written);
        Ok(())
    }

    /// The engine has dropped the waiting sound and counts from 0.
    pub fn was_reset(&mut self) {
        self.base = self.writer.position();
        self.told = Heard::default();
    }

    /// Frames heard since the last reset, and the performance counter at that moment, 0 if nothing was heard yet. The
    /// position never goes back and never passes what was written.
    pub fn position(&mut self) -> Result<(u64, u64), Problem> {
        self.check()?;
        if let Some(h) = self.pages.heard() {
            let most = self.writer.position().saturating_sub(self.base);
            if h.frames >= self.told.frames {
                self.told = Heard { frames: h.frames.min(most), ..h };
            }
        }
        Ok((self.told.frames, self.told.time))
    }

    /// Whether to ask the service if the stream still exists: if the service itself has ended, nobody can mark the stream.
    /// True at most once in `QUIET`.
    pub fn is_quiet(&mut self, now: u64) -> bool {
        if !self.running || self.check().is_err() {
            return false;
        }
        let sequence = self.pages.heard().map_or(self.sign.0, |h| h.sequence);
        let quiet = sequence == self.sign.0 && now.saturating_sub(self.sign.1) >= QUIET;
        if quiet || sequence != self.sign.0 {
            self.sign = (sequence, now);
        }
        quiet
    }
}

/// The volumes that the program wants, and those that the engine has. A new stream begins with full volume.
pub struct Levels {
    wanted: Volumes,
    /// None after a call that failed: only the answer may have been lost.
    sent: Option<Volumes>,
}

impl Levels {
    pub const fn new() -> Self {
        Self { wanted: [1.0; VOLUMES], sent: Some([1.0; VOLUMES]) }
    }

    pub fn want(&mut self, new: &Volumes) {
        self.wanted = *new;
    }

    /// Calls `f` if the engine does not have them yet. They stay wanted if it fails.
    pub fn send<E>(&mut self, f: impl FnOnce(&Volumes) -> Result<(), E>) -> Result<(), E> {
        if self.sent != Some(self.wanted) {
            self.sent = None;
            f(&self.wanted)?;
            self.sent = Some(self.wanted);
        }
        Ok(())
    }
}

/// Whether this answer of the service means that the stream is over: its device is gone (AUDCLNT_E_DEVICE_INVALIDATED), or
/// the service does not know it (E_HANDLE). Any other one says something about the service, such as that it is busy.
pub fn is_over(answer: i32) -> bool {
    matches!(answer as u32, 0x8889_0004 | 0x8007_0006)
}

/// Windows gives times of the performance counter in steps of 100 ns.
pub fn hundred_nanoseconds(time: u64, per_second: u64) -> u64 {
    const STEPS: u64 = 10_000_000;
    if per_second == STEPS {
        return time;
    }
    // exact enough for 28 years, and without the 64-bit division that 32-bit processors lack
    const HIGH: f64 = 4_294_967_296.0;
    let float = |v: u64| f64::from((v >> 32) as u32) * HIGH + f64::from(v as u32);
    let v = float(time) / float(per_second.max(1)) * 1e7;
    let high = (v / HIGH) as u32;
    u64::from(high) << 32 | u64::from((v - f64::from(high) * HIGH) as u32)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::vec::Vec;

    #[test]
    fn a_busy_service_ends_no_stream() {
        // out of memory (too many requests), not running, failed, not stopped
        for busy in [0x8007_000E_u32, 0x8889_0010, 0x8000_4005, 0x8889_0005, 0] {
            assert!(!is_over(busy as i32), "{busy:x}");
        }
        assert!(is_over(0x8889_0004_u32 as i32) && is_over(0x8007_0006_u32 as i32));
    }

    #[test]
    fn volumes_that_did_not_arrive_are_sent_again() {
        let mut l = Levels::new();
        assert_eq!(l.send(|_| Err("full volume needs no message")), Ok(()));
        l.want(&[0.0; VOLUMES]);
        assert_eq!(l.send(|_| Err("busy")), Err("busy"));
        let mut got = None;
        assert_eq!(l.send(|v| { got = Some(*v); Ok::<(), &str>(()) }), Ok(()));
        assert_eq!(got, Some([0.0; VOLUMES]));
        assert_eq!(l.send(|_| Err("it has them")), Ok(()));
        // full volume arrived, but not the answer: what was sent before is not true any more
        l.want(&[1.0; VOLUMES]);
        assert_eq!(l.send(|_| Err("lost")), Err("lost"));
        l.want(&[0.0; VOLUMES]);
        got = None;
        assert_eq!(l.send(|v| { got = Some(*v); Ok::<(), &str>(()) }), Ok(()));
        assert_eq!(got, Some([0.0; VOLUMES]));
    }

    const CAPACITY: NonZeroU32 = NonZeroU32::new(100).unwrap();

    #[derive(Default)]
    struct Fake {
        over: bool,
        consumed: u64,
        heard: Option<Heard>,
        written: u64,
        copies: Vec<(usize, Vec<u8>)>,
    }

    impl Pages for Fake {
        fn playable(&self) -> bool {
            !self.over
        }
        fn consumed(&self) -> u64 {
            self.consumed
        }
        fn heard(&self) -> Option<Heard> {
            self.heard
        }
        fn copy(&mut self, offset: usize, samples: &[u8]) {
            if !samples.is_empty() {
                self.copies.push((offset, samples.to_vec()));
            }
        }
        fn publish(&mut self, written: u64) {
            self.written = written;
        }
    }

    fn playback() -> Playback<Fake> {
        Playback::new(Fake::default(), CAPACITY, 4)
    }

    fn sound(frames: u8) -> Vec<u8> {
        (0..frames).flat_map(|i| [i; 4]).collect()
    }

    #[test]
    fn writes_round_the_end() {
        let mut p = playback();
        assert_eq!((p.write(&sound(70)), p.padding()), (Ok(()), Ok(70)));
        assert_eq!((p.write(&sound(31)), p.pages.written), (Err(Problem::TooMany), 70), "nothing is written if not all fits");
        p.pages.consumed = 60;
        assert_eq!((p.write(&sound(40)), p.padding(), p.pages.written), (Ok(()), Ok(50), 110));
        assert_eq!(p.pages.copies[1..], [(280, sound(30)), (0, sound(40)[120..].to_vec())]);
        assert_eq!((p.write(&[]), p.padding()), (Ok(()), Ok(50)));
    }

    #[test]
    fn wrong_counters_and_the_end_of_the_stream() {
        for consumed in [71, u64::MAX] {
            let mut p = playback();
            p.write(&sound(70)).unwrap();
            p.pages.consumed = consumed;
            assert_eq!((p.padding(), p.write(&sound(1))), (Err(Problem::Invalidated), Err(Problem::Invalidated)), "{consumed}");
        }
        for service in [false, true] {
            let mut p = playback();
            p.started(0);
            if service { p.pages.over = true } else { p.lose() }
            assert_eq!((p.padding(), p.write(&sound(1)), p.position(), p.pages.written), (Err(Problem::Invalidated), Err(Problem::Invalidated), Err(Problem::Invalidated), 0));
            assert!(!p.is_quiet(5000));
        }
    }

    #[test]
    fn the_position_only_grows() {
        let mut p = playback();
        assert_eq!(p.position(), Ok((0, 0)));
        p.write(&sound(50)).unwrap();
        for (heard, told) in [(Some((10, 1)), (10, 1)), (None, (10, 1)), (Some((9, 2)), (10, 1)), (Some((10, 3)), (10, 3)), (Some((60, 4)), (50, 4))] {
            p.pages.heard = heard.map(|(frames, time)| Heard { sequence: 2, frames, time });
            assert_eq!(p.position(), Ok(told));
        }
        // a reset counts from 0 again
        p.pages.consumed = 50;
        p.was_reset();
        p.pages.heard = Some(Heard::default());
        assert_eq!((p.position(), p.padding()), (Ok((0, 0)), Ok(0)));
        p.write(&sound(20)).unwrap();
        p.pages.heard = Some(Heard { sequence: 4, frames: 30, time: 9 });
        assert_eq!(p.position(), Ok((20, 9)));
    }

    #[test]
    fn asks_when_the_engine_is_quiet() {
        let mut p = playback();
        assert!(!p.is_quiet(5000), "a stopped stream has nothing to show");
        p.started(5000);
        p.pages.heard = Some(Heard { sequence: 2, ..Heard::default() });
        let mut asked = Vec::new();
        for now in (5000..9000).step_by(100) {
            if now == 6500 {
                p.pages.heard = Some(Heard { sequence: 4, ..Heard::default() });
            }
            if p.is_quiet(now) {
                asked.push(now);
            }
        }
        assert_eq!(asked, [6000, 7500, 8500]);
    }

    #[test]
    fn times() {
        assert_eq!(hundred_nanoseconds(u64::MAX, 10_000_000), u64::MAX);
        for (time, per_second) in [(0u64, 1u64), (3_579_545, 3_579_545), (1 << 44, 3_579_545), (1 << 50, 2_400_000_000), (123_456_789_012, 1_000_000), (7, 0)] {
            let exact = u128::from(time) * 10_000_000 / u128::from(per_second.max(1));
            assert!(u128::from(hundred_nanoseconds(time, per_second)).abs_diff(exact) <= 1, "{time} {per_second}");
        }
    }
}
