// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! Timer wheel used by the network stack: the behaviour of the fifteen `Rtl*TimerWheel*` exports.
//!
//! Written from the behaviour spec only (layouts, rules R1 to R6, per-export contracts). The wheel
//! and the entries live in memory owned by the caller, who also serializes the calls, so every
//! function here is `unsafe` over raw pointers; the exports in netio wrap them one to one. Nothing in
//! this module allocates, locks, waits or can panic. A corrupt list link is a fast fail with code 3.
//!
//! All ticks are 32 bit, compared in wrap-around order, and 0 means "none" (replaced by 1).

// Every function is an `unsafe fn` over caller-owned memory (see each `# Safety`); the whole body is the
// unsafe region, so the per-expression blocks would only repeat that contract.
#![allow(unsafe_op_in_unsafe_fn, clippy::undocumented_unsafe_blocks)]

use core::mem::size_of;
use core::ptr::{addr_of_mut, null_mut};

use crate::layout::ListEntry;

/// `Flags` bit 0: processing has caught up with the current tick.
pub const FLAG_IDLE: u16 = 1;

/// One bucket of the ring.
#[repr(C)]
pub struct Bucket {
    /// Entries queued here, in insertion order.
    pub list: ListEntry,
    /// Earliest future due tick of the bucket, 0 when unknown or empty.
    pub min_due: u32,
}

/// `RTL_TIMER_WHEEL`. The buckets follow the header in the same allocation.
#[repr(C)]
pub struct Wheel {
    /// How far expiry processing got.
    pub processed: u32,
    /// Last tick reported by the caller, 0 = suspended.
    pub current: u32,
    /// Earliest due tick known to be pending, 0 = unknown or none.
    pub hint: u32,
    /// Bucket head of the processed tick, or the entry last returned by the expiry walk.
    pub cursor: *mut ListEntry,
    /// `BucketCount - 1`.
    pub mask: u16,
    /// Timer slots per entry.
    pub timers_per_entry: u16,
    /// Set to 1 by initialize.
    pub version: u16,
    /// Bit 0 = idle.
    pub flags: u16,
    /// Bucket of the enumeration marker.
    pub enum_bucket: u32,
    /// Enumeration cursor, self-linked when no enumeration is active.
    pub enum_marker: ListEntry,
    buckets: [Bucket; 0],
}

/// `RTL_TIMER_WHEEL_ENTRY`, embedded in the caller's object. The slots follow `due`.
#[repr(C)]
pub struct Entry {
    /// Self-linked when not queued.
    pub link: ListEntry,
    /// Tick the entry is queued for, 0 = not queued.
    pub due: u32,
    /// Absolute ticks written by the caller, 0 = unset. `timers_per_entry` of them.
    pub timers: [u32; 0],
}

const P: usize = size_of::<usize>();
const _: () = {
    use core::mem::offset_of;
    assert!(offset_of!(Wheel, cursor) == if P == 8 { 0x10 } else { 0x0C });
    assert!(offset_of!(Wheel, mask) == if P == 8 { 0x18 } else { 0x10 });
    assert!(offset_of!(Wheel, enum_bucket) == if P == 8 { 0x20 } else { 0x18 });
    assert!(offset_of!(Wheel, enum_marker) == if P == 8 { 0x28 } else { 0x1C });
    assert!(offset_of!(Wheel, buckets) == if P == 8 { 0x38 } else { 0x24 });
    assert!(size_of::<Bucket>() == if P == 8 { 0x18 } else { 0x0C });
    assert!(offset_of!(Entry, due) == if P == 8 { 0x10 } else { 0x08 });
    assert!(offset_of!(Entry, timers) == if P == 8 { 0x14 } else { 0x0C });
};

/// Size in bytes of a wheel with `bucket_count` buckets.
pub const fn wheel_size(bucket_count: usize) -> usize {
    size_of::<Wheel>() + size_of::<Bucket>() * bucket_count
}

/// Size in bytes of an entry with `timers` slots.
pub const fn entry_size(timers: usize) -> usize {
    size_of::<Entry>() + 4 * timers
}

fn fast_fail_corrupt_list() -> ! {
    #[cfg(all(any(target_arch = "x86", target_arch = "x86_64"), not(feature = "host")))]
    // SAFETY: `int 0x29` with ecx = 3 is the Windows fast-fail interface; it does not return.
    unsafe {
        core::arch::asm!("int 0x29", in("ecx") 3u32, options(noreturn, nostack));
    }
    #[cfg(any(not(any(target_arch = "x86", target_arch = "x86_64")), feature = "host"))]
    loop {
        core::hint::spin_loop();
    }
}

/// `a` is earlier than `b` in wrap-around order.
fn before(a: u32, b: u32) -> bool {
    (a.wrapping_sub(b) as i32) < 0
}

/// `a` is at or before `b` in wrap-around order.
fn at_or_before(a: u32, b: u32) -> bool {
    (a.wrapping_sub(b) as i32) <= 0
}

fn nonzero(t: u32) -> u32 {
    if t == 0 {
        1
    } else {
        t
    }
}

unsafe fn self_link(l: *mut ListEntry) {
    (*l).flink = l;
    (*l).blink = l;
}

unsafe fn is_linked(l: *mut ListEntry) -> bool {
    (*l).flink != l
}

unsafe fn insert_tail(head: *mut ListEntry, e: *mut ListEntry) {
    let last = (*head).blink;
    if (*last).flink != head {
        fast_fail_corrupt_list();
    }
    (*e).flink = head;
    (*e).blink = last;
    (*last).flink = e;
    (*head).blink = e;
}

unsafe fn insert_after(pos: *mut ListEntry, e: *mut ListEntry) {
    let next = (*pos).flink;
    if (*next).blink != pos {
        fast_fail_corrupt_list();
    }
    (*e).flink = next;
    (*e).blink = pos;
    (*pos).flink = e;
    (*next).blink = e;
}

/// Unlinks `e` and leaves it self-linked.
unsafe fn remove(e: *mut ListEntry) {
    let (n, p) = ((*e).flink, (*e).blink);
    if (*n).blink != e || (*p).flink != e {
        fast_fail_corrupt_list();
    }
    (*p).flink = n;
    (*n).blink = p;
    self_link(e);
}

unsafe fn bucket(w: *mut Wheel, tick: u32) -> *mut Bucket {
    let base = addr_of_mut!((*w).buckets) as *mut Bucket;
    base.add((tick & u32::from((*w).mask)) as usize)
}

unsafe fn bucket_count(w: *mut Wheel) -> usize {
    usize::from((*w).mask) + 1
}

unsafe fn bucket_at(w: *mut Wheel, index: usize) -> *mut Bucket {
    (addr_of_mut!((*w).buckets) as *mut Bucket).add(index)
}

unsafe fn head(w: *mut Wheel, tick: u32) -> *mut ListEntry {
    addr_of_mut!((*bucket(w, tick)).list)
}

unsafe fn slot(w: *mut Wheel, e: *mut Entry, i: usize) -> *mut u32 {
    let _ = w;
    (addr_of_mut!((*e).timers) as *mut u32).add(i)
}

unsafe fn is_idle(w: *mut Wheel) -> bool {
    (*w).flags & FLAG_IDLE != 0
}

/// R1: the earliest non-zero slot, or 0.
unsafe fn due_from_slots(w: *mut Wheel, e: *mut Entry) -> u32 {
    let mut best = 0u32;
    for i in 0..usize::from((*w).timers_per_entry) {
        let t = *slot(w, e, i);
        if t != 0 && (best == 0 || before(t, best)) {
            best = t;
        }
    }
    best
}

/// R2 to R5 for an entry that is not queued. Returns R5's result.
unsafe fn queue(w: *mut Wheel, e: *mut Entry, mut due: u32) -> bool {
    let p = (*w).processed;
    if due == 0 || before(due, p) {
        for i in 0..usize::from((*w).timers_per_entry) {
            let s = slot(w, e, i);
            if *s != 0 && before(*s, p) {
                *s = p;
            }
        }
        due = p;
    }
    if is_idle(w) && at_or_before(due, p) {
        due = nonzero(p.wrapping_add(1));
    }
    (*e).due = due;
    let b = bucket(w, due);
    insert_tail(addr_of_mut!((*b).list), addr_of_mut!((*e).link));
    if at_or_before(due, p) {
        return false;
    }
    if (*b).min_due != 0 && !before(due, (*b).min_due) {
        return false;
    }
    (*b).min_due = due;
    if (*w).hint != 0 && !before(due, (*w).hint) {
        return false;
    }
    (*w).hint = due;
    is_idle(w)
}

/// R6: keeps a running expiry walk valid, then unlinks.
unsafe fn unlink_entry(w: *mut Wheel, e: *mut Entry) {
    let l = addr_of_mut!((*e).link);
    if (*w).cursor == l {
        (*w).cursor = (*l).blink;
    }
    remove(l);
}

unsafe fn min_due_of_all(w: *mut Wheel) -> u32 {
    let mut best = 0u32;
    for i in 0..bucket_count(w) {
        let m = (*bucket_at(w, i)).min_due;
        if m != 0 && (best == 0 || before(m, best)) {
            best = m;
        }
    }
    best
}

/// `RtlInitializeTimerWheel`.
///
/// # Safety
/// `w` must point to writable memory of [`wheel_size`] bytes for `bucket_count`, aligned for [`Wheel`].
pub unsafe fn initialize(w: *mut Wheel, bucket_count: u16, timers_per_entry: u16, start_tick: u32) -> bool {
    if !(1..=0x4000).contains(&timers_per_entry) || !(4..=0x8000).contains(&bucket_count) {
        return false;
    }
    core::ptr::write_bytes(w as *mut u8, 0, wheel_size(usize::from(bucket_count)));
    (*w).mask = bucket_count - 1;
    (*w).timers_per_entry = timers_per_entry;
    (*w).version = 1;
    (*w).flags = FLAG_IDLE;
    let t = nonzero(start_tick);
    (*w).processed = t;
    (*w).current = t;
    for i in 0..usize::from(bucket_count) {
        self_link(addr_of_mut!((*bucket_at(w, i)).list));
    }
    (*w).cursor = head(w, t);
    self_link(addr_of_mut!((*w).enum_marker));
    true
}

/// `RtlInitializeTimerWheelEntry`.
///
/// # Safety
/// Both pointers must be valid; the entry must have room for the wheel's slots.
pub unsafe fn initialize_entry(w: *mut Wheel, e: *mut Entry, due_tick: u32, queue_it: bool) -> bool {
    self_link(addr_of_mut!((*e).link));
    if !queue_it {
        return false;
    }
    queue(w, e, nonzero(due_tick))
}

/// `RtlIndicateTimerWheelEntryTimerStart`.
///
/// # Safety
/// Both pointers must be valid and the entry initialized.
pub unsafe fn indicate_timer_start(w: *mut Wheel, e: *mut Entry) -> bool {
    (*e).due = 0;
    let due = due_from_slots(w, e);
    if is_linked(addr_of_mut!((*e).link)) {
        unlink_entry(w, e);
    }
    queue(w, e, due)
}

/// `RtlCleanupTimerWheelEntry`. Returns the result and stores `HintChanged` in `hint_changed`.
///
/// # Safety
/// Both pointers must be valid, `hint_changed` writable.
pub unsafe fn cleanup_entry(w: *mut Wheel, e: *mut Entry, hint_changed: *mut u8) -> bool {
    *hint_changed = 0;
    let old = (*e).due;
    if old == 0 {
        return false;
    }
    (*e).due = 0;
    unlink_entry(w, e);
    let b = bucket(w, old);
    if (*b).min_due != old {
        return true;
    }
    let idle = is_idle(w);
    if !idle {
        // The running walk still rebuilds a bucket that lies ahead of it up to the bucket of the current tick.
        let m = u32::from((*w).mask);
        let dp = (old & m).wrapping_sub((*w).processed & m) & m;
        let dc = ((*w).current & m).wrapping_sub((*w).processed & m) & m;
        if dp > 0 && dp <= dc {
            return true;
        }
    }
    let c = (*w).current;
    let head = addr_of_mut!((*b).list);
    let mut min = 0u32;
    let mut l = (*head).flink;
    while l != head {
        let d = (*(l as *mut Entry)).due;
        if !at_or_before(d, c) {
            if !before(old, d) {
                // Equal, or earlier than the removed Due (an inconsistency): the scan ends here.
                min = d;
                break;
            }
            if min == 0 || before(d, min) {
                min = d;
            }
        }
        l = (*l).flink;
    }
    (*b).min_due = min;
    if idle {
        let h = (*w).hint;
        if before(h, old) {
            if min != 0 && (h == 0 || before(min, h)) {
                (*w).hint = min;
                *hint_changed = 1;
            }
        } else if before(old, min) {
            (*w).hint = min_due_of_all(w);
            *hint_changed = 1;
        }
    }
    true
}

/// `RtlUpdateCurrentTimerWheelTick`.
///
/// # Safety
/// `w` must be a valid initialized wheel.
pub unsafe fn update_current_tick(w: *mut Wheel, tick: u32) -> bool {
    if tick == 0 || before((*w).current, tick) {
        (*w).current = nonzero(tick);
        (*w).flags &= !FLAG_IDLE;
        true
    } else {
        false
    }
}

/// `RtlGetNextExpiredTimerWheelEntry`.
///
/// # Safety
/// `w` must be a valid initialized wheel.
pub unsafe fn get_next_expired(w: *mut Wheel) -> *mut Entry {
    let buckets = bucket_count(w);
    let mut scanned = 0usize;
    let mut next_future = 0u32;
    loop {
        let c = (*w).current;
        if before(c, (*w).processed) {
            (*w).flags |= FLAG_IDLE;
            (*w).processed = c;
            (*w).cursor = head(w, c);
            return null_mut();
        }
        let p = (*w).processed;
        let b = bucket(w, p);
        let hd = addr_of_mut!((*b).list);
        if (*w).cursor == hd && (*b).min_due != 0 && at_or_before((*b).min_due, c) {
            (*b).min_due = 0;
        }
        let mut l = (*(*w).cursor).flink;
        while l != hd {
            let d = (*(l as *mut Entry)).due;
            if at_or_before(d, p) {
                (*w).cursor = l;
                return l as *mut Entry;
            }
            if (*b).min_due == 0 || before(d, (*b).min_due) {
                (*b).min_due = d;
            }
            if next_future == 0 || before(d, next_future) {
                next_future = d;
            }
            l = (*l).flink;
        }
        let m = (*b).min_due;
        if m != 0 && ((*w).hint == 0 || before(m, (*w).hint)) {
            (*w).hint = m;
        }
        (*w).processed = nonzero(p.wrapping_add(1));
        (*w).cursor = head(w, (*w).processed);
        scanned += 1;
        if scanned > buckets {
            scanned = 0;
            let target = if next_future != 0 && before((*w).processed, next_future) {
                next_future
            } else {
                nonzero(c.wrapping_add(1))
            };
            (*w).processed = target;
            (*w).cursor = head(w, target);
            next_future = 0;
        }
    }
}

/// `RtlReturnTimerWheelEntry`.
///
/// # Safety
/// Both pointers must be valid; the entry comes from [`get_next_expired`].
pub unsafe fn return_entry(w: *mut Wheel, e: *mut Entry) -> bool {
    if (*e).due == 0 {
        return false;
    }
    (*e).due = 0;
    let due = due_from_slots(w, e);
    unlink_entry(w, e);
    if due != 0 {
        queue(w, e, due);
    }
    true
}

/// `RtlGetNextExpirationTimerWheelTick`.
///
/// # Safety
/// `w` must be a valid initialized wheel.
pub unsafe fn next_expiration_tick(w: *mut Wheel) -> u32 {
    if !is_idle(w) {
        return nonzero((*w).current.wrapping_add(1));
    }
    if (*w).hint != 0 && before((*w).current, (*w).hint) {
        return (*w).hint;
    }
    (*w).hint = min_due_of_all(w);
    (*w).hint
}

/// `RtlSuspendTimerWheel`.
///
/// # Safety
/// `w` must be a valid initialized wheel.
pub unsafe fn suspend(w: *mut Wheel) -> bool {
    for i in 0..bucket_count(w) {
        let h = addr_of_mut!((*bucket_at(w, i)).list);
        if (*h).flink != h {
            return false;
        }
    }
    (*w).processed = 0;
    (*w).current = 0;
    (*w).cursor = head(w, 0);
    true
}

/// `RtlResumeTimerWheel`.
///
/// # Safety
/// `w` must be a valid initialized wheel.
pub unsafe fn resume(w: *mut Wheel, tick: u32) -> bool {
    if (*w).current != 0 {
        return false;
    }
    let t = nonzero(tick);
    (*w).processed = t;
    (*w).current = t;
    (*w).cursor = head(w, t);
    true
}

/// `RtlIsTimerWheelSuspended`.
///
/// # Safety
/// `w` must be a valid initialized wheel.
pub unsafe fn is_suspended(w: *mut Wheel) -> bool {
    (*w).current == 0
}

/// `RtlInitializeTimerWheelEnumeration`.
///
/// # Safety
/// `w` must be a valid initialized wheel.
pub unsafe fn enum_init(w: *mut Wheel) -> bool {
    let m = addr_of_mut!((*w).enum_marker);
    if is_linked(m) {
        return false;
    }
    (*w).enum_bucket = (*w).current & u32::from((*w).mask);
    insert_after(head(w, (*w).current), m);
    true
}

/// `RtlEnumerateNextTimerWheelEntry`.
///
/// # Safety
/// `w` must be a valid initialized wheel with an active enumeration.
pub unsafe fn enum_next(w: *mut Wheel) -> *mut Entry {
    let m = addr_of_mut!((*w).enum_marker);
    if !is_linked(m) {
        return null_mut();
    }
    let start = (*w).current & u32::from((*w).mask);
    let mut b = (*w).enum_bucket;
    let mut l = (*m).flink;
    loop {
        let hd = head(w, b);
        if l == hd {
            b = (b + 1) & u32::from((*w).mask);
            if b == start {
                return null_mut();
            }
            l = (*head(w, b)).flink;
            continue;
        }
        break;
    }
    if (*w).cursor == m {
        (*w).cursor = (*m).blink;
    }
    remove(m);
    insert_after(l, m);
    (*w).enum_bucket = b;
    l as *mut Entry
}

/// `RtlEndTimerWheelEnumeration`.
///
/// # Safety
/// `w` must be a valid initialized wheel.
pub unsafe fn enum_end(w: *mut Wheel) {
    let m = addr_of_mut!((*w).enum_marker);
    if is_linked(m) {
        if (*w).cursor == m {
            (*w).cursor = (*m).blink;
        }
        remove(m);
    }
}

/// Head of the list of the bucket that holds `tick`. Used by tests and by diagnostics.
///
/// # Safety
/// `w` must be a valid initialized wheel.
pub unsafe fn bucket_head(w: *mut Wheel, tick: u32) -> *mut ListEntry {
    head(w, tick)
}
