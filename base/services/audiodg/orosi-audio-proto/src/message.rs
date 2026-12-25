// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Requests from the audio service to the engine, and the answers
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! Every message has the same size. Fields that a request does not use must be zero, so that a later version can give them a meaning.

use crate::format::{Format, MAX_BYTES, MAX_CHANNELS};
use crate::layout::section_bytes;
use core::num::{NonZeroU32, NonZeroU64};
pub use orosi_audio_dsp::mix::{Volumes, VOLUMES};

pub const MESSAGE_BYTES: usize = 96;
const _: () = assert!(VOLUMES == MAX_CHANNELS as usize);
const MAGIC: u32 = 0x4351_534F; // "OSQC"
const VERSION: u32 = 1;

/// Number of a stream, given by the service and never used twice.
pub type StreamId = NonZeroU64;
/// Number of an endpoint, given by the service each time it opens a device and never used twice.
pub type EndpointId = NonZeroU32;
/// Number of a handle that the service has duplicated into the engine.
pub type HandleNumber = NonZeroU32;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Flow {
    Playback,
    Capture,
    Loopback,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Command {
    /// `pin` is an open pin of a playback device, which plays `format`. The number of the endpoint is new. The answer comes at
    /// once, and `LookDevice` says how far it is.
    OpenDevice { endpoint: EndpointId, period: NonZeroU32, pin: HandleNumber, format: Format },
    /// Ends the streams of the endpoint too. The answer comes at once, and `LookDevice` says when the device is free.
    CloseDevice(EndpointId),
    /// Asks how far opening or closing is.
    LookDevice(EndpointId),
    Open { stream: StreamId, endpoint: EndpointId, flow: Flow, format: Format, capacity: NonZeroU32, engine_section: HandleNumber, client_section: HandleNumber },
    Start(StreamId),
    Stop(StreamId),
    Reset(StreamId),
    SetVolumes(StreamId, Volumes),
    SetEvent(StreamId, HandleNumber),
    Close(StreamId),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MessageError {
    Header,
    Operation,
    /// A field has a value that is not allowed, or an unused field is not zero.
    Field,
}

/// A request and the number that its answer repeats.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Request {
    pub sequence: u32,
    pub command: Command,
}

// offsets: 0 magic, 4 version, 8 operation, 12 sequence, 16 stream, 24..40 four numbers, 40 format, 80..96 zero.
// Volumes are eight numbers from 24.
const NUMBERS_AT: usize = 24;
const FORMAT_AT: usize = 40;

impl Request {
    pub fn to_bytes(self) -> [u8; MESSAGE_BYTES] {
        let (op, stream, n, format) = match self.command {
            Command::OpenDevice { endpoint, period, pin, format } => (10, 0, [endpoint.get(), period.get(), pin.get(), 0], format.to_bytes()),
            Command::CloseDevice(e) => (11, 0, [e.get(), 0, 0, 0], [0; MAX_BYTES]),
            Command::LookDevice(e) => (12, 0, [e.get(), 0, 0, 0], [0; MAX_BYTES]),
            Command::Open { stream, endpoint, flow, format, capacity, engine_section, client_section } => {
                let op = match flow { Flow::Playback => 1, Flow::Capture => 2, Flow::Loopback => 3 };
                (op, stream.get(), [endpoint.get(), capacity.get(), engine_section.get(), client_section.get()], format.to_bytes())
            }
            Command::Start(s) => (4, s.get(), [0; 4], [0; MAX_BYTES]),
            Command::Stop(s) => (5, s.get(), [0; 4], [0; MAX_BYTES]),
            Command::Reset(s) => (6, s.get(), [0; 4], [0; MAX_BYTES]),
            Command::SetVolumes(s, _) => (7, s.get(), [0; 4], [0; MAX_BYTES]),
            Command::SetEvent(s, h) => (8, s.get(), [h.get(), 0, 0, 0], [0; MAX_BYTES]),
            Command::Close(s) => (9, s.get(), [0; 4], [0; MAX_BYTES]),
        };
        let mut b = header(op, self.sequence);
        b[16..24].copy_from_slice(&stream.to_le_bytes());
        for (d, v) in b[NUMBERS_AT..FORMAT_AT].chunks_exact_mut(4).zip(n) {
            d.copy_from_slice(&v.to_le_bytes());
        }
        b[FORMAT_AT..FORMAT_AT + MAX_BYTES].copy_from_slice(&format);
        if let Command::SetVolumes(_, volumes) = self.command {
            for (d, v) in b[NUMBERS_AT..].chunks_exact_mut(4).zip(volumes) {
                d.copy_from_slice(&v.to_le_bytes());
            }
        }
        b
    }

    pub fn parse(b: &[u8; MESSAGE_BYTES]) -> Result<Self, MessageError> {
        let (op, sequence) = check_header(b)?;
        let stream = u64::from(word(b, 16)) | u64::from(word(b, 20)) << 32;
        let n = [word(b, 24), word(b, 28), word(b, 32), word(b, 36)];
        let used = match op { 1..=3 | 10 => 80, 7 => 56, 8 | 11 | 12 => 28, _ => 24 };
        if b.iter().skip(used).any(|v| *v != 0) {
            return Err(MessageError::Field);
        }
        let number = |v| NonZeroU32::new(v).ok_or(MessageError::Field);
        let format = || b.get(FORMAT_AT..FORMAT_AT + MAX_BYTES).and_then(|f| Format::parse(f).ok()).ok_or(MessageError::Field);
        if matches!(op, 10..=12) {
            if stream != 0 {
                return Err(MessageError::Field);
            }
            let endpoint = number(n[0])?;
            let command = match op {
                11 => Command::CloseDevice(endpoint),
                12 => Command::LookDevice(endpoint),
                _ => {
                    let format = format()?;
                    // more than a tenth of a second is no period
                    let period = number(n[1]).ok().filter(|p| p.get() <= format.rate() / 10 && n[3] == 0).ok_or(MessageError::Field)?;
                    Command::OpenDevice { endpoint, period, pin: number(n[2])?, format }
                }
            };
            return Ok(Self { sequence, command });
        }
        let stream = StreamId::new(stream).ok_or(MessageError::Field)?;
        let command = match op {
            1..=3 => {
                let format = format()?;
                let capacity = number(n[1])?;
                section_bytes(capacity.get(), format.frame_bytes()).ok_or(MessageError::Field)?;
                // the two sections have different rights, so one handle cannot be both
                if n[2] == n[3] {
                    return Err(MessageError::Field);
                }
                let flow = match op { 1 => Flow::Playback, 2 => Flow::Capture, _ => Flow::Loopback };
                Command::Open { stream, endpoint: number(n[0])?, flow, format, capacity, engine_section: number(n[2])?, client_section: number(n[3])? }
            }
            4 => Command::Start(stream),
            5 => Command::Stop(stream),
            6 => Command::Reset(stream),
            7 => {
                let mut volumes = [0.0; VOLUMES];
                for (i, v) in volumes.iter_mut().enumerate() {
                    *v = f32::from_bits(word(b, NUMBERS_AT + 4 * i));
                }
                if !volumes.iter().all(|v| (0.0..=1.0).contains(v)) {
                    return Err(MessageError::Field);
                }
                Command::SetVolumes(stream, volumes)
            }
            8 => Command::SetEvent(stream, number(n[0])?),
            9 => Command::Close(stream),
            _ => return Err(MessageError::Operation),
        };
        Ok(Self { sequence, command })
    }
}

/// What the engine answers. The service accepts it only for the request it is waiting for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Answer {
    Done,
    /// To `LookDevice`: the device is still being opened or closed.
    NotYet,
    /// To `LookDevice`: the device is open. How much work the engine can do for it, in its own units.
    Opened(NonZeroU32),
    /// To `LookDevice`: the device is free. How often the device ran out of sound while it played.
    Closed(u32),
    UnknownStream,
    WrongState,
    NoMemory,
    DeviceFailed,
    /// The engine cannot convert this format for the device.
    Unsupported,
}

const ANSWER: u32 = 0x100;

pub fn answer_bytes(sequence: u32, answer: Answer) -> [u8; MESSAGE_BYTES] {
    let mut b = header(ANSWER, sequence);
    match answer {
        Answer::Opened(work) => b[20..24].copy_from_slice(&work.get().to_le_bytes()),
        Answer::Closed(gaps) => b[20..24].copy_from_slice(&gaps.to_le_bytes()),
        _ => {}
    }
    b[16] = match answer { Answer::Done => 0, Answer::Opened(_) => 6, Answer::Closed(_) => 7, Answer::UnknownStream => 1, Answer::WrongState => 2, Answer::NoMemory => 3, Answer::DeviceFailed => 4, Answer::Unsupported => 5, Answer::NotYet => 8 };
    b
}

pub fn parse_answer(b: &[u8; MESSAGE_BYTES], expected: u32) -> Result<Answer, MessageError> {
    let (op, sequence) = check_header(b)?;
    if op != ANSWER || sequence != expected {
        return Err(MessageError::Operation);
    }
    let used = if matches!(b[16], 6 | 7) { 20..24 } else { 17..17 };
    if b.iter().enumerate().skip(17).any(|(at, v)| *v != 0 && !used.contains(&at)) {
        return Err(MessageError::Field);
    }
    if b[16] == 6 {
        return NonZeroU32::new(word(b, 20)).map(Answer::Opened).ok_or(MessageError::Field);
    }
    if b[16] == 7 {
        return Ok(Answer::Closed(word(b, 20)));
    }
    if b[16] == 8 {
        return Ok(Answer::NotYet);
    }
    [Answer::Done, Answer::UnknownStream, Answer::WrongState, Answer::NoMemory, Answer::DeviceFailed, Answer::Unsupported].get(usize::from(b[16])).copied().ok_or(MessageError::Field)
}

fn header(op: u32, sequence: u32) -> [u8; MESSAGE_BYTES] {
    let mut b = [0; MESSAGE_BYTES];
    for (d, v) in b.chunks_exact_mut(4).zip([MAGIC, VERSION, op, sequence]) {
        d.copy_from_slice(&v.to_le_bytes());
    }
    b
}

fn check_header(b: &[u8; MESSAGE_BYTES]) -> Result<(u32, u32), MessageError> {
    if word(b, 0) != MAGIC || word(b, 4) != VERSION {
        return Err(MessageError::Header);
    }
    Ok((word(b, 8), word(b, 12)))
}

fn word(b: &[u8; MESSAGE_BYTES], at: usize) -> u32 {
    match b.get(at..) {
        Some([a, b, c, d, ..]) => u32::from_le_bytes([*a, *b, *c, *d]),
        _ => 0,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn id(v: u64) -> StreamId {
        StreamId::new(v).unwrap()
    }

    fn n(v: u32) -> NonZeroU32 {
        NonZeroU32::new(v).unwrap()
    }

    fn format() -> Format {
        // 48 kHz, stereo, 16 bit
        Format::parse(&[1, 0, 2, 0, 0x80, 0xBB, 0, 0, 0, 0xEE, 2, 0, 4, 0, 16, 0]).unwrap()
    }

    fn all() -> std::vec::Vec<Command> {
        let s = id(u64::MAX);
        let open = |flow| Command::Open { stream: s, endpoint: n(3), flow, format: format(), capacity: n(1056), engine_section: n(0x80), client_section: n(0x84) };
        std::vec![open(Flow::Playback), open(Flow::Capture), open(Flow::Loopback), Command::Start(s), Command::Stop(s), Command::Reset(s), Command::SetVolumes(s, [0.5, 0.0, 1.0, 0.25, 0.125, 0.75, 1.0, 0.1]), Command::SetEvent(s, n(8)), Command::Close(s),
            Command::OpenDevice { endpoint: n(3), period: n(480), pin: n(0x88), format: format() }, Command::CloseDevice(n(3)), Command::LookDevice(n(3))]
    }

    #[test]
    fn requests_survive() {
        for (i, command) in all().into_iter().enumerate() {
            let r = Request { sequence: i as u32, command };
            assert_eq!(Request::parse(&r.to_bytes()), Ok(r));
        }
    }

    #[test]
    fn bad_requests() {
        use MessageError::*;
        let open = Request { sequence: 1, command: all()[0] }.to_bytes();
        let gain = Request { sequence: 1, command: all()[6] }.to_bytes();
        let start = Request { sequence: 1, command: all()[3] }.to_bytes();
        let device = Request { sequence: 1, command: all()[9] }.to_bytes();
        let set = |mut b: [u8; MESSAGE_BYTES], at: usize, v: u32| { b[at..at + 4].copy_from_slice(&v.to_le_bytes()); b };
        for (name, b, want) in [
            ("magic", set(open, 0, 0), Header),
            ("version", set(open, 4, 2), Header),
            ("operation 0", set(start, 8, 0), Operation),
            ("operation 13", set(start, 8, 13), Operation),
            ("a device with a stream", set(device, 16, 1), Field),
            ("a device without a number", set(device, 24, 0), Field),
            ("a device without a period", set(device, 28, 0), Field),
            ("a period too long", set(device, 28, 4801), Field),
            ("a device without a pin", set(device, 32, 0), Field),
            ("unused number of a device", set(device, 36, 1), Field),
            ("an answer as a request", set(start, 8, ANSWER), Operation),
            ("stream 0", set(set(start, 16, 0), 20, 0), Field),
            ("endpoint 0", set(open, 24, 0), Field),
            ("capacity 0", set(open, 28, 0), Field),
            ("capacity too large", set(open, 28, u32::MAX), Field),
            ("no section", set(open, 32, 0), Field),
            ("one section twice", set(open, 36, 0x80), Field),
            ("bad format", set(open, 40, 0), Field),
            ("last field of open", set(open, 92, 1), Field),
            ("unused number of start", set(start, 24, 1), Field),
            ("gain NaN", set(gain, 24, f32::NAN.to_bits()), Field),
            ("gain infinite", set(gain, 24, f32::INFINITY.to_bits()), Field),
            ("gain above 1", set(gain, 24, 1.5f32.to_bits()), Field),
            ("gain below 0", set(gain, 24, (-0.5f32).to_bits()), Field),
            ("last gain", set(gain, 52, 1.5f32.to_bits()), Field),
            ("after the gains", set(gain, 56, 1), Field),
        ] {
            assert_eq!(Request::parse(&b), Err(want), "{name}");
        }
    }

    #[test]
    fn answers() {
        for a in [Answer::Done, Answer::UnknownStream, Answer::WrongState, Answer::NoMemory, Answer::DeviceFailed, Answer::Unsupported, Answer::Opened(NonZeroU32::MIN), Answer::Opened(NonZeroU32::MAX), Answer::Closed(0), Answer::Closed(u32::MAX), Answer::NotYet] {
            assert_eq!(parse_answer(&answer_bytes(7, a), 7), Ok(a));
            assert_eq!(parse_answer(&answer_bytes(7, a), 8), Err(MessageError::Operation));
        }
        let mut b = answer_bytes(7, Answer::Done);
        for bad in [6, 9, 255] {
            b[16] = bad;
            assert_eq!(parse_answer(&b, 7), Err(MessageError::Field), "{bad}, and no work");
        }
        for a in [Answer::Opened(NonZeroU32::MIN), Answer::Closed(1)] {
            for at in [17, 19, 24, 95] {
                let mut b = answer_bytes(7, a);
                b[at] = 1;
                assert_eq!(parse_answer(&b, 7), Err(MessageError::Field), "{a:?} {at}");
            }
        }
        for (code, at) in [(0, 20), (3, 23), (8, 20)] {
            let mut b = answer_bytes(7, Answer::Done);
            (b[16], b[at]) = (code, 1);
            assert_eq!(parse_answer(&b, 7), Err(MessageError::Field), "this answer has no number");
        }
        b[16] = 0;
        b[95] = 1;
        assert_eq!(parse_answer(&b, 7), Err(MessageError::Field));
        assert_eq!(parse_answer(&Request { sequence: 7, command: all()[3] }.to_bytes(), 7), Err(MessageError::Operation));
    }

    /// Every value in every single byte of every request: no panic, and what is accepted reads back the same.
    #[test]
    fn one_changed_byte() {
        for command in all() {
            let good = Request { sequence: 9, command }.to_bytes();
            for at in 0..MESSAGE_BYTES {
                for v in 0..=255 {
                    let mut b = good;
                    b[at] = v;
                    if let Ok(r) = Request::parse(&b) {
                        assert_eq!(Request::parse(&r.to_bytes()), Ok(r), "byte {at} = {v}");
                    }
                }
            }
        }
    }
}
