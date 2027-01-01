//! Pended classifications and pended operations of the WFP engine (netio.sys).
//!
//! A callout can defer its verdict: `FwpsAcquireClassifyHandle0` + `FwpsPendClassify0` (completed
//! by `FwpsCompleteClassify0`) or `FwpsPendOperation0` (completed by `FwpsCompleteOperation0`, which
//! makes the engine reauthorize the operation). This crate owns the lifetime of every such
//! context. The C side (pend.c) owns the memory of the table, the spin lock, the events and the
//! NT exports; every function here is called with that lock held and only reads/writes the table.
//!
//! Rules enforced here:
//! * A handle names a slot and its generation. A handle whose slot has been freed (and maybe
//!   reused) no longer matches and every call with it fails without touching anything, so a
//!   completion after its entry was freed is a harmless no-op.
//! * A slot is freed only when nobody holds it any more. There are three holds:
//!   - the callout's classify handle (`FwpsAcquireClassifyHandle0` until
//!     `FwpsReleaseClassifyHandle0`, which it may call at any time, also while pended);
//!   - the callout's duty to complete (from pending until it completes; for a classify also until
//!     its callout goes away, for an operation until its endpoint closes);
//!   - the engine's interest in the verdict, taken in the same step as the pend, so a completion
//!     that comes before the engine attaches its waiter is kept for it, and dropped when the engine
//!     has read the outcome (or gives up).
//! * Cancellation (endpoint closed, optional deadline, and for a classify its callout unregistered)
//!   moves a pended entry to `CANCELLED`, which the waiter turns into the fail-closed verdict at the
//!   ALE authorization layers. An operation outlives the callouts that pended it (as on Windows 11
//!   26100): it waits for their late completions. A callout that goes away discards the classify
//!   verdicts it completed and nobody read yet.
//! * An inbound entry is found again by the full flow tuple, never by a hash, and a completed
//!   inbound verdict is only kept for a bounded time (the peer's SYN retransmissions).
//!
//! `no_std`, no heap, panic-free by construction: no indexing that can fail (only `get`/`get_mut`),
//! wrapping arithmetic only, no `unwrap`/`expect`/`assert!`. Built with the FORBID_PANIC gate.

#![cfg_attr(not(feature = "std"), no_std)]

/// The management device's ioctl input (device.c): checked here before it is used.
pub mod boot;
pub mod filter_enum;
pub mod ioctl;
/// NsiSetAllParameters (nsi.c): whether a write may go to the table provider.
pub mod nsi;
pub mod sd;
mod sdbuild;

use core::mem::size_of;

// The Rtl*TimerWheel* exports of netio.sys live in the timerwheel crate; linking it into this
// staticlib shares one panic handler. Referencing the crate keeps its symbols in the archive.
extern crate timerwheel;

/// NTSTATUS values returned through the C ABI.
pub const STATUS_SUCCESS: i32 = 0;
pub const STATUS_INVALID_HANDLE: i32 = 0xC000_0008_u32 as i32;
pub const STATUS_INVALID_PARAMETER: i32 = 0xC000_000D_u32 as i32;
pub const STATUS_INVALID_DEVICE_STATE: i32 = 0xC000_0184_u32 as i32;
pub const STATUS_PENDING: i32 = 0x0000_0103;
pub const STATUS_CANCELLED: i32 = 0xC000_0120_u32 as i32;
pub const STATUS_FWP_CANNOT_PEND: i32 = 0xC022_0103_u32 as i32;

/// Entry states.
pub const STATE_FREE: u8 = 0;
pub const STATE_ACQUIRED: u8 = 1;
pub const STATE_PENDED: u8 = 2;
pub const STATE_COMPLETED: u8 = 3;
pub const STATE_CANCELLED: u8 = 4;

/// Entry kinds.
pub const KIND_CLASSIFY: u8 = 1;
pub const KIND_OPERATION: u8 = 2;

/// Holders of an entry.
const HOLD_HANDLE: u8 = 0x1;
const HOLD_PEND: u8 = 0x2;
const HOLD_ENGINE: u8 = 0x4;

/// Why an entry was cancelled (reported to the waiter for the event log).
pub const REASON_NONE: u8 = 0;
pub const REASON_ENDPOINT_CLOSED: u8 = 1;
pub const REASON_CALLOUT_GONE: u8 = 2;
pub const REASON_DEADLINE: u8 = 3;

/// Selectors of `wfp_pend_cancel`.
pub const CANCEL_BY_ENDPOINT: u32 = 1;
pub const CANCEL_BY_CALLOUT: u32 = 2;

/// Verdict recorded by `wfp_pend_complete` for a pended operation: reauthorize.
pub const ACTION_REAUTHORIZE: u32 = 0xFFFF_FFFF;

/// `PendKey::flags`: the caller of the classification can wait for or absorb a pended verdict.
pub const KEY_CAN_PEND: u8 = 0x1;

/// Identity of a pended context, filled by the engine from the classify in progress.
#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq, Eq)]
pub struct PendKey {
    pub endpoint_id: u64,
    pub filter_id: u64,
    /// The flow tuple, so that a retransmitted inbound SYN finds the verdict of the pended one
    /// and nothing else does. IPv4 addresses use the first four bytes, the rest is zero.
    pub local_address: [u8; 16],
    pub remote_address: [u8; 16],
    pub callout_id: u32,
    pub layer_id: u16,
    pub local_port: u16,
    pub remote_port: u16,
    pub protocol: u8,
    pub flags: u8,
    pub reserved: u32,
}

/// Compares as one 128-bit value: comparing the arrays would call memcmp on i686, and the crate
/// links against nothing but its panic stop.
fn same_address(a: &[u8; 16], b: &[u8; 16]) -> bool {
    u128::from_ne_bytes(*a) == u128::from_ne_bytes(*b)
}

impl PendKey {
    fn same_flow(&self, other: &PendKey) -> bool {
        self.endpoint_id == other.endpoint_id
            && self.layer_id == other.layer_id
            && same_address(&self.local_address, &other.local_address)
            && same_address(&self.remote_address, &other.remote_address)
            && self.local_port == other.local_port
            && self.remote_port == other.remote_port
            && self.protocol == other.protocol
    }
}

const EMPTY_KEY: PendKey = PendKey {
    endpoint_id: 0,
    filter_id: 0,
    local_address: [0; 16],
    remote_address: [0; 16],
    callout_id: 0,
    layer_id: 0,
    local_port: 0,
    remote_port: 0,
    protocol: 0,
    flags: 0,
    reserved: 0,
};

#[repr(C)]
#[derive(Clone, Copy)]
struct Entry {
    key: PendKey,
    /// Interrupt-time deadline (100 ns units), 0 = none.
    deadline: u64,
    /// Interrupt time of the completion, 0 = not completed.
    completed_at: u64,
    /// Opaque waiter cookie (a WFP_SHIM_PEND_WAITER in pend.c), 0 = a polling waiter.
    waiter: usize,
    generation: u32,
    action: u32,
    rights: u32,
    state: u8,
    kind: u8,
    holders: u8,
    reason: u8,
    /// The engine attached its waiter (signalled or polling).
    attached: u8,
    /// The classify that acquired this handle has returned: it can no longer be pended.
    sealed: u8,
    /// An operation: the pends still to be completed (callouts of the classification that pended
    /// it may pend it again).
    pends: u8,
    /// Opaque engine state carried from the classification that pended to the one that resumes
    /// it (the verdicts completed so far). Only the engine reads or writes it, while it holds
    /// the entry.
    resume: [u64; RESUME_WORDS],
}

/// Words of `Entry::resume`.
pub const RESUME_WORDS: usize = 16;

const EMPTY: Entry = Entry {
    key: EMPTY_KEY,
    deadline: 0,
    completed_at: 0,
    waiter: 0,
    generation: 1,
    action: 0,
    rights: 0,
    state: STATE_FREE,
    kind: 0,
    holders: 0,
    reason: REASON_NONE,
    attached: 0,
    sealed: 0,
    pends: 0,
    resume: [0; RESUME_WORDS],
};

impl Entry {
    /// Only an inbound SYN path that polls on retransmission waits on this entry.
    fn polled(&self) -> bool {
        self.attached != 0 && self.waiter == 0
    }

    /// A completed verdict kept for a retransmission that did not come in time.
    fn expired(&self, now: u64, lifetime: u64) -> bool {
        self.state == STATE_COMPLETED
            && self.polled()
            && lifetime != 0
            && now.wrapping_sub(self.completed_at) >= lifetime
    }
}

#[repr(C)]
struct Header {
    capacity: u32,
    used: u32,
    /// Where the next allocation starts looking, so freed slots are not reused first.
    next: u32,
    reserved: u32,
}

/// The table: a header followed by `capacity` entries, in memory owned by the C side.
struct Table<'a> {
    header: &'a mut Header,
    entries: &'a mut [Entry],
}

/// Bytes the C side must allocate (nonpaged, pointer-aligned) for `capacity` entries.
#[no_mangle]
pub extern "C" fn wfp_pend_table_bytes(capacity: u32) -> usize {
    size_of::<Header>().wrapping_add(size_of::<Entry>().wrapping_mul(capacity as usize))
}

/// View a C-owned table. `None` for a null pointer.
///
/// # Safety
/// `table` must point to `wfp_pend_table_bytes(capacity)` writable bytes, aligned for `u64`,
/// initialised by `wfp_pend_init`, and the caller must hold the table lock for the lifetime of
/// the returned view (no other view exists at the same time).
unsafe fn view<'a>(table: *mut u8) -> Option<Table<'a>> {
    if table.is_null() {
        return None;
    }
    let header = &mut *(table as *mut Header);
    let first = table.add(size_of::<Header>()) as *mut Entry;
    let entries = core::slice::from_raw_parts_mut(first, header.capacity as usize);
    Some(Table { header, entries })
}

/// Slot bits of the 32-bit form of a handle: enough for `MAX_COMPACT_CAPACITY` slots.
const COMPACT_SLOT_BITS: u32 = 11;
const COMPACT_SLOT_MASK: u32 = (1 << COMPACT_SLOT_BITS) - 1;
/// The 32-bit form keeps this many low bits of the generation.
const COMPACT_GENERATION_MASK: u32 = (1 << (32 - COMPACT_SLOT_BITS)) - 1;
/// Highest capacity whose handles all have a 32-bit form.
pub const MAX_COMPACT_CAPACITY: u32 = COMPACT_SLOT_MASK - 1;

/// The 32-bit form of a handle, for a context that must fit a 32-bit HANDLE (the completion
/// context of `FwpsPendOperation0` on i386): 21 low bits of the generation and 11 bits of slot.
/// 0 when the slot does not fit (a table above `MAX_COMPACT_CAPACITY`).
#[no_mangle]
pub extern "C" fn wfp_pend_compact(handle: u64) -> u32 {
    let slot = (handle & 0xFFFF) as u32;
    if slot == 0 || slot > COMPACT_SLOT_MASK {
        return 0;
    }
    ((((handle >> 32) as u32) & COMPACT_GENERATION_MASK) << COMPACT_SLOT_BITS) | slot
}

/// The handle a 32-bit form names, if its slot is live with a matching generation; 0 otherwise.
///
/// # Safety
/// As for every function here: `table` from `wfp_pend_init`, table lock held.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_expand(table: *mut u8, compact: u32) -> u64 {
    let t = match view(table) {
        Some(t) => t,
        None => return 0,
    };
    let slot = (compact & COMPACT_SLOT_MASK) as usize;
    if slot == 0 {
        return 0;
    }
    match t.entries.get(slot.wrapping_sub(1)) {
        Some(e)
            if e.state != STATE_FREE
                && (e.generation & COMPACT_GENERATION_MASK) == (compact >> COMPACT_SLOT_BITS) =>
        {
            make_handle(slot.wrapping_sub(1), e.generation)
        }
        _ => 0,
    }
}

// One layout source: PendKey is mirrored by WFP_PEND_KEY in wfp.h, which asserts the same.
const _: () = assert!(size_of::<PendKey>() == 64);
const _: () = assert!(core::mem::offset_of!(PendKey, filter_id) == 8);
const _: () = assert!(core::mem::offset_of!(PendKey, local_address) == 16);
const _: () = assert!(core::mem::offset_of!(PendKey, remote_address) == 32);
const _: () = assert!(core::mem::offset_of!(PendKey, callout_id) == 48);
const _: () = assert!(core::mem::offset_of!(PendKey, layer_id) == 52);
const _: () = assert!(core::mem::offset_of!(PendKey, local_port) == 54);
const _: () = assert!(core::mem::offset_of!(PendKey, remote_port) == 56);
const _: () = assert!(core::mem::offset_of!(PendKey, protocol) == 58);
const _: () = assert!(core::mem::offset_of!(PendKey, flags) == 59);

/// Initialise a table of `capacity` entries.
///
/// # Safety
/// `table` must point to `wfp_pend_table_bytes(capacity)` writable bytes aligned for `u64`.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_init(table: *mut u8, capacity: u32) {
    if table.is_null() {
        return;
    }
    let header = &mut *(table as *mut Header);
    header.capacity = if capacity > MAX_CAPACITY { MAX_CAPACITY } else { capacity };
    header.used = 0;
    header.next = 0;
    header.reserved = 0;
    if let Some(t) = view(table) {
        for e in t.entries.iter_mut() {
            *e = EMPTY;
        }
    }
}

/// Highest capacity: the slot is the low 16 bits of a handle.
pub const MAX_CAPACITY: u32 = 0xFFFE;

/// A handle is the 32-bit generation of its slot (bits 32-63) and the slot + 1 (bits 0-15), so a
/// stale handle matches again only after 2^32 reuses of one slot.
fn make_handle(index: usize, generation: u32) -> u64 {
    ((generation as u64) << 32) | ((index as u64).wrapping_add(1) & 0xFFFF)
}

/// `a % b` without a panic path; 0 for `b == 0`.
fn rem(a: usize, b: usize) -> usize {
    a.checked_rem(b).unwrap_or(0)
}

fn next_generation(generation: u32) -> u32 {
    let g = generation.wrapping_add(1);
    if g == 0 { 1 } else { g }
}

impl<'a> Table<'a> {
    fn lookup(&mut self, handle: u64) -> Option<&mut Entry> {
        if handle & 0xFFFF_0000 != 0 {
            return None;
        }
        let slot = (handle & 0xFFFF) as usize;
        if slot == 0 {
            return None;
        }
        let generation = (handle >> 32) as u32;
        match self.entries.get_mut(slot.wrapping_sub(1)) {
            Some(e) if e.state != STATE_FREE && e.generation == generation => Some(e),
            _ => None,
        }
    }

    fn allocate(&mut self, key: &PendKey, kind: u8, state: u8, holders: u8, now: u64, lifetime: u64) -> u64 {
        let count = self.entries.len();
        if count == 0 {
            return 0;
        }
        let start = rem(self.header.next as usize, count);
        let mut found = None;
        for step in 0..count {
            let i = rem(start.wrapping_add(step), count);
            if let Some(e) = self.entries.get_mut(i) {
                if e.state != STATE_FREE && e.expired(now, lifetime) {
                    Table::drop_hold(&mut self.header.used, e, HOLD_ENGINE);
                }
                if e.state == STATE_FREE {
                    found = Some(i);
                    break;
                }
            }
        }
        if found.is_none() {
            // Full: reclaim a finished entry that only a polling waiter (an inbound SYN that was
            // never retransmitted) still holds, so a SYN flood cannot exhaust the table. A
            // reclaimed PERMIT only costs the peer a new classification of its retransmission.
            for (i, e) in self.entries.iter_mut().enumerate() {
                if (e.state == STATE_COMPLETED || e.state == STATE_CANCELLED)
                    && e.holders == HOLD_ENGINE
                    && e.polled()
                {
                    Table::drop_hold(&mut self.header.used, e, HOLD_ENGINE);
                    found = Some(i);
                    break;
                }
            }
        }
        let index = match found {
            Some(i) => i,
            None => return 0,
        };
        let generation = match self.entries.get_mut(index) {
            Some(e) => {
                let generation = e.generation;
                *e = EMPTY;
                e.key = *key;
                e.generation = generation;
                e.state = state;
                e.kind = kind;
                e.holders = holders;
                generation
            }
            None => return 0,
        };
        self.header.used = self.header.used.wrapping_add(1);
        self.header.next = rem(index.wrapping_add(1), count) as u32;
        make_handle(index, generation)
    }

    /// Drop `hold` from `e`; free the slot (new generation) when nobody holds it any more.
    fn drop_hold(used: &mut u32, e: &mut Entry, hold: u8) {
        if e.holders & hold == 0 {
            return;
        }
        e.holders &= !hold;
        if hold == HOLD_ENGINE {
            e.attached = 0;
            e.waiter = 0;
        }
        if e.holders == 0 {
            let generation = next_generation(e.generation);
            *e = EMPTY;
            e.generation = generation;
            *used = used.wrapping_sub(1);
        }
    }
}

fn deadline_of(now: u64, timeout: u64) -> u64 {
    if timeout == 0 {
        0
    } else {
        let d = now.wrapping_add(timeout);
        if d == 0 { 1 } else { d }
    }
}

/// `FwpsAcquireClassifyHandle0`: a classify handle for the classify in progress (not pended yet).
/// Returns 0 when the table is full.
///
/// # Safety
/// See `view`; `key` must be readable.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_acquire(table: *mut u8, key: *const PendKey, now: u64, lifetime: u64) -> u64 {
    match (view(table), key.as_ref()) {
        (Some(mut t), Some(k)) => t.allocate(k, KIND_CLASSIFY, STATE_ACQUIRED, HOLD_HANDLE, now, lifetime),
        _ => 0,
    }
}

/// `FwpsPendClassify0`: an acquired classify becomes pended. The callout must now complete it,
/// and the engine side holds it until it has read the outcome. `STATUS_FWP_CANNOT_PEND` when the
/// caller of the classification can neither wait nor absorb.
///
/// # Safety
/// See `view`.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_classify(table: *mut u8, handle: u64, now: u64, timeout: u64) -> i32 {
    let mut t = match view(table) {
        Some(t) => t,
        None => return STATUS_INVALID_PARAMETER,
    };
    match t.lookup(handle) {
        Some(e) if e.kind == KIND_CLASSIFY && e.state == STATE_ACQUIRED && e.holders & HOLD_HANDLE != 0 => {
            if e.key.flags & KEY_CAN_PEND == 0 || e.sealed != 0 {
                return STATUS_FWP_CANNOT_PEND;
            }
            e.state = STATE_PENDED;
            e.holders |= HOLD_PEND | HOLD_ENGINE;
            e.deadline = deadline_of(now, timeout);
            STATUS_SUCCESS
        }
        Some(_) => STATUS_INVALID_DEVICE_STATE,
        None => STATUS_INVALID_HANDLE,
    }
}

/// `FwpsPendOperation0`: a new pended operation; the returned handle is the completion context.
/// Returns 0 when the table is full.
///
/// # Safety
/// See `view`; `key` must be readable.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_operation(
    table: *mut u8,
    key: *const PendKey,
    now: u64,
    timeout: u64,
    lifetime: u64,
) -> u64 {
    let (mut t, k) = match (view(table), key.as_ref()) {
        (Some(t), Some(k)) => (t, *k),
        _ => return 0,
    };
    if k.flags & KEY_CAN_PEND == 0 {
        return 0;
    }
    let handle = t.allocate(&k, KIND_OPERATION, STATE_PENDED, HOLD_PEND | HOLD_ENGINE, now, lifetime);
    if let Some(e) = t.lookup(handle) {
        e.deadline = deadline_of(now, timeout);
        e.pends = 1;
    }
    handle
}

/// `FwpsPendOperation0` by another callout of the classification that pended the operation: the
/// operation waits for one more completion, with the same handle. Unregistering that callout, or
/// the first one, does not end the pend (as on Windows 11 26100); closing the endpoint does.
/// Refused unless it is still pended.
///
/// # Safety
/// See `view`.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_operation_again(table: *mut u8, handle: u64) -> i32 {
    let mut t = match view(table) {
        Some(t) => t,
        None => return STATUS_INVALID_PARAMETER,
    };
    match t.lookup(handle) {
        Some(e) if e.kind == KIND_OPERATION && e.state == STATE_PENDED && e.pends < u8::MAX => {
            e.pends = e.pends.wrapping_add(1);
            STATUS_SUCCESS
        }
        Some(_) => STATUS_FWP_CANNOT_PEND,
        None => STATUS_INVALID_HANDLE,
    }
}

/// The engine side attaches its waiter to an entry it holds. `waiter` is an opaque cookie
/// returned by the completing/cancelling call so the C side can signal it; 0 for a waiter that
/// polls (the inbound SYN path).
///
/// # Safety
/// See `view`.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_attach_waiter(table: *mut u8, handle: u64, waiter: usize) -> i32 {
    let mut t = match view(table) {
        Some(t) => t,
        None => return STATUS_INVALID_PARAMETER,
    };
    match t.lookup(handle) {
        Some(e) if e.state != STATE_ACQUIRED && e.holders & HOLD_ENGINE != 0 && e.attached == 0 => {
            e.attached = 1;
            e.waiter = waiter;
            STATUS_SUCCESS
        }
        Some(_) => STATUS_INVALID_DEVICE_STATE,
        None => STATUS_INVALID_HANDLE,
    }
}

/// `FwpsCompleteClassify0` (`action`, `rights` from the callout's classifyOut) or
/// `FwpsCompleteOperation0` (`action` = `ACTION_REAUTHORIZE`). Ends the callout's duty to
/// complete; a classify handle stays valid until `wfp_pend_release`. `*waiter` receives the
/// cookie to signal (0 = none). Completing an entry that is not pended (already completed,
/// cancelled, unknown) changes nothing but that duty.
///
/// # Safety
/// See `view`; `waiter` may be null.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_complete(
    table: *mut u8,
    handle: u64,
    kind: u8,
    action: u32,
    rights: u32,
    now: u64,
    waiter: *mut usize,
) -> i32 {
    if let Some(w) = waiter.as_mut() {
        *w = 0;
    }
    let mut t = match view(table) {
        Some(t) => t,
        None => return STATUS_INVALID_PARAMETER,
    };
    let used = &mut t.header.used as *mut u32;
    match t.lookup(handle) {
        Some(e) if e.kind == kind && kind == KIND_OPERATION && e.state == STATE_PENDED && e.pends > 1 => {
            // Another pend of the operation is still to be completed
            e.pends = e.pends.wrapping_sub(1);
            STATUS_PENDING
        }
        Some(e) if e.kind == kind && e.state == STATE_PENDED => {
            e.state = STATE_COMPLETED;
            e.action = action;
            e.rights = rights;
            e.completed_at = if now == 0 { 1 } else { now };
            if let Some(w) = waiter.as_mut() {
                if e.attached != 0 {
                    *w = e.waiter;
                }
            }
            // SAFETY: `used` points into the header, disjoint from the entry slice.
            Table::drop_hold(&mut *used, e, HOLD_PEND);
            STATUS_SUCCESS
        }
        Some(e) if e.kind == kind && e.state == STATE_CANCELLED => {
            // SAFETY: as above.
            Table::drop_hold(&mut *used, e, HOLD_PEND);
            STATUS_CANCELLED
        }
        Some(_) => STATUS_INVALID_DEVICE_STATE,
        None => STATUS_INVALID_HANDLE,
    }
}

/// `FwpsReleaseClassifyHandle0`: the callout drops its classify handle, in any state. A pended
/// classify stays pended until it is completed (or cancelled), and stays valid for that.
///
/// # Safety
/// See `view`.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_release(table: *mut u8, handle: u64) -> i32 {
    let mut t = match view(table) {
        Some(t) => t,
        None => return STATUS_INVALID_PARAMETER,
    };
    let used = &mut t.header.used as *mut u32;
    match t.lookup(handle) {
        Some(e) if e.kind == KIND_CLASSIFY && e.holders & HOLD_HANDLE != 0 => {
            // SAFETY: `used` points into the header, disjoint from the entry slice.
            Table::drop_hold(&mut *used, e, HOLD_HANDLE);
            STATUS_SUCCESS
        }
        Some(_) => STATUS_INVALID_DEVICE_STATE,
        None => STATUS_INVALID_HANDLE,
    }
}

/// The waiter reads the outcome. Returns `STATUS_PENDING` while pended, `STATUS_SUCCESS` with
/// `*action`/`*rights` when completed, `STATUS_CANCELLED` with `*reason` when cancelled (the
/// caller applies the fail-closed verdict). A pended entry whose deadline has passed is
/// cancelled here (reason `REASON_DEADLINE`).
///
/// # Safety
/// See `view`; the out pointers may be null.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_result(
    table: *mut u8,
    handle: u64,
    now: u64,
    action: *mut u32,
    rights: *mut u32,
    reason: *mut u8,
) -> i32 {
    let mut t = match view(table) {
        Some(t) => t,
        None => return STATUS_INVALID_PARAMETER,
    };
    let e = match t.lookup(handle) {
        Some(e) => e,
        None => return STATUS_INVALID_HANDLE,
    };
    if e.state == STATE_PENDED && e.deadline != 0 && now >= e.deadline {
        e.state = STATE_CANCELLED;
        e.reason = REASON_DEADLINE;
    }
    match e.state {
        STATE_COMPLETED => {
            if let Some(a) = action.as_mut() {
                *a = e.action;
            }
            if let Some(r) = rights.as_mut() {
                *r = e.rights;
            }
            STATUS_SUCCESS
        }
        STATE_CANCELLED => {
            if let Some(r) = reason.as_mut() {
                *r = e.reason;
            }
            STATUS_CANCELLED
        }
        STATE_PENDED => STATUS_PENDING,
        _ => STATUS_INVALID_DEVICE_STATE,
    }
}

/// The filter and callout whose classification pended (the engine substitutes the completed
/// verdict for that filter only when it classifies again).
///
/// # Safety
/// See `view`; the out pointers may be null.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_origin(table: *mut u8, handle: u64, filter_id: *mut u64, callout_id: *mut u32) -> i32 {
    let mut t = match view(table) {
        Some(t) => t,
        None => return STATUS_INVALID_PARAMETER,
    };
    match t.lookup(handle) {
        Some(e) => {
            if let Some(f) = filter_id.as_mut() {
                *f = e.key.filter_id;
            }
            if let Some(c) = callout_id.as_mut() {
                *c = e.key.callout_id;
            }
            STATUS_SUCCESS
        }
        None => STATUS_INVALID_HANDLE,
    }
}

/// The engine is done with the entry (after `wfp_pend_result` gave a final outcome, or when it
/// gives up, attached or not). Frees the slot if the callout no longer holds it.
///
/// # Safety
/// See `view`.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_detach_waiter(table: *mut u8, handle: u64) -> i32 {
    let mut t = match view(table) {
        Some(t) => t,
        None => return STATUS_INVALID_PARAMETER,
    };
    let used = &mut t.header.used as *mut u32;
    match t.lookup(handle) {
        Some(e) if e.holders & HOLD_ENGINE != 0 => {
            // SAFETY: `used` points into the header, disjoint from the entry slice.
            Table::drop_hold(&mut *used, e, HOLD_ENGINE);
            STATUS_SUCCESS
        }
        Some(_) => STATUS_INVALID_DEVICE_STATE,
        None => STATUS_INVALID_HANDLE,
    }
}

/// The classify that acquired `handle` returned without pending it: from now on
/// `wfp_pend_classify` refuses it, since nobody would read its verdict. The callout still
/// releases the handle.
///
/// # Safety
/// See `view`.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_seal(table: *mut u8, handle: u64) -> i32 {
    let mut t = match view(table) {
        Some(t) => t,
        None => return STATUS_INVALID_PARAMETER,
    };
    match t.lookup(handle) {
        Some(e) if e.kind == KIND_CLASSIFY && e.state == STATE_ACQUIRED => {
            e.sealed = 1;
            STATUS_SUCCESS
        }
        Some(_) => STATUS_INVALID_DEVICE_STATE,
        None => STATUS_INVALID_HANDLE,
    }
}

/// Store (`store` true) or load the engine's resume state of an entry the engine holds.
/// `words` must be `RESUME_WORDS`.
///
/// # Safety
/// See `view`; `data` must be valid for `words` u64 reads (store) or writes (load).
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_resume(table: *mut u8, handle: u64, data: *mut u64, words: u32, store: u8) -> i32 {
    let mut t = match view(table) {
        Some(t) => t,
        None => return STATUS_INVALID_PARAMETER,
    };
    if data.is_null() || words as usize != RESUME_WORDS {
        return STATUS_INVALID_PARAMETER;
    }
    // SAFETY: the caller guarantees `data` covers RESUME_WORDS words; it is not inside the table.
    let buffer = core::slice::from_raw_parts_mut(data, RESUME_WORDS);
    match t.lookup(handle) {
        Some(e) if e.holders & HOLD_ENGINE != 0 => {
            if store != 0 {
                e.resume.copy_from_slice(buffer);
            } else {
                buffer.copy_from_slice(&e.resume);
            }
            STATUS_SUCCESS
        }
        Some(_) => STATUS_INVALID_DEVICE_STATE,
        None => STATUS_INVALID_HANDLE,
    }
}

/// Cancel every acquired or pended entry of an endpoint (`CANCEL_BY_ENDPOINT`) or a callout
/// (`CANCEL_BY_CALLOUT`; classifies only: an operation outlives its callout). Pended entries
/// become `CANCELLED`; the cookies of their attached waiters are written to `waiters` (at most `max`; the C side calls again while the return value
/// equals `max`). An engine hold that no signalled waiter carries (not attached yet, or polling)
/// is dropped: that side fails closed when it finds the handle dead. For a callout that is going
/// away its holds are dropped as well, and the verdicts it completed that nobody read yet are
/// discarded, so its stale handles can never match again once the waiter is done. Returns the
/// number of cookies written.
///
/// # Safety
/// See `view`; `waiters` must have room for `max` entries (or `max` is 0).
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_cancel(
    table: *mut u8,
    selector: u32,
    id: u64,
    waiters: *mut usize,
    max: u32,
) -> u32 {
    let t = match view(table) {
        Some(t) => t,
        None => return 0,
    };
    let mut written: u32 = 0;
    let used = &mut t.header.used as *mut u32;
    for e in t.entries.iter_mut() {
        if e.state == STATE_FREE {
            continue;
        }
        let hit = match selector {
            CANCEL_BY_ENDPOINT => e.key.endpoint_id == id,
            // An operation outlives its callout (Windows 11 26100); its outcome carries no verdict.
            CANCEL_BY_CALLOUT => e.key.callout_id as u64 == id && e.kind != KIND_OPERATION,
            _ => false,
        };
        if !hit {
            continue;
        }
        let reason = if selector == CANCEL_BY_ENDPOINT { REASON_ENDPOINT_CLOSED } else { REASON_CALLOUT_GONE };
        match e.state {
            STATE_PENDED => {
                if e.attached != 0 && e.waiter != 0 {
                    if written >= max || waiters.is_null() {
                        // Leave this one pended; the caller loops.
                        return written;
                    }
                    // SAFETY: written < max and the caller gave room for max cookies.
                    waiters.add(written as usize).write(e.waiter);
                    written = written.wrapping_add(1);
                }
                e.state = STATE_CANCELLED;
                e.reason = reason;
            }
            STATE_ACQUIRED => {
                e.state = STATE_CANCELLED;
                e.reason = reason;
            }
            STATE_COMPLETED if selector == CANCEL_BY_CALLOUT => {
                // A signalled waiter was notified at completion and reads this outcome instead.
                e.state = STATE_CANCELLED;
                e.reason = reason;
            }
            _ => {}
        }
        if e.holders & HOLD_ENGINE != 0 && (e.attached == 0 || e.waiter == 0) {
            // SAFETY: `used` points into the header, disjoint from the entry slice.
            Table::drop_hold(&mut *used, e, HOLD_ENGINE);
            if e.state == STATE_FREE {
                continue;
            }
        }
        if selector == CANCEL_BY_ENDPOINT && e.kind == KIND_OPERATION {
            // The endpoint also ends the callout's duty to complete: nothing else would free it.
            // SAFETY: as above.
            Table::drop_hold(&mut *used, e, HOLD_PEND);
            if e.state == STATE_FREE {
                continue;
            }
        }
        if selector == CANCEL_BY_CALLOUT {
            // SAFETY: as above.
            Table::drop_hold(&mut *used, e, HOLD_HANDLE);
            if e.state == STATE_FREE {
                continue;
            }
            // SAFETY: as above.
            Table::drop_hold(&mut *used, e, HOLD_PEND);
        }
    }
    written
}

/// Inbound path: find the entry of a retransmitted SYN by endpoint, layer and the full flow tuple
/// of `key`. A completed verdict older than `lifetime` (100 ns units, 0 = no limit) is discarded
/// instead, and the SYN is classified again. Returns the handle (0 = none). The caller then uses
/// `wfp_pend_result`/`wfp_pend_detach_waiter`.
///
/// # Safety
/// See `view`; `key` must be readable.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_find(table: *mut u8, key: *const PendKey, now: u64, lifetime: u64) -> u64 {
    let (t, k) = match (view(table), key.as_ref()) {
        (Some(t), Some(k)) => (t, *k),
        _ => return 0,
    };
    let used = &mut t.header.used as *mut u32;
    for (i, e) in t.entries.iter_mut().enumerate() {
        if e.state == STATE_FREE || e.holders & HOLD_ENGINE == 0 || !e.polled() || !e.key.same_flow(&k) {
            continue;
        }
        if e.expired(now, lifetime) {
            // SAFETY: `used` points into the header, disjoint from the entry slice.
            Table::drop_hold(&mut *used, e, HOLD_ENGINE);
            continue;
        }
        return make_handle(i, e.generation);
    }
    0
}

/// Layer of a live entry (pend.c refuses to pend at layers whose caller cannot wait or absorb),
/// 0xFFFF for an unknown handle.
///
/// # Safety
/// See `view`.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_layer(table: *mut u8, handle: u64) -> u32 {
    match view(table) {
        Some(mut t) => match t.lookup(handle) {
            Some(e) => e.key.layer_id as u32,
            None => 0xFFFF,
        },
        None => 0xFFFF,
    }
}

/// Number of slots in use (diagnostics, tests).
///
/// # Safety
/// See `view`.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_used(table: *mut u8) -> u32 {
    match view(table) {
        Some(t) => t.header.used,
        None => 0,
    }
}

#[cfg(not(feature = "std"))]
extern "C" {
    /// Provided by pend.c: one controlled bug check. Never returns. Unreachable in a build that
    /// passes the FORBID_PANIC gate.
    fn WfpPendFatalStop(file: *const u8, file_len: usize, line: u32) -> !;
}

#[cfg(not(feature = "std"))]
#[panic_handler]
fn on_fatal(info: &core::panic::PanicInfo) -> ! {
    let (file, file_len, line) = match info.location() {
        Some(loc) => (loc.file().as_ptr(), loc.file().len(), loc.line()),
        None => (core::ptr::null(), 0usize, 0u32),
    };
    // SAFETY: pend.c defines WfpPendFatalStop in every build that links this crate.
    unsafe { WfpPendFatalStop(file, file_len, line) }
}

#[cfg(test)]
mod tests {
    use super::*;

    const NULL_U32: *mut u32 = core::ptr::null_mut();
    const NULL_U8: *mut u8 = core::ptr::null_mut();
    const LIFE: u64 = 1000;

    struct Buf {
        mem: Vec<u64>,
    }

    impl Buf {
        fn new(cap: u32) -> Buf {
            let words = (wfp_pend_table_bytes(cap) + 7) / 8;
            let mut b = Buf { mem: vec![0u64; words] };
            unsafe { wfp_pend_init(b.ptr(), cap) };
            b
        }
        fn ptr(&mut self) -> *mut u8 {
            self.mem.as_mut_ptr() as *mut u8
        }
    }

    fn v4(a: [u8; 4]) -> [u8; 16] {
        let mut out = [0u8; 16];
        out[..4].copy_from_slice(&a);
        out
    }

    fn tuple(endpoint: u64, remote: [u8; 4], remote_port: u16) -> PendKey {
        PendKey {
            endpoint_id: endpoint,
            filter_id: 5,
            local_address: v4([10, 0, 0, 1]),
            remote_address: v4(remote),
            callout_id: 9,
            layer_id: 48,
            local_port: 80,
            remote_port,
            protocol: 6,
            flags: KEY_CAN_PEND,
            reserved: 0,
        }
    }

    fn key(endpoint: u64, callout: u32) -> PendKey {
        PendKey { callout_id: callout, ..tuple(endpoint, [10, 0, 0, 5], 50000) }
    }

    unsafe fn acquire(t: *mut u8, k: &PendKey) -> u64 {
        wfp_pend_acquire(t, k, 0, LIFE)
    }

    unsafe fn operation(t: *mut u8, k: &PendKey, now: u64, timeout: u64) -> u64 {
        wfp_pend_operation(t, k, now, timeout, LIFE)
    }

    unsafe fn complete(t: *mut u8, h: u64, kind: u8, action: u32, rights: u32, now: u64, w: &mut usize) -> i32 {
        wfp_pend_complete(t, h, kind, action, rights, now, w)
    }

    unsafe fn state(t: *mut u8, h: u64) -> i32 {
        wfp_pend_result(t, h, 0, NULL_U32, NULL_U32, NULL_U8)
    }

    #[test]
    fn classify_pend_complete_release() {
        let mut b = Buf::new(4);
        let t = b.ptr();
        unsafe {
            let h = acquire(t, &key(1, 9));
            assert_ne!(h, 0);
            assert_eq!(wfp_pend_classify(t, h, 100, 0), STATUS_SUCCESS);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0xAB), STATUS_SUCCESS);
            assert_eq!(state(t, h), STATUS_PENDING);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_CLASSIFY, 2, 1, 5, &mut w), STATUS_SUCCESS);
            assert_eq!(w, 0xAB);
            let (mut a, mut r) = (0u32, 0u32);
            assert_eq!(wfp_pend_result(t, h, 300, &mut a, &mut r, NULL_U8), STATUS_SUCCESS);
            assert_eq!((a, r), (2, 1));
            let (mut f, mut c) = (0u64, 0u32);
            assert_eq!(wfp_pend_origin(t, h, &mut f, &mut c), STATUS_SUCCESS);
            assert_eq!((f, c), (5, 9));
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 1);
            assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
            // the handle is dead now: every call is a no-op error
            assert_eq!(complete(t, h, KIND_CLASSIFY, 1, 0, 6, &mut w), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_release(t, h), STATUS_INVALID_HANDLE);
        }
    }

    /// Pending after the classify returned is refused, and the handle is still freed by release.
    #[test]
    fn sealed_handle_cannot_pend() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = acquire(t, &key(1, 9));
            assert_eq!(wfp_pend_seal(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_classify(t, h, 0, 0), STATUS_FWP_CANNOT_PEND);
            assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
            // a pended handle cannot be sealed
            let h = acquire(t, &key(1, 9));
            assert_eq!(wfp_pend_classify(t, h, 0, 0), STATUS_SUCCESS);
            assert_eq!(wfp_pend_seal(t, h), STATUS_INVALID_DEVICE_STATE);
        }
    }

    /// Resume state round-trips while the engine holds the entry, starts zeroed, and is gone with it.
    #[test]
    fn resume_state_follows_the_engine_hold() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let mut data = [0u64; RESUME_WORDS];
            let h = acquire(t, &key(1, 9));
            // acquired only: no engine hold yet
            assert_eq!(wfp_pend_resume(t, h, data.as_mut_ptr(), RESUME_WORDS as u32, 0), STATUS_INVALID_DEVICE_STATE);
            assert_eq!(wfp_pend_classify(t, h, 0, 0), STATUS_SUCCESS);
            data[0] = 7;
            data[RESUME_WORDS - 1] = 9;
            assert_eq!(wfp_pend_resume(t, h, data.as_mut_ptr(), RESUME_WORDS as u32, 0), STATUS_SUCCESS);
            assert_eq!(data, [0u64; RESUME_WORDS]);
            data[0] = 7;
            data[RESUME_WORDS - 1] = 9;
            assert_eq!(wfp_pend_resume(t, h, data.as_mut_ptr(), RESUME_WORDS as u32, 1), STATUS_SUCCESS);
            let mut out = [0u64; RESUME_WORDS];
            assert_eq!(wfp_pend_resume(t, h, out.as_mut_ptr(), RESUME_WORDS as u32, 0), STATUS_SUCCESS);
            assert_eq!(out, data);
            assert_eq!(wfp_pend_resume(t, h, out.as_mut_ptr(), 3, 0), STATUS_INVALID_PARAMETER);
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_resume(t, h, out.as_mut_ptr(), RESUME_WORDS as u32, 0), STATUS_INVALID_DEVICE_STATE);
            assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_CLASSIFY, 1, 0, 1, &mut w), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
            // the next user of the slot starts from zero
            let h2 = acquire(t, &key(1, 9));
            let h2b = acquire(t, &key(1, 9));
            for h in [h2, h2b] {
                assert_eq!(wfp_pend_classify(t, h, 0, 0), STATUS_SUCCESS);
                assert_eq!(wfp_pend_resume(t, h, out.as_mut_ptr(), RESUME_WORDS as u32, 0), STATUS_SUCCESS);
                assert_eq!(out, [0u64; RESUME_WORDS]);
            }
        }
    }

    #[test]
    fn acquired_never_pended_is_freed_by_release() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = acquire(t, &key(1, 9));
            assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
        }
    }

    /// The documented order: pend, release the handle, complete later. Nothing leaks.
    #[test]
    fn release_while_pended_keeps_the_pend_and_frees_after_completion() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = acquire(t, &key(1, 9));
            assert_eq!(wfp_pend_classify(t, h, 0, 0), STATUS_SUCCESS);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x10), STATUS_SUCCESS);
            assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
            assert_eq!(state(t, h), STATUS_PENDING); // still pended and valid
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_CLASSIFY, 2, 0, 1, &mut w), STATUS_SUCCESS);
            assert_eq!(w, 0x10);
            assert_eq!(state(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0); // the slot is free again
        }
    }

    /// The table must not fill up with connections of a callout that releases after pending.
    #[test]
    fn release_after_pend_does_not_exhaust_the_table() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            for _ in 0..10 {
                let h = acquire(t, &key(1, 9));
                assert_ne!(h, 0);
                assert_eq!(wfp_pend_classify(t, h, 0, 0), STATUS_SUCCESS);
                assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
                assert_eq!(wfp_pend_attach_waiter(t, h, 0x20), STATUS_SUCCESS);
                let mut w = 0usize;
                assert_eq!(complete(t, h, KIND_CLASSIFY, 2, 0, 1, &mut w), STATUS_SUCCESS);
                assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            }
            assert_eq!(wfp_pend_used(t), 0);
        }
    }

    /// A completion before the engine attaches its waiter is kept for the engine.
    #[test]
    fn completion_before_attach_keeps_the_verdict() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = acquire(t, &key(1, 9));
            assert_eq!(wfp_pend_classify(t, h, 0, 0), STATUS_SUCCESS);
            let mut w = 7usize;
            assert_eq!(complete(t, h, KIND_CLASSIFY, 2, 1, 1, &mut w), STATUS_SUCCESS);
            assert_eq!(w, 0); // nobody to signal yet
            assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
            // the engine comes now: the handle is still valid and carries the verdict
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x30), STATUS_SUCCESS);
            let (mut a, mut r) = (0u32, 0u32);
            assert_eq!(wfp_pend_result(t, h, 2, &mut a, &mut r, NULL_U8), STATUS_SUCCESS);
            assert_eq!((a, r), (2, 1));
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
        }
        // the same for a pended operation completed at once
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = operation(t, &key(1, 9), 0, 0);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w), STATUS_SUCCESS);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x31), STATUS_SUCCESS);
            let mut a = 0u32;
            assert_eq!(wfp_pend_result(t, h, 2, &mut a, NULL_U32, NULL_U8), STATUS_SUCCESS);
            assert_eq!(a, ACTION_REAUTHORIZE);
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
        }
    }

    #[test]
    fn cannot_pend_where_the_caller_cannot_wait() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let k = PendKey { flags: 0, ..key(1, 9) };
            let h = acquire(t, &k);
            assert_eq!(wfp_pend_classify(t, h, 0, 0), STATUS_FWP_CANNOT_PEND);
            assert_eq!(state(t, h), STATUS_INVALID_DEVICE_STATE); // still only acquired
            assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
            assert_eq!(operation(t, &k, 0, 0), 0);
            assert_eq!(wfp_pend_used(t), 0);
        }
    }

    #[test]
    fn stale_handle_after_reuse_does_not_match() {
        let mut b = Buf::new(1);
        let t = b.ptr();
        unsafe {
            let h1 = acquire(t, &key(1, 9));
            wfp_pend_release(t, h1);
            let h2 = acquire(t, &key(2, 9));
            assert_ne!(h1, h2);
            assert_eq!(h1 & 0xFFFF, h2 & 0xFFFF); // same slot
            assert_eq!((h2 >> 32) as u32, ((h1 >> 32) as u32).wrapping_add(1)); // 32-bit generation
            assert_eq!(wfp_pend_expand(t, wfp_pend_compact(h1)), 0);
            assert_eq!(wfp_pend_expand(t, wfp_pend_compact(h2)), h2);
            assert_eq!(wfp_pend_classify(t, h2 | 0x1_0000, 0, 0), STATUS_INVALID_HANDLE);
            let mut w = 0usize;
            assert_eq!(wfp_pend_classify(t, h1, 0, 0), STATUS_INVALID_HANDLE);
            assert_eq!(complete(t, h1, KIND_CLASSIFY, 1, 0, 1, &mut w), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_classify(t, h2, 0, 0), STATUS_SUCCESS);
        }
    }

    /// The 32-bit form keeps 21 bits of generation: a stale one matches only after 2^21 reuses.
    #[test]
    fn compact_form_keeps_21_generation_bits() {
        let mut b = Buf::new(1);
        let t = b.ptr();
        unsafe {
            let first = operation(t, &key(1, 9), 0, 0);
            let stale = wfp_pend_compact(first);
            let mut w = 0usize;
            complete(t, first, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w);
            wfp_pend_detach_waiter(t, first);
            // 2^16 generations later: a 16-bit generation would match again
            for _ in 0..65_535u32 {
                let h = acquire(t, &key(1, 9));
                wfp_pend_release(t, h);
            }
            let live = operation(t, &key(1, 9), 0, 0);
            assert_eq!(live & 0xFFFF, first & 0xFFFF); // same slot
            assert_eq!((live >> 32) as u32 & 0xFFFF, (first >> 32) as u32 & 0xFFFF);
            assert_eq!(wfp_pend_expand(t, stale), 0);
            assert_eq!(wfp_pend_expand(t, wfp_pend_compact(live)), live);
        }
        assert_eq!(wfp_pend_compact((5u64 << 32) | 0x800), 0); // slot beyond 11 bits
        assert!(MAX_COMPACT_CAPACITY >= 1024);
    }

    /// Freed slots are not handed out again first.
    #[test]
    fn allocation_rotates_over_free_slots() {
        let mut b = Buf::new(4);
        let t = b.ptr();
        unsafe {
            let a = acquire(t, &key(1, 9));
            wfp_pend_release(t, a);
            let c = acquire(t, &key(1, 9));
            assert_ne!(a & 0xFFFF, c & 0xFFFF);
        }
    }

    #[test]
    fn table_full_returns_zero() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            assert_ne!(acquire(t, &key(1, 9)), 0);
            assert_ne!(operation(t, &key(1, 9), 0, 0), 0);
            assert_eq!(acquire(t, &key(1, 9)), 0);
            assert_eq!(operation(t, &key(1, 9), 0, 0), 0);
        }
    }

    #[test]
    fn operation_complete_means_reauthorize_and_ends_callout_hold() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = operation(t, &key(1, 9), 0, 0);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x10), STATUS_SUCCESS);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w), STATUS_SUCCESS);
            assert_eq!(w, 0x10);
            let mut a = 0u32;
            assert_eq!(wfp_pend_result(t, h, 0, &mut a, NULL_U32, NULL_U8), STATUS_SUCCESS);
            assert_eq!(a, ACTION_REAUTHORIZE);
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
            // second completion of the same context: no-op
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 2, &mut w), STATUS_INVALID_HANDLE);
        }
    }

    /// A second pend of an operation: the waiter is signalled and the operation reauthorized only
    /// with the last completion.
    #[test]
    fn operation_pended_twice_waits_for_both() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = operation(t, &key(1, 9), 0, 0);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x10), STATUS_SUCCESS);
            assert_eq!(wfp_pend_operation_again(t, h), STATUS_SUCCESS);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w), STATUS_PENDING);
            assert_eq!(w, 0);
            assert_eq!(state(t, h), STATUS_PENDING);
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 2, &mut w), STATUS_SUCCESS);
            assert_eq!(w, 0x10);
            let mut a = 0u32;
            assert_eq!(wfp_pend_result(t, h, 0, &mut a, NULL_U32, NULL_U8), STATUS_SUCCESS);
            assert_eq!(a, ACTION_REAUTHORIZE);
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 3, &mut w), STATUS_INVALID_HANDLE);
        }
    }

    /// Only a pended operation can be pended again.
    #[test]
    fn operation_again_only_while_pended() {
        let mut b = Buf::new(4);
        let t = b.ptr();
        unsafe {
            assert_eq!(wfp_pend_operation_again(t, 0x1234_0001), STATUS_INVALID_HANDLE);
            let c = acquire(t, &key(1, 9));
            assert_eq!(wfp_pend_operation_again(t, c), STATUS_FWP_CANNOT_PEND);
            let h = operation(t, &key(2, 9), 0, 0);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x10), STATUS_SUCCESS);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w), STATUS_SUCCESS);
            assert_eq!(wfp_pend_operation_again(t, h), STATUS_FWP_CANNOT_PEND);
        }
    }

    /// The pends of one operation are counted up to 255.
    #[test]
    fn operation_again_is_bounded() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = operation(t, &key(1, 9), 0, 0);
            for _ in 1..u8::MAX {
                assert_eq!(wfp_pend_operation_again(t, h), STATUS_SUCCESS);
            }
            assert_eq!(wfp_pend_operation_again(t, h), STATUS_FWP_CANNOT_PEND);
        }
    }

    /// Unregistering a callout that pended an operation, first or again, does not end it (as on
    /// Windows 11 26100): the operation still waits for the late completions.
    #[test]
    fn cancel_by_callout_with_two_pends() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = operation(t, &key(1, 9), 0, 0);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x10), STATUS_SUCCESS);
            assert_eq!(wfp_pend_operation_again(t, h), STATUS_SUCCESS);
            let mut cookies = [0usize; 4];
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_CALLOUT, 11, cookies.as_mut_ptr(), 4), 0);
            assert_eq!(state(t, h), STATUS_PENDING);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w), STATUS_PENDING);
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 2, &mut w), STATUS_SUCCESS);
            assert_eq!(w, 0x10);
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);

            let h = operation(t, &key(1, 9), 0, 0);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x10), STATUS_SUCCESS);
            assert_eq!(wfp_pend_operation_again(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_CALLOUT, 9, cookies.as_mut_ptr(), 4), 0);
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_CALLOUT, 11, cookies.as_mut_ptr(), 4), 0);
            assert_eq!(state(t, h), STATUS_PENDING);
            w = 0;
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 3, &mut w), STATUS_PENDING);
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 4, &mut w), STATUS_SUCCESS);
            assert_eq!(w, 0x10);
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
        }
    }

    /// Cancelling an operation pended twice signals its waiter once; both completions are no-ops.
    #[test]
    fn cancelled_operation_pended_twice() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = operation(t, &key(1, 9), 0, 0);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x10), STATUS_SUCCESS);
            assert_eq!(wfp_pend_operation_again(t, h), STATUS_SUCCESS);
            let mut cookies = [0usize; 4];
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_ENDPOINT, 1, cookies.as_mut_ptr(), 4), 1);
            assert_eq!(cookies[0], 0x10);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w), STATUS_CANCELLED);
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 2, &mut w), STATUS_CANCELLED);
            assert_eq!(w, 0);
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
        }
    }

    #[test]
    fn wrong_kind_is_refused() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = operation(t, &key(1, 9), 0, 0);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_CLASSIFY, 2, 0, 1, &mut w), STATUS_INVALID_DEVICE_STATE);
            assert_eq!(wfp_pend_release(t, h), STATUS_INVALID_DEVICE_STATE);
        }
    }

    #[test]
    fn endpoint_close_cancels_and_late_completion_is_noop() {
        let mut b = Buf::new(4);
        let t = b.ptr();
        unsafe {
            let h = acquire(t, &key(7, 9));
            wfp_pend_classify(t, h, 0, 0);
            wfp_pend_attach_waiter(t, h, 0x55);
            let other = acquire(t, &key(8, 9));
            wfp_pend_classify(t, other, 0, 0);
            let mut ws = [0usize; 4];
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_ENDPOINT, 7, ws.as_mut_ptr(), 4), 1);
            assert_eq!(ws[0], 0x55);
            let mut reason = 0u8;
            assert_eq!(wfp_pend_result(t, h, 0, NULL_U32, NULL_U32, &mut reason), STATUS_CANCELLED);
            assert_eq!(reason, REASON_ENDPOINT_CLOSED);
            wfp_pend_detach_waiter(t, h);
            // the callout completes late: refused, nothing changes, then it releases
            let mut w = 1usize;
            assert_eq!(complete(t, h, KIND_CLASSIFY, 2, 0, 1, &mut w), STATUS_CANCELLED);
            assert_eq!(w, 0);
            assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
            // the other endpoint is untouched
            assert_eq!(state(t, other), STATUS_PENDING);
            assert_eq!(wfp_pend_used(t), 1);
        }
    }

    /// The engine gave up before attaching (the endpoint closed): its hold does not leak.
    #[test]
    fn endpoint_close_drops_an_unattached_engine_hold() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = acquire(t, &key(7, 9));
            wfp_pend_classify(t, h, 0, 0);
            wfp_pend_release(t, h);
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_ENDPOINT, 7, core::ptr::null_mut(), 0), 0);
            assert_eq!(wfp_pend_used(t), 1); // the callout must still complete
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_CLASSIFY, 2, 0, 1, &mut w), STATUS_CANCELLED);
            assert_eq!(wfp_pend_used(t), 0);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x40), STATUS_INVALID_HANDLE); // fails closed
        }
    }

    #[test]
    fn callout_unload_cancels_and_frees_after_waiter() {
        let mut b = Buf::new(4);
        let t = b.ptr();
        unsafe {
            let h = acquire(t, &key(7, 3));
            wfp_pend_classify(t, h, 0, 0);
            wfp_pend_attach_waiter(t, h, 0x66);
            let op = operation(t, &key(7, 3), 0, 0);
            wfp_pend_attach_waiter(t, op, 0x67);
            let mut ws = [0usize; 4];
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_CALLOUT, 3, ws.as_mut_ptr(), 4), 1);
            assert_eq!(ws[0], 0x66);
            assert_eq!(state(t, op), STATUS_PENDING);
            // the pended operation still takes its late completion
            let mut w = 0usize;
            assert_eq!(complete(t, op, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w), STATUS_SUCCESS);
            assert_eq!(w, 0x67);
            let mut reason = 0u8;
            assert_eq!(wfp_pend_result(t, h, 0, NULL_U32, NULL_U32, &mut reason), STATUS_CANCELLED);
            assert_eq!(reason, REASON_CALLOUT_GONE);
            wfp_pend_detach_waiter(t, h);
            wfp_pend_detach_waiter(t, op);
            assert_eq!(wfp_pend_used(t), 0);
            // completion after unload: stale handle, no-op
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_CLASSIFY, 2, 0, 1, &mut w), STATUS_INVALID_HANDLE);
            assert_eq!(complete(t, op, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 2, &mut w), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_release(t, h), STATUS_INVALID_HANDLE);
        }
    }

    /// A completed inbound operation nobody read yet is kept when its callout goes away.
    #[test]
    fn callout_unload_keeps_completed_inbound_operations() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let k = key(4, 3);
            let h = operation(t, &k, 0, 0);
            wfp_pend_attach_waiter(t, h, 0);
            let mut w = 0usize;
            complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w);
            assert_eq!(wfp_pend_find(t, &k, 2, LIFE), h);
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_CALLOUT, 3, core::ptr::null_mut(), 0), 0);
            assert_eq!(wfp_pend_find(t, &k, 3, LIFE), h);
            assert_eq!(wfp_pend_used(t), 1);
        }
    }

    /// A completed classify verdict nobody read yet is discarded when its callout goes away.
    #[test]
    fn callout_unload_discards_completed_classify_verdicts() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let k = key(4, 3);
            let h = acquire(t, &k);
            assert_eq!(wfp_pend_classify(t, h, 0, 0), STATUS_SUCCESS);
            wfp_pend_attach_waiter(t, h, 0);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_CLASSIFY, 2, 1, 1, &mut w), STATUS_SUCCESS);
            assert_eq!(wfp_pend_find(t, &k, 2, LIFE), h);
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_CALLOUT, 3, core::ptr::null_mut(), 0), 0);
            assert_eq!(wfp_pend_find(t, &k, 3, LIFE), 0);
            assert_eq!(wfp_pend_used(t), 0);
        }
    }

    /// A completed classify verdict that a signalled waiter has not read yet is cancelled when its
    /// callout goes away: the waiter reads the cancellation, not the verdict.
    #[test]
    fn callout_unload_cancels_completed_classify_verdict_of_a_waiter() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = acquire(t, &key(4, 3));
            assert_eq!(wfp_pend_classify(t, h, 0, 0), STATUS_SUCCESS);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x40), STATUS_SUCCESS);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_CLASSIFY, 2, 1, 1, &mut w), STATUS_SUCCESS);
            assert_eq!(w, 0x40);
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_CALLOUT, 3, core::ptr::null_mut(), 0), 0);
            let mut reason = 0u8;
            assert_eq!(wfp_pend_result(t, h, 2, NULL_U32, NULL_U32, &mut reason), STATUS_CANCELLED);
            assert_eq!(reason, REASON_CALLOUT_GONE);
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
        }
    }

    /// An operation whose callout was unregistered without completing is freed when its endpoint
    /// closes: no slot is lost, and the late completion is a no-op.
    #[test]
    fn endpoint_close_frees_an_operation_whose_callout_left() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let op = operation(t, &key(5, 3), 0, 0);
            assert_eq!(wfp_pend_attach_waiter(t, op, 0x20), STATUS_SUCCESS);
            let mut ws = [0usize; 4];
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_CALLOUT, 3, ws.as_mut_ptr(), 4), 0);
            assert_eq!(state(t, op), STATUS_PENDING);
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_ENDPOINT, 5, ws.as_mut_ptr(), 4), 1);
            assert_eq!(ws[0], 0x20);
            assert_eq!(wfp_pend_detach_waiter(t, op), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
            let mut w = 0usize;
            assert_eq!(complete(t, op, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w), STATUS_INVALID_HANDLE);
            assert_eq!(w, 0);
        }
    }

    #[test]
    fn cancel_respects_max_and_resumes() {
        let mut b = Buf::new(4);
        let t = b.ptr();
        unsafe {
            for i in 0..3u64 {
                let h = acquire(t, &key(9, 1));
                wfp_pend_classify(t, h, 0, 0);
                wfp_pend_attach_waiter(t, h, 0x100 + i as usize);
            }
            let mut ws = [0usize; 2];
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_ENDPOINT, 9, ws.as_mut_ptr(), 2), 2);
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_ENDPOINT, 9, ws.as_mut_ptr(), 2), 1);
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_ENDPOINT, 9, ws.as_mut_ptr(), 2), 0);
        }
    }

    #[test]
    fn deadline_cancels_only_when_set() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let none = acquire(t, &key(1, 1));
            wfp_pend_classify(t, none, 10, 0);
            wfp_pend_attach_waiter(t, none, 1);
            assert_eq!(wfp_pend_result(t, none, u64::MAX, NULL_U32, NULL_U32, NULL_U8), STATUS_PENDING);
            let timed = operation(t, &key(1, 1), 10, 50);
            wfp_pend_attach_waiter(t, timed, 2);
            assert_eq!(wfp_pend_result(t, timed, 59, NULL_U32, NULL_U32, NULL_U8), STATUS_PENDING);
            let mut reason = 0u8;
            assert_eq!(wfp_pend_result(t, timed, 60, NULL_U32, NULL_U32, &mut reason), STATUS_CANCELLED);
            assert_eq!(reason, REASON_DEADLINE);
        }
    }

    #[test]
    fn inbound_find_by_tuple() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let k = key(4, 1);
            let h = operation(t, &k, 0, 0);
            assert_eq!(wfp_pend_find(t, &k, 0, LIFE), 0); // no waiter yet
            wfp_pend_attach_waiter(t, h, 0);
            assert_eq!(wfp_pend_find(t, &k, 0, LIFE), h);
            assert_eq!(wfp_pend_find(t, &PendKey { remote_port: 50001, ..k }, 0, LIFE), 0);
            assert_eq!(wfp_pend_find(t, &PendKey { endpoint_id: 5, ..k }, 0, LIFE), 0);
            assert_eq!(wfp_pend_find(t, &PendKey { layer_id: 44, ..k }, 0, LIFE), 0);
            // the filter and callout that pended are not part of the flow
            assert_eq!(wfp_pend_find(t, &PendKey { filter_id: 77, callout_id: 2, ..k }, 0, LIFE), h);
        }
    }

    /// 10.0.0.5:50000 and 11.0.0.5:(50000 ^ 0x100) produced one 64-bit flow hash before; the full
    /// tuple tells them apart.
    #[test]
    fn inbound_verdict_is_not_found_by_another_peer() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let victim = tuple(4, [10, 0, 0, 5], 50000);
            let other = tuple(4, [11, 0, 0, 5], 50000 ^ 0x100);
            let h = operation(t, &victim, 0, 0);
            wfp_pend_attach_waiter(t, h, 0);
            let mut w = 0usize;
            complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w);
            assert_eq!(wfp_pend_find(t, &other, 2, LIFE), 0);
            assert_eq!(wfp_pend_find(t, &victim, 2, LIFE), h);
        }
    }

    /// A completed inbound verdict is kept only for the retransmission window.
    #[test]
    fn completed_inbound_verdict_expires() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let k = key(4, 1);
            let h = operation(t, &k, 0, 0);
            wfp_pend_attach_waiter(t, h, 0);
            let mut w = 0usize;
            complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 100, &mut w);
            assert_eq!(wfp_pend_find(t, &k, 100 + LIFE - 1, LIFE), h);
            assert_eq!(wfp_pend_find(t, &k, 100 + LIFE, LIFE), 0);
            assert_eq!(wfp_pend_used(t), 0);
            // a pended (not completed) inbound entry does not expire this way
            let p = operation(t, &k, 0, 0);
            wfp_pend_attach_waiter(t, p, 0);
            assert_eq!(wfp_pend_find(t, &k, u64::MAX, LIFE), p);
        }
    }

    #[test]
    fn full_table_reclaims_abandoned_inbound_entries_only() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            // an inbound pend that completed but whose SYN never came back
            let k = key(4, 1);
            let inbound = operation(t, &k, 0, 0);
            wfp_pend_attach_waiter(t, inbound, 0);
            let mut w = 0usize;
            complete(t, inbound, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w);
            // a live outbound pend with a real waiter
            let live = acquire(t, &key(5, 1));
            wfp_pend_classify(t, live, 0, 0);
            wfp_pend_attach_waiter(t, live, 0x99);
            let fresh = acquire(t, &key(6, 1));
            assert_ne!(fresh, 0);
            assert_eq!(wfp_pend_find(t, &k, 2, LIFE), 0); // the abandoned one is gone
            assert_eq!(state(t, live), STATUS_PENDING);
            assert_eq!(acquire(t, &key(7, 1)), 0); // nothing else to reclaim
        }
    }

    #[test]
    fn endpoint_close_drops_polling_waiters() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = operation(t, &key(4, 1), 0, 0);
            wfp_pend_attach_waiter(t, h, 0);
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_ENDPOINT, 4, core::ptr::null_mut(), 0), 0);
            // The endpoint ends the callout's duty to complete too: the slot is free at once.
            assert_eq!(wfp_pend_used(t), 0);
            let mut w = 0usize;
            assert_eq!(complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, 1, &mut w), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_used(t), 0);
            assert_eq!(wfp_pend_layer(t, h), 0xFFFF);
        }
    }

    #[test]
    fn null_table_is_harmless() {
        unsafe {
            let n = core::ptr::null_mut();
            assert_eq!(wfp_pend_acquire(n, &key(1, 1), 0, LIFE), 0);
            assert_eq!(wfp_pend_classify(n, 1, 0, 0), STATUS_INVALID_PARAMETER);
            assert_eq!(wfp_pend_cancel(n, CANCEL_BY_ENDPOINT, 1, core::ptr::null_mut(), 0), 0);
            assert_eq!(wfp_pend_find(n, &key(1, 1), 0, LIFE), 0);
        }
    }

    #[test]
    fn bad_handles() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            assert_eq!(wfp_pend_classify(t, 0, 0, 0), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_classify(t, (1u64 << 32) | 99, 0, 0), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_release(t, u64::MAX), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_origin(t, 0, core::ptr::null_mut(), NULL_U32), STATUS_INVALID_HANDLE);
        }
    }
}
