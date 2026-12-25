// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Calls from a program to the audio service
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! The functions named Audio... are made from orosiaudio.idl. They return an HRESULT, or a positive number if the call
//! itself failed.

use crate::device::{Devices, UNITS};
use crate::ffi::{self, Raw};
use crate::handle::{Event, Handle, SystemError};
use crate::text::Text;
use core::num::{NonZeroU32, NonZeroU64};
use core::ptr::{null, null_mut, NonNull};
use core::sync::atomic::{AtomicU32, Ordering};
use orosi_audio_proto::format::MAX_BYTES;
use orosi_audio_proto::message::{Volumes, VOLUMES};

const NAME: usize = 300;

/// `AUDIO_NAME`
#[repr(C)]
pub struct DeviceName {
    pin: u32,
    twin: u32,
    name: [u16; NAME],
}

/// `AUDIO_OPEN`
#[repr(C)]
struct Request {
    capacity: u32,
    endpoint: u32,
    format: [u8; MAX_BYTES],
    flow: u32,
}

/// `AUDIO_OPENED`
#[repr(C)]
#[derive(Default)]
struct Reply {
    stream: u64,
    engine_section: u32,
    client_section: u32,
    period: u32,
    reserved: u32,
}

const _: () = assert!(size_of::<DeviceName>() == 608 && size_of::<Request>() == 52 && size_of::<Reply>() == 24);

extern "C" {
    fn AudioConnect(binding: Raw, version: u32, program: *mut Raw) -> i32;
    fn AudioDisconnect(program: *mut Raw) -> i32;
    fn AudioFind(program: Raw, name: *const DeviceName, endpoint: *mut u32) -> i32;
    fn AudioOpen(program: Raw, request: *const Request, reply: *mut Reply) -> i32;
    fn AudioOrder(program: Raw, stream: u64, order: u32, value: u32) -> i32;
    fn reactos_wdmaud_path() -> *const u16;
    fn AudioVolumes(program: Raw, stream: u64, volumes: *const [u32; VOLUMES]) -> i32;
    fn AudioClose(program: Raw, stream: u64) -> i32;
    fn AudioTake(program: Raw, endpoint: u32) -> i32;
    fn AudioGiveBack(program: Raw, endpoint: u32) -> i32;
}

/// What a call returned other than 0.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Failed {
    /// The service refused, with an HRESULT.
    Refused(i32),
    /// There was no answer. The connection is of no use any more.
    Lost,
}

fn check(r: i32) -> Result<(), Failed> {
    match r {
        0 => Ok(()),
        1.. => Err(Failed::Lost),
        _ => Err(Failed::Refused(r)),
    }
}

const NONSENSE: Failed = Failed::Refused(0x8000_4005_u32 as i32); // E_FAIL

#[derive(Clone, Copy)]
pub enum StreamFlow {
    Plays = 0,
    /// What the device plays.
    Records = 1,
}

#[derive(Clone, Copy)]
pub enum Order {
    Start = 1,
    Stop = 2,
    Reset = 3,
    /// Changes nothing. Says whether the stream is still there.
    Look = 4,
    Event = 5,
}

/// This program, as the service knows it. Dropping it ends all its streams.
pub struct Connection {
    program: Raw,
    binding: Raw,
}

// SAFETY: the RPC runtime allows every thread to use both, also at the same time. They change only while it is dropped.
unsafe impl Send for Connection {}
// SAFETY: as above.
unsafe impl Sync for Connection {}

impl Connection {
    pub fn open() -> Result<Self, Failed> {
        const VERSION: u32 = 1;
        const NONE: u32 = 0;
        /// S-1-5-18
        const SYSTEM: [u8; 12] = [1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0];
        const IDENTIFY: u32 = 2;
        #[repr(C, align(4))]
        struct Sid([u8; 12]);
        let server = Sid(SYSTEM);
        let quality = ffi::ServerQuality { version: 3, capabilities: 0, identity: 0, impersonation: IDENTIFY, kind: 0, credentials: null(), server: server.0.as_ptr().cast() };
        let text = Text::<40>::new("ncalrpc:[OrosiAudio]");
        let mut c = Self { program: null_mut(), binding: null_mut() };
        // SAFETY: a text that ends with zero, places for the results, and a quality that is copied.
        unsafe {
            check(ffi::RpcBindingFromStringBindingW(text.pointer().map_err(|_| NONSENSE)?, &mut c.binding))?;
            check(ffi::RpcBindingSetAuthInfoExW(c.binding, null(), NONE, NONE, null(), 0, &quality))?;
            check(AudioConnect(c.binding, VERSION, &mut c.program))?;
        }
        Ok(c)
    }

    pub fn find(&self, name: &DeviceName) -> Result<NonZeroU32, Failed> {
        let mut n = 0;
        // SAFETY: a connected program, a name that ends with zero, and a place for the number.
        check(unsafe { AudioFind(self.program, name, &mut n) })?;
        NonZeroU32::new(n).ok_or(NONSENSE)
    }

    /// `map` gets the section of the engine and that of the program.
    pub fn open_stream<P>(&self, device: NonZeroU32, flow: StreamFlow, format: &[u8; MAX_BYTES], capacity: NonZeroU32, map: impl FnOnce(Handle, Handle) -> Result<P, SystemError>) -> Result<(NonZeroU64, P), Failed> {
        let q = Request { capacity: capacity.get(), endpoint: device.get(), format: *format, flow: flow as u32 };
        let mut r = Reply::default();
        // SAFETY: a connected program and both structures.
        check(unsafe { AudioOpen(self.program, &q, &mut r) })?;
        let own = |n| NonZeroU32::new(n).map(|n| {
            // SAFETY: the service has made these handles for this process, and nobody else knows them.
            unsafe { Handle::from_number(n) }
        });
        let (engine, client) = (own(r.engine_section), own(r.client_section));
        let stream = NonZeroU64::new(r.stream).ok_or(NONSENSE)?;
        let pages = match (engine, client) {
            (Some(e), Some(c)) => map(e, c).map_err(|_| Failed::Refused(0x8007_000E_u32 as i32)),
            _ => Err(NONSENSE),
        };
        if pages.is_err() {
            let _ = self.close(stream);
        }
        pages.map(|p| (stream, p))
    }

    pub fn order(&self, stream: NonZeroU64, order: Order, value: u32) -> Result<(), Failed> {
        // SAFETY: a connected program; everything else is a number.
        check(unsafe { AudioOrder(self.program, stream.get(), order as u32, value) })
    }

    pub fn set_volumes(&self, stream: NonZeroU64, volumes: &Volumes) -> Result<(), Failed> {
        // SAFETY: a connected program, and eight numbers that live during the call.
        check(unsafe { AudioVolumes(self.program, stream.get(), &volumes.map(f32::to_bits)) })
    }

    pub fn set_event(&self, stream: NonZeroU64, event: &Event) -> Result<(), Failed> {
        self.order(stream, Order::Event, event.number())
    }

    pub fn close(&self, stream: NonZeroU64) -> Result<(), Failed> {
        // SAFETY: as in `order`.
        check(unsafe { AudioClose(self.program, stream.get()) })
    }

    pub fn take(&self, device: NonZeroU32) -> Result<(), Failed> {
        // SAFETY: as in `order`.
        check(unsafe { AudioTake(self.program, device.get()) })
    }

    pub fn give_back(&self, device: NonZeroU32) -> Result<(), Failed> {
        // SAFETY: as in `order`.
        check(unsafe { AudioGiveBack(self.program, device.get()) })
    }
}

impl Drop for Connection {
    fn drop(&mut self) {
        // SAFETY: both were made by `open` or are null. If the service does not answer, only this side forgets the program.
        unsafe {
            if !self.program.is_null() && AudioDisconnect(&mut self.program) != 0 && !self.program.is_null() {
                ffi::RpcSsDestroyClientContext(&mut self.program);
            }
            if !self.binding.is_null() {
                ffi::RpcBindingFree(&mut self.binding);
            }
        }
    }
}

/// The name of the playback device that wdmaud has at `index`.
pub fn device_name(index: u32) -> Result<DeviceName, SystemError> {
    const TOO_LONG: SystemError = SystemError(206);
    // Asking for the path again would need the Plug and Play service, which programs with low integrity cannot reach.
    // SAFETY: mmdevapi keeps the text as long as it is loaded, or has none.
    let devices = unsafe {
        let path = reactos_wdmaud_path();
        if path.is_null() {
            return Err(SystemError(20)); // ERROR_BAD_UNIT
        }
        Devices::at(path)?
    };
    let (mut units, mut other) = ([0u16; UNITS], [0u16; UNITS]);
    let pin = devices.name(index, &mut units)?;
    let mut n = DeviceName { pin, twin: 0, name: [0; NAME] };
    n.name.iter_mut().zip(units).for_each(|(d, u)| *d = u);
    if n.name.last() != Some(&0) {
        return Err(TOO_LONG);
    }
    for i in 0..index {
        other.iter_mut().for_each(|u| *u = 0);
        if devices.name(i, &mut other) == Ok(pin) && other == units {
            n.twin = n.twin.saturating_add(1);
        }
    }
    Ok(n)
}

/// One value with several owners. The last one drops it. For programs that have no heap of their own.
pub struct Common<T>(NonNull<Counted<T>>);

struct Counted<T> {
    owners: AtomicU32,
    value: T,
}

// SAFETY: the owners share the value, and any of them may drop it.
unsafe impl<T: Send + Sync> Send for Common<T> {}

impl<T> Common<T> {
    /// `None` if there is no memory.
    pub fn new(value: T) -> Option<Self> {
        hand_out(Counted { owners: AtomicU32::new(1), value }).map(Self)
    }

    /// One more owner. There are never more than threads.
    pub fn share(&self) -> Self {
        // SAFETY: this owner keeps it alive.
        unsafe { self.0.as_ref() }.owners.fetch_add(1, Ordering::Relaxed);
        Self(self.0)
    }
}

impl<T> core::ops::Deref for Common<T> {
    type Target = T;
    fn deref(&self) -> &T {
        // SAFETY: this owner keeps it alive.
        &unsafe { self.0.as_ref() }.value
    }
}

impl<T> Drop for Common<T> {
    fn drop(&mut self) {
        // SAFETY: this owner keeps it alive until here.
        if unsafe { self.0.as_ref() }.owners.fetch_sub(1, Ordering::AcqRel) == 1 {
            // SAFETY: it came from `hand_out`, and the last owner is going.
            unsafe { take_back(self.0) }
        }
    }
}

/// Memory for one value that code in C holds by its address. `None` if there is no memory.
pub fn hand_out<T>(value: T) -> Option<NonNull<T>> {
    const { assert!(align_of::<T>() <= 8) };
    let p = NonNull::new(crate::rpc::allocate(size_of::<T>()).cast::<T>())?;
    // SAFETY: new memory, large enough and aligned.
    unsafe { p.as_ptr().write(value) };
    Some(p)
}

/// # Safety
/// `p` came from `hand_out` and is not used any more.
pub unsafe fn take_back<T>(p: NonNull<T>) {
    // SAFETY: as promised by the caller.
    unsafe {
        p.as_ptr().drop_in_place();
        crate::rpc::free(p.as_ptr().cast());
    }
}
