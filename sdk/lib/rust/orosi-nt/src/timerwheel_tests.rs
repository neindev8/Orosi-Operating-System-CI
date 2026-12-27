// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! Host tests for the timer wheel, following the test list of the behaviour spec (tests 1 to 16).

#![allow(clippy::unwrap_used, clippy::expect_used, clippy::indexing_slicing)]

use crate::timerwheel::*;

const IDLE: u16 = FLAG_IDLE;

struct World {
    mem: Vec<u64>,
    n: u16,
}

impl World {
    fn new(buckets: u16, n: u16, start: u32) -> World {
        let mut mem = vec![0xA5A5_A5A5_A5A5_A5A5u64; wheel_size(usize::from(buckets)) / 8 + 1];
        let w = mem.as_mut_ptr() as *mut Wheel;
        assert!(unsafe { initialize(w, buckets, n, start) });
        World { mem, n }
    }
    fn w(&mut self) -> *mut Wheel {
        self.mem.as_mut_ptr() as *mut Wheel
    }
    fn wheel(&mut self) -> &mut Wheel {
        unsafe { &mut *self.w() }
    }
}

struct Ent {
    mem: Vec<u64>,
}

impl Ent {
    fn new(w: &mut World) -> Ent {
        let mut mem = vec![0u64; entry_size(usize::from(w.n)) / 8 + 1];
        let e = mem.as_mut_ptr() as *mut Entry;
        unsafe { initialize_entry(w.w(), e, 0, false) };
        Ent { mem }
    }
    fn p(&mut self) -> *mut Entry {
        self.mem.as_mut_ptr() as *mut Entry
    }
    fn set(&mut self, i: usize, t: u32) {
        unsafe { *(core::ptr::addr_of_mut!((*self.p()).timers) as *mut u32).add(i) = t };
    }
    fn get(&mut self, i: usize) -> u32 {
        unsafe { *(core::ptr::addr_of_mut!((*self.p()).timers) as *mut u32).add(i) }
    }
    fn due(&mut self) -> u32 {
        unsafe { (*self.p()).due }
    }
    fn start(&mut self, w: &mut World, tick: u32) -> bool {
        self.set(0, tick);
        unsafe { indicate_timer_start(w.w(), self.p()) }
    }
}

#[test]
fn initialize_validation() {
    for (bc, n, ok) in [(3u16, 1u16, false), (4, 1, true), (0x8000, 1, true), (0x8001, 1, false), (8, 0, false), (8, 0x4000, true), (8, 0x4001, false)] {
        let mut mem = vec![0x5Au64; wheel_size(0x8001) / 8 + 1];
        let before = mem.clone();
        let r = unsafe { initialize(mem.as_mut_ptr() as *mut Wheel, bc, n, 7) };
        assert_eq!(r, ok, "{bc} {n}");
        if !ok {
            assert_eq!(mem, before, "failed initialize writes nothing");
        }
    }
}

#[test]
fn initialize_state() {
    let mut w = World::new(512, 1, 0);
    let wp = w.w();
    let wh = w.wheel();
    assert_eq!((wh.processed, wh.current, wh.hint, wh.flags, wh.version, wh.mask), (1, 1, 0, IDLE, 1, 511));
    assert_eq!(wh.cursor, unsafe { bucket_head(wp, 1) });
    for i in 0..512 {
        let h = unsafe { bucket_head(wp, i) };
        assert_eq!(unsafe { (*h).flink }, h);
    }
    assert!(!unsafe { is_suspended(wp) });
}

#[test]
fn entry_not_queued_is_self_linked() {
    let mut w = World::new(16, 1, 100);
    let mut e = Ent::new(&mut w);
    e.set(0, 77);
    assert!(!unsafe { initialize_entry(w.w(), e.p(), 55, false) });
    assert_eq!((e.due(), e.get(0)), (0, 77));
}

#[test]
fn indicate_start_hint_and_result() {
    let mut w = World::new(16, 1, 100);
    let (mut a, mut b, mut c) = (Ent::new(&mut w), Ent::new(&mut w), Ent::new(&mut w));
    assert!(a.start(&mut w, 120));
    assert_eq!(w.wheel().hint, 120);
    assert_eq!(a.due(), 120);
    assert!(!b.start(&mut w, 130));
    assert!(c.start(&mut w, 110));
    assert_eq!(w.wheel().hint, 110);
}

#[test]
fn slot_earlier_than_processed_is_raised() {
    let mut w = World::new(16, 1, 100);
    let mut a = Ent::new(&mut w);
    a.start(&mut w, 50);
    assert_eq!(a.get(0), 100);
    assert_eq!(a.due(), 101);
    let mut z = Ent::new(&mut w);
    z.set(0, 0);
    unsafe { indicate_timer_start(w.w(), z.p()) };
    assert_eq!(z.due(), 101);
    assert!(unsafe { update_current_tick(w.w(), 102) });
    let mut seen = 0;
    loop {
        let e = unsafe { get_next_expired(w.w()) };
        if e.is_null() {
            break;
        }
        assert!(e == a.p() || e == z.p());
        seen += 1;
        a.set(0, 0);
        unsafe { return_entry(w.w(), e) };
    }
    assert_eq!(seen, 2);
}

#[test]
fn multiple_slots_pick_earliest_in_wrap_order() {
    let mut w = World::new(16, 4, 0xFFFF_FFF0);
    let mut e = Ent::new(&mut w);
    e.set(0, 0x10);
    e.set(1, 0xFFFF_FFF8);
    e.set(2, 0);
    e.set(3, 0x4);
    unsafe { indicate_timer_start(w.w(), e.p()) };
    assert_eq!(e.due(), 0xFFFF_FFF8);
}

#[test]
fn update_current_tick_rules() {
    let mut w = World::new(16, 1, 100);
    let wp = w.w();
    assert!(unsafe { update_current_tick(wp, 105) });
    assert_eq!(w.wheel().flags & IDLE, 0);
    assert!(!unsafe { update_current_tick(wp, 105) });
    assert!(!unsafe { update_current_tick(wp, 104) });
    let mut w = World::new(16, 1, 100);
    assert!(unsafe { update_current_tick(w.w(), 0) });
    assert_eq!(w.wheel().current, 1);
}

#[test]
fn expiry_order_is_insertion_order() {
    let mut w = World::new(16, 1, 100);
    let mut same: Vec<Ent> = (0..5).map(|_| Ent::new(&mut w)).collect();
    let mut other: Vec<Ent> = (0..3).map(|_| Ent::new(&mut w)).collect();
    for (i, e) in same.iter_mut().enumerate() {
        e.start(&mut w, 110);
        let _ = i;
    }
    for (i, e) in other.iter_mut().enumerate() {
        e.start(&mut w, 120 + i as u32);
    }
    assert!(unsafe { update_current_tick(w.w(), 110) });
    let mut got = Vec::new();
    loop {
        let e = unsafe { get_next_expired(w.w()) };
        if e.is_null() {
            break;
        }
        got.push(e);
        unsafe { (*e).due = 0 };
        unsafe { return_entry(w.w(), e) };
    }
    let want: Vec<*mut Entry> = same.iter_mut().map(|e| e.p()).collect();
    assert_eq!(got, want, "insertion order");
    assert_eq!(w.wheel().flags & IDLE, IDLE);
    let (pp, cc) = (w.wheel().processed, w.wheel().current);
    assert_eq!(pp, cc);
}

#[test]
fn return_requeues_later_and_removes_unset() {
    let mut w = World::new(16, 1, 100);
    let (mut a, mut b) = (Ent::new(&mut w), Ent::new(&mut w));
    a.start(&mut w, 105);
    b.start(&mut w, 105);
    unsafe { update_current_tick(w.w(), 105) };
    let e = unsafe { get_next_expired(w.w()) };
    assert_eq!(e, a.p());
    a.set(0, 130);
    assert!(unsafe { return_entry(w.w(), e) });
    assert_eq!(a.due(), 130);
    let e = unsafe { get_next_expired(w.w()) };
    assert_eq!(e, b.p());
    b.set(0, 0);
    assert!(unsafe { return_entry(w.w(), e) });
    assert_eq!(b.due(), 0);
    assert!(unsafe { get_next_expired(w.w()) }.is_null());
    assert!(!unsafe { return_entry(w.w(), b.p()) });
}

#[test]
fn skip_ahead_across_a_long_gap() {
    let mut w = World::new(512, 1, 100);
    let mut a = Ent::new(&mut w);
    a.start(&mut w, 100 + 1_000_000);
    unsafe { update_current_tick(w.w(), 100 + 1_000_001) };
    let e = unsafe { get_next_expired(w.w()) };
    assert_eq!(e, a.p());
}

#[test]
fn future_revolution_in_same_bucket_is_skipped() {
    let mut w = World::new(16, 1, 100);
    let mut a = Ent::new(&mut w);
    a.start(&mut w, 100 + 16 + 4);
    unsafe { update_current_tick(w.w(), 105) };
    assert!(unsafe { get_next_expired(w.w()) }.is_null());
    assert!(unsafe { next_expiration_tick(w.w()) } == 120);
}

#[test]
fn cleanup_entry_hint_rules() {
    let mut w = World::new(16, 1, 100);
    let (mut a, mut b, mut u) = (Ent::new(&mut w), Ent::new(&mut w), Ent::new(&mut w));
    a.start(&mut w, 110);
    b.start(&mut w, 120);
    let mut hc = 9u8;
    assert!(!unsafe { cleanup_entry(w.w(), u.p(), &mut hc) });
    assert_eq!(hc, 0);
    assert!(unsafe { cleanup_entry(w.w(), b.p(), &mut hc) });
    assert_eq!((hc, w.wheel().hint), (0, 110));
    assert!(unsafe { cleanup_entry(w.w(), a.p(), &mut hc) });
    assert_eq!((hc, w.wheel().hint), (0, 110), "the hint stays stale when its bucket empties");
}

#[test]
fn cleanup_entry_same_bucket_recomputes() {
    let mut w = World::new(16, 1, 100);
    let (mut a, mut c) = (Ent::new(&mut w), Ent::new(&mut w));
    a.start(&mut w, 110);
    c.start(&mut w, 126);
    let mut hc = 0u8;
    assert!(unsafe { cleanup_entry(w.w(), a.p(), &mut hc) });
    assert_eq!((hc, w.wheel().hint), (1, 126));
}

#[test]
fn cleanup_entry_not_bucket_min_leaves_hint() {
    let mut w = World::new(16, 1, 100);
    let (mut a, mut c) = (Ent::new(&mut w), Ent::new(&mut w));
    a.start(&mut w, 110);
    c.start(&mut w, 126);
    let mut hc = 0u8;
    assert!(unsafe { cleanup_entry(w.w(), c.p(), &mut hc) });
    assert_eq!((hc, w.wheel().hint), (0, 110));
}

#[test]
fn cleanup_of_the_cursor_entry_keeps_the_walk_valid() {
    let mut w = World::new(16, 1, 100);
    let (mut a, mut b) = (Ent::new(&mut w), Ent::new(&mut w));
    a.start(&mut w, 105);
    b.start(&mut w, 105);
    unsafe { update_current_tick(w.w(), 105) };
    let e = unsafe { get_next_expired(w.w()) };
    assert_eq!(e, a.p());
    let mut hc = 0u8;
    assert!(unsafe { cleanup_entry(w.w(), e, &mut hc) });
    assert_eq!(unsafe { get_next_expired(w.w()) }, b.p());
}

#[test]
fn next_expiration_tick_rules() {
    let mut w = World::new(16, 1, 100);
    assert_eq!(unsafe { next_expiration_tick(w.w()) }, 0);
    w.wheel().current = 0xFFFF_FFFF;
    w.wheel().flags = 0;
    assert_eq!(unsafe { next_expiration_tick(w.w()) }, 1);
    let mut w = World::new(16, 1, 100);
    let mut a = Ent::new(&mut w);
    a.start(&mut w, 110);
    w.wheel().hint = 90;
    assert_eq!(unsafe { next_expiration_tick(w.w()) }, 110);
}

#[test]
fn suspend_and_resume() {
    let mut w = World::new(16, 1, 100);
    let mut a = Ent::new(&mut w);
    a.start(&mut w, 110);
    assert!(!unsafe { suspend(w.w()) });
    let mut hc = 0u8;
    unsafe { cleanup_entry(w.w(), a.p(), &mut hc) };
    assert!(unsafe { suspend(w.w()) });
    assert!(unsafe { is_suspended(w.w()) });
    assert!(unsafe { resume(w.w(), 0) });
    assert_eq!(w.wheel().current, 1);
    assert!(!unsafe { resume(w.w(), 5) });
}

#[test]
fn enumeration_visits_each_entry_once() {
    let mut w = World::new(16, 1, 100);
    let mut v: Vec<Ent> = (0..6).map(|_| Ent::new(&mut w)).collect();
    for (i, e) in v.iter_mut().enumerate() {
        e.start(&mut w, 105 + i as u32 * 3);
    }
    assert!(unsafe { enum_init(w.w()) });
    assert!(!unsafe { enum_init(w.w()) });
    let mut seen = Vec::new();
    loop {
        let e = unsafe { enum_next(w.w()) };
        if e.is_null() {
            break;
        }
        assert!(!seen.contains(&e));
        seen.push(e);
    }
    assert_eq!(seen.len(), 6);
    unsafe { enum_end(w.w()) };
    let m = unsafe { core::ptr::addr_of_mut!((*w.w()).enum_marker) };
    assert_eq!(unsafe { (*m).flink }, m);
    let mut empty = World::new(16, 1, 100);
    assert!(unsafe { enum_init(empty.w()) });
    assert!(unsafe { enum_next(empty.w()) }.is_null());
}
