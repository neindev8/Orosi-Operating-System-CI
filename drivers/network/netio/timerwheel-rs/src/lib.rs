//! Timer wheel of netio.sys: the fifteen `Rtl*TimerWheel*` exports.
//!
//! A wheel schedules entries that each carry a few absolute tick values. Ticks are compared in
//! wrap-around order and tick 0 is never stored (it becomes 1). The caller owns and serialises
//! the wheel and its entries; nothing here allocates, blocks, locks or raises IRQL. The wheel and
//! entry layouts are the ones callers (and debugger extensions) read, so they are fixed.
//!
//! `no_std`, no heap, no panic path: raw pointer arithmetic with wrapping operations only. A
//! corrupt list entry stops the system with a fast fail (code 3) instead of continuing.

#![cfg_attr(not(feature = "std"), no_std)]
#![allow(clippy::missing_safety_doc)]

use core::ptr::null_mut;

type Ptr = *mut u8;

/// `FAST_FAIL_CORRUPT_LIST_ENTRY`
const FAST_FAIL_CORRUPT_LIST_ENTRY: u32 = 3;

/// Wheel header fields (byte offsets).
const W_BASE: usize = 0x00;
const W_CURRENT: usize = 0x04;
const W_CACHED: usize = 0x08;
const W_CURSOR: usize = 0x10;
const W_MASK: usize = 0x18;
const W_TIMERS: usize = 0x1A;
const W_ONE: usize = 0x1C;
const W_FLAGS: usize = 0x1E;
const W_ENUM_SLOT: usize = 0x20;
const W_MARKER: usize = 0x28;
const W_HEADER: usize = 0x38;
const SLOT_SIZE: usize = 24;
const SLOT_MIN: usize = 0x10;
const FLAG_IDLE: u16 = 1;

/// Entry fields.
const E_DUE: usize = 0x10;
const E_TIMERS: usize = 0x14;

const MAX_SLOTS: u16 = 0x8000;
const MAX_TIMERS: u16 = 0x4000;
const MIN_SLOTS: u16 = 4;

// ---- raw field access ---------------------------------------------------------------------

#[inline(always)]
unsafe fn rd32(p: Ptr, off: usize) -> u32 {
    (p.add(off) as *const u32).read_unaligned()
}
#[inline(always)]
unsafe fn wr32(p: Ptr, off: usize, v: u32) {
    (p.add(off) as *mut u32).write_unaligned(v)
}
#[inline(always)]
unsafe fn rd16(p: Ptr, off: usize) -> u16 {
    (p.add(off) as *const u16).read_unaligned()
}
#[inline(always)]
unsafe fn wr16(p: Ptr, off: usize, v: u16) {
    (p.add(off) as *mut u16).write_unaligned(v)
}
#[inline(always)]
unsafe fn rdp(p: Ptr, off: usize) -> Ptr {
    (p.add(off) as *const Ptr).read_unaligned()
}
#[inline(always)]
unsafe fn wrp(p: Ptr, off: usize, v: Ptr) {
    (p.add(off) as *mut Ptr).write_unaligned(v)
}

// ---- ticks ----------------------------------------------------------------------------------

/// `a` is earlier than `b` in wrap-around order.
#[inline(always)]
fn before(a: u32, b: u32) -> bool {
    (a.wrapping_sub(b) as i32) < 0
}

/// A tick that is never 0.
#[inline(always)]
fn nz(t: u32) -> u32 {
    if t == 0 {
        1
    } else {
        t
    }
}

/// The earlier of two ticks where 0 means "none".
#[inline(always)]
fn min0(a: u32, b: u32) -> u32 {
    if a == 0 {
        b
    } else if b == 0 || !before(b, a) {
        a
    } else {
        b
    }
}

// ---- lists ----------------------------------------------------------------------------------

#[inline(never)]
fn fast_fail() -> ! {
    #[cfg(all(not(feature = "std"), any(target_arch = "x86_64", target_arch = "x86")))]
    unsafe {
        core::arch::asm!("int 0x29", in("ecx") FAST_FAIL_CORRUPT_LIST_ENTRY, options(noreturn));
    }
    #[cfg(all(not(feature = "std"), not(any(target_arch = "x86_64", target_arch = "x86"))))]
    loop {}
    #[cfg(feature = "std")]
    {
        let _ = FAST_FAIL_CORRUPT_LIST_ENTRY;
        std::process::abort()
    }
}

#[inline(always)]
unsafe fn flink(e: Ptr) -> Ptr {
    rdp(e, 0)
}
#[inline(always)]
unsafe fn blink(e: Ptr) -> Ptr {
    rdp(e, 8)
}
#[inline(always)]
unsafe fn self_link(e: Ptr) {
    wrp(e, 0, e);
    wrp(e, 8, e);
}
#[inline(always)]
unsafe fn is_linked(e: Ptr) -> bool {
    flink(e) != e
}

/// Unlinks `e`; the neighbours must point back at it.
unsafe fn unlink(e: Ptr) {
    let f = flink(e);
    let b = blink(e);
    if blink(f) != e || flink(b) != e {
        fast_fail();
    }
    wrp(b, 0, f);
    wrp(f, 8, b);
}

/// Links `e` at the tail of the list headed by `head`.
unsafe fn insert_tail(head: Ptr, e: Ptr) {
    let b = blink(head);
    if flink(b) != head {
        fast_fail();
    }
    wrp(e, 0, head);
    wrp(e, 8, b);
    wrp(b, 0, e);
    wrp(head, 8, e);
}

/// Links `e` at the head of the list headed by `head`.
unsafe fn insert_head(head: Ptr, e: Ptr) {
    let f = flink(head);
    if blink(f) != head {
        fast_fail();
    }
    wrp(e, 0, f);
    wrp(e, 8, head);
    wrp(f, 8, e);
    wrp(head, 0, e);
}

/// Moves the expiry cursor off `e` (to its predecessor) when it points at it.
#[inline(always)]
unsafe fn cursor_off(w: Ptr, e: Ptr) {
    if rdp(w, W_CURSOR) == e {
        wrp(w, W_CURSOR, blink(e));
    }
}

// ---- wheel geometry -------------------------------------------------------------------------

#[inline(always)]
unsafe fn slot_head(w: Ptr, index: usize) -> Ptr {
    w.add(W_HEADER + index.wrapping_mul(SLOT_SIZE))
}
#[inline(always)]
unsafe fn slot_of(w: Ptr, tick: u32) -> usize {
    (tick & rd16(w, W_MASK) as u32) as usize
}
#[inline(always)]
unsafe fn slot_min(w: Ptr, index: usize) -> u32 {
    rd32(slot_head(w, index), SLOT_MIN)
}
#[inline(always)]
unsafe fn set_slot_min(w: Ptr, index: usize, v: u32) {
    wr32(slot_head(w, index), SLOT_MIN, v)
}
#[inline(always)]
unsafe fn slot_count(w: Ptr) -> usize {
    rd16(w, W_MASK) as usize + 1
}
#[inline(always)]
unsafe fn is_idle(w: Ptr) -> bool {
    rd16(w, W_FLAGS) & FLAG_IDLE != 0
}
#[inline(always)]
unsafe fn set_idle(w: Ptr, idle: bool) {
    let f = rd16(w, W_FLAGS);
    wr16(w, W_FLAGS, if idle { f | FLAG_IDLE } else { f & !FLAG_IDLE });
}
#[inline(always)]
unsafe fn timer_count(w: Ptr) -> usize {
    rd16(w, W_TIMERS) as usize
}

/// The earliest nonzero timer of `e` in wrap order, 0 if none is armed.
unsafe fn earliest_timer(w: Ptr, e: Ptr) -> u32 {
    let mut due = 0u32;
    let mut i = 0usize;
    let n = timer_count(w);
    while i < n {
        due = min0(due, rd32(e, E_TIMERS.wrapping_add(i.wrapping_mul(4))));
        i = i.wrapping_add(1);
    }
    due
}

/// Files `e` into the wheel (late clamp, idle bump, link, minimum bookkeeping). TRUE when the
/// wheel is idle and its next expiration moved earlier.
unsafe fn insert(w: Ptr, e: Ptr, due_in: u32) -> bool {
    let base = rd32(w, W_BASE);
    let mut due = due_in;
    if before(due, base) {
        let n = timer_count(w);
        let mut i = 0usize;
        while i < n {
            let off = E_TIMERS.wrapping_add(i.wrapping_mul(4));
            let t = rd32(e, off);
            if t != 0 && before(t, base) {
                wr32(e, off, base);
            }
            i = i.wrapping_add(1);
        }
        due = base;
    }
    let idle = is_idle(w);
    if idle && !before(base, due) {
        due = nz(due.wrapping_add(1));
    }
    wr32(e, E_DUE, due);
    let s = slot_of(w, due);
    insert_tail(slot_head(w, s), e);
    if before(base, due) {
        let old_min = slot_min(w, s);
        let new_min = min0(old_min, due);
        if new_min != old_min {
            set_slot_min(w, s, new_min);
            let old_cached = rd32(w, W_CACHED);
            let cached = min0(old_cached, due);
            if cached != old_cached {
                wr32(w, W_CACHED, cached);
                return idle;
            }
        }
    }
    false
}

// ---- exports --------------------------------------------------------------------------------

#[no_mangle]
pub unsafe extern "C" fn RtlInitializeTimerWheel(
    wheel: Ptr,
    slots: u16,
    timers_per_entry: u16,
    _reserved: usize,
    start_tick: u32,
) -> u8 {
    if !(MIN_SLOTS..=MAX_SLOTS).contains(&slots) || timers_per_entry == 0 || timers_per_entry > MAX_TIMERS {
        return 0;
    }
    let total = W_HEADER.wrapping_add((slots as usize).wrapping_mul(SLOT_SIZE));
    let mut i = 0usize;
    while i < total {
        *wheel.add(i) = 0;
        i = i.wrapping_add(1);
    }
    let tick = nz(start_tick);
    wr32(wheel, W_BASE, tick);
    wr32(wheel, W_CURRENT, tick);
    wr16(wheel, W_MASK, slots - 1);
    wr16(wheel, W_TIMERS, timers_per_entry);
    wr16(wheel, W_ONE, 1);
    wr16(wheel, W_FLAGS, FLAG_IDLE);
    self_link(wheel.add(W_MARKER));
    let mut s = 0usize;
    while s < slots as usize {
        self_link(slot_head(wheel, s));
        s = s.wrapping_add(1);
    }
    wrp(wheel, W_CURSOR, slot_head(wheel, slot_of(wheel, tick)));
    1
}

#[no_mangle]
pub unsafe extern "C" fn RtlCleanupTimerWheel(_wheel: Ptr) {}

#[no_mangle]
pub unsafe extern "C" fn RtlInitializeTimerWheelEntry(wheel: Ptr, entry: Ptr, due_tick: u32, insert_now: u8) -> u8 {
    self_link(entry);
    if insert_now == 0 {
        return 0;
    }
    insert(wheel, entry, nz(due_tick)) as u8
}

#[no_mangle]
pub unsafe extern "C" fn RtlIndicateTimerWheelEntryTimerStart(wheel: Ptr, entry: Ptr) -> u8 {
    let due = earliest_timer(wheel, entry);
    if is_linked(entry) {
        cursor_off(wheel, entry);
        unlink(entry);
    }
    insert(wheel, entry, due) as u8
}

#[no_mangle]
pub unsafe extern "C" fn RtlReturnTimerWheelEntry(wheel: Ptr, entry: Ptr) -> u8 {
    if rd32(entry, E_DUE) == 0 {
        return 0;
    }
    if !is_linked(entry) {
        // Win11 stops the system on this inconsistency; refuse instead of corrupting the wheel.
        return 0;
    }
    let due = earliest_timer(wheel, entry);
    cursor_off(wheel, entry);
    unlink(entry);
    if due == 0 {
        self_link(entry);
        wr32(entry, E_DUE, 0);
        return 1;
    }
    insert(wheel, entry, due);
    1
}

#[no_mangle]
pub unsafe extern "C" fn RtlCleanupTimerWheelEntry(wheel: Ptr, entry: Ptr, changed: *mut u8) -> u8 {
    *changed = 0;
    let old = rd32(entry, E_DUE);
    if old == 0 {
        return 0;
    }
    // A scheduled entry that is not linked (a caller wrote Due by hand) is accepted as it is on
    // the reference system: it only has its Due cleared.
    wr32(entry, E_DUE, 0);
    if is_linked(entry) {
        cursor_off(wheel, entry);
        unlink(entry);
        self_link(entry);
    }

    let base = rd32(wheel, W_BASE);
    let current = rd32(wheel, W_CURRENT);
    let s = slot_of(wheel, old);
    let idle = is_idle(wheel);
    if slot_min(wheel, s) == old {
        let lo = slot_of(wheel, base);
        let hi = slot_of(wheel, current);
        // The slots of the pending expiry walk, (Base, Current], keep their minimum.
        let in_window = if lo <= hi { s > lo && s <= hi } else { s > lo || s <= hi };
        if idle || !in_window {
            let head = slot_head(wheel, s);
            let mut m = 0u32;
            let marker = wheel.add(W_MARKER);
            let mut p = flink(head);
            while p != head {
                let d = rd32(p, E_DUE);
                if p != marker && before(current, d) {
                    m = min0(m, d);
                }
                p = flink(p);
            }
            set_slot_min(wheel, s, m);
        }
    }
    if idle {
        let cached = rd32(wheel, W_CACHED);
        let new_min = slot_min(wheel, s);
        if before(cached, old) {
            if new_min != 0 && before(new_min, cached) {
                wr32(wheel, W_CACHED, new_min);
                *changed = 1;
            }
        } else if (new_min.wrapping_sub(old) as i32) > 0 {
            wr32(wheel, W_CACHED, min_of_slots(wheel));
            *changed = 1;
        }
    }
    1
}

/// The earliest nonzero slot minimum (ties keep the first).
unsafe fn min_of_slots(w: Ptr) -> u32 {
    let mut m = 0u32;
    let n = slot_count(w);
    let mut i = 0usize;
    while i < n {
        m = min0(m, slot_min(w, i));
        i = i.wrapping_add(1);
    }
    m
}

#[no_mangle]
pub unsafe extern "C" fn RtlUpdateCurrentTimerWheelTick(wheel: Ptr, tick: u32) -> u8 {
    let current = rd32(wheel, W_CURRENT);
    if (tick.wrapping_sub(current) as i32) > 0 {
        wr32(wheel, W_CURRENT, nz(tick));
        set_idle(wheel, false);
        return 1;
    }
    0
}

#[no_mangle]
pub unsafe extern "C" fn RtlGetNextExpirationTimerWheelTick(wheel: Ptr) -> u32 {
    let current = rd32(wheel, W_CURRENT);
    if !is_idle(wheel) {
        return nz(current.wrapping_add(1));
    }
    let cached = rd32(wheel, W_CACHED);
    if cached != 0 && before(current, cached) {
        return cached;
    }
    let m = min_of_slots(wheel);
    wr32(wheel, W_CACHED, m);
    m
}

#[no_mangle]
pub unsafe extern "C" fn RtlGetNextExpiredTimerWheelEntry(wheel: Ptr) -> Ptr {
    let mut visits = 0usize;
    let mut nearest = 0u32;
    let lap = slot_count(wheel).wrapping_add(1);
    loop {
        let base = rd32(wheel, W_BASE);
        let current = rd32(wheel, W_CURRENT);
        if before(current, base) {
            break;
        }
        let s = slot_of(wheel, base);
        let head = slot_head(wheel, s);
        let m = slot_min(wheel, s);
        if m != 0 && !before(current, m) {
            set_slot_min(wheel, s, 0);
        }
        let marker = wheel.add(W_MARKER);
        let mut p = flink(rdp(wheel, W_CURSOR));
        while p != head {
            if p == marker {
                p = flink(p);
                continue;
            }
            let due = rd32(p, E_DUE);
            if base != 0 && !before(base, due) {
                wrp(wheel, W_CURSOR, p);
                return p;
            }
            set_slot_min(wheel, s, min0(slot_min(wheel, s), due));
            nearest = min0(nearest, due);
            p = flink(p);
        }
        let m = slot_min(wheel, s);
        if m != 0 {
            wr32(wheel, W_CACHED, min0(rd32(wheel, W_CACHED), m));
        }
        let mut next = base.wrapping_add(1);
        visits = visits.wrapping_add(1);
        if visits >= lap {
            next = if nearest != 0 { nearest } else { current.wrapping_add(1) };
            visits = 0;
            nearest = 0;
        }
        wr32(wheel, W_BASE, next);
        wrp(wheel, W_CURSOR, slot_head(wheel, slot_of(wheel, next)));
    }
    let current = rd32(wheel, W_CURRENT);
    set_idle(wheel, true);
    wr32(wheel, W_BASE, current);
    wrp(wheel, W_CURSOR, slot_head(wheel, slot_of(wheel, current)));
    null_mut()
}

#[no_mangle]
pub unsafe extern "C" fn RtlIsTimerWheelSuspended(wheel: Ptr) -> u8 {
    (rd32(wheel, W_CURRENT) == 0) as u8
}

#[no_mangle]
pub unsafe extern "C" fn RtlSuspendTimerWheel(wheel: Ptr) -> u8 {
    let marker = wheel.add(W_MARKER);
    let n = slot_count(wheel);
    let mut i = 0usize;
    while i < n {
        let head = slot_head(wheel, i);
        let mut p = flink(head);
        while p != head {
            if p != marker {
                return 0;
            }
            p = flink(p);
        }
        i = i.wrapping_add(1);
    }
    wr32(wheel, W_BASE, 0);
    wr32(wheel, W_CURRENT, 0);
    wrp(wheel, W_CURSOR, slot_head(wheel, 0));
    1
}

#[no_mangle]
pub unsafe extern "C" fn RtlResumeTimerWheel(wheel: Ptr, tick: u32) -> u8 {
    if rd32(wheel, W_CURRENT) != 0 {
        return 0;
    }
    let t = nz(tick);
    wr32(wheel, W_BASE, t);
    wr32(wheel, W_CURRENT, t);
    wrp(wheel, W_CURSOR, slot_head(wheel, slot_of(wheel, t)));
    1
}

#[no_mangle]
pub unsafe extern "C" fn RtlInitializeTimerWheelEnumeration(wheel: Ptr) -> u8 {
    let marker = wheel.add(W_MARKER);
    if is_linked(marker) {
        return 0;
    }
    let s = slot_of(wheel, rd32(wheel, W_CURRENT));
    wr32(wheel, W_ENUM_SLOT, s as u32);
    insert_head(slot_head(wheel, s), marker);
    1
}

#[no_mangle]
pub unsafe extern "C" fn RtlEnumerateNextTimerWheelEntry(wheel: Ptr) -> Ptr {
    let marker = wheel.add(W_MARKER);
    if !is_linked(marker) {
        return null_mut();
    }
    let start = slot_of(wheel, rd32(wheel, W_CURRENT));
    loop {
        let s = rd32(wheel, W_ENUM_SLOT) as usize;
        let head = slot_head(wheel, s);
        let next = flink(marker);
        if next != head {
            // Move the marker to just after the entry that is returned.
            cursor_off(wheel, marker);
            unlink(marker);
            let after = flink(next);
            if blink(after) != next {
                fast_fail();
            }
            wrp(marker, 0, after);
            wrp(marker, 8, next);
            wrp(next, 0, marker);
            wrp(after, 8, marker);
            return next;
        }
        let mut n = s.wrapping_add(1);
        if n >= slot_count(wheel) {
            n = 0;
        }
        if n == start {
            return null_mut();
        }
        cursor_off(wheel, marker);
        unlink(marker);
        wr32(wheel, W_ENUM_SLOT, n as u32);
        insert_head(slot_head(wheel, n), marker);
    }
}

#[no_mangle]
pub unsafe extern "C" fn RtlEndTimerWheelEnumeration(wheel: Ptr) {
    let marker = wheel.add(W_MARKER);
    if is_linked(marker) {
        cursor_off(wheel, marker);
        unlink(marker);
    }
    self_link(marker);
}
