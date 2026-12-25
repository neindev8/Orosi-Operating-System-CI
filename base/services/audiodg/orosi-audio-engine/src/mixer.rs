// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     All streams of one playback endpoint
// COPYRIGHT:   Copyright 2026 Leeway Open Software

use crate::stream::{Moment, Port, State, Stream};
use crate::tap::Tap;
use alloc::boxed::Box;
use alloc::vec::Vec;
use orosi_audio_dsp::format::encode;
use orosi_audio_dsp::limit::Limiter;
use orosi_audio_dsp::mix::Volumes;
use orosi_audio_dsp::{zeroed, Refused};
use orosi_audio_proto::format::Format;
use orosi_audio_proto::message::StreamId;

/// What a program has opened: it plays, or it records what is played.
pub enum Member<P> {
    Plays(Box<Stream<P>>),
    Records(Box<Tap<P>>),
}

impl<P> From<Box<Stream<P>>> for Member<P> {
    fn from(s: Box<Stream<P>>) -> Self {
        Self::Plays(s)
    }
}

impl<P> From<Box<Tap<P>>> for Member<P> {
    fn from(t: Box<Tap<P>>) -> Self {
        Self::Records(t)
    }
}

impl<P: Port> Member<P> {
    pub fn bytes(&self) -> usize {
        match self {
            Self::Plays(s) => s.bytes(),
            Self::Records(t) => t.bytes(),
        }
    }

    pub fn state(&self) -> State {
        match self {
            Self::Plays(s) => s.state(),
            Self::Records(t) => t.state(),
        }
    }

    pub fn start(&mut self) -> bool {
        match self {
            Self::Plays(s) => s.start(),
            Self::Records(t) => t.start(),
        }
    }

    pub fn stop(&mut self) -> bool {
        match self {
            Self::Plays(s) => s.stop(),
            Self::Records(t) => t.stop(),
        }
    }

    pub fn reset(&mut self) -> bool {
        match self {
            Self::Plays(s) => s.reset(),
            Self::Records(t) => t.reset(),
        }
    }

    /// A recording has no volume here. Its program changes the samples itself.
    pub fn set_volumes(&mut self, v: Volumes) -> bool {
        match self {
            Self::Plays(s) => s.set_volumes(v),
            Self::Records(_) => false,
        }
    }

    pub fn port(&mut self) -> &mut P {
        match self {
            Self::Plays(s) => s.port(),
            Self::Records(t) => t.port(),
        }
    }
}

pub struct Mixer<P> {
    device: Format,
    streams: Vec<(StreamId, Member<P>)>,
    /// kept here, because the list may have got more room than was asked for
    most_streams: usize,
    most_bytes: usize,
    bytes: usize,
    mix: Vec<f32>,
    limiter: Option<Limiter>,
    mixed: u64,
}

impl<P: Port> Mixer<P> {
    /// At most `streams` streams, which together hold at most `bytes`. The room for the list is taken now, so that adding one does not allocate.
    /// Shared sound needs the limiter. A program that has the device alone gets its samples through unchanged.
    pub fn new(device: Format, period: u32, streams: usize, bytes: usize, shared: bool) -> Result<Self, Refused> {
        let limiter = if shared { Some(Limiter::new(device.channels(), device.rate(), period)?) } else { None };
        let mut list = Vec::new();
        list.try_reserve_exact(streams).map_err(|_| Refused::NoMemory)?;
        Ok(Self { limiter, device, streams: list, most_streams: streams, most_bytes: bytes, bytes: 0, mix: zeroed(period as usize * device.channels())?, mixed: 0 })
    }

    pub fn device(&self) -> Format {
        self.device
    }

    pub fn is_empty(&self) -> bool {
        self.streams.is_empty()
    }

    /// Device frames mixed since the start.
    pub fn mixed(&self) -> u64 {
        self.mixed
    }

    /// At least one stream plays. Recordings alone do not keep the device going, as on Windows.
    pub fn is_running(&self) -> bool {
        self.streams.iter().any(|(_, s)| matches!(s, Member::Plays(_)) && s.state() == State::Running)
    }

    /// The device has gone on without us: the next period will be heard this many frames later.
    pub fn skip(&mut self, frames: u64) {
        self.mixed += frames;
    }

    pub fn period_frames(&self) -> u32 {
        (self.mix.len() / self.device.channels()) as u32
    }

    /// Gives the stream back if there is no room or the number is taken.
    pub fn add(&mut self, id: StreamId, stream: impl Into<Member<P>>) -> Result<(), Member<P>> {
        let stream = stream.into();
        let bytes = self.bytes.saturating_add(stream.bytes());
        if self.streams.len() >= self.most_streams || bytes > self.most_bytes || self.get(id).is_some() {
            return Err(stream);
        }
        self.bytes = bytes;
        self.streams.push((id, stream));
        Ok(())
    }

    /// The stream goes back to the caller, because freeing memory does not belong on the mixing thread.
    pub fn remove(&mut self, id: StreamId) -> Option<Member<P>> {
        let at = self.streams.iter().position(|s| s.0 == id)?;
        let s = self.streams.swap_remove(at).1;
        self.bytes -= s.bytes();
        Some(s)
    }

    pub fn get(&mut self, id: StreamId) -> Option<&mut Member<P>> {
        self.streams.iter_mut().find(|s| s.0 == id).map(|s| &mut s.1)
    }

    pub fn each(&mut self, mut f: impl FnMut(&mut Member<P>)) {
        self.streams.iter_mut().for_each(|(_, s)| f(s));
    }

    /// Mixes the next period into `out` and returns the frames. `played` device frames had been heard at `time`.
    pub fn period(&mut self, out: &mut [u8], played: u64, time: u64) -> usize {
        self.mix.fill(0.0);
        let late = self.limiter.as_ref().map_or(0, |l| l.delay_frames() as u64);
        let now = Moment { mixed: self.mixed + late, played, time };
        for (_, s) in &mut self.streams {
            if let Member::Plays(s) = s {
                s.period(&mut self.mix, self.device.channels(), now);
            }
        }
        if let Some(l) = &mut self.limiter {
            l.process(&mut self.mix);
        }
        for (_, s) in &mut self.streams {
            if let Member::Records(t) = s {
                t.period(&self.mix, time);
            }
        }
        let frames = encode(self.device.sample(), &self.mix, out) / self.device.channels();
        self.mixed += u64::from(self.period_frames());
        frames
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::stream::Status;
    use core::num::NonZeroU32;
    use std::cell::RefCell;
    use std::rc::Rc;

    /// A program: its ring, its counter and what it has seen.
    struct Program {
        ring: Vec<u8>,
        counter: u64,
        status: Status,
        signals: u32,
    }

    struct Side(Rc<RefCell<Program>>);

    impl Port for Side {
        fn written(&mut self) -> u64 {
            self.0.borrow().counter
        }
        fn copy(&mut self, offset: usize, out: &mut [u8]) {
            out.copy_from_slice(&self.0.borrow().ring[offset..offset + out.len()]);
        }
        fn store(&mut self, offset: usize, samples: &[u8]) {
            self.0.borrow_mut().ring[offset..offset + samples.len()].copy_from_slice(samples);
        }
        fn publish(&mut self, status: Status) {
            self.0.borrow_mut().status = status;
        }
        fn signal(&mut self) {
            self.0.borrow_mut().signals += 1;
        }
    }

    const PERIOD: u32 = 480;

    fn format(rate: u32, channels: u16, float: bool) -> Format {
        let block = channels * if float { 4 } else { 2 };
        let mut b = Vec::new();
        b.extend(if float { 3u16 } else { 1 }.to_le_bytes());
        b.extend(channels.to_le_bytes());
        b.extend(rate.to_le_bytes());
        b.extend((rate * u32::from(block)).to_le_bytes());
        b.extend(block.to_le_bytes());
        b.extend((block / channels * 8).to_le_bytes());
        Format::parse(&b).unwrap()
    }

    fn device() -> Format {
        format(48000, 2, false)
    }

    fn id(v: u64) -> StreamId {
        StreamId::new(v).unwrap()
    }

    fn open(m: &mut Mixer<Side>, n: u64, f: Format, capacity: u32) -> Rc<RefCell<Program>> {
        let p = Rc::new(RefCell::new(Program { ring: std::vec![0; (capacity * f.frame_bytes()) as usize], counter: 0, status: Status::default(), signals: 0 }));
        let s = Stream::new(Side(p.clone()), f, NonZeroU32::new(capacity).unwrap(), m.device(), m.period_frames()).unwrap();
        assert!(m.add(id(n), Box::new(s)).is_ok());
        assert!(m.get(id(n)).unwrap().start());
        p
    }

    /// Writes 16-bit frames; every channel gets the same value.
    fn write(p: &Rc<RefCell<Program>>, channels: usize, values: impl IntoIterator<Item = i16>) {
        let mut p = p.borrow_mut();
        let frames = p.ring.len() / (2 * channels);
        for v in values {
            let at = (p.counter % frames as u64) as usize * 2 * channels;
            for c in 0..channels {
                p.ring[at + 2 * c..at + 2 * c + 2].copy_from_slice(&v.to_le_bytes());
            }
            p.counter += 1;
        }
    }

    fn period(m: &mut Mixer<Side>, played: u64) -> Vec<i16> {
        let mut out = std::vec![0; PERIOD as usize * 4];
        assert_eq!(m.period(&mut out, played, played * 10), PERIOD as usize);
        out.chunks(4).map(|f| { assert_eq!(f[..2], f[2..]); i16::from_le_bytes([f[0], f[1]]) }).collect()
    }

    fn ramp(from: u32, n: u32) -> impl Iterator<Item = i16> {
        (from..from + n).map(|v| (v % 20000) as i16)
    }

    #[test]
    fn one_stream_passes_unchanged_across_the_end_of_its_ring() {
        let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, false).unwrap();
        let p = open(&mut m, 1, device(), 1056);
        for n in 0..50 {
            write(&p, 2, ramp(n * PERIOD, PERIOD));
            assert_eq!(period(&mut m, 0), ramp(n * PERIOD, PERIOD).collect::<Vec<_>>(), "period {n}");
        }
        let p = p.borrow();
        assert_eq!((p.status.consumed, p.status.lost, p.signals), (24000, 0, 50));
    }

    #[test]
    fn a_recording_hears_all_streams_together() {
        let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, false).unwrap();
        let r = Rc::new(RefCell::new(Program { ring: std::vec![0; 960 * 4], counter: 0, status: Status::default(), signals: 0 }));
        assert!(m.add(id(9), Box::new(Tap::new(Side(r.clone()), device(), NonZeroU32::new(960).unwrap(), device(), PERIOD).unwrap())).is_ok());
        assert!(m.get(id(9)).unwrap().start() && !m.is_running(), "it does not keep the device going");
        let (a, b) = (open(&mut m, 1, device(), 960), open(&mut m, 2, device(), 960));
        write(&a, 2, [1000; 480]);
        write(&b, 2, [300; 480]);
        assert_eq!(period(&mut m, 7), [1300; 480]);
        let heard = |p: &Rc<RefCell<Program>>| p.borrow().ring.chunks(2).take(960).map(|v| i16::from_le_bytes([v[0], v[1]])).collect::<Vec<_>>();
        assert_eq!(heard(&r), [1300; 960]);
        assert_eq!((r.borrow().status.consumed, r.borrow().status.time, r.borrow().signals), (480, 70, 1));
        // a broken one does not disturb the others
        r.borrow_mut().counter = 5000;
        write(&a, 2, [1000; 480]);
        assert_eq!(period(&mut m, 7), [1000; 480]);
        assert_eq!(m.get(id(9)).unwrap().state(), State::Faulted);
        assert!(m.remove(id(9)).is_some() && m.is_running());
    }

    #[test]
    fn closing_the_first_stream_leaves_the_others_alone() {
        let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, false).unwrap();
        let (a, b) = (open(&mut m, 1, device(), 960), open(&mut m, 2, device(), 960));
        write(&a, 2, [1000; 960]);
        write(&b, 2, [300; 960]);
        assert_eq!(period(&mut m, 0), [1300; 480]);
        assert!(m.remove(id(1)).is_some());
        assert_eq!(period(&mut m, 0), [300; 480]);
        assert!(m.remove(id(1)).is_none());
        assert_eq!(b.borrow().status.lost, 0);
    }

    #[test]
    fn a_bad_counter_stops_only_that_stream() {
        for bad in [u64::MAX, 961, 1 << 63] {
            let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, false).unwrap();
            let (a, b) = (open(&mut m, 1, device(), 960), open(&mut m, 2, device(), 960));
            write(&b, 2, [300; 960]);
            a.borrow_mut().counter = bad;
            assert_eq!(period(&mut m, 0), [300; 480]);
            assert_eq!(m.get(id(1)).unwrap().state(), State::Faulted);
            assert!(a.borrow().status.faulted && a.borrow().signals == 1);
            a.borrow_mut().counter = 0;
            assert!(!m.get(id(1)).unwrap().start() && !m.get(id(1)).unwrap().reset());
            assert_eq!(period(&mut m, 0), [300; 480]);
        }
        let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, false).unwrap();
        let a = open(&mut m, 1, device(), 960);
        write(&a, 2, [5; 500]);
        period(&mut m, 0);
        a.borrow_mut().counter = 100;
        period(&mut m, 0);
        assert_eq!(m.get(id(1)).unwrap().state(), State::Faulted, "a counter that goes back");
    }

    #[test]
    fn bad_samples_do_not_reach_another_stream() {
        let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, false).unwrap();
        let a = open(&mut m, 1, format(48000, 2, true), 960);
        let b = open(&mut m, 2, device(), 960);
        write(&b, 2, [300; 960]);
        for (n, v) in [f32::NAN, f32::INFINITY, f32::NEG_INFINITY].iter().cycle().take(1920).enumerate() {
            a.borrow_mut().ring[n * 4..n * 4 + 4].copy_from_slice(&v.to_le_bytes());
        }
        a.borrow_mut().counter = 960;
        assert_eq!(period(&mut m, 0), [300; 480]);
        assert_eq!(period(&mut m, 0), [300; 480]);
    }

    #[test]
    fn a_sample_of_128_silences_one_period_of_its_own_stream() {
        for (rate, channels) in [(48_000, 2), (44_100, 2), (48_000, 1)] {
            let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, true).unwrap();
            let a = open(&mut m, 1, format(rate, channels, true), rate / 10);
            let ring = (rate / 10 * u32::from(channels)) as usize;
            for n in 0..ring {
                // a very quiet stream, with one damaged sample in its fourth period
                let v: f32 = if n == ring * 35 / 100 { 128.0 } else { 0.01 };
                a.borrow_mut().ring[n * 4..n * 4 + 4].copy_from_slice(&v.to_le_bytes());
            }
            a.borrow_mut().counter = u64::from(rate / 10);
            let b = open(&mut m, 2, device(), 4800);
            write(&b, 2, [3000; 4800]);
            let loudest: Vec<_> = (0..9).map(|_| period(&mut m, 0).into_iter().fold((i16::MAX, 0), |(l, h), v| (l.min(v), h.max(v)))).collect();
            assert!(loudest[1..].iter().all(|(low, high)| *low >= 2940 && *high <= 3400), "{rate} {channels}: {loudest:?}");
            assert!(loudest.iter().any(|(low, _)| *low <= 3010) && loudest[8].1 >= 3300, "{rate} {channels}: {loudest:?}");
            assert_eq!(a.borrow().status.lost, 0);
        }
    }

    #[test]
    fn an_empty_buffer_is_silence_and_is_counted() {
        let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, false).unwrap();
        let p = open(&mut m, 1, device(), 960);
        write(&p, 2, [700; 100]);
        let out = period(&mut m, 0);
        assert!(out[..100].iter().all(|v| *v == 700) && out[100..].iter().all(|v| *v == 0));
        assert_eq!(period(&mut m, 0), [0; 480]);
        assert_eq!((p.borrow().status.consumed, p.borrow().status.lost), (100, 860));
        write(&p, 2, [700; 480]);
        assert_eq!(period(&mut m, 0), [700; 480]);
    }

    #[test]
    fn position_follows_what_is_heard_and_stands_still_in_a_gap() {
        let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, false).unwrap();
        let p = open(&mut m, 1, device(), 960);
        let heard = |p: &Rc<RefCell<Program>>| p.borrow().status.heard;
        write(&p, 2, [1; 480]);
        period(&mut m, 0); // stream 0..480 at device 0..480
        period(&mut m, 240); // nothing written: gap at device 480..960
        assert_eq!(heard(&p), 240);
        write(&p, 2, [1; 480]);
        period(&mut m, 700); // stream 480..960 at device 960..1440
        assert_eq!(heard(&p), 480);
        assert!(m.get(id(1)).unwrap().stop());
        period(&mut m, 1200);
        assert_eq!((heard(&p), p.borrow().status.time), (720, 12000));
        period(&mut m, 3000);
        assert_eq!(heard(&p), 960);
        assert!(m.get(id(1)).unwrap().reset());
        assert_eq!((heard(&p), p.borrow().status.consumed), (0, 960));
        assert!(m.get(id(1)).unwrap().start());
        write(&p, 2, [9; 480]);
        assert_eq!(period(&mut m, 3000), [9; 480]);
    }

    #[test]
    fn a_stopped_stream_is_silent_and_keeps_its_sound() {
        let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, false).unwrap();
        let p = open(&mut m, 1, device(), 960);
        write(&p, 2, [50; 960]);
        assert!(m.get(id(1)).unwrap().stop() && !m.get(id(1)).unwrap().stop());
        assert_eq!(period(&mut m, 0), [0; 480]);
        assert_eq!((p.borrow().status.consumed, p.borrow().signals), (0, 0));
        assert!(m.get(id(1)).unwrap().start() && !m.get(id(1)).unwrap().start() && !m.get(id(1)).unwrap().reset());
        assert_eq!(period(&mut m, 0), [50; 480]);
    }

    #[test]
    fn volumes_belong_to_the_channels_of_the_program() {
        let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, false).unwrap();
        let p = open(&mut m, 1, device(), 4800);
        let volumes = |left, right| [left, right, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0];
        let hear = |m: &mut Mixer<Side>| {
            let mut out = std::vec![0; PERIOD as usize * 4];
            assert_eq!(m.period(&mut out, 0, 0), PERIOD as usize);
            out.chunks(4).map(|f| (i16::from_le_bytes([f[0], f[1]]), i16::from_le_bytes([f[2], f[3]]))).collect::<Vec<_>>()
        };
        write(&p, 2, [8000; 1920]);
        let s = m.get(id(1)).unwrap();
        assert!(s.stop() && s.set_volumes(volumes(0.0, 0.5)) && s.start());
        assert_eq!(hear(&mut m), [(0, 4000); 480], "from the first frame");
        // while it plays, the volume moves over one period
        assert!(m.get(id(1)).unwrap().set_volumes(volumes(1.0, 0.5)));
        let moving = hear(&mut m);
        assert!(moving.windows(2).all(|w| (16..=17).contains(&(w[1].0 - w[0].0)) && w[1].1 == 4000));
        assert_eq!(hear(&mut m), [(8000, 4000); 480]);
        assert!(!m.get(id(1)).unwrap().set_volumes(volumes(f32::NAN, 1.0)));
        assert_eq!(hear(&mut m), [(8000, 4000); 480]);
    }

    #[test]
    fn other_rates_and_channels_keep_time() {
        for (rate, channels) in [(44100, 2), (44100, 1), (22050, 6), (96000, 2), (8000, 1), (384000, 8), (1000, 2), (100, 2)] {
            let f = format(rate, channels, false);
            let mut m = Mixer::new(device(), PERIOD, 1, usize::MAX, false).unwrap();
            let p = open(&mut m, 1, f, rate / 10);
            let mut last = Vec::new();
            for n in 0..100 {
                let free = u64::from(rate / 10) - (p.borrow().counter - p.borrow().status.consumed);
                write(&p, usize::from(channels), std::iter::repeat_n(8000, free as usize));
                last = period(&mut m, n * 480);
            }
            let s = p.borrow().status;
            assert!(last.iter().all(|v| (7990..=8010).contains(v)), "{rate} {channels}: {:?}", &last[..8]);
            assert_eq!(s.lost, 0, "{rate} {channels}");
            assert!(s.consumed.abs_diff(u64::from(rate)) <= 1 + u64::from(rate) / 48000, "{rate} {channels}: {}", s.consumed);
            // the rate converter itself is late by 39 frames of the program
            assert!(s.heard <= s.consumed && s.heard + u64::from(rate) / 40 + 40 > s.consumed, "{rate} {channels}: {s:?}");
        }
    }

    #[test]
    fn loud_programs_together_stay_below_full_level_and_the_position_counts_the_delay() {
        let mut m = Mixer::new(device(), PERIOD, 4, usize::MAX, true).unwrap();
        let all: Vec<_> = (1..=4).map(|n| open(&mut m, n, device(), 960)).collect();
        for n in 0..20 {
            all.iter().for_each(|p| write(p, 2, [20000; 480]));
            let top = period(&mut m, n * 480).into_iter().max().unwrap();
            assert!(top <= 32277 && (n == 0 || top > 32200), "{n}: {top}");
        }
        // heard: 19 periods, less the 60 frames that the limiter holds back
        assert_eq!(all[0].borrow().status.heard, 19 * 480 - 60);
    }

    #[test]
    fn the_limit_and_double_numbers_are_refused() {
        let mut m = Mixer::new(device(), PERIOD, 2, usize::MAX, false).unwrap();
        let room = m.streams.capacity();
        for n in 0..room as u64 {
            open(&mut m, n + 1, device(), 960);
        }
        let spare = || Box::new(Stream::new(Side(Rc::new(RefCell::new(Program { ring: Vec::new(), counter: 0, status: Status::default(), signals: 0 }))), device(), NonZeroU32::MIN, device(), PERIOD).unwrap());
        assert!(m.add(id(99), spare()).is_err());
        m.remove(id(1));
        assert!(m.add(id(2), spare()).is_err());
        assert!(m.add(id(99), spare()).is_ok());
    }

    #[test]
    fn memory_has_a_limit() {
        let slow = Format::parse(&[1, 0, 1, 0, 0x40, 0x1F, 0, 0, 0x80, 0x3E, 0, 0, 2, 0, 16, 0]).unwrap(); // 8 kHz, mono, 16 bit
        let make = || Box::new(Stream::new(Side(Rc::new(RefCell::new(Program { ring: Vec::new(), counter: 0, status: Status::default(), signals: 0 }))), slow, NonZeroU32::MIN, device(), PERIOD).unwrap());
        let one = make().bytes();
        assert!(one > 257 * 64 * 4, "the table of the converter is counted: {one}");
        let mut m = Mixer::new(device(), PERIOD, 9, 2 * one + 1, false).unwrap();
        assert!(m.add(StreamId::MIN, make()).is_ok());
        assert!(m.add(StreamId::new(2).unwrap(), make()).is_ok());
        assert!(m.add(StreamId::new(3).unwrap(), make()).is_err());
        drop(m.remove(StreamId::MIN));
        assert!(m.add(StreamId::new(3).unwrap(), make()).is_ok());
    }
}
