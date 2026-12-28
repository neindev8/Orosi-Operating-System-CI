//! Rules of the specification that the recorded run does not reach.

use timerwheel::*;

type P = *mut u8;

struct Wheel {
    mem: Vec<u64>,
    ents: Vec<Vec<u64>>,
}

impl Wheel {
    fn new(slots: u16, timers: u16, start: u32) -> Wheel {
        let mut mem = vec![0u64; (0x38 + 24 * slots as usize + 7) / 8];
        assert_eq!(unsafe { RtlInitializeTimerWheel(mem.as_mut_ptr() as P, slots, timers, 0, start) }, 1);
        Wheel { mem, ents: Vec::new() }
    }
    fn w(&mut self) -> P {
        self.mem.as_mut_ptr() as P
    }
    /// A new unlinked entry holding the given timers.
    fn entry(&mut self, timers: &[u32]) -> P {
        let mut v = vec![0u64; 4 + timers.len()];
        let p = v.as_mut_ptr() as P;
        unsafe {
            (p as *mut P).write(p);
            (p.add(8) as *mut P).write(p);
            for (i, t) in timers.iter().enumerate() {
                (p.add(0x14 + 4 * i) as *mut u32).write_unaligned(*t);
            }
        }
        self.ents.push(v);
        p
    }
}

unsafe fn due(e: P) -> u32 {
    (e.add(0x10) as *const u32).read_unaligned()
}
unsafe fn timer(e: P, i: usize) -> u32 {
    (e.add(0x14 + 4 * i) as *const u32).read_unaligned()
}
unsafe fn cached(w: P) -> u32 {
    (w.add(8) as *const u32).read_unaligned()
}

#[test]
fn cancelling_the_earlier_entry_of_a_slot_moves_the_next_expiration() {
    unsafe {
        let mut t = Wheel::new(8, 1, 1);
        let w = t.w();
        let (a, b) = (t.entry(&[10]), t.entry(&[18]));
        assert_eq!(RtlIndicateTimerWheelEntryTimerStart(w, a), 1);
        assert_eq!(RtlIndicateTimerWheelEntryTimerStart(w, b), 0);
        assert_eq!(cached(w), 10);
        let mut changed = 7u8;
        assert_eq!(RtlCleanupTimerWheelEntry(w, a, &mut changed), 1);
        assert_eq!(changed, 1);
        assert_eq!(cached(w), 18);
        assert_eq!(RtlGetNextExpirationTimerWheelTick(w), 18);
        assert_eq!(due(a), 0);
        assert_eq!(timer(a, 0), 10, "cancelling leaves the timers alone");
    }
}

#[test]
fn cancelling_a_later_entry_keeps_the_hint() {
    unsafe {
        let mut t = Wheel::new(8, 1, 1);
        let w = t.w();
        let (a, b) = (t.entry(&[10]), t.entry(&[18]));
        RtlIndicateTimerWheelEntryTimerStart(w, a);
        RtlIndicateTimerWheelEntryTimerStart(w, b);
        let mut changed = 7u8;
        assert_eq!(RtlCleanupTimerWheelEntry(w, b, &mut changed), 1);
        assert_eq!(changed, 0);
        assert_eq!(RtlGetNextExpirationTimerWheelTick(w), 10);
    }
}

#[test]
fn late_timers_are_raised_to_the_base_and_filed_on_the_next_tick() {
    unsafe {
        let mut t = Wheel::new(8, 2, 100);
        let w = t.w();
        let e = t.entry(&[90, 0]);
        assert_eq!(RtlIndicateTimerWheelEntryTimerStart(w, e), 1);
        assert_eq!(timer(e, 0), 100);
        assert_eq!(due(e), 101);
        assert_eq!(RtlGetNextExpirationTimerWheelTick(w), 101);
    }
}

#[test]
fn a_busy_wheel_reports_the_next_tick() {
    unsafe {
        let mut t = Wheel::new(8, 1, 5);
        let w = t.w();
        assert_eq!(RtlUpdateCurrentTimerWheelTick(w, 9), 1);
        assert_eq!(RtlGetNextExpirationTimerWheelTick(w), 10);
        assert!(RtlGetNextExpiredTimerWheelEntry(w).is_null());
        assert_eq!(RtlGetNextExpirationTimerWheelTick(w), 0, "idle again, nothing scheduled");
    }
}

#[test]
fn a_returned_entry_with_no_timer_left_leaves_the_wheel() {
    unsafe {
        let mut t = Wheel::new(8, 1, 1);
        let w = t.w();
        let e = t.entry(&[3]);
        RtlIndicateTimerWheelEntryTimerStart(w, e);
        RtlUpdateCurrentTimerWheelTick(w, 3);
        assert_eq!(RtlGetNextExpiredTimerWheelEntry(w), e);
        (e.add(0x14) as *mut u32).write(0);
        assert_eq!(RtlReturnTimerWheelEntry(w, e), 1);
        assert_eq!(due(e), 0);
        assert_eq!(RtlReturnTimerWheelEntry(w, e), 0, "an entry that is not scheduled is ignored");
        assert!(RtlGetNextExpiredTimerWheelEntry(w).is_null());
    }
}

#[test]
fn enumeration_stays_safe_with_a_non_power_of_two_slot_count() {
    unsafe {
        let mut t = Wheel::new(6, 1, 1);
        let w = t.w();
        let es: Vec<P> = (0..3).map(|i| t.entry(&[10 + i])).collect();
        for e in &es {
            RtlIndicateTimerWheelEntryTimerStart(w, *e);
        }
        assert_eq!(RtlInitializeTimerWheelEnumeration(w), 1);
        let mut seen = 0;
        while !RtlEnumerateNextTimerWheelEntry(w).is_null() {
            seen += 1;
            assert!(seen <= 3);
        }
        assert_eq!(seen, 3);
        RtlEndTimerWheelEnumeration(w);
    }
}

#[test]
fn suspend_ignores_an_active_enumeration() {
    unsafe {
        let mut t = Wheel::new(8, 1, 1);
        let w = t.w();
        assert_eq!(RtlInitializeTimerWheelEnumeration(w), 1);
        assert_eq!(RtlSuspendTimerWheel(w), 1);
        RtlEndTimerWheelEnumeration(w);
    }
}

#[test]
fn the_enumeration_marker_is_never_an_entry() {
    unsafe {
        let mut t = Wheel::new(8, 1, 1);
        let w = t.w();
        let (a, b) = (t.entry(&[10]), t.entry(&[18]));
        RtlIndicateTimerWheelEntryTimerStart(w, a);
        RtlIndicateTimerWheelEntryTimerStart(w, b);
        // Park the marker in slot 2, the slot of both entries, in front of them.
        assert_eq!(RtlInitializeTimerWheelEnumeration(w), 1);
        assert_eq!(RtlEnumerateNextTimerWheelEntry(w), a);
        // Cancel the entry the marker sits behind: the minimum comes from b alone.
        let mut changed = 0u8;
        assert_eq!(RtlCleanupTimerWheelEntry(w, a, &mut changed), 1);
        assert_eq!(RtlGetNextExpirationTimerWheelTick(w), 18);
        // Expiry while the marker is parked in the slot must hand out b and never the marker.
        RtlUpdateCurrentTimerWheelTick(w, 20);
        let mut got = Vec::new();
        loop {
            let x = RtlGetNextExpiredTimerWheelEntry(w);
            if x.is_null() {
                break;
            }
            got.push(x);
            (x.add(0x14) as *mut u32).write(0);
            assert_eq!(RtlReturnTimerWheelEntry(w, x), 1);
        }
        assert_eq!(got, vec![b]);
        RtlEndTimerWheelEnumeration(w);
    }
}
