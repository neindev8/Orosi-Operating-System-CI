// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     The service itself: its thread, its RPC interface
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! RPC threads check the caller and put requests into the queue. One thread owns the hub and works on them.
//! The functions with C names are the routines of the interface `OrosiAudio` (orosiaudio.idl) and the two calls that
//! audiosrv.exe makes when it starts and stops.

use crate::engine::{Engine, Fault};
use crate::endpoints::Endpoints;
use crate::hub::{progress, Device, DeviceNumber, Error, Host, Hub, Mark, NoPin, Note, Order};
use crate::limits::{Limits, Use, Who, REQUESTS, REQUEST_SHARES};
use crate::list::{Name, LONGEST};
use crate::programs::{Left, Program, Programs};
use crate::queue::Queue;
use crate::times::SLICE;
use core::mem::offset_of;
use core::num::{NonZeroU32, NonZeroU64};
use orosi_audio_proto::format::{Format, MAX_BYTES};
use orosi_audio_proto::layout::{EnginePage, FAULTED, INVALIDATED, PAGE};
use orosi_audio_proto::message::{Answer, Command, Flow, HandleNumber, VOLUMES};
use orosi_audio_win::caller::{give, take_event, Binding, Caller, User, View};
use orosi_audio_win::child::Rights;
use orosi_audio_win::handle::{Event, Handle};
use orosi_audio_win::lock::{Lock, Once};
use orosi_audio_win::rpc::{allocate, end, free, serve, stop_listening, Connections, Interface};
use orosi_audio_win::shared::{section, Access, Shared};
use orosi_audio_win::thread::{set_priority, Priority, Thread};
use orosi_audio_win::wait::{milliseconds, wait};

/// Each ended process is noticed within this many slices, if its connection does not say so first.
const PARTS: usize = 10;
/// Ended programs that are cleaned up in one go, so that programs that come and go do not keep the hub busy.
const GONE: usize = 32;
/// While a device is being opened or closed, the engine is asked this often, in milliseconds.
const SOON: u32 = 10;

const ENDPOINT: &str = "OrosiAudio";
/// Every program may play: also restricted ones, those in an AppContainer, and those with the lowest integrity. What it may
/// do is decided for each request.
const ENDPOINT_ACCESS: &str = "D:P(A;;GRGW;;;WD)(A;;GRGW;;;RC)(A;;GRGW;;;AC)(A;;GRGW;;;S-1-15-2-2)(A;;GA;;;SY)S:(ML;;NW;;;S-1-16-0)";
const CONNECTIONS: Connections = Connections { process: 8, user: 256, weak_user: 64, all: 512 };

struct System(&'static Endpoints);

/// Handles and memory of one stream.
struct Objects {
    engine_section: Handle,
    client_section: Handle,
    page: Shared,
    event: Option<Event>,
}

impl Host for System {
    type Engine = Engine;
    type Stream = Objects;

    fn start(&mut self) -> Option<Engine> {
        Engine::start().ok()
    }

    fn ask(&mut self, engine: &mut Engine, command: Command) -> Result<Answer, Fault> {
        engine.ask(command)
    }

    fn device(&mut self, number: DeviceNumber) -> Option<Device> {
        self.0.device(number)
    }

    fn begin_pin(&mut self, engine: &Engine, number: DeviceNumber, device: &Device) -> Result<(), NoPin> {
        self.0.begin_pin(engine.child().process(), number, device)
    }

    fn pin(&mut self) -> Option<Result<HandleNumber, NoPin>> {
        self.0.pin()
    }

    fn forget_pin(&mut self) {
        self.0.forget_pin();
    }

    fn note(&mut self, what: Note) {
        self.0.note(what);
    }

    fn device_leaves(&mut self, at: usize) -> Option<DeviceNumber> {
        self.0.due(at)
    }

    fn device_closed(&mut self, number: DeviceNumber, now: u64) {
        self.0.closed(number, now);
    }

    fn end(&mut self, engine: &Engine) -> Option<u32> {
        engine.child().end();
        // so that it does not write into the page after `invalidate`; a stuck one is waited for elsewhere
        engine.child().has_ended(SLICE);
        engine.child().own_exit()
    }

    fn ended(&mut self, engine: &Engine, ms: u32) -> bool {
        engine.child().has_ended(ms)
    }

    fn make(&mut self, bytes: usize, flow: Flow) -> Option<Objects> {
        // the samples lie behind the page of the side that writes them
        let (own, other) = if flow == Flow::Playback { (PAGE, bytes) } else { (bytes, PAGE) };
        let (engine_section, client_section) = (section(own).ok()?, section(other).ok()?);
        let page = Shared::map(&engine_section, PAGE, Access::Write).ok()?;
        Some(Objects { engine_section, client_section, page, event: None })
    }

    fn give(&mut self, engine: &Engine, s: &Objects) -> Option<(HandleNumber, HandleNumber)> {
        Some((engine.give(&s.engine_section, Rights::WriteSection).ok()?, engine.give(&s.client_section, Rights::ReadSection).ok()?))
    }

    fn give_event(&mut self, engine: &Engine, s: &Objects) -> Option<HandleNumber> {
        engine.give(s.event.as_ref()?.handle(), Rights::SetEvent).ok()
    }

    fn mark(&mut self, s: &Objects) -> Mark {
        let value = |at| s.page.load64(at);
        match s.page.load32(offset_of!(EnginePage, state)) {
            FAULTED => Mark::Faulted,
            INVALIDATED => Mark::NoDevice,
            _ => Mark::At(progress(value(offset_of!(EnginePage, counter)), value(offset_of!(EnginePage, lost_frames)))),
        }
    }

    fn invalidate(&mut self, s: &Objects) {
        s.page.store32(offset_of!(EnginePage, state), INVALIDATED);
        if let Some(e) = &s.event {
            e.set();
        }
    }
}

struct Connected {
    process: Handle,
    user: User,
    weak: bool,
    boxed: bool,
    may_record: bool,
}

impl Program for Connected {
    fn user(&self) -> &[u8] {
        self.user.sid()
    }
    fn weak(&self) -> bool {
        self.weak
    }
    fn also(&mut self, other: Self) {
        self.weak |= other.weak;
        self.boxed |= other.boxed;
        self.may_record &= other.may_record;
    }
    fn has_ended(&self) -> bool {
        self.process.is_signaled()
    }
}

enum Request {
    /// Without a number: the first device.
    Open { device: Option<DeviceNumber>, flow: Flow, format: Format, capacity: NonZeroU32 },
    Order { stream: NonZeroU64, order: Order },
    Event { stream: NonZeroU64, event: Event },
    Close { stream: NonZeroU64 },
    Take { device: DeviceNumber },
    GiveBack { device: DeviceNumber },
}

impl Request {
    /// The same once more, if it may have to wait for a device.
    fn again(&self) -> Option<Self> {
        match *self {
            Self::Open { device, flow, format, capacity } => Some(Self::Open { device, flow, format, capacity }),
            Self::Take { device } => Some(Self::Take { device }),
            _ => None,
        }
    }
}

/// Number of the stream and of the two handles in the program.
#[derive(Clone, Copy, Default)]
struct Opened {
    stream: u64,
    engine_section: u32,
    client_section: u32,
    period: u32,
}

/// Events that are being copied from programs. A program can make its call take as long as it likes, so there is a limit.
struct Copies {
    limits: Limits<REQUESTS>,
    last: u64,
}

struct Service {
    queue: Lock<Queue<(u64, Request), Result<Opened, Error>>>,
    programs: Lock<Programs<Connected>>,
    copies: Lock<Copies>,
    work: Event,
    /// a note was taken, see `ask_to_leave`
    room: Event,
    /// one for each place in the queue
    answered: [Option<Event>; REQUESTS],
    stopping: Lock<bool>,
    thread: Lock<Option<Thread>>,
    endpoints: Endpoints,
}

static SERVICE: Once<Service> = Once::new();

impl Service {
    /// Giving something up always gets through. If too many requests are waiting, the hub does it later, before anything else of
    /// this program.
    fn ask_to_leave(&self, program: u64, left: Left) -> Result<Opened, Error> {
        const PATIENCE: u32 = 20;
        for _ in 0..PATIENCE {
            let request = match left {
                Left::Stream(stream) => Request::Close { stream },
                Left::Device(device) => Request::GiveBack { device },
            };
            match self.ask(program, request) {
                Err(Error::Memory) => {}
                r => return r,
            }
            if self.programs.lock().note(program, left) {
                self.work.set();
                return Ok(Opened::default());
            }
            wait(&self.room, SLICE);
        }
        Err(Error::Memory)
    }

    fn leave(&self, hub: &mut Hub<System>, program: u64, left: Left) {
        let _ = match left {
            Left::Stream(stream) => hub.close(program, stream, milliseconds()),
            Left::Device(device) => hub.give_back(program, device),
        };
        self.room.set();
    }

    fn left_by(&self, program: u64) -> Option<Left> {
        self.programs.lock().left_by(program)
    }

    fn ask(&self, program: u64, request: Request) -> Result<Opened, Error> {
        let put = |_: &Connected, who: Who| self.queue.lock().put(who, (program, request));
        let place = self.programs.lock().with(program, put).ok_or(Error::Unknown)?.ok_or(Error::Memory)?;
        self.work.set();
        let answered = self.answered.get(place).and_then(Option::as_ref).ok_or(Error::Memory)?;
        loop {
            wait(answered, u32::MAX);
            // an old signal does no harm
            if let Some(r) = self.queue.lock().finish(place) {
                return r;
            }
        }
    }

    /// Copies an event of the program. Runs on the thread of the call: if the program makes it wait, only that call waits.
    fn copy_event(&self, program: u64, handle: u32) -> Result<Event, Error> {
        let begin = |c: &Connected, who: Who| {
            let mut copies = self.copies.lock();
            copies.last = copies.last.wrapping_add(1);
            let id = copies.last;
            copies.limits.take(id, who, Use::default()).map_err(|_| Error::Memory)?;
            Ok((id, c.process.duplicate()))
        };
        let (id, process) = self.programs.lock().with(program, begin).ok_or(Error::Unknown)??;
        let event = process.map_err(|_| Error::Memory).and_then(|p| take_event(&p, handle).map_err(|_| Error::BadRequest));
        self.copies.lock().limits.give_back(id);
        event
    }

    /// The thread of the hub. It never closes a handle that a program has chosen, because that can wait without a limit.
    fn run(&'static self) {
        // so that it still notices an engine that uses up the processor
        set_priority(Priority::Highest);
        let mut hub = Hub::new(System(&self.endpoints));
        let mut part = 0usize;
        let mut next = milliseconds();
        loop {
            wait(&self.work, if hub.is_waiting() { SOON } else { SLICE });
            let stopping = *self.stopping.lock();
            loop {
                hub.advance(milliseconds());
                if hub.has_changed() || stopping {
                    self.queue.lock().again();
                }
                let Some((place, (program, request))) = self.take() else { break };
                let again = request.again();
                let r = if stopping { Err(Error::NotRunning) } else { self.carry_out(&mut hub, program, request) };
                match again.filter(|_| matches!(r, Err(Error::Later))) {
                    Some(request) => self.queue.lock().later(place, (program, request)),
                    None => self.queue.lock().answer(place, r),
                }
                if let Some(Some(e)) = self.answered.get(place) {
                    e.set();
                }
                self.tick(&mut hub, &mut next, &mut part);
            }
            self.tick(&mut hub, &mut next, &mut part);
            if stopping {
                hub.stop(milliseconds());
                return;
            }
        }
    }

    fn take(&self) -> Option<(usize, (u64, Request))> {
        self.queue.lock().take()
    }

    /// A slice, if it is time for one. After a pause of the whole computer there is one, not many.
    fn tick(&self, hub: &mut Hub<System>, next: &mut u64, part: &mut usize) {
        for _ in 0..GONE {
            let gone = self.programs.lock().next_gone();
            let Some(number) = gone else { break };
            hub.gone(number, milliseconds());
            let program = self.programs.lock().remove(number);
            drop(program);
        }
        for _ in 0..GONE {
            let left = self.programs.lock().next_left();
            let Some((number, left)) = left else { break };
            self.leave(hub, number, left);
        }
        let now = milliseconds();
        if now < *next {
            return;
        }
        *next = now.saturating_add(u64::from(SLICE));
        hub.slice(now);
        self.programs.lock().look(*part, PARTS);
        *part = part.wrapping_add(1) % PARTS;
    }

    fn carry_out(&self, hub: &mut Hub<System>, program: u64, request: Request) -> Result<Opened, Error> {
        while let Some(left) = self.left_by(program) {
            self.leave(hub, program, left);
        }
        let now = milliseconds();
        // a copy, so that the table is not locked while the engine works
        let (user, weak, boxed, may_record, process) =
            self.programs.lock().with(program, |p, _| (p.user, p.weak, p.boxed, p.may_record, p.process.duplicate())).ok_or(Error::Unknown)?;
        match request {
            // It hears every program of the computer.
            Request::Open { flow, .. } if flow != Flow::Playback && !may_record => Err(Error::NoRight),
            Request::Open { device, flow, format, capacity } => {
                let process = process.map_err(|_| Error::Memory)?;
                let device = device.or_else(|| self.endpoints.first()).ok_or(Error::NoDevice)?;
                let (stream, period, objects) = hub.open(Who { process: program, user: user.sid(), weak }, device, flow, format, capacity, now)?;
                let engine_section = give(&process, &objects.engine_section, View::Read);
                let client_section = give(&process, &objects.client_section, View::ReadWrite);
                if let (Ok(e), Ok(c)) = (engine_section, client_section) {
                    return Ok(Opened { stream: stream.get(), engine_section: e.get(), client_section: c.get(), period });
                }
                // If there is one handle, the program keeps it. Its number may stand for something else by now.
                let _ = hub.close(program, stream, now);
                Err(Error::Memory)
            }
            Request::Order { stream, order } => hub.order(program, stream, order, now).map(|()| Opened::default()),
            Request::Event { stream, event } => {
                let objects = hub.stream_mut(program, stream)?;
                // the old event is still in the engine until the new one has arrived there, which holds its own handle
                objects.event = Some(event);
                hub.order(program, stream, Order::Event, now).map(|()| Opened::default())
            }
            Request::Close { stream } => hub.close(program, stream, now).map(|()| Opened::default()),
            // On Windows programs with low integrity may do this too. What it does for an AppContainer is not measured yet.
            Request::Take { .. } if boxed => Err(Error::NotAllowed),
            Request::Take { device } => hub.take(Who { process: program, user: user.sid(), weak }, device, now).map(|()| Opened::default()),
            Request::GiveBack { device } => hub.give_back(program, device).map(|()| Opened::default()),
        }
    }
}

/// The codes that programs get from the audio functions of Windows.
fn code(e: Error) -> i32 {
    let c: u32 = match e {
        Error::Streams | Error::NoDevice | Error::Later => 0x8889_000F, // AUDCLNT_E_ENDPOINT_CREATE_FAILED
        Error::Taken => 0x8889_000A,       // AUDCLNT_E_DEVICE_IN_USE
        Error::Memory => 0x8007_000E,      // E_OUTOFMEMORY
        Error::NotRunning => 0x8889_0010,  // AUDCLNT_E_SERVICE_NOT_RUNNING
        Error::Invalidated => 0x8889_0004, // AUDCLNT_E_DEVICE_INVALIDATED
        Error::Unsupported => 0x8889_0008, // AUDCLNT_E_UNSUPPORTED_FORMAT
        Error::WrongState => 0x8889_0005,  // AUDCLNT_E_NOT_STOPPED
        Error::NotAllowed => 0x8889_000E,  // AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED
        Error::NoRight => 0x8007_0005,     // E_ACCESSDENIED
        Error::Unknown => 0x8007_0006,     // E_HANDLE
        Error::BadRequest => 0x8007_0057,  // E_INVALIDARG
    };
    c as i32
}

fn result(r: Result<Opened, Error>) -> i32 {
    r.map_or_else(code, |_| 0)
}

/// `AUDIO_OPEN` in orosiaudio.idl.
#[repr(C)]
pub struct OpenRequest {
    capacity: u32,
    endpoint: u32,
    format: [u8; MAX_BYTES],
    flow: u32,
}

const _: () = assert!(size_of::<OpenRequest>() == 52);

/// `AUDIO_NAME` in orosiaudio.idl.
#[repr(C)]
pub struct NameRequest {
    pin: u32,
    twin: u32,
    name: [u16; LONGEST],
}

/// `AUDIO_OPENED` in orosiaudio.idl.
#[repr(C)]
#[derive(Default)]
pub struct OpenReply {
    stream: u64,
    engine_section: u32,
    client_section: u32,
    period: u32,
    reserved: u32,
}

/// The number of a program travels as the value of the context handle.
type Context = *mut core::ffi::c_void;

fn start() -> Result<(), u32> {
    let work = Event::new().map_err(|e| e.0)?;
    let room = Event::new().map_err(|e| e.0)?;
    let answered = Event::several().map_err(|e| e.0)?;
    let service = Service {
        queue: Lock::new(Queue::new()),
        programs: Lock::new(Programs::new()),
        copies: Lock::new(Copies { limits: Limits::new(&REQUEST_SHARES), last: 0 }),
        work,
        room,
        answered,
        stopping: Lock::new(false),
        thread: Lock::new(None),
        endpoints: Endpoints::new().map_err(|e| e.0)?,
    };
    let service = SERVICE.set(service).map_err(|_| 1056u32)?;
    let thread = Thread::start(|| {
        if let Some(s) = SERVICE.get() {
            s.run();
        }
    })
    .map_err(|e| e.0)?;
    *service.thread.lock() = Some(thread);
    // it is never waited for, because a driver may hold it
    Thread::start(|| {
        if let Some(s) = SERVICE.get() {
            s.endpoints.run(&s.work);
        }
    })
    .map_err(|e| e.0)?;
    Ok(())
}

#[allow(unsafe_code)]
mod exports {
    use super::*;

    extern "C" {
        static OrosiAudio_v1_0_s_ifspec: Context;
    }

    fn interface() -> Interface {
        // SAFETY: made by widl, never written.
        unsafe { Interface::new(OrosiAudio_v1_0_s_ifspec) }
    }

    /// Called once by audiosrv.exe before it reports that it runs. Returns an error code of the system, or 0.
    #[no_mangle]
    pub extern "C" fn OrosiAudioStart() -> u32 {
        start().and_then(|()| serve(interface(), ENDPOINT, ENDPOINT_ACCESS, &CONNECTIONS).map_err(|e| e.0)).err().unwrap_or(0)
    }

    #[no_mangle]
    pub extern "system" fn MIDL_user_allocate(bytes: usize) -> Context {
        allocate(bytes)
    }

    /// # Safety
    /// Called by the generated file with memory from `MIDL_user_allocate`.
    #[no_mangle]
    pub unsafe extern "system" fn MIDL_user_free(p: Context) {
        // SAFETY: as promised by the caller.
        unsafe { free(p) }
    }

    /// Ends the engine. Waiting requests get an error. A call that a program holds up does not hold up the service.
    #[no_mangle]
    pub extern "C" fn OrosiAudioStop() {
        let Some(s) = SERVICE.get() else { return };
        s.queue.lock().close();
        *s.stopping.lock() = true;
        s.endpoints.stop();
        s.work.set();
        let thread = s.thread.lock().take();
        if let Some(t) = thread {
            t.wait(3000);
        }
        stop_listening();
        if let Ok(t) = Thread::start(|| end(interface())) {
            t.wait(1000);
        }
    }

    /// # Safety
    /// Called by the RPC runtime: `binding` belongs to this call and `program` is a place for the result.
    #[no_mangle]
    pub unsafe extern "C" fn AudioConnect(binding: Context, version: u32, program: *mut Context) -> i32 {
        const VERSION: u32 = 1;
        let Some(s) = SERVICE.get().filter(|_| version == VERSION) else { return code(Error::NotRunning) };
        // SAFETY: as promised by the caller.
        let c = match Caller::of(unsafe { Binding::new(binding) }) {
            Ok(c) => c,
            Err(e) => return (0x8007_0000 | (e.0 & 0xFFFF)) as i32, // HRESULT_FROM_WIN32
        };
        let number = s.programs.lock().connect(c.process_id, Connected { process: c.process, user: c.user, weak: c.weak, boxed: c.boxed, may_record: c.may_record });
        match number.and_then(|n| usize::try_from(n).ok()) {
            Some(n) => {
                // SAFETY: as promised by the caller.
                unsafe { program.write(n as Context) };
                0
            }
            None => code(Error::Memory),
        }
    }

    /// The number of a playback device that the program knows by its name.
    ///
    /// # Safety
    /// Called by the RPC runtime, which has checked the context and made both structures.
    #[no_mangle]
    pub unsafe extern "C" fn AudioFind(program: Context, name: *const NameRequest, endpoint: *mut u32) -> i32 {
        // SAFETY: as promised by the caller. It is not written while the call lasts.
        let q = unsafe { &*name };
        let Some(s) = SERVICE.get() else { return code(Error::NotRunning) };
        if s.programs.lock().with(program as usize as u64, |_, _| ()).is_none() {
            return code(Error::Unknown);
        }
        // a name without its zero may have been cut off
        let Some(name) = Name::new(&q.name, q.pin, q.twin).filter(|_| q.name.contains(&0)) else { return code(Error::BadRequest) };
        let Some(number) = s.endpoints.find(&name) else { return code(Error::NoDevice) };
        // SAFETY: as promised by the caller.
        unsafe { endpoint.write(number.get()) };
        0
    }

    /// # Safety
    /// Called by the RPC runtime, which has checked the context and made both structures.
    #[no_mangle]
    pub unsafe extern "C" fn AudioOpen(program: Context, request: *const OpenRequest, reply: *mut OpenReply) -> i32 {
        // SAFETY: as promised by the caller.
        let q = unsafe { request.read() };
        let Some(s) = SERVICE.get() else { return code(Error::NotRunning) };
        let Ok(format) = Format::parse(&q.format) else { return code(Error::Unsupported) };
        let Some(capacity) = NonZeroU32::new(q.capacity) else { return code(Error::BadRequest) };
        let flow = match q.flow { 0 => Flow::Playback, 1 => Flow::Loopback, _ => return code(Error::BadRequest) };
        match s.ask(program as usize as u64, Request::Open { device: NonZeroU32::new(q.endpoint), flow, format, capacity }) {
            Ok(o) => {
                let r = OpenReply { stream: o.stream, engine_section: o.engine_section, client_section: o.client_section, period: o.period, reserved: 0 };
                // SAFETY: as promised by the caller.
                unsafe { reply.write(r) };
                0
            }
            Err(e) => code(e),
        }
    }

    /// Start, stop, reset, look and event (`value` is the number of a handle).
    #[no_mangle]
    pub extern "C" fn AudioOrder(program: Context, stream: u64, order: u32, value: u32) -> i32 {
        let Some(s) = SERVICE.get() else { return code(Error::NotRunning) };
        let Some(stream) = NonZeroU64::new(stream) else { return code(Error::Unknown) };
        let request = match order {
            1 => Request::Order { stream, order: Order::Start },
            2 => Request::Order { stream, order: Order::Stop },
            3 => Request::Order { stream, order: Order::Reset },
            4 => Request::Order { stream, order: Order::Look },
            5 => match s.copy_event(program as usize as u64, value) {
                Ok(event) => Request::Event { stream, event },
                Err(e) => return code(e),
            },
            _ => return code(Error::BadRequest),
        };
        result(s.ask(program as usize as u64, request))
    }

    /// # Safety
    /// Called by the RPC runtime with eight 32-bit floats.
    #[no_mangle]
    pub unsafe extern "C" fn AudioVolumes(program: Context, stream: u64, volumes: *const [u32; VOLUMES]) -> i32 {
        // SAFETY: as promised by the caller.
        let volumes = unsafe { volumes.read() }.map(f32::from_bits);
        let Some(s) = SERVICE.get() else { return code(Error::NotRunning) };
        let Some(stream) = NonZeroU64::new(stream) else { return code(Error::Unknown) };
        result(s.ask(program as usize as u64, Request::Order { stream, order: Order::Volumes(volumes) }))
    }

    #[no_mangle]
    pub extern "C" fn AudioClose(program: Context, stream: u64) -> i32 {
        let Some(s) = SERVICE.get() else { return code(Error::NotRunning) };
        let Some(stream) = NonZeroU64::new(stream) else { return code(Error::Unknown) };
        result(s.ask_to_leave(program as usize as u64, Left::Stream(stream)))
    }

    /// Before the program opens the device itself, to play alone.
    #[no_mangle]
    pub extern "C" fn AudioTake(program: Context, endpoint: u32) -> i32 {
        let Some(s) = SERVICE.get() else { return code(Error::NotRunning) };
        let Some(device) = NonZeroU32::new(endpoint) else { return code(Error::BadRequest) };
        result(s.ask(program as usize as u64, Request::Take { device }))
    }

    #[no_mangle]
    pub extern "C" fn AudioGiveBack(program: Context, endpoint: u32) -> i32 {
        let Some(s) = SERVICE.get() else { return code(Error::NotRunning) };
        let Some(device) = NonZeroU32::new(endpoint) else { return code(Error::BadRequest) };
        result(s.ask_to_leave(program as usize as u64, Left::Device(device)))
    }

    /// # Safety
    /// Called by the RPC runtime, which has checked the context.
    #[no_mangle]
    pub unsafe extern "C" fn AudioDisconnect(program: *mut Context) -> i32 {
        // SAFETY: as promised by the caller. A context of 0 tells the runtime that it is gone.
        let p = unsafe { program.replace(core::ptr::null_mut()) };
        AUDIO_PROGRAM_rundown(p);
        0
    }

    /// The connection is gone.
    #[no_mangle]
    pub extern "system" fn AUDIO_PROGRAM_rundown(program: Context) {
        if let Some(s) = SERVICE.get() {
            s.programs.lock().disconnect(program as usize as u64);
            s.work.set();
        }
    }

    /// The generated file wants one for each type of handle. No handle is ever made with this type.
    #[no_mangle]
    pub extern "system" fn AUDIO_PROGRAM_WAITING_rundown(_: Context) {}
}
