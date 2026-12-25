// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     One playback stream inside the engine
// COPYRIGHT:   Copyright 2026 Leeway Open Software

use crate::history::History;
use alloc::vec::Vec;
use core::num::NonZeroU32;
use orosi_audio_dsp::channels::Matrix;
use orosi_audio_dsp::format::decode;
use orosi_audio_dsp::mix::{add, Gain, Volumes};
use orosi_audio_dsp::resample::Resampler;
use orosi_audio_dsp::{zeroed, Refused};
use orosi_audio_proto::counter::{Fault, Reader, Span};
use orosi_audio_proto::format::Format;

/// Shared memory and event of one stream. Every call works on plain copies.
pub trait Port {
    /// The program's counter, read once: frames that it has written, or read if it records.
    fn written(&mut self) -> u64;
    /// Copies samples out of the ring. Offsets are inside the ring, `out` never crosses its end.
    fn copy(&mut self, offset: usize, out: &mut [u8]);
    /// For a recording: copies samples into the ring, in the same way.
    fn store(&mut self, offset: usize, samples: &[u8]);
    fn publish(&mut self, status: Status);
    /// Tells the program that there is room again, or sound.
    fn signal(&mut self);
}

/// What the program may see. For a recording, `consumed` is what was written for it.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Status {
    pub consumed: u64,
    pub heard: u64,
    /// Performance counter that belongs to `heard`.
    pub time: u64,
    pub lost: u64,
    pub faulted: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum State {
    Stopped,
    Running,
    /// The program wrote an impossible counter. Only closing the stream helps.
    Faulted,
}

/// The device side of one period.
#[derive(Clone, Copy, Debug)]
pub struct Moment {
    /// Device frame at which this period will be heard first.
    pub mixed: u64,
    /// Device frames that have been heard, and when that was measured.
    pub played: u64,
    pub time: u64,
}

pub struct Stream<P> {
    port: P,
    format: Format,
    state: State,
    reader: Reader,
    resampler: Option<Resampler>,
    map: Matrix,
    gain: Gain,
    history: History,
    /// device frames by which the rate converter is late
    late: u64,
    /// value of the counter at the last reset
    base: u64,
    heard: u64,
    time: u64,
    lost: u64,
    raw: Vec<u8>,
    samples: Vec<f32>,
    at_rate: Vec<f32>,
    mapped: Vec<f32>,
}

/// At least the memory that a stream will hold. The service counts with it before it asks the engine.
pub fn most_bytes(format: Format, device: Format, period: u32) -> u64 {
    let (from, to) = (format.rate(), device.rate().max(1));
    let input = u64::from(period.saturating_mul(from).div_ceil(to)).saturating_add(3);
    let period = u64::from(period);
    let (channels, float) = (format.channels() as u64, size_of::<f32>() as u64);
    let samples = |frames: u64, channels: u64| frames.saturating_mul(channels).saturating_mul(float);
    let converter = if from == to { 0 } else { Resampler::most_bytes(format.rate(), device.rate(), format.channels()).saturating_add(samples(period, channels)) };
    [input.saturating_mul(u64::from(format.frame_bytes())), samples(input, channels), samples(period, device.channels() as u64), converter].into_iter().fold(2048, u64::saturating_add)
}

impl<P: Port> Stream<P> {
    /// `Unsupported` if the format cannot be converted for this device.
    pub fn new(port: P, format: Format, capacity: NonZeroU32, device: Format, period: u32) -> Result<Self, Refused> {
        let period = period as usize;
        let resampler = if format.rate() == device.rate() { None } else { Some(Resampler::new(format.rate(), device.rate(), format.channels())?) };
        // one frame more than the average need, because the need changes by one between periods
        let input = resampler.as_ref().map_or(period, |r| r.input_needed(period).max(period * format.rate() as usize / device.rate() as usize + 2));
        Ok(Self {
            port,
            format,
            state: State::Stopped,
            reader: Reader::new(capacity),
            map: Matrix::new(format.channels(), format.mask(), device.channels(), device.mask()).ok_or(Refused::Unsupported)?,
            gain: Gain::full(),
            history: History::default(),
            late: resampler.as_ref().map_or(0, |r| r.delay_frames() as u64 * u64::from(device.rate()) / u64::from(format.rate())),
            base: 0,
            heard: 0,
            time: 0,
            lost: 0,
            raw: zeroed(input * format.frame_bytes() as usize)?,
            samples: zeroed(input * format.channels())?,
            at_rate: zeroed(if resampler.is_some() { period * format.channels() } else { 0 })?,
            mapped: zeroed(period * device.channels())?,
            resampler,
        })
    }

    /// Memory this stream holds, so that the engine can keep all of them below a limit.
    pub fn bytes(&self) -> usize {
        size_of::<Self>() + self.raw.capacity() + size_of::<f32>() * (self.samples.capacity() + self.at_rate.capacity() + self.mapped.capacity()) + self.resampler.as_ref().map_or(0, Resampler::bytes)
    }

    pub fn state(&self) -> State {
        self.state
    }

    pub fn start(&mut self) -> bool {
        let ok = self.state == State::Stopped;
        if ok {
            self.state = State::Running;
        }
        ok
    }

    pub fn stop(&mut self) -> bool {
        let ok = self.state == State::Running;
        if ok {
            self.state = State::Stopped;
        }
        ok
    }

    /// Drops waiting sound and sets the position back to 0. Only for a stopped stream.
    pub fn reset(&mut self) -> bool {
        if self.state != State::Stopped {
            return false;
        }
        let written = self.port.written();
        if self.reader.skip_to(written).is_err() {
            self.fault();
            return false;
        }
        self.base = written;
        (self.heard, self.lost) = (0, 0);
        self.history.clear();
        if let Some(r) = &mut self.resampler {
            r.clear();
        }
        self.publish();
        true
    }

    pub fn set_volumes(&mut self, v: Volumes) -> bool {
        let ok = self.gain.set(v);
        if self.state != State::Running {
            self.gain.arrive();
        }
        ok
    }

    pub fn port(&mut self) -> &mut P {
        &mut self.port
    }

    /// Adds one period of this stream to `mix`, which holds whole device frames.
    pub fn period(&mut self, mix: &mut [f32], device_channels: usize, now: Moment) {
        if self.state == State::Faulted {
            return;
        }
        let heard = self.history.heard(now.played);
        if heard != self.heard {
            (self.heard, self.time) = (heard, now.time);
        }
        if self.state == State::Running {
            if self.mix(mix, device_channels, now.mixed).is_err() {
                self.fault();
                return;
            }
            self.publish();
            self.port.signal();
        } else {
            self.publish();
        }
    }

    fn mix(&mut self, mix: &mut [f32], device_channels: usize, mixed: u64) -> Result<(), Fault> {
        let frames = mix.len() / device_channels.max(1);
        let written = self.port.written();
        let want = self.resampler.as_ref().map_or(frames, |r| r.input_needed(frames));
        let from = self.reader.position();
        let span = self.reader.take(written, want as u32)?;
        let got = (span.first + span.second) as usize;
        self.fetch(span);
        let channels = self.format.channels();
        let input = self.samples.get_mut(..want * channels).ok_or(Fault)?;
        decode(self.format.sample(), self.raw.get(..got * self.format.frame_bytes() as usize).ok_or(Fault)?, input);
        input.iter_mut().skip(got * channels).for_each(|v| *v = 0.0);
        if got < want {
            self.lost += (want - got) as u64;
        }
        let source = match &mut self.resampler {
            Some(r) => {
                let out = self.at_rate.get_mut(..frames * channels).ok_or(Fault)?;
                r.process(input, out);
                out
            }
            None => input,
        };
        let mapped = self.mapped.get_mut(..frames * device_channels).ok_or(Fault)?;
        self.gain.apply(source, channels);
        self.map.apply(source, mapped);
        add(mix, mapped);
        // at a very low rate a period can need no new frame, which is not a gap
        if got > 0 || want == 0 {
            let part = if got == want { frames as u64 } else { (frames as u64 * got as u64).div_ceil(want as u64) };
            self.history.note((mixed, mixed + part), (from - self.base, from - self.base + got as u64), self.late);
        }
        Ok(())
    }

    fn fetch(&mut self, span: Span) {
        let size = self.format.frame_bytes() as usize;
        let (first, second) = (span.first as usize * size, span.second as usize * size);
        if let Some((a, b)) = self.raw.get_mut(..first + second).and_then(|r| r.split_at_mut_checked(first)) {
            if !a.is_empty() {
                self.port.copy(span.start as usize * size, a);
            }
            if !b.is_empty() {
                self.port.copy(0, b);
            }
        }
    }

    fn fault(&mut self) {
        self.state = State::Faulted;
        self.publish();
        self.port.signal();
    }

    fn publish(&mut self) {
        self.port.publish(Status {
            consumed: self.reader.position(),
            heard: self.heard,
            time: self.time,
            lost: self.lost,
            faulted: self.state == State::Faulted,
        });
    }
}

#[cfg(test)]
mod memory_tests {
    use super::*;

    struct Nothing;
    impl Port for Nothing {
        fn written(&mut self) -> u64 {
            0
        }
        fn copy(&mut self, _: usize, _: &mut [u8]) {}
        fn store(&mut self, _: usize, _: &[u8]) {}
        fn publish(&mut self, _: Status) {}
        fn signal(&mut self) {}
    }

    fn pcm(rate: u32, channels: u16) -> Format {
        let mut b = [0; 16];
        let frame = channels * 2;
        for (at, v) in [(0, 1), (2, channels), (12, frame), (14, 16)] {
            b[at..at + 2].copy_from_slice(&u16::to_le_bytes(v));
        }
        b[4..8].copy_from_slice(&rate.to_le_bytes());
        b[8..12].copy_from_slice(&(rate * u32::from(frame)).to_le_bytes());
        Format::parse(&b).unwrap()
    }

    #[test]
    fn the_estimate_is_enough_and_not_far_off() {
        for from in [8_000, 11_025, 22_050, 44_100, 48_000, 96_000, 192_000, 384_000] {
            for to in [8_000, 44_100, 48_000, 192_000] {
                for channels in [1, 2, 6, 8] {
                    let (f, d) = (pcm(from, channels), pcm(to, 2));
                    let period = to / 100;
                    let real = Stream::new(Nothing, f, NonZeroU32::new(4800).unwrap(), d, period).unwrap().bytes() as u64;
                    let most = most_bytes(f, d, period);
                    assert!(most >= real && most <= real + real / 4 + 8192, "{from} to {to}, {channels} channels: {real}, counted {most}");
                }
            }
        }
    }
}
