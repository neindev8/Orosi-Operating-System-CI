// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     The streams of this program and its connection to the service
// COPYRIGHT:   Copyright 2026 Leeway Open Software

use crate::recording::{Got, Pages, Recording};
use crate::playback::{hundred_nanoseconds, is_over, Levels, Playback, Problem};
use core::num::{NonZeroU32, NonZeroU64};
use orosi_audio_proto::format::{Format, MAX_BYTES};
use orosi_audio_proto::layout::most_frames;
use orosi_audio_proto::message::Volumes;
use orosi_audio_win::calls::{device_name, Common, Connection, Failed, Order, StreamFlow};
use orosi_audio_win::handle::Event;
use orosi_audio_win::lock::{Guard, Lock};
use orosi_audio_win::pages::{ProgramPages, RecordingPages};
use orosi_audio_win::wait::{frequency, milliseconds, now, program_is_ending};

pub const NOT_STOPPED: i32 = 0x8889_0005_u32 as i32;
const INVALIDATED: i32 = 0x8889_0004_u32 as i32;
const TOO_LARGE: i32 = 0x8889_0006_u32 as i32;
const UNSUPPORTED: i32 = 0x8889_0008_u32 as i32;
const NOT_RUNNING: i32 = 0x8889_0010_u32 as i32;
const OUT_OF_MEMORY: i32 = 0x8007_000E_u32 as i32;
const INVALID_ARGUMENT: i32 = 0x8007_0057_u32 as i32;

struct Link {
    connection: Common<Connection>,
    /// Streams and devices that need it, and those that are being opened. The last one closes it.
    users: u32,
    number: u32,
}

struct Links {
    link: Option<Link>,
    last: u32,
}

/// One connection for the whole program. The lock is held during a call, so calls of several threads go one after the
/// other. Writing sound and asking for the position do not need it, and nobody holds it while a device is opened.
static LINKS: Lock<Links> = Lock::new(Links { link: None, last: 0 });

/// Held while a device is opened, which can take seconds. So a program never has more than two calls at the same time, and
/// the service allows only a few.
static OPENING: Lock<()> = Lock::new(());

/// While the program ends, its other threads are gone and may have left a lock behind, so nothing is locked any more. The
/// service sees the end of the program and closes everything itself.
fn unless_ending() -> Result<(), i32> {
    if program_is_ending() { Err(INVALIDATED) } else { Ok(()) }
}

/// Connects if necessary. `f` runs again on a new connection if the service has been restarted.
fn join<T>(f: impl Fn(&Connection) -> Result<T, Failed>) -> Result<(u32, T), i32> {
    unless_ending()?;
    let _opening = OPENING.lock();
    loop {
        let (connection, number, fresh) = enter()?;
        let e = match f(&connection) {
            Ok(v) => return Ok((number, v)),
            Err(e) => e,
        };
        unless_ending()?;
        let mut links = LINKS.lock();
        give_up(&mut links, number, e == Failed::Lost);
        drop(links);
        match e {
            Failed::Refused(r) => return Err(r),
            Failed::Lost if fresh => return Err(NOT_RUNNING),
            Failed::Lost => {}
        }
    }
}

/// The connection with one more user, its number, and whether it is new.
fn enter() -> Result<(Common<Connection>, u32, bool), i32> {
    let mut links = LINKS.lock();
    let fresh = links.link.is_none();
    if fresh {
        let connection = Connection::open().map_err(|e| if let Failed::Refused(r) = e { r } else { NOT_RUNNING })?;
        let connection = Common::new(connection).ok_or(OUT_OF_MEMORY)?;
        links.last = links.last.wrapping_add(1);
        links.link = Some(Link { connection, users: 0, number: links.last });
    }
    let Some(link) = &mut links.link else { return Err(NOT_RUNNING) };
    link.users = link.users.saturating_add(1);
    Ok((link.connection.share(), link.number, fresh))
}

/// One user less. The last one closes the connection, and so does one who has found it broken.
fn give_up(links: &mut Links, number: u32, lost: bool) {
    if let Some(link) = links.link.as_mut().filter(|l| l.number == number) {
        link.users = link.users.saturating_sub(1);
        if lost || link.users == 0 {
            links.link = None;
        }
    }
}

/// For a stream or device of connection `number`.
fn call(number: u32, f: impl FnOnce(&Connection) -> Result<(), Failed>) -> Result<(), i32> {
    unless_ending()?;
    let mut links = LINKS.lock();
    let Some(link) = links.link.as_ref().filter(|l| l.number == number) else { return Err(INVALIDATED) };
    match f(&link.connection) {
        Ok(()) => Ok(()),
        Err(Failed::Refused(r)) => Err(r),
        Err(Failed::Lost) => {
            links.link = None;
            Err(INVALIDATED)
        }
    }
}

fn leave(number: u32, f: impl FnOnce(&Connection) -> Result<(), Failed>) {
    let _ = call(number, f);
    if program_is_ending() {
        return;
    }
    give_up(&mut LINKS.lock(), number, false);
}

fn problem(p: Problem) -> i32 {
    match p {
        Problem::Invalidated => INVALIDATED,
        Problem::TooMany => TOO_LARGE,
    }
}

pub struct Stream {
    id: NonZeroU64,
    link: u32,
    frame_bytes: usize,
    event: Event,
    /// Held during start, stop and reset, so that they happen one after the other.
    turn: Lock<()>,
    /// Held while they change, so that the last ones stay.
    volumes: Lock<Levels>,
    playback: Lock<Playback<ProgramPages>>,
}

impl Stream {
    /// `index` is the number of the device in wdmaud. The second value is the capacity in frames.
    pub fn open(index: u32, format: &[u8; MAX_BYTES], frames: u32) -> Result<(Self, u32), i32> {
        let frame_bytes = Format::parse(format).map_err(|_| UNSUPPORTED)?.frame_bytes();
        let capacity = NonZeroU32::new(frames.min(most_frames(frame_bytes))).ok_or(INVALID_ARGUMENT)?;
        let event = Event::new().map_err(|_| OUT_OF_MEMORY)?;
        let name = device_name(index).map_err(|_| INVALIDATED)?;
        let (link, (id, pages)) = join(|c| {
            let (id, pages) = c.open_stream(c.find(&name)?, StreamFlow::Plays, format, capacity, |e, p| ProgramPages::open(e, p, capacity, frame_bytes))?;
            if let Err(e) = c.set_event(id, &event) {
                let _ = c.close(id);
                return Err(e);
            }
            Ok((id, pages))
        })?;
        let playback = Lock::new(Playback::new(pages, capacity, frame_bytes));
        Ok((Self { id, link, frame_bytes: frame_bytes as usize, event, turn: Lock::new(()), volumes: Lock::new(Levels::new()), playback }, capacity.get()))
    }

    pub fn frame_bytes(&self) -> usize {
        self.frame_bytes
    }

    pub fn event(&self) -> &Event {
        &self.event
    }

    fn playback(&self) -> Result<Guard<'_, Playback<ProgramPages>>, i32> {
        unless_ending()?;
        Ok(self.playback.lock())
    }

    fn order(&self, order: Order, value: u32) -> Result<(), i32> {
        self.tell(|c| c.order(self.id, order, value))
    }

    fn tell(&self, f: impl Fn(&Connection) -> Result<(), Failed>) -> Result<(), i32> {
        match call(self.link, f) {
            Err(e) if is_over(e) => {
                self.playback()?.lose();
                Err(INVALIDATED)
            }
            r => r,
        }
    }

    pub fn start(&self) -> Result<(), i32> {
        unless_ending()?;
        let _turn = self.turn.lock();
        {
            let p = self.playback()?;
            p.check().map_err(problem)?;
            if p.is_running() {
                return Err(NOT_STOPPED);
            }
        }
        // volumes that did not arrive before: it must not play louder than wanted
        self.volumes.lock().send(|v| self.tell(|c| c.set_volumes(self.id, v)))?;
        self.order(Order::Start, 0)?;
        self.playback()?.started(milliseconds());
        Ok(())
    }

    /// Returns false if it did not run, also because its device is gone or another program has it alone.
    pub fn stop(&self) -> Result<bool, i32> {
        unless_ending()?;
        let _turn = self.turn.lock();
        {
            let mut p = self.playback()?;
            if p.check().is_err() {
                p.stopped();
            }
            if !p.is_running() {
                return Ok(false);
            }
        }
        let answer = self.order(Order::Stop, 0);
        if !matches!(answer, Ok(()) | Err(INVALIDATED)) {
            return answer.map(|()| true);
        }
        self.playback()?.stopped();
        Ok(answer.is_ok())
    }

    pub fn reset(&self) -> Result<(), i32> {
        unless_ending()?;
        let _turn = self.turn.lock();
        {
            let p = self.playback()?;
            p.check().map_err(problem)?;
            if p.is_running() {
                return Err(NOT_STOPPED);
            }
        }
        self.order(Order::Reset, 0)?;
        self.playback()?.was_reset();
        Ok(())
    }

    /// One factor from 0 to 1 for each channel of the program's format.
    pub fn set_volumes(&self, new: &Volumes) -> Result<(), i32> {
        unless_ending()?;
        let mut volumes = self.volumes.lock();
        volumes.want(new);
        volumes.send(|v| self.tell(|c| c.set_volumes(self.id, v)))
    }

    pub fn write(&self, samples: &[u8]) -> Result<(), i32> {
        self.playback()?.write(samples).map_err(problem)
    }

    pub fn padding(&self) -> Result<u32, i32> {
        let quiet = self.playback()?.is_quiet(milliseconds());
        if quiet {
            // changes nothing, but says whether the stream is still there
            let _ = self.order(Order::Look, 0);
        }
        self.playback()?.padding().map_err(problem)
    }

    /// Frames, and the time that belongs to them in steps of 100 ns.
    pub fn position(&self) -> Result<(u64, u64), i32> {
        let (frames, time) = self.playback()?.position().map_err(problem)?;
        Ok((frames, hundred_nanoseconds(if time == 0 { now() } else { time }, frequency())))
    }
}

impl Drop for Stream {
    fn drop(&mut self) {
        leave(self.link, |c| c.close(self.id));
    }
}

impl Pages for RecordingPages {
    fn playable(&self) -> bool {
        self.playable()
    }
    fn written(&self) -> u64 {
        self.written()
    }
    fn lost(&self) -> u64 {
        self.lost()
    }
    fn fetch(&self, offset: usize, samples: &mut [u8]) {
        self.fetch(offset, samples);
    }
    fn publish(&mut self, read: u64) {
        self.publish(read);
    }
}

/// Records what a device plays.
pub struct Recorder {
    id: NonZeroU64,
    link: u32,
    frame_bytes: usize,
    recording: Lock<Recording<RecordingPages>>,
}

impl Recorder {
    /// `format` has the rate and the channels of the device `index`.
    pub fn open(index: u32, format: &[u8; MAX_BYTES], frames: u32) -> Result<Self, i32> {
        let frame_bytes = Format::parse(format).map_err(|_| UNSUPPORTED)?.frame_bytes();
        let capacity = NonZeroU32::new(frames.min(most_frames(frame_bytes))).ok_or(INVALID_ARGUMENT)?;
        let name = device_name(index).map_err(|_| INVALIDATED)?;
        let (link, (id, pages)) = join(|c| c.open_stream(c.find(&name)?, StreamFlow::Records, format, capacity, |e, p| RecordingPages::open(e, p, capacity, frame_bytes)))?;
        Ok(Self { id, link, frame_bytes: frame_bytes as usize, recording: Lock::new(Recording::new(pages, capacity, frame_bytes)) })
    }

    pub fn frame_bytes(&self) -> usize {
        self.frame_bytes
    }

    fn recording(&self) -> Result<Guard<'_, Recording<RecordingPages>>, i32> {
        unless_ending()?;
        Ok(self.recording.lock())
    }

    fn order(&self, order: Order, value: u32) -> Result<(), i32> {
        match call(self.link, |c| c.order(self.id, order, value)) {
            Err(e) if is_over(e) => {
                self.recording()?.lose();
                Err(INVALIDATED)
            }
            r => r,
        }
    }

    pub fn start(&self) -> Result<(), i32> {
        self.recording()?.begin(milliseconds());
        self.order(Order::Start, 0)
    }

    pub fn stop(&self) -> Result<(), i32> {
        self.order(Order::Stop, 0)
    }

    pub fn read(&self, out: &mut [u8]) -> Got {
        self.recording().map_or(Got { over: true, ..Got::default() }, |mut r| r.read(out, milliseconds()))
    }

    /// Asks the service whether it still knows this stream.
    pub fn look(&self) {
        let _ = self.order(Order::Look, 0);
    }

    pub fn is_over(&self) -> bool {
        self.recording().map_or(true, |r| r.is_over())
    }
}

impl Drop for Recorder {
    fn drop(&mut self) {
        leave(self.link, |c| c.close(self.id));
    }
}

/// A device that this program uses alone. The program opens it itself.
pub struct Alone {
    device: NonZeroU32,
    link: u32,
}

impl Alone {
    pub fn take(index: u32) -> Result<Self, i32> {
        let name = device_name(index).map_err(|_| INVALIDATED)?;
        let (link, device) = join(|c| {
            let device = c.find(&name)?;
            c.take(device).map(|()| device)
        })?;
        Ok(Self { device, link })
    }
}

impl Drop for Alone {
    fn drop(&mut self) {
        leave(self.link, |c| c.give_back(self.device));
    }
}
