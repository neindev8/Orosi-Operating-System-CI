// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     The thread that talks to the audio devices
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! Opening a device calls its driver, and a driver may need long or never come back. So only this thread does it, and it
//! alone closes handles of devices. The hub does not wait for it.

use crate::desk::Desk;
use crate::hub::{Device, DeviceNumber, NoPin, Note};
use crate::leave::Leave;
use crate::list::{List, Name, PLACES};
use crate::times::{Rarely, SLICE};
use core::num::NonZeroU32;
use orosi_audio_proto::message::HandleNumber;
use orosi_audio_win::device::{give_pin, take_back, watch_arrivals, Devices, Holder, Watch, UNITS};
use orosi_audio_win::events::{report, Kind};
use orosi_audio_win::handle::{Event, Handle, SystemError};
use orosi_audio_win::lock::{Lock, Once};
use orosi_audio_win::wait::{milliseconds, wait};

/// Slices that Windows waits for the hub when it takes a device away.
const FAREWELL: u32 = 30;
/// While there is no device, one is looked for this often.
const LOOK: u32 = 2_000;
/// Between two looks for names that are not there, in milliseconds.
const MISSED: u64 = 2_000;
/// Looks after a change. Some time passes between the news and the moment when wdmaud knows the device.
const LOOKS: u8 = 3;
/// More devices than this are not asked about.
const MOST: u32 = 64;

/// The process that gets the pin, and the format.
struct Order {
    engine: Handle,
    number: DeviceNumber,
    device: Device,
}

/// The handle is there in the engine. The process belongs to it, so that the handle can be taken back.
struct Placed {
    engine: Handle,
    number: Result<HandleNumber, NoPin>,
}

/// Entries that wait for the event log.
#[derive(Clone, Copy, Default)]
struct Notes {
    engine: Option<Option<u32>>,
    device: bool,
    gaps: u32,
}

/// Hears what Windows says about the device in one place of the list.
struct Seat {
    place: usize,
    home: Once<&'static Endpoints>,
}

pub struct Endpoints {
    notes: Lock<Notes>,
    list: Lock<List>,
    /// looks that are still to be made
    looks: Lock<u8>,
    /// looks because of names that are not there
    missed: Lock<Rarely>,
    seats: [Seat; PLACES],
    left: Event,
    desk: Lock<Desk<Order, Placed>>,
    asked: Event,
    stopping: Lock<bool>,
}

impl Endpoints {
    pub fn new() -> Result<Self, SystemError> {
        let mut seats = [const { Seat { place: 0, home: Once::new() } }; PLACES];
        seats.iter_mut().zip(0..).for_each(|(s, place)| s.place = place);
        Ok(Self { notes: Lock::new(Notes::default()), list: Lock::new(List::new()), looks: Lock::new(1), missed: Lock::new(Rarely::default()), seats, left: Event::new()?, desk: Lock::new(Desk::Free), asked: Event::new()?, stopping: Lock::new(false) })
    }

    /// What the last look has shown. Nothing while Windows takes the device away.
    pub fn device(&self, number: DeviceNumber) -> Option<Device> {
        self.list.lock().device(number, milliseconds())
    }

    /// The device that programs use if they do not choose one.
    pub fn first(&self) -> Option<DeviceNumber> {
        self.list.lock().first(milliseconds())
    }

    /// The number of a device that a program knows by its name. If there is none, the next look may find it.
    pub fn find(&self, name: &Name) -> Option<DeviceNumber> {
        let found = self.list.lock().find(name);
        if found.is_none() {
            // however many programs ask, because pins have to wait for a look
            let due = self.missed.lock().is_due(milliseconds(), MISSED);
            if due {
                self.look_again(1);
            }
        }
        found
    }

    /// For the hub: the devices that it has to close.
    pub fn due(&self, at: usize) -> Option<DeviceNumber> {
        self.list.lock().due(at)
    }

    /// For the hub: the engine has closed the device.
    pub fn closed(&self, number: DeviceNumber, now: u64) {
        self.list.lock().closed(number, now);
        self.left.set();
    }

    fn look_again(&self, times: u8) {
        let mut looks = self.looks.lock();
        *looks = times.max(*looks);
        drop(looks);
        self.asked.set();
    }

    /// For the hub: begins to put a pin of the device into the engine.
    pub fn begin_pin(&self, engine: &Handle, number: DeviceNumber, device: &Device) -> Result<(), NoPin> {
        let order = Order { engine: engine.duplicate().map_err(|_| NoPin::Failed)?, number, device: *device };
        if !self.desk.lock().ask(order) {
            return Err(NoPin::Busy);
        }
        self.asked.set();
        Ok(())
    }

    /// For the hub: what has come out of it.
    pub fn pin(&self) -> Option<Result<HandleNumber, NoPin>> {
        let placed = self.desk.lock().collect();
        placed.map(|p| p.number)
    }

    /// For the hub: the engine has ended, and a pin in it with it.
    pub fn forget_pin(&self) {
        let placed = self.desk.lock().give_up();
        drop(placed);
    }

    /// For the hub: this thread writes it into the event log.
    pub fn note(&self, what: Note) {
        let mut notes = self.notes.lock();
        match what {
            Note::EngineFailed(code) => notes.engine = Some(code.or(notes.engine.flatten())),
            Note::DeviceFailed => notes.device = true,
            Note::Gaps(n) => notes.gaps = notes.gaps.saturating_add(n.get()),
        }
        drop(notes);
        self.asked.set();
    }

    fn write_notes(&self) {
        let notes = core::mem::take(&mut *self.notes.lock());
        const LOST: &str = "Programs that were playing have lost their sound. It starts again when a program plays.";
        match notes.engine {
            Some(Some(code)) => report("AudioSrv", Kind::Error, 1, format_args!("The audio engine ended unexpectedly with exit code {code:#x}. {LOST}")),
            Some(None) => report("AudioSrv", Kind::Error, 1, format_args!("The audio engine did not start or did not answer correctly. {LOST}")),
            None => {}
        }
        if notes.device {
            report("AudioSrv", Kind::Error, 2, format_args!("The playback device could not be opened or failed while it was playing. It is tried again when a program plays."));
        }
        if notes.gaps > 0 {
            report("AudioSrv", Kind::Information, 3, format_args!("Breaks in the sound of a playback device, because it got no new sound in time: {}. The usual reason is that the computer was busy.", notes.gaps));
        }
    }

    pub fn stop(&self) {
        *self.stopping.lock() = true;
        self.asked.set();
    }

    /// The thread itself. It sets `ready` when there is a pin.
    pub fn run(&'static self, ready: &'static Event) {
        let mut watches = [const { None }; PLACES];
        let mut arrivals = None;
        self.seats.iter().for_each(|s| {
            let _ = s.home.set(self);
        });
        loop {
            if *self.stopping.lock() {
                return;
            }
            let order = self.desk.lock().take();
            if let Some(o) = order {
                self.carry_out(o, ready);
                continue;
            }
            self.write_notes();
            if arrivals.is_none() {
                // wdmaud and its functions may not be there yet when the service starts
                arrivals = self.seats.first().and_then(|s| watch_arrivals(s).ok());
            }
            let mut looks = self.looks.lock();
            let due = *looks > 0;
            *looks = looks.saturating_sub(1);
            let more = *looks > 0;
            drop(looks);
            let empty = self.list.lock().is_empty();
            if due || empty {
                self.look();
                self.watch(&mut watches);
            }
            let rest = more || empty || arrivals.is_none();
            wait(&self.asked, if rest { LOOK } else { u32::MAX });
        }
    }

    /// Asks wdmaud for all devices.
    fn look(&self) {
        // a driver may take its time, so the list is not locked while it is asked
        self.list.lock().begin();
        if let Ok(devices) = Devices::open() {
            for index in 0..devices.count().unwrap_or(0).min(MOST) {
                if let (Some(name), Some(device)) = (name(&devices, index), device(&devices, index)) {
                    self.list.lock().seen(index, name, device);
                }
            }
        }
        self.list.lock().end();
    }

    /// Watches the devices that are there, and no others.
    fn watch(&'static self, watches: &mut [Option<Watch>; PLACES]) {
        for (seat, watch) in self.seats.iter().zip(watches) {
            let (stop, index) = self.list.lock().watched(seat.place);
            if stop {
                // this waits for a call that is going on, so no lock is held
                *watch = None;
            }
            if let (None, Some(i)) = (&watch, index) {
                *watch = Devices::open().ok().and_then(|d| d.watch(i, seat).ok());
            }
        }
    }

    fn carry_out(&self, o: Order, ready: &Event) {
        let number = self.place(&o);
        if number == Err(NoPin::Failed) {
            // it may have gone, or another one may have taken its place
            self.look_again(1);
        }
        let late = self.desk.lock().finish(Placed { engine: o.engine, number });
        ready.set();
        if let Some(Placed { engine, number: Ok(n) }) = late {
            take_back(&engine, n);
        }
    }

    fn place(&self, o: &Order) -> Result<HandleNumber, NoPin> {
        let index = self.list.lock().index(o.number).ok_or(NoPin::Failed)?;
        let devices = Devices::open().map_err(|_| NoPin::Failed)?;
        let is_it = || name(&devices, index).is_some_and(|n| self.list.lock().is_named(o.number, &n));
        if !is_it() {
            return Err(NoPin::Failed);
        }
        let pin = match devices.pin(index, o.device.format) {
            Ok(pin) => pin,
            Err(_) if devices.is_taken(index) == Ok(true) => return Err(NoPin::Taken),
            Err(_) => return Err(NoPin::Failed),
        };
        // wdmaud may have counted anew in between
        if !is_it() {
            return Err(NoPin::Failed);
        }
        give_pin(&o.engine, &pin).map_err(|_| NoPin::Failed)
    }
}

impl Seat {
    fn say(&self, leave: Leave) {
        if let Some(home) = self.home.get() {
            home.list.lock().set_leave(self.place, leave);
            if leave != Leave::Asked {
                home.look_again(LOOKS);
            }
        }
    }
}

impl Holder for Seat {
    fn leaves(&self) {
        self.say(Leave::Asked);
        let Some(home) = self.home.get() else { return };
        for _ in 0..FAREWELL {
            let leave = home.list.lock().leave(self.place);
            if !leave.is_due() {
                return;
            }
            wait(&home.left, SLICE);
        }
        // if it is still open, the drivers refuse
    }

    fn stays(&self) {
        self.say(Leave::Stays);
    }

    fn gone(&self) {
        self.say(Leave::Gone);
    }

    fn arrives(&self) {
        if let Some(home) = self.home.get() {
            home.look_again(LOOKS);
        }
    }
}

fn name(devices: &Devices, index: u32) -> Option<Name> {
    let mut units = [0; UNITS];
    let pin = devices.name(index, &mut units).ok()?;
    Name::new(&units, pin, 0)
}

fn device(devices: &Devices, index: u32) -> Option<Device> {
    let format = devices.format(index).ok()??;
    // ten milliseconds
    Some(Device { format, period: NonZeroU32::new(format.rate() / 100)? })
}
