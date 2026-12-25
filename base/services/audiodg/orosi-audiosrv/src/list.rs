// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     The list of playback devices
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! wdmaud counts its devices, and a count changes when one is added. So a device is known here by the name of the driver
//! part with its jack and the pin there. It gets a number that never stands for another device.

use crate::hub::{Device, DeviceNumber};
use crate::leave::Leave;
use core::num::NonZeroU32;

pub const PLACES: usize = 32;
/// The longest name with its zero, in units of UTF-16.
pub const LONGEST: usize = 300;

/// What a device is known by.
#[derive(Clone, PartialEq, Eq)]
pub struct Name {
    units: [u16; LONGEST],
    pin: u32,
    /// How many devices before it have the same name and pin.
    twin: u32,
}

impl Name {
    /// The name ends at the first zero. The kernel and programs write its beginning in different ways, and big and small
    /// letters are the same.
    pub fn new(name: &[u16], pin: u32, twin: u32) -> Option<Self> {
        const PREFIX: usize = 4;
        let mut n = Self { units: [0; LONGEST], pin, twin };
        let rest = name.get(PREFIX..)?.iter().take_while(|u| **u != 0);
        let mut left = n.units.iter_mut();
        for u in rest {
            // the last place stays zero
            *left.next().filter(|_| left.len() > 0)? = if (0x61..=0x7A).contains(u) { u & !0x20 } else { *u };
        }
        n.units.first().is_some_and(|u| *u != 0).then_some(n)
    }

    /// The same jack. Two devices that share one cannot be told apart.
    pub fn is_like(&self, other: &Self) -> bool {
        self.pin == other.pin && self.units == other.units
    }
}

struct Place {
    number: DeviceNumber,
    name: Name,
    /// The number that wdmaud has for it now. `None` if it is not there.
    index: Option<u32>,
    device: Device,
    leave: Leave,
    seen: bool,
    /// The device behind the name is another one than before, or none.
    changed: bool,
}

pub struct List {
    places: [Option<Place>; PLACES],
    last: u32,
}

impl Default for List {
    fn default() -> Self {
        Self::new()
    }
}

impl List {
    pub const fn new() -> Self {
        Self { places: [const { None }; PLACES], last: 0 }
    }

    /// A look at all devices begins. Until it ends, everything that was known stays.
    pub fn begin(&mut self) {
        self.places.iter_mut().flatten().for_each(|p| p.seen = false);
    }

    /// The look has found this device. Returns false if there is no room for it.
    pub fn seen(&mut self, index: u32, mut name: Name, device: Device) -> bool {
        while self.places.iter().flatten().any(|p| p.seen && p.name == name) {
            name.twin = name.twin.saturating_add(1);
        }
        if let Some(p) = self.places.iter_mut().flatten().find(|p| p.name == name) {
            (p.index, p.device, p.seen) = (Some(index), device, true);
            return true;
        }
        let Some(number) = self.last.checked_add(1).and_then(NonZeroU32::new) else { return false };
        let mut place = self.places.iter_mut().find(|p| p.is_none());
        if place.is_none() {
            place = self.places.iter_mut().find(|p| p.as_ref().is_some_and(|p| p.index.is_none() && !p.leave.is_due()));
        }
        let Some(place) = place else { return false };
        *place = Some(Place { number, name, index: Some(index), device, leave: Leave::Stays, seen: true, changed: true });
        self.last = number.get();
        true
    }

    pub fn end(&mut self) {
        self.places.iter_mut().flatten().filter(|p| !p.seen).for_each(|p| p.index = None);
    }

    pub fn is_empty(&self) -> bool {
        !self.places.iter().flatten().any(|p| p.index.is_some())
    }

    pub fn find(&self, name: &Name) -> Option<DeviceNumber> {
        self.places.iter().flatten().find(|p| p.index.is_some() && p.name == *name).map(|p| p.number)
    }

    /// The first device of wdmaud, for programs that do not choose one. Not one that Windows is taking away.
    pub fn first(&self, now: u64) -> Option<DeviceNumber> {
        self.places.iter().flatten().filter(|p| p.index.is_some() && p.leave.is_open(now)).min_by_key(|p| p.index).map(|p| p.number)
    }

    /// Nothing while Windows takes the device away.
    pub fn device(&self, number: DeviceNumber, now: u64) -> Option<Device> {
        self.of(number).filter(|p| p.index.is_some() && p.leave.is_open(now)).map(|p| p.device)
    }

    pub fn index(&self, number: DeviceNumber) -> Option<u32> {
        self.of(number)?.index
    }

    pub fn is_named(&self, number: DeviceNumber, name: &Name) -> bool {
        self.of(number).is_some_and(|p| p.name.is_like(name))
    }

    fn of(&self, number: DeviceNumber) -> Option<&Place> {
        self.places.iter().flatten().find(|p| p.number == number)
    }

    /// The devices that the hub has to close.
    pub fn due(&self, at: usize) -> Option<DeviceNumber> {
        self.places.iter().flatten().filter(|p| p.leave.is_due()).nth(at).map(|p| p.number)
    }

    /// The hub has closed it.
    pub fn closed(&mut self, number: DeviceNumber, now: u64) {
        if let Some(p) = self.places.iter_mut().flatten().find(|p| p.number == number) {
            p.leave = p.leave.closed(now);
        }
    }

    pub fn leave(&self, place: usize) -> Leave {
        self.places.get(place).and_then(Option::as_ref).map_or(Leave::Stays, |p| p.leave)
    }

    /// What Windows says about the device in this place.
    pub fn set_leave(&mut self, place: usize, leave: Leave) {
        if let Some(p) = self.places.get_mut(place).and_then(Option::as_mut) {
            p.leave = leave;
            if leave == Leave::Gone {
                (p.index, p.changed) = (None, true);
            }
        }
    }

    /// For the one who watches the devices: whether to stop watching this place, and the device that is there now.
    pub fn watched(&mut self, place: usize) -> (bool, Option<u32>) {
        self.places.get_mut(place).and_then(Option::as_mut).map_or((true, None), |p| (core::mem::take(&mut p.changed) || p.index.is_none(), p.index))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use orosi_audio_proto::format::Format;
    use std::{format, string::String, vec::Vec};

    fn name(s: &str, pin: u32) -> Name {
        Name::new(&s.encode_utf16().collect::<Vec<_>>(), pin, 0).unwrap()
    }

    fn device(period: u32) -> Device {
        let pcm = [1, 0, 2, 0, 0x80, 0xBB, 0, 0, 0, 0xEE, 2, 0, 4, 0, 16, 0];
        Device { format: Format::parse(&pcm).unwrap(), period: NonZeroU32::new(period).unwrap() }
    }

    fn look(l: &mut List, found: &[(&str, u32)]) {
        l.begin();
        for (i, (n, pin)) in found.iter().enumerate() {
            assert!(l.seen(i as u32, name(n, *pin), device(480 + i as u32)));
        }
        l.end();
    }

    #[test]
    fn names() {
        assert!(name(r"\\?\HDAUDIO#a#{1}\eLine", 3) == name(r"\??\hdaudio#A#{1}\ELINE", 3));
        assert!(name(r"\\?\a", 3) != name(r"\\?\a", 4) && name(r"\\?\a", 3) != name(r"\\?\ab", 3));
        assert!(name("0123a\0b", 0) == name("0123a", 0));
        for bad in ["", "abc", "0123", "0123\0a"] {
            assert!(Name::new(&bad.encode_utf16().collect::<Vec<_>>(), 0, 0).is_none(), "{bad:?}");
        }
        let long = |n| Name::new(&std::vec![0x41u16; n], 0, 0).is_some();
        assert!(long(4 + LONGEST - 1) && !long(4 + LONGEST));
    }

    #[test]
    fn a_number_stays_with_its_device() {
        let mut l = List::new();
        assert!(l.is_empty() && l.first(0).is_none());
        look(&mut l, &[(r"\\?\one", 1), (r"\\?\one", 2)]);
        let (a, b) = (l.find(&name(r"\\?\one", 1)).unwrap(), l.find(&name(r"\\?\one", 2)).unwrap());
        assert_ne!(a, b);
        assert_eq!((l.first(0), l.index(b)), (Some(a), Some(1)));
        // another device takes the first place in wdmaud
        look(&mut l, &[(r"\\?\usb", 1), (r"\\?\one", 1), (r"\\?\one", 2)]);
        let c = l.find(&name(r"\\?\usb", 1)).unwrap();
        assert_eq!((l.first(0), l.index(a), l.index(b)), (Some(c), Some(1), Some(2)));
        assert_eq!(l.device(b, 0).unwrap().period.get(), 482, "as seen last");
        // it goes, and comes back
        look(&mut l, &[(r"\\?\one", 1)]);
        assert_eq!((l.first(0), l.index(c), l.device(c, 0), l.find(&name(r"\\?\usb", 1))), (Some(a), None, None, None));
        look(&mut l, &[(r"\\?\one", 1), (r"\\?\usb", 1)]);
        assert_eq!(l.find(&name(r"\\?\usb", 1)), Some(c));
        assert!(l.is_named(c, &name(r"\\?\USB", 1)) && !l.is_named(a, &name(r"\\?\usb", 1)));
    }

    #[test]
    fn devices_with_one_jack() {
        let mut l = List::new();
        for _ in 0..2 {
            look(&mut l, &[(r"\\?\x", 1), (r"\\?\x", 1), (r"\\?\x", 1)]);
        }
        let of = |twin| l.find(&Name { twin, ..name(r"\\?\x", 1) }).map(|n| l.index(n).unwrap());
        assert_eq!([of(0), of(1), of(2), of(3)], [Some(0), Some(1), Some(2), None]);
        assert_eq!(l.last, 3, "found again");
    }

    #[test]
    fn a_full_list_gives_away_only_what_has_gone() {
        let mut l = List::new();
        let names: Vec<String> = (0..=PLACES).map(|i| format!(r"\\?\{i}")).collect();
        let all: Vec<_> = names.iter().map(|n| (n.as_str(), 0)).collect();
        look(&mut l, &all[..PLACES]);
        l.begin();
        assert!(!l.seen(99, name(&names[PLACES], 0), device(1)));
        look(&mut l, &all[1..PLACES]);
        let old = NonZeroU32::MIN;
        look(&mut l, &all[1..]);
        assert_eq!((l.of(old).is_none(), l.device(old, 0), l.last), (true, None, PLACES as u32 + 1), "the old number stands for nothing");
    }

    #[test]
    fn a_device_that_leaves() {
        let mut l = List::new();
        look(&mut l, &[(r"\\?\a", 1), (r"\\?\b", 1)]);
        let (a, b) = (l.first(0).unwrap(), l.find(&name(r"\\?\b", 1)).unwrap());
        assert_eq!([l.watched(0), l.watched(0), l.watched(5)], [(true, Some(0)), (false, Some(0)), (true, None)]);
        l.set_leave(1, Leave::Asked);
        assert_eq!((l.due(0), l.device(a, 0).is_some(), l.device(b, 0)), (Some(b), true, None));
        l.closed(b, 5);
        assert_eq!((l.due(0), l.leave(1), l.device(b, 6)), (None, Leave::Closed(5), None));
        l.set_leave(1, Leave::Stays);
        assert!(l.device(b, 6).is_some());
        l.set_leave(1, Leave::Gone);
        assert_eq!((l.due(0), l.index(b)), (Some(b), None));
        // it is back before anybody has looked after it
        look(&mut l, &[(r"\\?\a", 1), (r"\\?\b", 1)]);
        assert_eq!(l.device(b, 7), None, "the old one is still open");
        l.closed(b, 7);
        assert!(l.device(b, 7).is_some());
        assert_eq!([l.watched(1), l.watched(1)], [(true, Some(1)), (false, Some(1))], "watch the new one");
        l.set_leave(PLACES, Leave::Asked);
        assert_eq!(l.due(0), None);
    }
}
