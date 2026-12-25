// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     A playback device that takes its sound in packets
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! USB devices and older sound cards have no buffer that a program could share with them. They get one period after the
//! other and give each one back when they no longer need it. That is also the only thing that tells how much was played.

use crate::output::{Device, Failed, Position};

/// The way to the driver. Packets are used in turn, and each one is sent again only after it came back.
pub trait Line {
    fn prepare(&mut self) -> Result<(), Failed>;
    fn play(&mut self) -> Result<(), Failed>;
    /// Afterwards the driver has no packet any more.
    fn stop(&mut self) -> Result<(), Failed>;
    /// Copies one period into a packet and hands it over.
    fn send(&mut self, packet: usize, samples: &[u8]) -> Result<(), Failed>;
    fn is_back(&mut self, packet: usize) -> Result<bool, Failed>;
    /// Lets the mixing thread look again.
    fn wake(&mut self);
}

/// How many periods are on their way. Two would be enough for a driver that gives a packet back at the right moment, but
/// many use the next one well before.
pub const PACKETS: usize = 4;

pub struct Packets<L> {
    line: L,
    period: u32,
    bytes: usize,
    sent: u64,
    back: u64,
    failed: bool,
}

impl<L: Line> Packets<L> {
    /// `period` in frames of `frame` bytes.
    pub fn new(line: L, frame: u32, period: u32) -> Self {
        Self { line, period, bytes: period as usize * frame as usize, sent: 0, back: 0, failed: false }
    }

    pub fn line(&self) -> &L {
        &self.line
    }

    fn slot(count: u64) -> usize {
        (count % PACKETS as u64) as usize
    }

    fn give(&mut self, frame: u32, samples: &[u8]) -> Result<(), Failed> {
        let slot = Self::slot(self.sent);
        // the place follows from the position, which moves by whole periods
        if u64::from(frame) != slot as u64 * u64::from(self.period) || samples.len() != self.bytes || self.sent - self.back >= PACKETS as u64 {
            return Err(Failed);
        }
        self.line.send(slot, samples)?;
        self.sent += 1;
        // handing one over can swallow the signal of another one that came back meanwhile
        if self.line.is_back(Self::slot(self.back))? {
            self.line.wake();
        }
        Ok(())
    }
}

impl<L: Line> Device for Packets<L> {
    fn frames(&self) -> u32 {
        self.period.saturating_mul(PACKETS as u32)
    }

    fn prepare(&mut self) -> Result<(), Failed> {
        (self.sent, self.back, self.failed) = (0, 0, false);
        self.line.prepare()
    }

    fn play(&mut self) -> Result<(), Failed> {
        self.line.play()
    }

    fn stop(&mut self) -> Result<(), Failed> {
        self.line.stop()
    }

    fn position(&mut self) -> Result<Position, Failed> {
        while !self.failed && self.back < self.sent && self.line.is_back(Self::slot(self.back))? {
            self.back += 1;
        }
        if self.failed {
            return Err(Failed);
        }
        let at = Self::slot(self.back) as u32 * self.period;
        Ok(Position { play: at, read: at, total: Some(self.back * u64::from(self.period)) })
    }

    fn write(&mut self, frame: u32, samples: &[u8]) {
        // the next look at the position says it
        self.failed = self.failed || self.give(frame, samples).is_err();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::mixer::Mixer;
    use crate::output::{Next, Output};
    use crate::stream::{Port, Status, Stream};
    use core::num::NonZeroU32;
    use orosi_audio_proto::format::Format;
    use orosi_audio_proto::message::StreamId;
    use std::boxed::Box;
    use std::cell::RefCell;
    use std::collections::VecDeque;
    use std::rc::Rc;
    use std::vec::Vec;

    const PERIOD: u32 = 480;
    const RATE: u64 = 48_000;
    const RING: u32 = 30_000;

    #[derive(Default)]
    struct Wire {
        /// what the driver has, oldest first
        there: VecDeque<(usize, Vec<i16>)>,
        heard: Vec<i16>,
        running: bool,
        starts: u32,
        wakes: u32,
        gone: bool,
        /// a driver that gives everything back at once
        greedy: bool,
    }
    #[derive(Clone)]
    struct Cable(Rc<RefCell<Wire>>);
    impl Cable {
        fn play(&self, packets: usize) {
            let mut w = self.0.borrow_mut();
            for _ in 0..packets {
                if let Some((_, s)) = w.there.pop_front() {
                    w.heard.extend(s);
                }
            }
        }
    }
    impl Line for Cable {
        fn prepare(&mut self) -> Result<(), Failed> {
            assert!(self.0.borrow().there.is_empty());
            Ok(())
        }
        fn play(&mut self) -> Result<(), Failed> {
            let mut w = self.0.borrow_mut();
            assert_eq!(w.there.len(), PACKETS, "everything is there before the start");
            w.running = true;
            w.starts += 1;
            Ok(())
        }
        fn stop(&mut self) -> Result<(), Failed> {
            let mut w = self.0.borrow_mut();
            w.there.clear();
            w.running = false;
            Ok(())
        }
        fn send(&mut self, packet: usize, samples: &[u8]) -> Result<(), Failed> {
            let mut w = self.0.borrow_mut();
            assert!(w.there.iter().all(|(p, _)| *p != packet), "the driver still has packet {packet}");
            if w.gone {
                return Err(Failed);
            }
            let s = samples.chunks(4).map(|f| i16::from_le_bytes([f[0], f[1]])).collect();
            if !(w.greedy && w.running) {
                w.there.push_back((packet, s));
            }
            Ok(())
        }
        fn is_back(&mut self, packet: usize) -> Result<bool, Failed> {
            let w = self.0.borrow();
            if w.gone { Err(Failed) } else { Ok(w.there.iter().all(|(p, _)| *p != packet)) }
        }
        fn wake(&mut self) {
            self.0.borrow_mut().wakes += 1;
        }
    }

    struct Side(Rc<RefCell<Status>>);
    impl Port for Side {
        fn written(&mut self) -> u64 {
            self.0.borrow().consumed + u64::from(RING)
        }
        fn copy(&mut self, offset: usize, out: &mut [u8]) {
            for (i, f) in out.chunks_mut(4).enumerate() {
                let v = ((offset / 4 + i) as i16 + 1).to_le_bytes();
                f.copy_from_slice(&[v[0], v[1], v[0], v[1]]);
            }
        }
        fn store(&mut self, _: usize, _: &[u8]) {}
        fn publish(&mut self, status: Status) {
            *self.0.borrow_mut() = status;
        }
        fn signal(&mut self) {}
    }

    const ID: StreamId = StreamId::MIN;
    type All = (Output<Packets<Cable>, Side>, Cable, Rc<RefCell<Status>>);

    fn all() -> All {
        let f = Format::parse(&[1, 0, 2, 0, 0x80, 0xBB, 0, 0, 0, 0xEE, 2, 0, 4, 0, 16, 0]).unwrap();
        let (cable, status) = (Cable(Rc::default()), Rc::new(RefCell::new(Status::default())));
        let mut mixer = Mixer::new(f, PERIOD, 4, usize::MAX, false).unwrap();
        let s = Stream::new(Side(status.clone()), f, NonZeroU32::new(RING).unwrap(), f, PERIOD).unwrap();
        assert!(mixer.add(ID, Box::new(s)).is_ok());
        (Output::new(Packets::new(cable.clone(), 4, PERIOD), mixer, RATE).unwrap(), cable, status)
    }

    fn is_whole(heard: &[i16]) -> bool {
        heard.windows(2).all(|w| w[1] == if w[0] == RING as i16 { 1 } else { w[0] + 1 })
    }

    #[test]
    fn sound_is_whole_whether_packets_come_back_one_by_one_or_together() {
        let (mut o, cable, status) = all();
        o.mixer().get(ID).unwrap().start();
        assert_eq!(o.turn(|| 0), Ok(Next::Again));
        let mut now = 0;
        for i in 0..3000usize {
            // three in one go leave one on its way
            let n = [1, 0, 2, 1, 1, 3, 0, 0][i % 8];
            cable.play(n);
            now += u64::from(PERIOD);
            assert_eq!(o.turn(|| now), Ok(Next::Within(PERIOD)));
            assert_eq!(cable.0.borrow().there.len(), PACKETS);
        }
        let heard = &cable.0.borrow().heard;
        assert!(heard.len() == 3000 * PERIOD as usize && heard[0] == 1 && is_whole(heard));
        assert_eq!((o.gaps(), status.borrow().heard), (0, heard.len() as u64));
    }

    #[test]
    fn when_all_packets_are_back_there_is_a_gap_and_nothing_is_lost() {
        let (mut o, cable, _) = all();
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        let mut now = 0;
        for i in 1..=100 {
            let n = if i % 10 == 0 { PACKETS } else { 1 };
            cable.play(n);
            // much longer than the packets lasted
            now += u64::from(PERIOD) * if n == 1 { 1 } else { 9 };
            o.turn(|| now).unwrap();
        }
        assert_eq!(o.gaps(), 10);
        assert!(is_whole(&cable.0.borrow().heard));
    }

    #[test]
    fn a_pause_is_one_gap_when_the_packets_come_back_one_by_one() {
        let (mut o, cable, _) = all();
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        let mut now = 0;
        for i in 1..=100 {
            // the thread sleeps for less, then for more than the four packets last
            now += u64::from(PERIOD) * if i % 20 == 0 { 5 } else if i % 20 == 10 { 3 } else { 1 };
            cable.play(1);
            o.turn(|| now).unwrap();
        }
        assert_eq!(o.gaps(), 5);
        assert!(is_whole(&cable.0.borrow().heard));
    }

    #[test]
    fn a_pause_is_one_gap_however_the_packets_come_back() {
        for looks in [&[4][..], &[1, 3], &[0, 4], &[0, 0, 1, 3], &[2, 0, 2], &[0, 1, 1, 1, 1]] {
            let (mut o, cable, _) = all();
            o.mixer().get(ID).unwrap().start();
            o.turn(|| 0).unwrap();
            let mut now = 0;
            for round in 1..=5 {
                for _ in 0..3 {
                    now += u64::from(PERIOD);
                    cable.play(1);
                    o.turn(|| now).unwrap();
                }
                now += u64::from(PERIOD) * 60;
                for packets in looks {
                    cable.play(*packets);
                    o.turn(|| now).unwrap();
                    now += 1;
                }
                assert_eq!(o.gaps(), round, "{looks:?}");
            }
            assert!(is_whole(&cable.0.borrow().heard));
        }
    }

    #[test]
    fn it_rests_and_starts_again_from_the_first_packet() {
        let (mut o, cable, _) = all();
        let mut now = 0;
        for round in 1..4 {
            o.mixer().get(ID).unwrap().start();
            let mut go = |o: &mut Output<_, _>, n| {
                (0..n).fold(Ok(Next::Sleep), |_, _| {
                    cable.play(1);
                    now += u64::from(PERIOD);
                    o.turn(|| now)
                })
            };
            go(&mut o, 23).unwrap();
            o.mixer().get(ID).unwrap().stop();
            assert_eq!(go(&mut o, 130), Ok(Next::Sleep));
            assert!(!cable.0.borrow().running && cable.0.borrow().starts == round);
        }
        assert_eq!(o.gaps(), 0);
        let sound: Vec<i16> = cable.0.borrow().heard.iter().copied().filter(|v| *v != 0).collect();
        assert!(is_whole(&sound));
    }

    #[test]
    fn a_device_that_is_gone_stands_still_or_runs_away_is_a_failure() {
        let (mut o, cable, _) = all();
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        cable.0.borrow_mut().gone = true;
        assert_eq!(o.turn(|| 480), Err(Failed));

        let (mut o, _, _) = all();
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        let failed = (1..200u64).find(|i| o.turn(|| i * 480).is_err()).unwrap();
        assert!((50..=52).contains(&failed), "half a second: {failed}");

        let (mut o, cable, _) = all();
        o.mixer().get(ID).unwrap().start();
        o.turn(|| 0).unwrap();
        (cable.0.borrow_mut().greedy, cable.0.borrow_mut().running) = (true, true);
        cable.play(PACKETS);
        let failed = (1..200u64).find(|_| o.turn(|| 10).is_err()).unwrap();
        assert!((25..=27).contains(&failed), "a second of sound at once: {failed}");
        assert!(cable.0.borrow().wakes > 0);
    }

    #[test]
    fn only_whole_periods_in_turn_are_taken() {
        for (frame, bytes) in [(1, 1920), (480, 1920), (0, 1916), (0, 0)] {
            let mut p = Packets::new(Cable(Rc::default()), 4, PERIOD);
            p.write(frame, &std::vec![0; bytes]);
            assert_eq!(p.position(), Err(Failed), "{frame} {bytes}");
        }
        let mut p = Packets::new(Cable(Rc::default()), 4, PERIOD);
        for i in 0..=PACKETS as u32 {
            assert!(p.position().is_ok());
            p.write(i % PACKETS as u32 * PERIOD, &[0; 1920]);
        }
        assert_eq!(p.position(), Err(Failed), "one more than there are");
    }
}
