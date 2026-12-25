// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Keeps the buffer of a playback device filled
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! The device plays a buffer of a few periods in a circle and says where it is. A signal of the device only wakes the
//! mixing thread: how much may be written always follows from the position, because signals can come late or be merged.
//!
//! At a signal the position is often some frames short of a whole period. If the thread waited for these frames, the next
//! period would be ready only just in time. So the period is mixed, what fits is written, and the rest follows next time.

use crate::mixer::Mixer;
use crate::stream::Port;
use alloc::vec::Vec;
use orosi_audio_dsp::{zeroed, Refused};

/// The device is gone or its driver refuses to go on.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Failed;

/// Offsets in frames from the beginning of the buffer.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Position {
    /// being heard
    pub play: u32,
    /// The device has read everything before this one already.
    pub read: u32,
    /// Frames played since `prepare`, if the device counts them. Then nothing has to be found out with the clock.
    pub total: Option<u64>,
}

pub trait Device {
    /// Frames of the whole buffer.
    fn frames(&self) -> u32;
    /// Gets ready without playing yet, so that the position can be asked for.
    fn prepare(&mut self) -> Result<(), Failed>;
    fn play(&mut self) -> Result<(), Failed>;
    fn stop(&mut self) -> Result<(), Failed>;
    fn position(&mut self) -> Result<Position, Failed>;
    /// Copies whole frames into the buffer. They never cross its end.
    fn write(&mut self, frame: u32, samples: &[u8]);
}

/// No device needs more, and it keeps every sum of offsets far from an overflow.
pub const MOST_BYTES: u32 = 16 << 20;

/// What a driver says about its buffer: whole frames, two periods or more, aligned for words, and not beyond the end of the address space.
pub fn buffer_is_usable(address: usize, bytes: u32, frame: u32, period: u32) -> bool {
    let least = u64::from(period).saturating_mul(u64::from(frame)).saturating_mul(2);
    frame != 0
        && period != 0
        && address % 4 == 0
        && bytes % 4 == 0
        && bytes <= MOST_BYTES
        && bytes % frame == 0
        && u64::from(bytes) >= least
        && address.checked_add(bytes as usize).is_some()
}

/// Splits what goes to the offset `at` of the buffer: single bytes up to the next word, whole words, single bytes.
/// A frame can begin anywhere, for example with 24 bits or with one channel.
pub fn words(at: usize, samples: &[u8]) -> (&[u8], &[u8], &[u8]) {
    let (first, rest) = samples.split_at(samples.len().min(at.wrapping_neg() % 4));
    let (middle, last) = rest.split_at(rest.len() / 4 * 4);
    (first, middle, last)
}

/// Turns the position in the buffer into frames since the start.
struct Track {
    size: u64,
    rate: u64,
    /// steps of the clock per second
    steps: u64,
    offset: u64,
    played: u64,
    /// `None` until the device has started, which can take longer than a turn
    time: Option<u64>,
    /// for how long the position has not moved, and how often that was seen
    still: (u64, u32),
    /// of a device that counts: its last number, and by how much it was more than twice as fast as the clock, in frames
    /// times `steps`, so that nothing is lost by rounding
    total: u64,
    ahead: u128,
}

impl Track {
    /// A device whose position does not move for half a second is broken. Fewer looks than this say too little.
    const LOOKS: u32 = 10;

    fn update(&mut self, p: Position, now: u64) -> Result<(), Failed> {
        let (play, size) = (u64::from(p.play), self.size);
        let before = self.time.replace(now).unwrap_or(now);
        let elapsed = u128::from(now.saturating_sub(before)) * u128::from(self.rate) / u128::from(self.steps);
        let elapsed = elapsed.min(u128::from(u64::MAX / 4)) as u64;
        let (moved, back) = match p.total {
            Some(total) => (total.saturating_sub(self.total), false),
            None => {
                let moved = (play % size + size - self.offset) % size;
                // some devices go back by a few frames now and then
                (moved, moved > elapsed + size / 2)
            }
        };
        if moved == 0 || back {
            // no look counts for more than half a buffer: the computer may have slept, or the device has made a whole turn
            let half = (u128::from(size) * u128::from(self.steps) / u128::from(self.rate.max(1) * 2)) as u64;
            let (time, looks) = self.still;
            self.still = (time.saturating_add(now.saturating_sub(before).min(half)), looks.saturating_add(1));
            if self.still.1 >= Self::LOOKS && self.still.0 >= self.steps / 2 {
                return Err(Failed);
            }
        } else {
            self.still = (0, 0);
        }
        if let Some(total) = p.total {
            self.total = self.total.max(total);
            // The clock of the device may be a little faster than ours, for days. Only one that plays nothing and gives
            // everything back at once is far beyond twice the speed, and the thread would never rest.
            let time = u128::from(now.saturating_sub(before)) * u128::from(self.rate) * 2;
            self.ahead = (self.ahead + u128::from(moved) * u128::from(self.steps)).saturating_sub(time);
            if self.ahead > u128::from(self.rate) * u128::from(self.steps) {
                return Err(Failed);
            }
        }
        if !back {
            // whole turns that nobody has seen, but only if the clock clearly shows one
            let turns = if p.total.is_some() { 0 } else { (elapsed + size / 4).saturating_sub(moved) / size };
            self.offset = play % size;
            self.played += moved + turns * size;
        }
        Ok(())
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Next {
    /// Nothing to do until a stream starts.
    Sleep,
    /// The device has just started. Come back at once, with a new time.
    Again,
    /// Come back at the next signal, or after this many frames.
    Within(u32),
}

pub struct Output<D, P> {
    device: D,
    mixer: Mixer<P>,
    track: Option<Track>,
    steps: u64,
    /// device frame up to which streams were running
    active: u64,
    /// The last period. Its end may still wait for room in the buffer.
    out: Vec<u8>,
    waiting: u32,
    gaps: u64,
    /// `written` at the last gap of a device that counts. Until there is more, it is still the same gap.
    empty_at: Option<u64>,
}

impl<D: Device, P: Port> Output<D, P> {
    /// `steps` of the clock are one second. The buffer must hold at least two periods of the mixer.
    pub fn new(device: D, mixer: Mixer<P>, steps: u64) -> Result<Self, Refused> {
        if device.frames() < mixer.period_frames().saturating_mul(2) || steps == 0 {
            return Err(Refused::Unsupported);
        }
        let out = zeroed(mixer.period_frames() as usize * mixer.device().frame_bytes() as usize)?;
        Ok(Self { device, mixer, track: None, steps, active: 0, out, waiting: 0, gaps: 0, empty_at: None })
    }

    pub fn mixer(&mut self) -> &mut Mixer<P> {
        &mut self.mixer
    }

    /// How often the device was not filled in time.
    pub fn gaps(&self) -> u64 {
        self.gaps
    }

    /// Stops the device at once, so that it does not play its buffer again and again after a failure.
    pub fn halt(&mut self) {
        self.track = None;
        // it may be gone already
        let _ = self.device.stop();
    }

    /// The position and its time. If the thread had to wait between the two they do not belong together, and it looks again.
    fn look(&mut self, clock: &mut impl FnMut() -> u64) -> Result<(Position, u64), Failed> {
        let short = u64::from(self.device.frames()) * self.steps / (8 * u64::from(self.mixer.device().rate()));
        let mut before = clock();
        let mut looks = 0;
        loop {
            let p = self.device.position()?;
            let after = clock();
            looks += 1;
            if after.saturating_sub(before) <= short || looks == 3 {
                return Ok((p, after));
            }
            before = after;
        }
    }

    /// Fills what is free. The clock never goes back.
    pub fn turn(&mut self, mut clock: impl FnMut() -> u64) -> Result<Next, Failed> {
        let running = self.mixer.is_running();
        if self.track.is_none() {
            return if running { self.begin(clock()) } else { Ok(Next::Sleep) };
        }
        let (p, now) = self.look(&mut clock)?;
        let written = self.written();
        let Some(track) = &mut self.track else { return Ok(Next::Sleep) };
        let (queued, before) = (written.saturating_sub(track.played), track.time.unwrap_or(now));
        track.update(p, now)?;
        // more time has passed than there was sound to play
        let dry = u128::from(now.saturating_sub(before)) * u128::from(track.rate) > u128::from(queued) * u128::from(track.steps);
        let (played, size) = (track.played, track.size);
        let taken = (u64::from(p.read) + size - u64::from(p.play) % size) % size;
        // a device that has read more than half of the buffer ahead would leave no room at all
        let first = played + taken.min(size / 2);
        if first > written {
            self.gaps += 1;
            let late = first - written;
            let dropped = late.min(self.waiting.into());
            self.waiting -= dropped as u32;
            self.mixer.skip(late - dropped);
        } else if p.total.is_some() && (played == written || dry) && self.empty_at != Some(written) {
            // Such a device waits when it has nothing left, so nothing is skipped. After a pause its packets may come back
            // one by one, and then only the time shows that it had nothing to play.
            self.gaps += 1;
            self.empty_at = Some(written);
        }
        self.fill(played, now);
        if running {
            self.active = self.mixer.mixed();
        } else if played > self.active + u64::from(self.mixer.device().rate()) {
            // a second of silence; what was mixed last has been heard
            self.track = None;
            self.device.stop()?;
            return Ok(Next::Sleep);
        }
        Ok(Next::Within(self.mixer.period_frames()))
    }

    fn begin(&mut self, now: u64) -> Result<Next, Failed> {
        self.device.prepare()?;
        let size = u64::from(self.device.frames());
        let offset = u64::from(self.device.position()?.play) % size;
        self.waiting = 0;
        let played = self.mixer.mixed();
        self.track = Some(Track { size, rate: u64::from(self.mixer.device().rate()), steps: self.steps, offset, played, time: None, still: (0, 0), total: 0, ahead: 0 });
        self.fill(played, now);
        self.active = self.mixer.mixed();
        self.device.play()?;
        Ok(Next::Again)
    }

    /// Device frame up to which the buffer is filled.
    fn written(&self) -> u64 {
        self.mixer.mixed() - u64::from(self.waiting)
    }

    /// Fills everything up to what is still being played. A new period is mixed as soon as half of it fits.
    fn fill(&mut self, played: u64, now: u64) {
        let Some(t) = &self.track else { return };
        let (size, offset, period) = (t.size, t.offset, self.mixer.period_frames());
        loop {
            let room = (played + size).saturating_sub(self.written());
            if self.waiting == 0 {
                if room < u64::from(period.div_ceil(2)) {
                    return;
                }
                self.mixer.period(&mut self.out, played, now);
                self.waiting = period;
            }
            let frames = room.min(self.waiting.into()) as u32;
            if frames == 0 {
                return;
            }
            self.write((offset + (self.written() - played)) % size, frames);
            self.waiting -= frames;
        }
    }

    /// Copies the first frames that wait to this place in the buffer.
    fn write(&mut self, at: u64, frames: u32) {
        let frame = self.mixer.device().frame_bytes() as usize;
        let from = self.out.len() - self.waiting as usize * frame;
        let all = &self.out[from..from + frames as usize * frame];
        let (a, b) = all.split_at(all.len().min((u64::from(self.device.frames()) - at) as usize * frame));
        self.device.write(at as u32, a);
        if !b.is_empty() {
            self.device.write(0, b);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::stream::{Status, Stream};
    use core::num::NonZeroU32;
    use orosi_audio_proto::format::Format;
    use orosi_audio_proto::message::StreamId;
    use std::boxed::Box;
    use std::cell::RefCell;
    use std::rc::Rc;

    const PERIOD: u32 = 480;
    /// steps of the clock for one frame
    const STEP: u64 = 10;
    /// the ring of the program; each frame holds its place in it, plus one
    const RING: u32 = 30_000;

    #[derive(Default)]
    struct Program {
        status: Status,
        silent: bool,
    }
    struct Side(Rc<RefCell<Program>>);
    impl Port for Side {
        fn written(&mut self) -> u64 {
            let p = self.0.borrow();
            if p.silent { p.status.consumed } else { p.status.consumed + u64::from(RING) }
        }
        fn copy(&mut self, offset: usize, out: &mut [u8]) {
            for (i, f) in out.chunks_mut(4).enumerate() {
                let v = ((offset / 4 + i) as i16 + 1).to_le_bytes();
                f.copy_from_slice(&[v[0], v[1], v[0], v[1]]);
            }
        }
        fn store(&mut self, _: usize, _: &[u8]) {}
        fn publish(&mut self, status: Status) {
            self.0.borrow_mut().status = status;
        }
        fn signal(&mut self) {}
    }

    /// A device that reads some frames ahead of what is heard.
    struct Sim {
        buffer: Vec<i16>,
        at: u64,
        ahead: u64,
        playing: bool,
        heard: Vec<i16>,
        back: u32,
        starts: u32,
        broken: bool,
    }
    struct Card(Rc<RefCell<Sim>>);
    impl Device for Card {
        fn frames(&self) -> u32 {
            self.0.borrow().buffer.len() as u32
        }
        fn prepare(&mut self) -> Result<(), Failed> {
            Ok(())
        }
        fn play(&mut self) -> Result<(), Failed> {
            let mut s = self.0.borrow_mut();
            s.playing = true;
            s.starts += 1;
            Ok(())
        }
        fn stop(&mut self) -> Result<(), Failed> {
            self.0.borrow_mut().playing = false;
            Ok(())
        }
        fn position(&mut self) -> Result<Position, Failed> {
            let s = self.0.borrow();
            let size = s.buffer.len() as u64;
            let ahead = if s.playing { s.ahead } else { 0 };
            if s.broken { Err(Failed) } else { Ok(Position { play: ((s.at + size - u64::from(s.back)) % size) as u32, read: ((s.at + ahead) % size) as u32, total: None }) }
        }
        fn write(&mut self, frame: u32, samples: &[u8]) {
            let mut s = self.0.borrow_mut();
            for (i, f) in samples.chunks(4).enumerate() {
                s.buffer[frame as usize + i] = i16::from_le_bytes([f[0], f[1]]);
            }
        }
    }

    fn pass(card: &Rc<RefCell<Sim>>, frames: u64) {
        let mut s = card.borrow_mut();
        for _ in 0..if s.playing { frames } else { 0 } {
            let v = s.buffer[((s.at + s.ahead) % s.buffer.len() as u64) as usize];
            s.heard.push(v);
            s.at += 1;
        }
    }

    type All = (Output<Card, Side>, Rc<RefCell<Sim>>, Rc<RefCell<Program>>);
    fn all(size: usize, at: u64, ahead: u64) -> All {
        let f = Format::parse(&[1, 0, 2, 0, 0x80, 0xBB, 0, 0, 0, 0xEE, 2, 0, 4, 0, 16, 0]).unwrap();
        let card = Rc::new(RefCell::new(Sim { buffer: std::vec![0; size], at, ahead, playing: false, heard: Vec::new(), back: 0, starts: 0, broken: false }));
        let program = Rc::new(RefCell::new(Program::default()));
        let mut mixer = Mixer::new(f, PERIOD, 4, usize::MAX, false).unwrap();
        let s = Stream::new(Side(program.clone()), f, NonZeroU32::new(RING).unwrap(), f, PERIOD).unwrap();
        assert!(mixer.add(ID, Box::new(s)).is_ok());
        (Output::new(Card(card.clone()), mixer, 48_000 * STEP).unwrap(), card, program)
    }
    const ID: StreamId = StreamId::MIN;

    /// The next value of the program's ramp.
    fn after(v: i16) -> i16 {
        if v == RING as i16 { 1 } else { v + 1 }
    }

    #[test]
    fn every_byte_is_written_wherever_a_frame_begins() {
        let samples: Vec<u8> = (1..=40).collect();
        for at in 0..9 {
            for bytes in 0..=samples.len() {
                let (first, middle, last) = words(at, &samples[..bytes]);
                assert!(first.len() < 4 && last.len() < 4 && middle.len() % 4 == 0);
                assert!(middle.is_empty() || (at + first.len()) % 4 == 0, "{at} {bytes}");
                assert_eq!([first, middle, last].concat(), samples[..bytes], "{at} {bytes}");
            }
        }
    }

    #[test]
    fn a_position_that_stands_still_is_a_failure() {
        for every in [100u64, 470, 480, 481, 500, 719, 960] {
            let (mut o, card, program) = all(960, 0, 0);
            o.mixer().get(ID).unwrap().start();
            o.turn(|| 0).unwrap();
            o.turn(|| 0).unwrap();
            let failed = (1..=300).find(|i| o.turn(|| i * every * STEP).is_err()).unwrap() * every;
            // half a second, or longer if the looks are further apart than half a buffer
            let least = 24_000 * every.max(480) / 480;
            assert!((least..=least + every).contains(&failed), "{every}: {failed}");
            if every < 720 {
                assert_eq!((o.gaps(), program.borrow().status.consumed), (0, 960), "{every}: nothing was played");
            }
            assert!(card.borrow().playing);
            o.halt();
            assert!(!card.borrow().playing);
        }
    }

    #[test]
    fn a_pause_between_time_and_position_is_no_turn() {
        // the thread loses the processor for almost a whole buffer, right before or right after it reads the position
        for after_position in [false, true] {
            let (mut o, card, _) = all(960, 0, 0);
            o.mixer().get(ID).unwrap().start();
            o.turn(|| 0).unwrap();
            let (mut now, mut real) = (0, 0);
            for i in 0..200 {
                pass(&card, 480);
                (now, real) = (now + 480 * STEP, real + 480);
                let mut reads = 0;
                o.turn(|| {
                    reads += 1;
                    let early = now;
                    let hit = i % 50 == 7 && reads == if after_position { 2 } else { 1 };
                    if hit {
                        pass(&card, 900);
                        (now, real) = (now + 900 * STEP, real + 900);
                    }
                    if after_position { now } else { early }
                })
                .unwrap();
                assert_eq!(o.track.as_ref().unwrap().played, real, "look {i}");
            }
        }
    }

    #[test]
    fn after_sleep_the_device_has_time_to_move_again() {
        let (mut o, card, _) = all(960, 0, 0);
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        let mut now = 0;
        for _ in 0..100 {
            pass(&card, 480);
            now += 480 * STEP;
            o.turn(|| now).unwrap();
        }
        // an hour of sleep, then 0.4 s until the device plays again
        now += 3600 * 48_000 * STEP;
        for _ in 0..40 {
            o.turn(|| now).unwrap();
            now += 480 * STEP;
        }
        pass(&card, 480);
        o.turn(|| now).unwrap();
        assert_eq!(o.track.as_ref().unwrap().still, (0, 0));
    }

    #[test]
    fn a_device_that_moves_now_and_then_or_a_computer_that_slept_is_no_failure() {
        let (mut o, card, _) = all(960, 0, 0);
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        o.turn(|| 0).unwrap();
        let mut now = 0;
        // the position stands for 0.4 s, then the device goes on
        for _ in 0..5 {
            for _ in 0..40 {
                now += 480 * STEP;
                o.turn(|| now).unwrap();
            }
            pass(&card, 300);
            o.turn(|| now + 1).unwrap();
        }
        // a pause of whole turns, after which the position is the same
        for _ in 0..9 {
            now += 960 * 100 * STEP;
            o.turn(|| now).unwrap();
        }
        // every period is seen twice, once a moment too early
        let (mut o, card, _) = all(960, 0, 0);
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        o.turn(|| 0).unwrap();
        for i in 1..=200u64 {
            o.turn(|| (i * 480 - 1) * STEP).unwrap();
            pass(&card, 480);
            o.turn(|| i * 480 * STEP).unwrap();
        }
        let heard = &card.borrow().heard;
        assert!(heard.windows(2).all(|w| w[1] == after(w[0])));
        assert_eq!((o.gaps(), o.track.as_ref().unwrap().played), (0, 96_000));
    }

    #[test]
    fn sound_has_no_gap_when_signals_are_late_or_early() {
        for (size, at, ahead) in [(960, 0, 0), (960, 0, 64), (960, 313, 0), (1000, 77, 20), (1920, 5, 300)] {
            let (mut o, card, program) = all(size, at, ahead);
            assert_eq!(o.turn(|| 0), Ok(Next::Sleep));
            assert!(o.mixer().get(ID).unwrap().start());
            let mut now = 1000;
            assert_eq!((o.turn(|| now), o.turn(|| now)), (Ok(Next::Again), Ok(Next::Within(PERIOD))));
            for i in 0..2000u64 {
                // up to the last frame that is there
                let left = o.written() - o.track.as_ref().unwrap().played - ahead;
                let frames = [480, 300, 660, 100, 860, 480, 1, 0][i as usize % 8].min(left);
                pass(&card, frames);
                now += frames * STEP + i % 3;
                o.turn(|| now).unwrap();
            }
            let heard = &card.borrow().heard;
            assert!(heard.len() > 400_000);
            assert_eq!(heard[0], ahead as i16 + 1);
            assert!(heard.windows(2).all(|w| w[1] == after(w[0])), "{size} {at} {ahead}");
            assert_eq!(o.gaps(), 0);
            let s = program.borrow().status;
            let real = card.borrow().at - at;
            assert!(s.heard <= real && s.heard + 2 * size as u64 > real && s.lost == 0, "{s:?} {real}");
        }
    }

    #[test]
    fn after_a_gap_the_sound_goes_on_where_it_was() {
        for frames in [961, 1300, 1919, 4000, 100_123] {
            let (mut o, card, _) = all(960, 0, 0);
            o.mixer().get(ID).unwrap().start();
            o.turn(|| 0).unwrap();
            let mut now = 0;
            let mut go = |o: &mut Output<_, _>, frames| { pass(&card, frames); now += frames * STEP; o.turn(|| now).unwrap(); };
            for _ in 0..10 { go(&mut o, PERIOD.into()); }
            go(&mut o, frames);
            assert_eq!(o.gaps(), 1, "{frames}");
            let (from, played) = (card.borrow().heard.len(), o.track.as_ref().unwrap().played);
            assert_eq!(played, 4800 + frames, "whole turns are counted");
            for _ in 0..10 { go(&mut o, PERIOD.into()); }
            assert_eq!((o.gaps(), card.borrow().heard[from]), (1, 5761), "eleven times 480 and one buffer ahead were mixed before");
            assert!(card.borrow().heard[from..].windows(2).all(|w| w[1] == after(w[0])));
        }
    }

    #[test]
    fn a_position_that_is_a_little_behind_leaves_time_for_a_late_signal() {
        for back in [1, 7, 48, 200, 239] {
            let (mut o, card, _) = all(960, 0, 0);
            o.mixer().get(ID).unwrap().start();
            assert_eq!(o.turn(|| 0), Ok(Next::Again));
            o.turn(|| 0).unwrap();
            card.borrow_mut().back = back;
            for i in 1..500 {
                // every second signal is 5 ms late
                let (frames, late) = if i % 2 == 0 { (240, 0) } else { (720, 240) };
                pass(&card, frames);
                o.turn(|| (i * u64::from(PERIOD) + late) * STEP).unwrap();
            }
            let heard = &card.borrow().heard;
            let bad = heard.windows(2).filter(|w| w[1] != after(w[0])).count();
            assert_eq!((bad, o.gaps()), (0, 0), "{back} frames behind");
        }
    }

    #[test]
    fn a_device_that_starts_slowly_has_made_no_turn() {
        let (mut o, card, _) = all(960, 0, 0);
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        // the call that started it took 40 ms
        let mut now = 1920 * STEP;
        o.turn(|| now).unwrap();
        for _ in 0..100 {
            pass(&card, PERIOD.into());
            now += u64::from(PERIOD) * STEP;
            o.turn(|| now).unwrap();
        }
        assert_eq!(o.gaps(), 0);
        assert!(card.borrow().heard.windows(2).all(|w| w[1] == after(w[0])));
    }

    #[test]
    fn a_position_that_goes_back_a_little_is_no_turn() {
        let (mut o, card, _) = all(960, 0, 0);
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        let mut now = 0;
        for i in 0..500u32 {
            pass(&card, 240);
            now += 240 * STEP;
            o.turn(|| now).unwrap();
            card.borrow_mut().back = 1 + i % 7;
            o.turn(|| now + 1).unwrap();
            card.borrow_mut().back = 0;
        }
        assert_eq!(o.gaps(), 0);
        assert!(card.borrow().heard.windows(2).all(|w| w[1] == after(w[0])));
    }

    #[test]
    fn the_device_rests_when_nothing_runs_and_starts_again() {
        let (mut o, card, program) = all(960, 0, 0);
        let mut now = 0;
        for round in 1..4 {
            o.mixer().get(ID).unwrap().start();
            o.turn(|| now).unwrap();
            let mut go = |o: &mut Output<_, _>, n: u32| { let mut r = Ok(Next::Sleep); for _ in 0..n { pass(&card, 480); now += 480 * STEP; r = o.turn(|| now); } r };
            go(&mut o, 20).unwrap();
            o.mixer().get(ID).unwrap().stop();
            assert_eq!(go(&mut o, 90), Ok(Next::Within(PERIOD)));
            let s = program.borrow().status;
            assert_eq!(s.heard, s.consumed, "the end has been heard");
            assert_eq!(go(&mut o, 20), Ok(Next::Sleep));
            assert!(!card.borrow().playing);
            assert_eq!(card.borrow().starts, round);
            now += 1_000_000_000;
        }
        assert_eq!(o.gaps(), 0);
        let all: Vec<i16> = card.borrow().heard.iter().copied().filter(|v| *v != 0).collect();
        assert!(all.windows(2).all(|w| w[1] == after(w[0])));
    }

    #[test]
    fn a_program_without_sound_is_silence_and_no_gap() {
        let (mut o, card, program) = all(960, 0, 0);
        program.borrow_mut().silent = true;
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        for i in 1..100 { pass(&card, 480); o.turn(|| i * 480 * STEP).unwrap(); }
        assert_eq!(o.gaps(), 0);
        assert!(card.borrow().heard.iter().all(|v| *v == 0));
    }

    #[test]
    fn a_broken_device_is_an_error() {
        let (mut o, card, _) = all(960, 0, 0);
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        card.borrow_mut().broken = true;
        assert_eq!(o.turn(|| 1), Err(Failed));
        let f = o.mixer().device();
        let small = Rc::new(RefCell::new(Sim { buffer: std::vec![0; 959], at: 0, ahead: 0, playing: false, heard: Vec::new(), back: 0, starts: 0, broken: false }));
        assert!(Output::<_, Side>::new(Card(small), Mixer::new(f, PERIOD, 1, 0, true).unwrap(), 1).is_err());
    }

    #[test]
    fn only_whole_and_large_enough_buffers_are_used() {
        assert!(buffer_is_usable(0x10000, 3840, 4, 480) && buffer_is_usable(0x10880, 3840, 4, 480) && buffer_is_usable(0x10000, 4096, 8, 100));
        for (address, bytes, frame, period) in [
            (0x10000, 0, 4, 480),
            (0x10000, 3836, 4, 480),
            (0x10000, 3842, 4, 480),
            (0x10000, 4096, 6, 100),
            (0x10002, 3840, 4, 480),
            (0x10000, (16 << 20) + 4, 4, 480),
            (0x10000, u32::MAX, 4, 480),
            (usize::MAX - 3, 3840, 4, 480),
            (0x10000, 3840, 0, 480),
            (0x10000, 3840, 4, 0),
            (0x10000, 3840, u32::MAX, u32::MAX),
        ] {
            assert!(!buffer_is_usable(address, bytes, frame, period), "{address:#x} {bytes} {frame} {period}");
        }
    }

    /// Looks at a device that counts, two or three times in each period and at uneven times. Its clock is faster than ours by
    /// `faster` millionths. Gives the period in which it was called broken.
    fn count(rate: u64, period: u64, faster: u64, periods: u64) -> Option<u64> {
        const STEPS: u64 = 10_000_000;
        let mut t = Track { size: period * 4, rate, steps: STEPS, offset: 0, played: 0, time: None, still: (0, 0), total: 0, ahead: 0 };
        let mut dice = 1u64;
        for k in 1..=periods {
            let time = |frames: u64| (u128::from(frames) * u128::from(STEPS) * 1_000_000 / (u128::from(rate) * u128::from(1_000_000 + faster))) as u64;
            for look in 0..2 + k % 2 {
                dice = dice.wrapping_mul(6_364_136_223_846_793_005).wrapping_add(1_442_695_040_888_963_407);
                let now = time(k * period) + look * time(period) / 4 + (dice >> 33) % (time(period) / 8);
                let play = (k * period % (period * 4)) as u32;
                if t.update(Position { play, read: play, total: Some(k * period) }, now).is_err() {
                    return Some(k);
                }
            }
        }
        assert_eq!(t.played, periods * period);
        None
    }

    #[test]
    fn a_device_with_a_fast_clock_plays_for_a_day() {
        const DAY: u64 = 24 * 3600 * 100;
        for (rate, period) in [(48_000, 480), (44_100, 441)] {
            for faster in [0, 200, 5_000] {
                assert_eq!(count(rate, period, faster, DAY), None, "{rate} Hz, {faster}");
            }
        }
    }

    #[test]
    fn a_device_that_gives_everything_back_at_once_is_found() {
        // a hundred times too fast: broken after a little more than a second of sound
        let k = count(48_000, 480, 99_000_000, 1_000).unwrap();
        assert!((100..200).contains(&k), "{k}");
    }
}
