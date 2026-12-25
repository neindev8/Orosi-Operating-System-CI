// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     What the service knows about streams and the engine
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! One thread owns the hub and does everything here, one request after the other. Every wait inside is bounded, so the
//! same thread also watches the engine: `slice` is called ten times a second.
//!
//! An entry stays until its program closes the stream or ends, also when the engine is gone. So a program cannot get
//! more than its share by making the engine fail.
//!
//! The device is opened for the first stream and closed some time after the last one. A device that fails ends its streams
//! and is opened again after a delay; the engine goes on.
//!
//! Drivers may need long to open or close a device. Nobody waits for that here: what needs the device gets `Error::Later`
//! and is asked again after `has_changed`.

use crate::engine::Fault;
use crate::limits::{Full, Limits, Use, Who, STREAMS, STREAM_SHARES};
use crate::times::{Failures, Watch, DEVICE, SLICE};
use core::num::{NonZeroU32, NonZeroU64};
use orosi_audio_engine::stream::most_bytes;
use orosi_audio_engine::work;
use orosi_audio_proto::format::Format;
use orosi_audio_proto::layout::{section_bytes, PAGE};
use orosi_audio_proto::message::{Answer, Command, EndpointId, Flow, HandleNumber, StreamId, Volumes, VOLUMES};

/// Without a stream for this long, the engine ends.
const IDLE: u64 = 60_000;
/// Without a stream for this long, the device is closed, so that others can use it.
const DEVICE_IDLE: u64 = 10_000;
/// Devices that are open at the same time.
const DEVICES: usize = 8;
/// For so long nobody asks again whether another program still has the device alone.
const TAKEN: u64 = 300;
/// An engine that was told to end gets this long before a program hears that there is none.
const END: u32 = 500;

/// Everything that touches the system. The tests have their own.
pub trait Host {
    type Engine;
    type Stream;
    fn start(&mut self) -> Option<Self::Engine>;
    fn ask(&mut self, engine: &mut Self::Engine, command: Command) -> Result<Answer, Fault>;
    /// The device with this number in the list, as far as the service knows. Does not wait.
    fn device(&mut self, number: DeviceNumber) -> Option<Device>;
    /// Begins to open a pin of this device and to put it into the engine. One at a time. Does not wait.
    fn begin_pin(&mut self, engine: &Self::Engine, number: DeviceNumber, device: &Device) -> Result<(), NoPin>;
    /// What has come out of it, once.
    fn pin(&mut self) -> Option<Result<HandleNumber, NoPin>>;
    /// Nobody wants it any more, because the engine has gone.
    fn forget_pin(&mut self);
    /// The devices that Windows takes away. Each one waits until `device_closed`.
    fn device_leaves(&mut self, at: usize) -> Option<DeviceNumber>;
    fn device_closed(&mut self, number: DeviceNumber, now: u64);
    /// Returns the exit code if the engine had ended by itself.
    fn end(&mut self, engine: &Self::Engine) -> Option<u32>;
    fn ended(&mut self, engine: &Self::Engine, ms: u32) -> bool;
    /// Makes both sections: one page that the engine writes, and this many bytes that the program writes.
    fn make(&mut self, bytes: usize, flow: Flow) -> Option<Self::Stream>;
    /// Handles for the engine: the section it writes, and the section it reads.
    fn give(&mut self, engine: &Self::Engine, stream: &Self::Stream) -> Option<(HandleNumber, HandleNumber)>;
    fn give_event(&mut self, engine: &Self::Engine, stream: &Self::Stream) -> Option<HandleNumber>;
    fn mark(&mut self, stream: &Self::Stream) -> Mark;
    /// For the event log. Does not wait.
    fn note(&mut self, what: Note);
    /// Tells the program that the stream is dead.
    fn invalidate(&mut self, stream: &Self::Stream);
}

/// Why there is no pin.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum NoPin {
    /// Another program uses the device alone. That is no fault, and it can end at any time.
    Taken,
    /// The device is not asked, because a driver still holds the thread that would do it.
    Busy,
    Failed,
}

/// What an administrator should know.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Note {
    /// The engine did not start, ended by itself or was ended because it did not answer. With the exit code if it ended by itself.
    EngineFailed(Option<u32>),
    /// The playback device could not be opened, or it failed while it played.
    DeviceFailed,
    /// The playback device ran out of sound this many times while it played.
    Gaps(NonZeroU32),
}

/// What the engine's page says about a stream.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mark {
    /// `progress`
    At(u64),
    /// The engine has stopped the stream because of a bad counter.
    Faulted,
    /// The device of the stream has failed.
    NoDevice,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Error {
    /// The device is being opened or closed. Not for programs: the request is made again after `has_changed`.
    Later,
    /// There is no device, or it cannot be opened now.
    NoDevice,
    /// Another program uses the device alone.
    Taken,
    /// No room for one more stream.
    Streams,
    Memory,
    /// There is no engine now.
    NotRunning,
    /// The engine or the device of this stream is gone. The program has to open a new one.
    Invalidated,
    Unsupported,
    WrongState,
    /// Weaker programs may not use a device alone. Windows was not measured here; this is our own careful choice.
    NotAllowed,
    /// This program may not record.
    NoRight,
    /// The caller has no such stream.
    Unknown,
    BadRequest,
}

/// A value that changes in every period in which a stream runs: the engine takes frames from it, or it counts lost ones.
/// The time of the last sound would not do, because a stream without sound is no hang.
pub fn progress(consumed: u64, lost: u64) -> u64 {
    consumed.wrapping_add(lost)
}

/// What a program can ask for its own stream.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Order {
    Start,
    Stop,
    Reset,
    Volumes(Volumes),
    /// Changes nothing. Says whether the stream is still there.
    Look,
    /// The host has put the event into the stream.
    Event,
}

/// Stands for one device in the list of the service, and never for another one.
pub type DeviceNumber = NonZeroU32;

/// How a device plays.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Device {
    pub format: Format,
    pub period: NonZeroU32,
}

struct Entry<S> {
    id: StreamId,
    device: DeviceNumber,
    process: u64,
    alive: bool,
    running: bool,
    /// A recording gets nothing while nothing plays, so standing still is no hang.
    records: bool,
    /// starts anew when the stream starts, so that a program cannot make a healthy engine look like one that hangs
    watch: Watch,
    stream: S,
}

#[derive(Clone, Copy, Debug, PartialEq)]
enum State {
    Closed,
    /// The pin is on its way into the engine.
    Pin(Device),
    /// The engine gets the device ready.
    Opening(EndpointId, Device),
    Open(EndpointId, Device),
    Closing(EndpointId),
}

/// A device that is or was open.
struct Used {
    number: DeviceNumber,
    state: State,
    /// slices that opening or closing has taken so far
    slices: u32,
    /// what the engine can mix for this device
    work: u64,
    failures: Failures,
    /// when another program had it alone
    taken: Option<u64>,
    idle_since: u64,
    /// the program that plays on it alone, without the engine
    alone: Option<u64>,
}

pub struct Hub<H: Host> {
    pub host: H,
    devices: [Option<Used>; DEVICES],
    last_endpoint: u32,
    engine: Option<H::Engine>,
    /// told to end, maybe not gone yet
    old: Option<H::Engine>,
    streams: [Option<Entry<H::Stream>>; STREAMS],
    limits: Limits<STREAMS>,
    failures: Failures,
    last: u64,
    idle_since: u64,
    /// a device has become ready, closed or late
    changed: bool,
}

impl Used {
    /// The driver has the word.
    fn is_between(&self) -> bool {
        !matches!(self.state, State::Closed | State::Open(..))
    }

    /// Nobody waits for it any more. If it gets ready after all, it can be used again.
    fn is_late(&self) -> bool {
        self.is_between() && self.slices >= DEVICE / SLICE
    }
}

impl<H: Host> Hub<H> {
    pub fn new(host: H) -> Self {
        Self {
            host,
            devices: [const { None }; DEVICES],
            last_endpoint: 0,
            engine: None,
            old: None,
            streams: [const { None }; STREAMS],
            limits: Limits::new(&STREAM_SHARES),
            failures: Failures::default(),
            last: 0,
            idle_since: 0,
            changed: false,
        }
    }

    /// Whether requests that got `Error::Later` can have another answer now. Says so once.
    pub fn has_changed(&mut self) -> bool {
        core::mem::take(&mut self.changed)
    }

    /// Whether to come back soon, because a device may be ready in a moment.
    pub fn is_waiting(&self) -> bool {
        self.devices.iter().flatten().any(|u| u.is_between() && !u.is_late())
    }

    /// The number of the stream, the period of the device in frames, and the stream. `now` is in milliseconds and never goes back.
    pub fn open(&mut self, who: Who, number: DeviceNumber, flow: Flow, format: Format, capacity: NonZeroU32, now: u64) -> Result<(StreamId, u32, &H::Stream), Error> {
        let bytes = section_bytes(capacity.get(), format.frame_bytes()).ok_or(Error::Memory)?;
        let id = self.last.checked_add(1).and_then(NonZeroU64::new).ok_or(Error::Streams)?;
        let device = self.used(number).and_then(|u| if let State::Open(_, d) = u.state { Some(d) } else { None }).or_else(|| self.host.device(number)).ok_or(Error::NoDevice)?;
        let uses = Use {
            shared: (bytes as u64).saturating_add(PAGE as u64),
            engine: most_bytes(format, device.format, device.period.get()),
            work: work::units(format, device.format, device.period.get()),
            ordinary: work::is_ordinary(format),
        };
        self.limits.take(id.get(), who, uses).map_err(|full| match full {
            Full::Count => Error::Streams,
            Full::Memory => Error::Memory,
        })?;
        self.last = id.get();
        let made = self.open_counted(who, id, number, device, flow, format, capacity, bytes, now);
        if made.is_err() {
            self.limits.give_back(id.get());
            self.rest(number, now);
        }
        made?;
        Ok((id, device.period.get(), self.stream(who.process, id)?))
    }

    #[allow(clippy::too_many_arguments)]
    fn open_counted(&mut self, who: Who, id: StreamId, number: DeviceNumber, device: Device, flow: Flow, format: Format, capacity: NonZeroU32, bytes: usize, now: u64) -> Result<(), Error> {
        self.run(now)?;
        // the old engine may have ended just now, and Windows may be taking the device away
        if self.used(number).is_none_or(|u| !matches!(u.state, State::Open(..))) && self.host.device(number).is_none() {
            return Err(Error::NoDevice);
        }
        let (endpoint, work) = self.open_device(number, device, now)?;
        // the streams of all devices count together, because they may share a processor
        if !self.limits.work_fits(id.get(), work) {
            return Err(Error::Streams);
        }
        let stream = self.host.make(bytes, flow).ok_or(Error::Memory)?;
        let engine = self.engine.as_ref().ok_or(Error::NotRunning)?;
        let Some((engine_section, client_section)) = self.host.give(engine, &stream) else {
            // one of the two may be there already, and nobody would close it
            self.lost(now, true);
            return Err(Error::Invalidated);
        };
        let command = Command::Open { stream: id, endpoint, flow, format, capacity, engine_section, client_section };
        self.ask(number, command, now)?;
        let place = self.streams.iter_mut().find(|e| e.is_none()).ok_or(Error::Streams)?;
        *place = Some(Entry { id, device: number, process: who.process, alive: true, running: false, records: flow != Flow::Playback, watch: Watch::default(), stream });
        Ok(())
    }

    pub fn order(&mut self, process: u64, id: StreamId, order: Order, now: u64) -> Result<(), Error> {
        let entry = self.streams.iter().flatten().find(|e| e.id == id && e.process == process).ok_or(Error::Unknown)?;
        if !entry.alive {
            return Err(Error::Invalidated);
        }
        let device = entry.device;
        let command = match order {
            Order::Start => Command::Start(id),
            Order::Stop => Command::Stop(id),
            Order::Reset => Command::Reset(id),
            Order::Volumes(v) if v.iter().all(|v| (0.0..=1.0).contains(v)) => Command::SetVolumes(id, v),
            Order::Volumes(_) => return Err(Error::BadRequest),
            // the watch sees when playback does not go on
            Order::Look if !entry.records => return Ok(()),
            // a recording has no volume, so this changes nothing, but the engine has to answer
            Order::Look => Command::SetVolumes(id, [1.0; VOLUMES]),
            Order::Event => {
                let engine = self.engine.as_ref().ok_or(Error::Invalidated)?;
                Command::SetEvent(id, self.host.give_event(engine, &entry.stream).ok_or(Error::Memory)?)
            }
        };
        match self.ask(device, command, now) {
            Err(Error::WrongState) if order == Order::Look => {}
            answer => answer?,
        }
        if let (Some(e), Order::Start | Order::Stop) = (self.find_mut(process, id), order) {
            e.running = order == Order::Start;
            e.watch = Watch::default();
        }
        Ok(())
    }

    pub fn close(&mut self, process: u64, id: StreamId, now: u64) -> Result<(), Error> {
        let e = self.streams.iter_mut().find(|e| e.as_ref().is_some_and(|e| e.id == id && e.process == process)).and_then(Option::take).ok_or(Error::Unknown)?;
        self.limits.give_back(id.get());
        if e.alive {
            // a fault here is the engine's, and the stream is gone in any case
            let _ = self.ask(e.device, Command::Close(id), now);
        }
        self.rest(e.device, now);
        Ok(())
    }

    /// The program has ended, or its connection is gone.
    pub fn gone(&mut self, process: u64, now: u64) {
        while let Some(id) = self.streams.iter().flatten().find(|e| e.process == process).map(|e| e.id) {
            let _ = self.close(process, id, now);
        }
        self.devices.iter_mut().flatten().filter(|u| u.alone == Some(process)).for_each(|u| (u.alone, u.taken) = (None, None));
    }

    fn used(&mut self, number: DeviceNumber) -> Option<&mut Used> {
        self.devices.iter_mut().flatten().find(|u| u.number == number)
    }

    /// The entry of this device, new if there is none.
    fn place(&mut self, number: DeviceNumber, now: u64) -> Result<&mut Used, Error> {
        if self.used(number).is_none() {
            // a free place, or that of a device that is closed
            let mut place = self.devices.iter_mut().find(|u| u.is_none());
            if place.is_none() {
                // its failures are not forgotten before their time
                place = self.devices.iter_mut().find(|u| u.as_ref().is_some_and(|u| u.state == State::Closed && u.alone.is_none() && now >= u.failures.next_start(now)));
            }
            *place.ok_or(Error::NoDevice)? = Some(Used { number, state: State::Closed, slices: 0, work: 0, failures: Failures::default(), taken: None, idle_since: now, alone: None });
        }
        self.used(number).ok_or(Error::NoDevice)
    }

    /// A program wants to play alone and opens the device itself. Shared streams on it end, as on Windows, and there are no
    /// new ones until the program gives it back or ends.
    pub fn take(&mut self, who: Who, number: DeviceNumber, now: u64) -> Result<(), Error> {
        self.host.device(number).ok_or(Error::NoDevice)?;
        if self.place(number, now)?.alone.is_some() {
            return Err(Error::Taken);
        }
        self.close_device(number, now, false);
        let u = self.used(number).ok_or(Error::NoDevice)?;
        if u.state != State::Closed {
            return Err(if u.is_late() { Error::NoDevice } else { Error::Later });
        }
        u.alone = Some(who.process);
        Ok(())
    }

    pub fn give_back(&mut self, process: u64, number: DeviceNumber) -> Result<(), Error> {
        let used = self.used(number).filter(|u| u.alone == Some(process)).ok_or(Error::Unknown)?;
        (used.alone, used.taken) = (None, None);
        Ok(())
    }

    /// The number of the device in the engine, and what it can mix. Begins to open the device if it is not open.
    fn open_device(&mut self, number: DeviceNumber, device: Device, now: u64) -> Result<(EndpointId, u64), Error> {
        if let Some(open) = self.ready(number, now)? {
            return Ok(open);
        }
        let engine = self.engine.as_ref().ok_or(Error::NotRunning)?;
        match self.host.begin_pin(engine, number, &device) {
            Ok(()) => self.enter(number, State::Pin(device)),
            Err(NoPin::Busy) => return Err(Error::NoDevice),
            Err(e) => self.no_pin(number, e, now),
        }
        self.advance(now);
        self.ready(number, now)?.ok_or(Error::NoDevice)
    }

    /// The device if it is open, or nothing if it can be opened now.
    fn ready(&mut self, number: DeviceNumber, now: u64) -> Result<Option<(EndpointId, u64)>, Error> {
        let running = self.engine.is_some();
        let used = self.place(number, now)?;
        match used.state {
            _ if used.alone.is_some() => Err(Error::Taken),
            State::Open(id, _) => Ok(Some((id, used.work))),
            State::Closed if !running => Err(Error::NotRunning),
            State::Closed if now < used.failures.next_start(now) => Err(Error::NoDevice),
            State::Closed if used.taken.is_some_and(|t| now.saturating_sub(t) < TAKEN) => Err(Error::Taken),
            State::Closed => match self.devices.iter().flatten().find(|u| matches!(u.state, State::Pin(_))) {
                Some(u) if u.is_late() => Err(Error::NoDevice),
                Some(_) => Err(Error::Later),
                None => Ok(None),
            },
            _ if used.is_late() => Err(Error::NoDevice),
            _ => Err(Error::Later),
        }
    }

    fn enter(&mut self, number: DeviceNumber, state: State) {
        if let Some(u) = self.used(number) {
            // the pin and the engine have one time together
            if !matches!(state, State::Opening(..)) {
                u.slices = 0;
            }
            u.state = state;
        }
        self.changed = true;
    }

    fn no_pin(&mut self, number: DeviceNumber, why: NoPin, now: u64) {
        let late = self.used(number).is_some_and(|u| u.is_late());
        self.enter(number, State::Closed);
        match why {
            // a late one was counted already
            NoPin::Failed if late => {}
            NoPin::Failed => self.device_failed(number, now),
            NoPin::Taken | NoPin::Busy => self.used(number).into_iter().for_each(|u| u.taken = Some(now)),
        }
    }

    /// Looks how far the devices are that are being opened or closed. Late ones are looked at in each slice only.
    pub fn advance(&mut self, now: u64) {
        if !self.devices.iter().flatten().any(Used::is_between) {
            return;
        }
        if self.engine.as_ref().is_some_and(|e| self.host.ended(e, 0)) {
            return self.lost(now, true);
        }
        let pin = self.devices.iter().flatten().find_map(|u| if let State::Pin(d) = u.state { Some((u.number, d)) } else { None });
        if let Some((number, device)) = pin {
            match self.host.pin() {
                Some(Ok(pin)) => self.pin_there(number, device, pin, now),
                Some(Err(e)) => self.no_pin(number, e, now),
                None => {}
            }
        }
        for at in 0..DEVICES {
            if let Some(number) = self.devices.get(at).and_then(Option::as_ref).filter(|u| !u.is_late()).map(|u| u.number) {
                self.look_at(number, now);
            }
        }
    }

    fn pin_there(&mut self, number: DeviceNumber, device: Device, pin: HandleNumber, now: u64) {
        let Some(id) = self.last_endpoint.checked_add(1).and_then(NonZeroU32::new) else { return self.lost(now, false) };
        self.last_endpoint = id.get();
        let Some(engine) = self.engine.as_mut() else { return };
        match self.host.ask(engine, Command::OpenDevice { endpoint: id, period: device.period, pin, format: device.format }) {
            Ok(Answer::Done) => self.enter(number, State::Opening(id, device)),
            Ok(Answer::NoMemory) => self.no_pin(number, NoPin::Failed, now),
            // the pin may be there without an owner, so the engine has to go
            Ok(_) | Err(_) => self.lost_by(number, now),
        }
    }

    /// Asks the engine about a device that it opens or closes.
    fn look_at(&mut self, number: DeviceNumber, now: u64) {
        let Some(state) = self.used(number).map(|u| u.state) else { return };
        let (State::Opening(id, _) | State::Closing(id)) = state else { return };
        let Some(engine) = self.engine.as_mut() else { return };
        match (self.host.ask(engine, Command::LookDevice(id)), state) {
            (Ok(Answer::NotYet), _) => {}
            (Ok(Answer::Opened(fits)), State::Opening(_, device)) => {
                let work = u64::from(fits.get()).max(work::least(device.format, device.period.get()));
                self.enter(number, State::Open(id, device));
                if let Some(u) = self.used(number) {
                    (u.work, u.idle_since) = (work, now);
                }
            }
            (Ok(Answer::DeviceFailed | Answer::Unsupported | Answer::NoMemory), State::Opening(..)) => {
                self.no_pin(number, NoPin::Failed, now);
            }
            (Ok(Answer::Closed(gaps)), State::Closing(_)) => {
                self.enter(number, State::Closed);
                if let Some(gaps) = NonZeroU32::new(gaps) {
                    self.host.note(Note::Gaps(gaps));
                }
            }
            // the pin may still be open
            _ => self.lost_by(number, now),
        }
    }

    /// Ends the streams of the device and begins to close it. The engine and other devices go on.
    fn close_device(&mut self, number: DeviceNumber, now: u64, failure: bool) {
        let Some(State::Open(id, _)) = self.used(number).map(|u| u.state) else { return };
        if failure {
            self.device_failed(number, now);
        }
        if self.plays(number) {
            self.invalidate(Some(number));
            self.rest(number, now);
        }
        let Some(engine) = self.engine.as_mut() else { return };
        match self.host.ask(engine, Command::CloseDevice(id)) {
            Ok(Answer::Done) => {
                self.enter(number, State::Closing(id));
                self.look_at(number, now);
            }
            // the pin may still be open
            _ if failure => self.lost(now, false),
            _ => self.lost_by(number, now),
        }
    }

    /// Counts the time of the devices that are being opened or closed, and looks at the late ones.
    fn count_slices(&mut self, now: u64) {
        for at in 0..DEVICES {
            let Some(u) = self.devices.get_mut(at).and_then(Option::as_mut).filter(|u| u.is_between()) else { continue };
            let (number, before) = (u.number, u.is_late());
            u.slices = u.slices.saturating_add(1);
            if u.is_late() && !before {
                self.changed = true;
                self.device_failed(number, now);
            }
            if before {
                self.look_at(number, now);
            }
        }
    }

    /// Closes the devices that Windows takes away, and says so when they are closed.
    fn let_go(&mut self, now: u64) {
        let mut at = 0usize;
        for _ in 0..DEVICES.saturating_mul(2) {
            let Some(number) = self.host.device_leaves(at) else { break };
            self.close_device(number, now, false);
            if self.used(number).is_none_or(|u| u.state == State::Closed) {
                self.host.device_closed(number, now);
            } else {
                at = at.saturating_add(1);
            }
        }
    }

    fn device_failed(&mut self, number: DeviceNumber, now: u64) {
        if let Some(u) = self.used(number) {
            u.failures.add(now);
        }
        self.host.note(Note::DeviceFailed);
    }

    /// The engine cannot go on because of this device. It has to go with all streams, but only the device has to wait: other
    /// devices can play again at once.
    fn lost_by(&mut self, number: DeviceNumber, now: u64) {
        self.device_failed(number, now);
        self.lost(now, false);
    }

    fn engine_failed(&mut self, now: u64, code: Option<u32>) {
        self.failures.add(now);
        self.host.note(Note::EngineFailed(code));
    }

    /// Ends the streams of one device, or all.
    fn invalidate(&mut self, device: Option<DeviceNumber>) {
        for e in self.streams.iter_mut().flatten().filter(|e| e.alive && device.is_none_or(|d| d == e.device)) {
            (e.alive, e.running) = (false, false);
            self.host.invalidate(&e.stream);
        }
    }

    /// Ten times a second.
    pub fn slice(&mut self, now: u64) {
        if self.old.as_ref().is_some_and(|e| self.host.ended(e, 0)) {
            self.old = None;
        }
        if self.engine.as_ref().is_some_and(|e| self.host.ended(e, 0)) {
            self.lost(now, true);
        }
        self.advance(now);
        self.count_slices(now);
        self.let_go(now);
        if self.engine.is_none() {
            return;
        }
        let (mut any, mut hangs, mut several, mut failed) = (false, None, false, None);
        for e in self.streams.iter_mut().flatten().filter(|e| e.alive) {
            any = true;
            let mark = self.host.mark(&e.stream);
            if mark == Mark::NoDevice {
                failed = Some(e.device);
            }
            if e.running && !e.records {
                if e.watch.slice(if let Mark::At(m) = mark { Some(m) } else { None }) {
                    several |= hangs.is_some_and(|d| d != e.device);
                    hangs = Some(e.device);
                }
            }
        }
        match hangs {
            Some(_) if several => return self.lost(now, true),
            // the driver holds the thread of this device, and others play on
            Some(number) if self.streams.iter().flatten().any(|e| e.alive && e.device != number) => return self.close_device(number, now, true),
            Some(number) => return self.lost_by(number, now),
            None => {}
        }
        // if two fail at once, the other one follows in the next slice
        if let Some(number) = failed {
            return self.close_device(number, now, true);
        }
        // a device that does not come back is given a new engine as soon as nobody else plays
        let stuck = self.devices.iter().flatten().any(|u| u.is_late() && !matches!(u.state, State::Pin(_)));
        if !any && (stuck || now.saturating_sub(self.idle_since) >= IDLE) {
            return self.lost(now, false);
        }
        if let Some(number) = self.unused(now) {
            self.close_device(number, now, false);
        }
    }

    /// A device that has been open without a stream for long enough.
    fn unused(&self, now: u64) -> Option<DeviceNumber> {
        let long = |u: &&Used| matches!(u.state, State::Open(..)) && now.saturating_sub(u.idle_since) >= DEVICE_IDLE;
        self.devices.iter().flatten().filter(long).find(|u| !self.plays(u.number)).map(|u| u.number)
    }

    /// Whether the device has a stream, running or not.
    fn plays(&self, number: DeviceNumber) -> bool {
        self.streams.iter().flatten().any(|e| e.alive && e.device == number)
    }

    /// Ends everything, when the service stops.
    pub fn stop(&mut self, now: u64) {
        self.lost(now, false);
    }

    /// The stream, if it belongs to this process.
    pub fn stream(&self, process: u64, id: StreamId) -> Result<&H::Stream, Error> {
        self.streams.iter().flatten().find(|e| e.id == id && e.process == process).map(|e| &e.stream).ok_or(Error::Unknown)
    }

    pub fn stream_mut(&mut self, process: u64, id: StreamId) -> Result<&mut H::Stream, Error> {
        self.find_mut(process, id).map(|e| &mut e.stream).ok_or(Error::Unknown)
    }

    fn find_mut(&mut self, process: u64, id: StreamId) -> Option<&mut Entry<H::Stream>> {
        self.streams.iter_mut().flatten().find(|e| e.id == id && e.process == process)
    }

    /// Makes sure that there is an engine.
    fn run(&mut self, now: u64) -> Result<(), Error> {
        if self.engine.as_ref().is_some_and(|e| self.host.ended(e, 0)) {
            self.lost(now, true);
        }
        if self.engine.is_some() {
            return Ok(());
        }
        if now < self.failures.next_start(now) {
            return Err(Error::NotRunning);
        }
        if let Some(old) = &self.old {
            if !self.host.ended(old, END) {
                return Err(Error::NotRunning);
            }
            self.old = None;
        }
        self.engine = self.host.start();
        self.idle_since = now;
        if self.engine.is_none() {
            self.engine_failed(now, None);
            return Err(Error::NotRunning);
        }
        Ok(())
    }

    fn ask(&mut self, device: DeviceNumber, command: Command, now: u64) -> Result<(), Error> {
        let engine = self.engine.as_mut().ok_or(Error::Invalidated)?;
        match self.host.ask(engine, command) {
            Ok(Answer::Done) => Ok(()),
            Ok(Answer::WrongState) => Err(Error::WrongState),
            Ok(Answer::NoMemory) => Err(Error::Memory),
            Ok(Answer::DeviceFailed) => {
                self.close_device(device, now, true);
                Err(Error::Invalidated)
            }
            Ok(Answer::Unsupported) => Err(Error::Unsupported),
            Err(Fault::Hangs) => {
                self.lost_by(device, now);
                Err(Error::Invalidated)
            }
            // the service only asks about streams that the engine has confirmed
            Ok(Answer::UnknownStream | Answer::Opened(_) | Answer::Closed(_) | Answer::NotYet) | Err(_) => {
                self.lost(now, true);
                Err(Error::Invalidated)
            }
        }
    }

    fn lost(&mut self, now: u64, failure: bool) {
        let Some(engine) = self.engine.take() else { return };
        if self.devices.iter().flatten().any(|u| matches!(u.state, State::Pin(_))) {
            self.host.forget_pin();
        }
        self.devices.iter_mut().flatten().for_each(|u| u.state = State::Closed);
        self.changed = true;
        let code = self.host.end(&engine);
        self.old = Some(engine);
        if failure {
            self.engine_failed(now, code);
        }
        self.invalidate(None);
    }

    /// Remembers since when nothing plays, after a stream of this device has ended.
    fn rest(&mut self, number: DeviceNumber, now: u64) {
        if !self.streams.iter().flatten().any(|e| e.alive) {
            self.idle_since = now;
        }
        if !self.plays(number) {
            if let Some(u) = self.used(number) {
                u.idle_since = now;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::vec::Vec;

    #[derive(Default)]
    struct Fake {
        started: u32,
        refuse_start: bool,
        dead: Vec<u32>,
        /// engines that were told to end and do not
        stuck: bool,
        commands: Vec<Command>,
        next: Option<Result<Answer, Fault>>,
        /// orders about the device, and the next answer to one
        devices: Vec<Command>,
        next_device: Option<Result<Answer, Fault>>,
        no_device: bool,
        leaves: Option<DeviceNumber>,
        /// the devices that pins were asked for
        opened: Vec<u32>,
        closed: Vec<(u64, usize)>,
        no_pin: Option<NoPin>,
        pins: u32,
        pin: Option<Result<HandleNumber, NoPin>>,
        /// devices whose driver takes its time: with the pin, or in the engine
        slow_pin: bool,
        slow: Vec<u32>,
        looks: u32,
        forgotten: u32,
        mark: Option<Mark>,
        invalidated: Vec<u32>,
        made: u32,
        no_handles: bool,
        notes: Vec<Note>,
    }

    impl Host for Fake {
        type Engine = u32;
        type Stream = u32;
        fn start(&mut self) -> Option<u32> {
            self.started += 1;
            (!self.refuse_start).then_some(self.started)
        }
        fn ask(&mut self, engine: &mut u32, command: Command) -> Result<Answer, Fault> {
            assert!(!self.dead.contains(engine), "a dead engine was asked");
            if matches!(command, Command::OpenDevice { .. } | Command::CloseDevice(_)) {
                self.devices.push(command);
                return Ok(Answer::Done);
            }
            if let Command::LookDevice(id) = command {
                self.looks += 1;
                if self.slow.contains(&id.get()) {
                    return Ok(Answer::NotYet);
                }
                let closing = self.devices.contains(&Command::CloseDevice(id));
                let done = if closing { Answer::Closed(0) } else { Answer::Opened(NonZeroU32::new(100_000_000).unwrap()) };
                return self.next_device.take().unwrap_or(Ok(done));
            }
            self.commands.push(command);
            self.next.take().unwrap_or(Ok(Answer::Done))
        }
        fn device(&mut self, _: DeviceNumber) -> Option<Device> {
            (!self.no_device).then_some(Device { format: Format::parse(&PCM).unwrap(), period: NonZeroU32::new(480).unwrap() })
        }
        fn begin_pin(&mut self, _: &u32, number: DeviceNumber, _: &Device) -> Result<(), NoPin> {
            assert!(self.pin.is_none(), "one at a time");
            self.pins += 1;
            self.opened.push(number.get());
            if self.no_pin == Some(NoPin::Busy) {
                return Err(NoPin::Busy);
            }
            self.pin = Some(self.no_pin.map_or(Ok(NonZeroU32::MIN), Err));
            Ok(())
        }
        fn pin(&mut self) -> Option<Result<HandleNumber, NoPin>> {
            if self.slow_pin { None } else { self.pin.take() }
        }
        fn forget_pin(&mut self) {
            self.pin = None;
            self.forgotten += 1;
        }
        fn device_leaves(&mut self, at: usize) -> Option<DeviceNumber> {
            self.leaves.filter(|_| at == 0)
        }
        fn device_closed(&mut self, number: DeviceNumber, now: u64) {
            assert_eq!(self.leaves.take(), Some(number));
            self.closed.push((now, self.devices.len()));
        }
        fn end(&mut self, engine: &u32) -> Option<u32> {
            let by_itself = self.dead.contains(engine);
            if !self.stuck {
                self.dead.push(*engine);
            }
            by_itself.then_some(7)
        }
        fn ended(&mut self, engine: &u32, _: u32) -> bool {
            self.dead.contains(engine)
        }
        fn make(&mut self, _: usize, _: Flow) -> Option<u32> {
            self.made += 1;
            Some(self.made)
        }
        fn give(&mut self, _: &u32, _: &u32) -> Option<(HandleNumber, HandleNumber)> {
            (!self.no_handles).then_some((NonZeroU32::MIN, NonZeroU32::MAX))
        }
        fn give_event(&mut self, _: &u32, _: &u32) -> Option<HandleNumber> {
            Some(NonZeroU32::MIN)
        }
        fn mark(&mut self, _: &u32) -> Mark {
            self.mark.unwrap_or(Mark::Faulted)
        }
        fn note(&mut self, what: Note) {
            self.notes.push(what);
        }
        fn invalidate(&mut self, s: &u32) {
            self.invalidated.push(*s);
        }
    }

    const PCM: [u8; 16] = [1, 0, 2, 0, 0x80, 0xBB, 0, 0, 0, 0xEE, 2, 0, 4, 0, 16, 0];
    const FIRST: DeviceNumber = NonZeroU32::MIN;
    const A: Who = Who { process: 1, user: b"a", weak: false };
    const B: Who = Who { process: 2, user: b"b", weak: false };

    fn hub() -> Hub<Fake> {
        Hub::new(Fake::default())
    }

    fn open(h: &mut Hub<Fake>, who: Who, now: u64) -> Result<StreamId, Error> {
        on(h, who, 1, now)
    }

    fn on(h: &mut Hub<Fake>, who: Who, device: u32, now: u64) -> Result<StreamId, Error> {
        h.open(who, NonZeroU32::new(device).unwrap(), Flow::Playback, Format::parse(&PCM).unwrap(), NonZeroU32::new(4800).unwrap(), now).map(|(id, _, _)| id)
    }

    #[test]
    fn a_stream_lives_and_ends() {
        let mut h = hub();
        let id = open(&mut h, A, 0).unwrap();
        for o in [Order::Event, Order::Volumes([0.5; 8]), Order::Look, Order::Start, Order::Stop, Order::Reset] {
            assert_eq!(h.order(1, id, o, 0), Ok(()));
        }
        assert_eq!(h.close(1, id, 0), Ok(()));
        assert_eq!(h.host.commands.len(), 7);
        assert_eq!(h.close(1, id, 0), Err(Error::Unknown));
        assert_eq!(h.host.started, 1);
    }

    #[test]
    fn streams_of_others_do_not_exist() {
        let mut h = hub();
        let id = open(&mut h, A, 0).unwrap();
        let n = h.host.commands.len();
        assert_eq!(h.order(2, id, Order::Start, 0), Err(Error::Unknown));
        assert_eq!(h.close(2, id, 0), Err(Error::Unknown));
        assert!(h.stream(2, id).is_err() && h.stream(1, id).is_ok());
        assert_eq!(h.host.commands.len(), n, "the engine heard nothing of it");
    }

    #[test]
    fn bad_volumes_stay_here() {
        let mut h = hub();
        let id = open(&mut h, A, 0).unwrap();
        for g in [f32::NAN, -0.1, 1.1, f32::INFINITY] {
            assert_eq!(h.order(1, id, Order::Volumes([1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, g]), 0), Err(Error::BadRequest));
        }
        assert_eq!(h.host.commands.len(), 1);
    }

    #[test]
    fn a_refused_open_costs_nothing() {
        let mut h = hub();
        for (answer, error) in [(Answer::NoMemory, Error::Memory), (Answer::Unsupported, Error::Unsupported)] {
            for _ in 0..300 {
                h.host.next = Some(Ok(answer));
                assert_eq!(open(&mut h, A, 0), Err(error));
            }
        }
        assert_eq!((0..100).filter(|_| open(&mut h, A, 0).is_ok()).count(), 64);
        assert_eq!(open(&mut h, A, 0), Err(Error::Streams));
        assert_eq!(h.host.started, 1);
    }

    #[test]
    fn a_hang_ends_the_engine_for_all_and_the_next_one_waits() {
        let mut h = hub();
        let (a, b) = (open(&mut h, A, 1000).unwrap(), open(&mut h, B, 1000).unwrap());
        h.host.next = Some(Err(Fault::Hangs));
        assert_eq!(h.order(1, a, Order::Start, 1000), Err(Error::Invalidated));
        assert_eq!(h.host.invalidated, [1, 2]);
        assert_eq!(h.order(2, b, Order::Start, 1000), Err(Error::Invalidated));
        assert_eq!(open(&mut h, B, 1100), Err(Error::NoDevice));
        let c = open(&mut h, B, 1250).unwrap();
        assert_eq!(h.host.started, 2);
        assert_eq!(h.order(2, c, Order::Start, 1250), Ok(()));
        let n = h.host.commands.len();
        assert_eq!(h.close(2, b, 1300), Ok(()), "the dead one can be closed");
        assert_eq!(h.host.commands.len(), n, "without the engine");
    }

    #[test]
    fn a_look_at_a_recording_finds_a_hang() {
        let mut h = hub();
        let (n, format) = (|v| NonZeroU32::new(v).unwrap(), Format::parse(&PCM).unwrap());
        let id = h.open(A, n(1), Flow::Loopback, format, n(4800), 0).map(|(id, _, _)| id).unwrap();
        assert_eq!(h.order(1, id, Order::Start, 0), Ok(()));
        h.host.next = Some(Ok(Answer::WrongState));
        assert_eq!(h.order(1, id, Order::Look, 10), Ok(()), "it has no volume, but it is there");
        assert!(h.host.invalidated.is_empty());
        h.host.next = Some(Err(Fault::Hangs));
        assert_eq!(h.order(1, id, Order::Look, 20), Err(Error::Invalidated));
        assert_eq!(h.host.invalidated, [1]);
    }

    #[test]
    fn dead_streams_still_count() {
        let mut h = hub();
        while open(&mut h, A, 0).is_ok() {}
        h.host.dead.push(1);
        h.slice(100);
        assert_eq!(h.host.invalidated.len(), 64);
        assert_eq!(open(&mut h, A, 1000), Err(Error::Streams));
        h.gone(1, 1000);
        assert!(open(&mut h, A, 1000).is_ok());
    }

    #[test]
    fn handles_that_cannot_be_given_end_the_engine() {
        let mut h = hub();
        h.host.no_handles = true;
        assert_eq!(open(&mut h, A, 0), Err(Error::Invalidated));
        assert_eq!(h.host.dead, [1]);
    }

    #[test]
    fn no_progress() {
        let mut h = hub();
        let id = open(&mut h, A, 0).unwrap();
        for i in 0..100 {
            h.slice(i * 100);
        }
        assert!(h.host.dead.is_empty(), "nothing runs");
        h.order(1, id, Order::Start, 0).unwrap();
        for i in 0..100 {
            h.host.mark = Some(Mark::At(i));
            h.slice(i * 100);
        }
        assert!(h.host.dead.is_empty(), "it plays");
        for i in 0..19 {
            h.slice(10_000 + i * 100);
        }
        assert!(h.host.dead.is_empty());
        h.slice(12_000);
        assert_eq!(h.host.dead, [1]);
    }

    #[test]
    fn a_program_with_a_bad_counter_is_no_hang() {
        let mut h = hub();
        let id = open(&mut h, A, 0).unwrap();
        h.order(1, id, Order::Start, 0).unwrap();
        for i in 0..1000 {
            h.slice(i * 100);
        }
        assert!(h.host.dead.is_empty());
    }

    #[test]
    fn idle_end_is_no_failure() {
        let mut h = hub();
        let id = open(&mut h, A, 0).unwrap();
        h.slice(500_000);
        assert!(h.host.dead.is_empty(), "a stopped stream keeps the engine");
        h.close(1, id, 500_000).unwrap();
        h.slice(559_999);
        assert!(h.host.dead.is_empty());
        h.slice(560_000);
        assert_eq!(h.host.dead, [1]);
        assert!(open(&mut h, A, 560_000).is_ok(), "no delay");
        assert_eq!((h.host.started, h.host.notes.len()), (2, 0));
    }

    /// One device is stuck in its driver again and again: when it is opened, when it plays, or when it is closed.
    #[test]
    fn a_bad_device_does_not_block_the_others() {
        for way in 0..3 {
            let mut h = hub();
            let mut now = 1_000_000;
            for _ in 0..8 {
                assert!(on(&mut h, A, 1, now).is_ok(), "way {way}: the good device plays at once");
                let bad = NonZeroU32::new(2).unwrap();
                h.host.next_device = (way == 0).then_some(Err(Fault::Hangs));
                let id = on(&mut h, B, 2, now);
                if let (1, Ok(id)) = (way, id) {
                    h.order(2, id, Order::Start, now).unwrap();
                    h.host.mark = Some(Mark::At(7));
                    (0..25).for_each(|i| h.slice(now + i * 100));
                    h.host.mark = None;
                }
                if way == 2 && id.is_ok() {
                    h.host.mark = Some(Mark::At(7));
                    h.host.leaves = Some(bad);
                    h.host.next_device = Some(Ok(Answer::WrongState));
                    h.slice(now);
                    h.host.mark = None;
                }
                h.host.next_device = None;
                // while the good one has a stream, a device that hangs is closed and the engine stays
                let ends = way != 1;
                assert!(id.is_ok() == (way != 0) && h.engine.is_none() == ends, "way {way}");
                assert_eq!(on(&mut h, B, 2, now), Err(Error::NoDevice), "way {way}: the bad one waits");
                h.gone(1, now);
                h.gone(2, now);
                now = now.max(h.used(bad).unwrap().failures.next_start(now));
            }
            assert_eq!(h.failures.next_start(now), 0);
            assert!(h.host.notes.iter().all(|n| *n == Note::DeviceFailed), "way {way}");
            assert_eq!(h.host.notes.len(), 8, "way {way}: each time once");
        }
    }

    /// Everything that a program can get while a driver takes its time, and that the others notice nothing.
    #[test]
    fn a_slow_device_holds_up_nobody() {
        let second = NonZeroU32::new(2).unwrap();
        for pin in [true, false] {
            let mut h = hub();
            let a = on(&mut h, A, 1, 0).unwrap();
            h.host.slow_pin = pin;
            h.host.slow = std::vec![2];
            assert!(h.has_changed() && !h.has_changed());
            for who in [A, B] {
                assert_eq!(on(&mut h, who, 2, 0), Err(Error::Later));
            }
            assert_eq!(h.take(B, second, 0), Err(Error::Later));
            assert_eq!(h.host.opened, [1, 2], "asked once");
            assert_eq!((on(&mut h, B, 3, 0).err(), h.host.pins), if pin { (Some(Error::Later), 2) } else { (None, 3) }, "one pin at a time");
            h.has_changed();
            for i in 1..90 {
                h.slice(i * 100);
                assert_eq!(h.order(1, a, Order::Start, i * 100), Ok(()));
            }
            assert!(h.is_waiting() && !h.has_changed());
            h.host.leaves = Some(second);
            h.slice(9_000);
            assert!(h.host.closed.is_empty(), "Windows waits as long as the driver has it");
            (h.host.slow_pin, h.host.leaves) = (false, None);
            h.host.slow.clear();
            h.advance(9_010);
            assert!(h.has_changed() && !h.is_waiting());
            assert!(on(&mut h, B, 2, 9_010).is_ok());
            assert_eq!((h.host.started, h.host.notes.len(), h.host.invalidated.len()), (1, 0, 0));
        }
    }

    #[test]
    fn a_device_that_does_not_open_fails_alone() {
        for pin in [true, false] {
            for works in [true, false] {
                let mut h = hub();
                let a = on(&mut h, A, 1, 0).unwrap();
                h.host.slow_pin = pin;
                h.host.slow = std::vec![2];
                assert_eq!(on(&mut h, B, 2, 0), Err(Error::Later));
                h.has_changed();
                for i in 1..=300 {
                    h.slice(i * 100);
                    assert_eq!(h.has_changed(), i == 100, "{i}");
                    assert_eq!(on(&mut h, B, 2, i * 100), Err(if i < 100 { Error::Later } else { Error::NoDevice }));
                }
                assert!(!h.is_waiting());
                assert_eq!(h.host.notes, [Note::DeviceFailed], "once");
                // it comes back in the end, and is as good as any other
                h.host.slow_pin = false;
                h.host.slow.clear();
                if !works {
                    h.host.next_device = Some(Ok(Answer::DeviceFailed));
                }
                h.slice(30_100);
                assert!(on(&mut h, B, 2, 30_100).is_ok(), "it has waited long enough");
                assert_eq!(h.order(1, a, Order::Start, 30_100), Ok(()));
                assert_eq!((h.host.started, h.host.notes.len(), h.host.pins), (1, 1, if works { 2 } else { 3 }));
            }
        }
    }

    #[test]
    fn a_device_that_does_not_close_keeps_the_engine_only_while_others_play() {
        let second = NonZeroU32::new(2).unwrap();
        for others in [true, false] {
            let mut h = hub();
            let a = on(&mut h, A, 1, 0).unwrap();
            let b = on(&mut h, B, 2, 0).unwrap();
            h.host.slow = std::vec![2];
            h.host.next = Some(Ok(Answer::DeviceFailed));
            assert_eq!(h.order(2, b, Order::Start, 0), Err(Error::Invalidated));
            h.host.leaves = Some(second);
            assert_eq!((on(&mut h, B, 2, 0), h.take(B, second, 0)), (Err(Error::Later), Err(Error::Later)));
            if !others {
                h.close(1, a, 0).unwrap();
            }
            (1..=99).for_each(|i| h.slice(i * 100));
            assert!(h.host.dead.is_empty() && h.host.closed.is_empty());
            h.slice(10_000);
            assert_eq!(h.host.dead.is_empty(), others);
            assert_eq!(h.host.closed.len(), 0);
            if others {
                assert_eq!((on(&mut h, B, 2, 10_000), h.take(B, second, 10_000)), (Err(Error::NoDevice), Err(Error::NoDevice)));
                assert_eq!(h.order(1, a, Order::Start, 10_000), Ok(()));
                h.host.slow.clear();
            }
            h.slice(10_100);
            assert_eq!(h.host.closed.len(), 1, "now it is free");
            assert_eq!((h.host.started, h.host.notes.len()), (1, 2));
            assert!(on(&mut h, B, 2, 20_000).is_ok());
        }
    }

    #[test]
    fn an_engine_that_ends_while_a_device_opens() {
        for pin in [true, false] {
            let mut h = hub();
            h.host.slow_pin = pin;
            h.host.slow = std::vec![1];
            assert_eq!(open(&mut h, A, 0), Err(Error::Later));
            h.host.dead.push(1);
            h.has_changed();
            h.advance(10);
            assert!(h.has_changed() && !h.is_waiting());
            assert_eq!((h.host.forgotten, h.host.notes.len()), (u32::from(pin), 1));
            assert_eq!(open(&mut h, A, 10), Err(Error::NotRunning));
            (h.host.slow_pin, h.host.slow) = (false, Vec::new());
            assert!(open(&mut h, A, 300).is_ok());
        }
    }

    #[test]
    fn a_hang_without_a_clear_cause_is_the_engines() {
        let mut h = hub();
        for d in [1, 2] {
            let id = on(&mut h, A, d, 0).unwrap();
            h.order(1, id, Order::Start, 0).unwrap();
        }
        h.host.mark = Some(Mark::At(7));
        (0..25).for_each(|i| h.slice(i * 100));
        assert_eq!(h.host.notes, [Note::EngineFailed(None)]);
    }

    #[test]
    fn a_busy_desk_says_nothing_about_the_device() {
        let mut h = hub();
        h.host.no_pin = Some(NoPin::Busy);
        for _ in 0..20 {
            assert_eq!(open(&mut h, A, 0), Err(Error::NoDevice));
        }
        h.host.no_pin = None;
        assert!(open(&mut h, A, 0).is_ok() && h.host.notes.is_empty());
    }

    #[test]
    fn a_device_in_use_is_not_asked_all_the_time() {
        let mut h = hub();
        h.host.no_pin = Some(NoPin::Taken);
        (0..1000).for_each(|now| assert_eq!(open(&mut h, A, now), Err(Error::Taken)));
        assert_eq!((h.host.pins, h.host.notes.len()), (4, 0));
        h.host.no_pin = None;
        assert!(open(&mut h, A, 1200).is_ok());
    }

    #[test]
    fn failures_are_not_forgotten_for_a_new_device() {
        let mut h = hub();
        for d in 1..=8 {
            h.host.no_pin = Some(NoPin::Failed);
            assert_eq!(on(&mut h, A, d, 0), Err(Error::NoDevice));
        }
        h.host.no_pin = None;
        assert_eq!((on(&mut h, A, 9, 0), on(&mut h, A, 1, 0)), (Err(Error::NoDevice), Err(Error::NoDevice)));
        assert!(on(&mut h, A, 9, 250).is_ok());
    }

    #[test]
    fn no_second_engine_beside_the_first() {
        let mut h = hub();
        let id = open(&mut h, A, 0).unwrap();
        h.host.stuck = true;
        h.host.next = Some(Err(Fault::Hangs));
        assert_eq!(h.order(1, id, Order::Start, 0), Err(Error::Invalidated));
        assert_eq!(open(&mut h, A, 10_000), Err(Error::NotRunning));
        assert_eq!(h.host.started, 1);
        h.host.dead.push(1);
        assert!(open(&mut h, A, 10_000).is_ok());
    }

    #[test]
    fn the_note_has_the_exit_code_of_an_engine_that_ended_by_itself() {
        let mut h = hub();
        open(&mut h, A, 0).unwrap();
        h.host.dead.push(1);
        h.slice(100);
        assert_eq!(h.host.notes, [Note::EngineFailed(Some(7))]);
    }

    #[test]
    fn an_engine_that_cannot_start() {
        let mut h = hub();
        h.host.refuse_start = true;
        for now in 0..60_000 {
            assert_eq!(open(&mut h, A, now), Err(Error::NotRunning));
        }
        assert_eq!(h.host.started, 5, "0, 0.25, 1.25, 5.25 and 20.25 s");
        assert_eq!(h.host.notes, [Note::EngineFailed(None); 5]);
        h.host.refuse_start = false;
        assert!(open(&mut h, A, 700_000).is_ok());
    }

    /// Number of a device that is opened or closed.
    fn number(c: &Command) -> (bool, u32) {
        match c {
            Command::OpenDevice { endpoint, .. } => (true, endpoint.get()),
            Command::CloseDevice(e) => (false, e.get()),
            _ => panic!("{c:?}"),
        }
    }

    #[test]
    fn a_device_that_fails_ends_its_streams_and_not_the_engine() {
        // the engine says so in its page, or in an answer to one of the programs
        for in_answer in [false, true] {
            let mut h = hub();
            let (a, b) = (open(&mut h, A, 1000).unwrap(), open(&mut h, B, 1000).unwrap());
            if in_answer {
                h.host.next = Some(Ok(Answer::DeviceFailed));
                assert_eq!(h.order(1, a, Order::Start, 1000), Err(Error::Invalidated));
            } else {
                h.host.mark = Some(Mark::NoDevice);
                h.slice(1000);
            }
            assert_eq!(h.host.invalidated, [1, 2]);
            assert_eq!(h.host.devices.iter().map(number).collect::<Vec<_>>(), [(true, 1), (false, 1)]);
            assert_eq!(h.order(2, b, Order::Start, 1000), Err(Error::Invalidated));
            assert_eq!(open(&mut h, B, 1249), Err(Error::NoDevice), "not at once");
            assert_eq!(h.host.pins, 1);
            h.host.mark = None;
            assert!(open(&mut h, B, 1250).is_ok());
            assert_eq!(number(&h.host.devices[2]), (true, 2), "a new number");
            assert_eq!((h.host.started, h.host.dead.len()), (1, 0));
            assert_eq!(h.host.notes, [Note::DeviceFailed]);
            for id in [a, b] { assert_eq!(h.close(if id == a { 1 } else { 2 }, id, 1250), Ok(())) }
        }
    }

    #[test]
    fn a_device_that_cannot_be_opened_is_asked_less_and_less() {
        for by_engine in [false, true] {
            let mut h = hub();
            h.host.no_pin = (!by_engine).then_some(NoPin::Failed);
            for now in 0..60_000 {
                h.host.next_device = by_engine.then_some(Ok(Answer::DeviceFailed));
                assert_eq!(open(&mut h, A, now), Err(Error::NoDevice));
            }
            assert_eq!(h.host.pins, 5, "0, 0.25, 1.25, 5.25 and 20.25 s");
            assert_eq!((h.host.started, h.host.commands.len(), h.host.made), (1, 0, 0));
            (h.host.no_pin, h.host.next_device) = (None, None);
            assert_eq!((0..100).filter(|_| open(&mut h, A, 700_000).is_ok()).count(), 64, "nothing was counted");
        }
    }

    #[test]
    fn a_device_that_another_program_uses_alone_is_no_fault() {
        let mut h = hub();
        h.host.no_pin = Some(NoPin::Taken);
        for now in 0..100 {
            assert_eq!(open(&mut h, A, now), Err(Error::Taken));
        }
        assert_eq!((h.host.pins, h.host.started, h.host.made, h.host.notes.len()), (1, 1, 0, 0));
        h.host.no_pin = None;
        assert_eq!((0..100).filter(|_| open(&mut h, A, 300).is_ok()).count(), 64, "nothing was counted");
    }

    #[test]
    fn a_device_that_windows_takes_away_is_closed_first() {
        let mut h = hub();
        h.host.leaves = Some(FIRST);
        h.slice(0);
        assert_eq!(h.host.closed, [(0, 0)], "nothing was open");
        let id = open(&mut h, A, 0).unwrap();
        h.slice(100);
        assert_eq!((h.host.devices.len(), h.host.closed.len()), (1, 1));
        h.host.leaves = Some(FIRST);
        h.slice(200);
        assert_eq!(h.host.devices.iter().map(number).collect::<Vec<_>>(), [(true, 1), (false, 1)]);
        assert_eq!(h.host.closed, [(0, 0), (200, 2)], "Windows hears it when the engine has closed it");
        assert_eq!(h.host.invalidated, [1]);
        assert_eq!(h.order(1, id, Order::Start, 200), Err(Error::Invalidated));
        assert!(open(&mut h, B, 201).is_ok(), "it was no failure");
        assert_eq!((h.host.started, h.host.notes.len()), (1, 0));
    }

    #[test]
    fn devices_do_not_disturb_each_other() {
        let second = NonZeroU32::new(2).unwrap();
        // the second one fails, leaves, or has no stream any more
        for how in 0..3 {
            let mut h = hub();
            let (a, b) = (on(&mut h, A, 1, 0).unwrap(), on(&mut h, B, 2, 0).unwrap());
            let c = on(&mut h, A, 2, 0).unwrap();
            assert_eq!(h.host.opened, [1, 2], "each is opened once");
            let mut now = 1000;
            match how {
                0 => {
                    h.host.next = Some(Ok(Answer::DeviceFailed));
                    assert_eq!(h.order(2, b, Order::Start, now), Err(Error::Invalidated));
                    assert_eq!(on(&mut h, B, 2, now), Err(Error::NoDevice), "not at once");
                }
                1 => {
                    h.host.leaves = Some(second);
                    h.slice(now);
                    assert_eq!(h.host.closed.len(), 1);
                }
                _ => {
                    (h.close(2, b, now).unwrap(), h.close(1, c, now).unwrap());
                    // programs that come and go on the first one do not keep the second one open
                    for _ in 0..99 {
                        now += 100;
                        let d = on(&mut h, B, 1, now).unwrap();
                        h.close(2, d, now).unwrap();
                        h.slice(now);
                    }
                    assert_eq!(h.host.devices.len(), 2);
                    now += 100;
                    h.slice(now);
                }
            }
            assert_eq!(h.host.devices.iter().map(number).collect::<Vec<_>>(), [(true, 1), (true, 2), (false, 2)]);
            assert_eq!(h.host.invalidated, if how < 2 { std::vec![2, 3] } else { Vec::new() });
            assert_eq!(h.order(1, a, Order::Start, now), Ok(()), "the first one plays on");
            assert!(on(&mut h, B, 1, now).is_ok());
            assert!(on(&mut h, B, 2, now + 250).is_ok());
            assert_eq!(number(h.host.devices.last().unwrap()), (true, 3), "a new number in the engine");
            assert_eq!((h.host.started, h.host.dead.len()), (1, 0));
        }
    }

    #[test]
    fn a_program_that_plays_alone() {
        let mut h = hub();
        let (a, b) = (on(&mut h, A, 1, 0).unwrap(), on(&mut h, A, 2, 0).unwrap());
        assert_eq!(h.take(B, FIRST, 0), Ok(()));
        assert_eq!(h.host.devices.iter().map(number).collect::<Vec<_>>(), [(true, 1), (true, 2), (false, 1)], "closed when the call returns");
        assert_eq!((h.order(1, a, Order::Start, 0), h.order(1, b, Order::Start, 0)), (Err(Error::Invalidated), Ok(())));
        for who in [A, B] {
            assert_eq!(h.take(who, FIRST, 0), Err(Error::Taken), "one at a time");
        }
        assert_eq!((on(&mut h, A, 1, 0), on(&mut h, B, 1, 0)), (Err(Error::Taken), Err(Error::Taken)));
        assert_eq!((h.give_back(1, FIRST), h.give_back(2, NonZeroU32::MAX)), (Err(Error::Unknown), Err(Error::Unknown)));
        assert_eq!((h.give_back(2, FIRST), h.give_back(2, FIRST)), (Ok(()), Err(Error::Unknown)));
        assert!(on(&mut h, A, 1, 0).is_ok(), "at once");
        // a program that ends without giving it back, and others that take the last places
        assert_eq!(h.take(B, FIRST, 1), Ok(()));
        for d in 3..=8 {
            on(&mut h, B, d, 1).unwrap();
        }
        assert_eq!(on(&mut h, A, 9, 1), Err(Error::NoDevice), "a taken place is not given away");
        h.gone(2, 1);
        assert!(on(&mut h, A, 1, 1).is_ok());
        assert_eq!((h.host.started, h.host.notes.len()), (1, 0));
        h.host.no_device = true;
        assert_eq!(h.take(B, FIRST, 2), Err(Error::NoDevice));
    }

    #[test]
    fn more_devices_than_places() {
        let mut h = hub();
        let ids: Vec<_> = (1..=8).map(|d| on(&mut h, A, d, 0).unwrap()).collect();
        assert_eq!(on(&mut h, A, 9, 0), Err(Error::NoDevice));
        h.close(1, ids[3], 0).unwrap();
        h.slice(9_999);
        assert_eq!(on(&mut h, A, 9, 9_999), Err(Error::NoDevice));
        h.slice(10_000);
        assert!(on(&mut h, A, 9, 10_000).is_ok(), "the place of a closed one");
        assert_eq!(h.host.opened, [1, 2, 3, 4, 5, 6, 7, 8, 9]);
        // the end of the engine is the end of all
        h.host.dead.push(1);
        h.slice(10_100);
        assert_eq!(h.host.invalidated.len(), 8);
        assert!(on(&mut h, B, 4, 20_000).is_ok());
        assert_eq!((h.host.started, h.host.opened.len()), (2, 10));
    }

    #[test]
    fn without_a_device_no_engine_starts() {
        let mut h = hub();
        h.host.no_device = true;
        assert_eq!(open(&mut h, A, 0), Err(Error::NoDevice));
        assert_eq!((h.host.started, h.host.pins), (0, 0));
        h.host.no_device = false;
        assert!(open(&mut h, A, 0).is_ok());
    }

    #[test]
    fn a_pin_that_may_have_no_owner_ends_the_engine() {
        for fault in [Fault::Hangs, Fault::Ended, Fault::Nonsense] {
            let mut h = hub();
            h.host.next_device = Some(Err(fault));
            assert_eq!(open(&mut h, A, 0), Err(Error::NotRunning));
            assert_eq!(h.host.dead, [1]);
            assert!(open(&mut h, A, 250).is_ok());
        }
    }

    #[test]
    fn a_device_without_streams_is_closed_and_the_engine_stays() {
        let mut h = hub();
        let id = open(&mut h, A, 0).unwrap();
        h.slice(100_000);
        assert_eq!(h.host.devices.len(), 1, "a stopped stream keeps the device");
        h.close(1, id, 100_000).unwrap();
        h.slice(109_999);
        assert_eq!(h.host.devices.len(), 1);
        for i in 0..100 { h.slice(110_000 + i * 100) }
        assert_eq!(h.host.devices.iter().map(number).collect::<Vec<_>>(), [(true, 1), (false, 1)]);
        assert!(open(&mut h, A, 120_000).is_ok(), "no delay");
        assert_eq!(h.host.started, 1);
        // a device that does not close in time is an engine that hangs
        h.gone(1, 120_000);
        h.host.next_device = Some(Err(Fault::Hangs));
        h.slice(130_000);
        assert_eq!(h.host.dead, [1]);
    }

    #[test]
    fn a_stream_that_would_take_too_much_time_is_refused_and_leaves_nothing() {
        // 32-bit float, 8 channels, 192 kHz
        let big = Format::parse(&big_bytes()).unwrap();
        let device = Format::parse(&PCM).unwrap();
        let one = work::units(big, device, 480);
        let mut h = hub();
        // room for ten: one program may take six
        h.host.next_device = Some(Ok(Answer::Opened(NonZeroU32::new(one as u32 * 10).unwrap())));
        let more = |h: &mut Hub<Fake>, who| h.open(who, FIRST, Flow::Playback, big, NonZeroU32::new(1920).unwrap(), 0).map(|(id, _, _)| id);
        let mine: Vec<_> = (0..6).map(|_| more(&mut h, A).unwrap()).collect();
        assert_eq!(more(&mut h, A), Err(Error::Streams));
        assert_eq!((h.host.commands.len(), h.host.made), (6, 6), "the engine did not hear of it");
        assert!(open(&mut h, B, 0).is_ok());
        assert_eq!((0..9).filter(|_| more(&mut h, B).is_ok()).count(), 3, "what is left for another");
        assert_eq!(h.close(1, mine[0], 0), Ok(()));
        assert!(more(&mut h, A).is_ok(), "its time has come back");
        // an engine that says next to nothing: some streams always play
        let mut h = hub();
        h.host.next_device = Some(Ok(Answer::Opened(NonZeroU32::MIN)));
        assert!((0..5).all(|_| open(&mut h, A, 0).is_ok()));
        // the wrong kind of answer ends the engine
        for (device, answer) in [(true, Answer::Done), (true, Answer::WrongState), (false, Answer::Opened(NonZeroU32::MIN))] {
            let mut h = hub();
            *if device { &mut h.host.next_device } else { &mut h.host.next } = Some(Ok(answer));
            assert!(open(&mut h, A, 0).is_err());
            assert_eq!(h.host.dead, [1], "{answer:?}");
        }
    }

    #[test]
    fn a_device_that_ran_empty_is_noted_when_it_closes() {
        for (answer, notes, dead) in [
            (Answer::Closed(0), &[][..], &[][..]),
            (Answer::Closed(3), &[Note::Gaps(NonZeroU32::new(3).unwrap())], &[]),
            // the wrong kind of answer ends the engine
            (Answer::Done, &[Note::DeviceFailed], &[1]),
        ] {
            let mut h = hub();
            let id = open(&mut h, A, 0).unwrap();
            h.close(1, id, 0).unwrap();
            h.host.next_device = Some(Ok(answer));
            h.slice(DEVICE_IDLE);
            assert_eq!((&h.host.notes[..], &h.host.dead[..]), (notes, dead), "{answer:?}");
        }
    }

    fn big_bytes() -> [u8; 16] {
        let mut b = [3, 0, 8, 0, 0, 0xEE, 2, 0, 0, 0, 0, 0, 32, 0, 32, 0];
        b[8..12].copy_from_slice(&(192_000u32 * 32).to_le_bytes());
        b
    }
}
