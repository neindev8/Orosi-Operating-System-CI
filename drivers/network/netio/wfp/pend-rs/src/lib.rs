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
//!   completion after teardown, after the callout unregistered, or after its driver unloaded is a
//!   harmless no-op.
//! * A slot is freed only when nobody holds it any more: the callout (until it completes an
//!   operation, or releases a classify handle) and the waiter (the engine side that applies the
//!   verdict).
//! * Cancellation (endpoint closed, callout unregistered, optional deadline) moves a pended entry
//!   to `CANCELLED`, which the waiter turns into the fail-closed verdict at the ALE authorization
//!   layers.
//!
//! `no_std`, no heap, panic-free by construction: no indexing that can fail (only `get`/`get_mut`),
//! wrapping arithmetic only, no `unwrap`/`expect`/`assert!`. Built with the FORBID_PANIC gate.

#![cfg_attr(not(feature = "std"), no_std)]

use core::mem::size_of;

/// NTSTATUS values returned through the C ABI.
pub const STATUS_SUCCESS: i32 = 0;
pub const STATUS_INVALID_HANDLE: i32 = 0xC000_0008_u32 as i32;
pub const STATUS_INVALID_PARAMETER: i32 = 0xC000_000D_u32 as i32;
pub const STATUS_INSUFFICIENT_RESOURCES: i32 = 0xC000_009A_u32 as i32;
pub const STATUS_INVALID_DEVICE_STATE: i32 = 0xC000_0184_u32 as i32;
pub const STATUS_PENDING: i32 = 0x0000_0103;
pub const STATUS_CANCELLED: i32 = 0xC000_0120_u32 as i32;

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
const HOLD_CALLOUT: u8 = 0x1;
const HOLD_WAITER: u8 = 0x2;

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

/// Identity of a pended context, filled by the engine from the classify in progress.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct PendKey {
    pub endpoint_id: u64,
    /// Tuple hash of the flow (local/remote address and port, protocol), so that a retransmitted
    /// inbound SYN finds the verdict of the pended one.
    pub flow_key: u64,
    pub filter_id: u64,
    pub callout_id: u32,
    pub layer_id: u16,
    pub reserved: u16,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct Entry {
    key: PendKey,
    /// Interrupt-time deadline (100 ns units), 0 = none.
    deadline: u64,
    /// Opaque waiter cookie (a KEVENT pointer in pend.c), 0 = none.
    waiter: usize,
    generation: u32,
    action: u32,
    rights: u32,
    state: u8,
    kind: u8,
    holders: u8,
    reason: u8,
}

const EMPTY: Entry = Entry {
    key: PendKey { endpoint_id: 0, flow_key: 0, filter_id: 0, callout_id: 0, layer_id: 0, reserved: 0 },
    deadline: 0,
    waiter: 0,
    generation: 1,
    action: 0,
    rights: 0,
    state: STATE_FREE,
    kind: 0,
    holders: 0,
    reason: REASON_NONE,
};

#[repr(C)]
struct Header {
    capacity: u32,
    used: u32,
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

/// The 32-bit form of a handle, for a context that must fit a 32-bit HANDLE (the completion
/// context of `FwpsPendOperation0` on i386): low 16 bits of the generation and the slot.
#[no_mangle]
pub extern "C" fn wfp_pend_compact(handle: u64) -> u32 {
    ((((handle >> 32) as u32) & 0xFFFF) << 16) | ((handle as u32) & 0xFFFF)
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
    let slot = (compact & 0xFFFF) as usize;
    if slot == 0 {
        return 0;
    }
    match t.entries.get(slot.wrapping_sub(1)) {
        Some(e) if e.state != STATE_FREE && (e.generation & 0xFFFF) == (compact >> 16) => {
            make_handle(slot.wrapping_sub(1), e.generation)
        }
        _ => 0,
    }
}

// One layout source: PendKey is mirrored by WFP_PEND_KEY in wfp.h, which asserts the same.
const _: () = assert!(size_of::<PendKey>() == 32);
const _: () = assert!(core::mem::offset_of!(PendKey, flow_key) == 8);
const _: () = assert!(core::mem::offset_of!(PendKey, filter_id) == 16);
const _: () = assert!(core::mem::offset_of!(PendKey, callout_id) == 24);
const _: () = assert!(core::mem::offset_of!(PendKey, layer_id) == 28);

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

    fn allocate(&mut self, key: &PendKey, kind: u8, state: u8) -> u64 {
        let mut found = None;
        for (i, e) in self.entries.iter().enumerate() {
            if e.state == STATE_FREE {
                found = Some(i);
                break;
            }
        }
        if found.is_none() {
            // Full: reclaim a finished entry that only a polling waiter (an inbound SYN that was
            // never retransmitted) still holds, so a SYN flood cannot exhaust the table.
            let mut reclaimed = None;
            for (i, e) in self.entries.iter_mut().enumerate() {
                if (e.state == STATE_COMPLETED || e.state == STATE_CANCELLED)
                    && e.holders == HOLD_WAITER
                    && e.waiter == 0
                {
                    Table::drop_hold(&mut self.header.used, e, HOLD_WAITER);
                    reclaimed = Some(i);
                    break;
                }
            }
            found = reclaimed;
        }
        let index = match found {
            Some(i) => i,
            None => return 0,
        };
        let generation = match self.entries.get_mut(index) {
            Some(e) => {
                let generation = e.generation;
                *e = Entry {
                    key: *key,
                    deadline: 0,
                    waiter: 0,
                    generation,
                    action: 0,
                    rights: 0,
                    state,
                    kind,
                    holders: HOLD_CALLOUT,
                    reason: REASON_NONE,
                };
                generation
            }
            None => return 0,
        };
        self.header.used = self.header.used.wrapping_add(1);
        make_handle(index, generation)
    }

    /// Drop `hold` from `e`; free the slot (new generation) when nobody holds it any more.
    fn drop_hold(used: &mut u32, e: &mut Entry, hold: u8) {
        e.holders &= !hold;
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
pub unsafe extern "C" fn wfp_pend_acquire(table: *mut u8, key: *const PendKey) -> u64 {
    match (view(table), key.as_ref()) {
        (Some(mut t), Some(k)) => t.allocate(k, KIND_CLASSIFY, STATE_ACQUIRED),
        _ => 0,
    }
}

/// `FwpsPendClassify0`: an acquired classify becomes pended. The engine side will wait (waiter).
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
        Some(e) if e.kind == KIND_CLASSIFY && e.state == STATE_ACQUIRED => {
            e.state = STATE_PENDED;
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
pub unsafe extern "C" fn wfp_pend_operation(table: *mut u8, key: *const PendKey, now: u64, timeout: u64) -> u64 {
    let (mut t, k) = match (view(table), key.as_ref()) {
        (Some(t), Some(k)) => (t, *k),
        _ => return 0,
    };
    let handle = t.allocate(&k, KIND_OPERATION, STATE_PENDED);
    if let Some(e) = t.lookup(handle) {
        e.deadline = deadline_of(now, timeout);
    }
    handle
}

/// The engine side takes an interest in a pended entry (it will apply the verdict). `waiter` is
/// an opaque cookie returned by the completing/cancelling call so the C side can signal it; 0 for
/// a waiter that polls (the inbound SYN path).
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
        Some(e) if e.state != STATE_ACQUIRED && e.holders & HOLD_WAITER == 0 => {
            e.holders |= HOLD_WAITER;
            e.waiter = waiter;
            STATUS_SUCCESS
        }
        Some(_) => STATUS_INVALID_DEVICE_STATE,
        None => STATUS_INVALID_HANDLE,
    }
}

/// `FwpsCompleteClassify0` (`action`, `rights` from the callout's classifyOut) or
/// `FwpsCompleteOperation0` (`action` = `ACTION_REAUTHORIZE`). Completing an operation also ends
/// the callout's hold (its completion context is invalid afterwards); a classify handle stays
/// held until `wfp_pend_release`. `*waiter` receives the cookie to signal (0 = none).
/// Completing an entry that is not pended (already completed, cancelled, unknown) does nothing.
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
        Some(e) if e.kind == kind && e.state == STATE_PENDED => {
            e.state = STATE_COMPLETED;
            e.action = action;
            e.rights = rights;
            if let Some(w) = waiter.as_mut() {
                if e.holders & HOLD_WAITER != 0 {
                    *w = e.waiter;
                }
            }
            if kind == KIND_OPERATION {
                // SAFETY: `used` points into the header, disjoint from the entry slice.
                Table::drop_hold(&mut *used, e, HOLD_CALLOUT);
            }
            STATUS_SUCCESS
        }
        Some(e) if e.kind == kind && e.state == STATE_CANCELLED => {
            if kind == KIND_OPERATION && e.holders & HOLD_CALLOUT != 0 {
                // SAFETY: as above.
                Table::drop_hold(&mut *used, e, HOLD_CALLOUT);
            }
            STATUS_CANCELLED
        }
        Some(_) => STATUS_INVALID_DEVICE_STATE,
        None => STATUS_INVALID_HANDLE,
    }
}

/// `FwpsReleaseClassifyHandle0`: the callout drops its classify handle. A handle that was
/// acquired but never pended is freed at once. Releasing a classify that is still pended is
/// refused (the callout must complete it first).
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
        Some(e) if e.kind == KIND_CLASSIFY && e.state != STATE_PENDED && e.holders & HOLD_CALLOUT != 0 => {
            // SAFETY: `used` points into the header, disjoint from the entry slice.
            Table::drop_hold(&mut *used, e, HOLD_CALLOUT);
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

/// The waiter is done with the entry (after `wfp_pend_result` gave a final outcome, or when it
/// gives up). Frees the slot if the callout no longer holds it.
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
        Some(e) if e.holders & HOLD_WAITER != 0 => {
            e.waiter = 0;
            // SAFETY: `used` points into the header, disjoint from the entry slice.
            Table::drop_hold(&mut *used, e, HOLD_WAITER);
            STATUS_SUCCESS
        }
        Some(_) => STATUS_INVALID_DEVICE_STATE,
        None => STATUS_INVALID_HANDLE,
    }
}

/// Cancel every acquired or pended entry of an endpoint (`CANCEL_BY_ENDPOINT`) or a callout
/// (`CANCEL_BY_CALLOUT`). Pended entries become `CANCELLED`; their waiter cookies are written to
/// `waiters` (at most `max`; the C side calls again while the return value equals `max`).
/// For a callout that is going away its hold is dropped as well, so its stale handles can never
/// match again once the waiter is done. Returns the number of cookies written.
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
            CANCEL_BY_CALLOUT => e.key.callout_id as u64 == id,
            _ => false,
        };
        if !hit {
            continue;
        }
        let reason = if selector == CANCEL_BY_ENDPOINT { REASON_ENDPOINT_CLOSED } else { REASON_CALLOUT_GONE };
        match e.state {
            STATE_PENDED => {
                if e.holders & HOLD_WAITER != 0 && e.waiter != 0 {
                    if written >= max {
                        // Leave this one pended; the caller loops.
                        return written;
                    }
                    if waiters.is_null() {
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
            _ => {}
        }
        if selector == CANCEL_BY_ENDPOINT && e.holders & HOLD_WAITER != 0 && e.waiter == 0 {
            // A polling waiter (inbound SYN) of a closed endpoint will never poll again.
            // SAFETY: `used` points into the header, disjoint from the entry slice.
            Table::drop_hold(&mut *used, e, HOLD_WAITER);
            if e.state == STATE_FREE {
                continue;
            }
        }
        if selector == CANCEL_BY_CALLOUT && e.holders & HOLD_CALLOUT != 0 {
            // SAFETY: `used` points into the header, disjoint from the entry slice.
            Table::drop_hold(&mut *used, e, HOLD_CALLOUT);
        }
    }
    written
}

/// Inbound path: find the entry of a retransmitted SYN by endpoint, flow tuple and layer.
/// Returns the handle (0 = none). The caller then uses `wfp_pend_result`/`wfp_pend_detach_waiter`.
///
/// # Safety
/// See `view`.
#[no_mangle]
pub unsafe extern "C" fn wfp_pend_find(table: *mut u8, endpoint_id: u64, flow_key: u64, layer_id: u16) -> u64 {
    let t = match view(table) {
        Some(t) => t,
        None => return 0,
    };
    for (i, e) in t.entries.iter().enumerate() {
        if e.state != STATE_FREE
            && e.holders & HOLD_WAITER != 0
            && e.key.endpoint_id == endpoint_id
            && e.key.flow_key == flow_key
            && e.key.layer_id == layer_id
        {
            return make_handle(i, e.generation);
        }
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

    fn key(endpoint: u64, callout: u32) -> PendKey {
        PendKey { endpoint_id: endpoint, flow_key: 77, filter_id: 5, callout_id: callout, layer_id: 48, reserved: 0 }
    }

    #[test]
    fn classify_pend_complete_release() {
        let mut b = Buf::new(4);
        let t = b.ptr();
        unsafe {
            let h = wfp_pend_acquire(t, &key(1, 9));
            assert_ne!(h, 0);
            assert_eq!(wfp_pend_classify(t, h, 100, 0), STATUS_SUCCESS);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0xAB), STATUS_SUCCESS);
            assert_eq!(wfp_pend_result(t, h, 200, core::ptr::null_mut(), core::ptr::null_mut(), core::ptr::null_mut()), STATUS_PENDING);
            let mut w = 0usize;
            assert_eq!(wfp_pend_complete(t, h, KIND_CLASSIFY, 2, 1, &mut w), STATUS_SUCCESS);
            assert_eq!(w, 0xAB);
            let (mut a, mut r) = (0u32, 0u32);
            assert_eq!(wfp_pend_result(t, h, 300, &mut a, &mut r, core::ptr::null_mut()), STATUS_SUCCESS);
            assert_eq!((a, r), (2, 1));
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 1);
            assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
            // the handle is dead now: every call is a no-op error
            assert_eq!(wfp_pend_complete(t, h, KIND_CLASSIFY, 1, 0, &mut w), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_release(t, h), STATUS_INVALID_HANDLE);
        }
    }

    #[test]
    fn acquired_never_pended_is_freed_by_release() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = wfp_pend_acquire(t, &key(1, 9));
            assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
        }
    }

    #[test]
    fn release_while_pended_is_refused() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = wfp_pend_acquire(t, &key(1, 9));
            wfp_pend_classify(t, h, 0, 0);
            assert_eq!(wfp_pend_release(t, h), STATUS_INVALID_DEVICE_STATE);
            assert_eq!(wfp_pend_used(t), 1);
        }
    }

    #[test]
    fn stale_handle_after_reuse_does_not_match() {
        let mut b = Buf::new(1);
        let t = b.ptr();
        unsafe {
            let h1 = wfp_pend_acquire(t, &key(1, 9));
            wfp_pend_release(t, h1);
            let h2 = wfp_pend_acquire(t, &key(2, 9));
            assert_ne!(h1, h2);
            assert_eq!(h1 & 0xFFFF, h2 & 0xFFFF); // same slot
            assert_eq!((h2 >> 32) as u32, ((h1 >> 32) as u32).wrapping_add(1)); // 32-bit generation
            assert_eq!(wfp_pend_expand(t, wfp_pend_compact(h1)), 0);
            assert_eq!(wfp_pend_expand(t, wfp_pend_compact(h2)), h2);
            assert_eq!(wfp_pend_classify(t, h2 | 0x1_0000, 0, 0), STATUS_INVALID_HANDLE);
            let mut w = 0usize;
            assert_eq!(wfp_pend_classify(t, h1, 0, 0), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_complete(t, h1, KIND_CLASSIFY, 1, 0, &mut w), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_classify(t, h2, 0, 0), STATUS_SUCCESS);
        }
    }

    #[test]
    fn table_full_returns_zero() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            assert_ne!(wfp_pend_acquire(t, &key(1, 9)), 0);
            assert_ne!(wfp_pend_operation(t, &key(1, 9), 0, 0), 0);
            assert_eq!(wfp_pend_acquire(t, &key(1, 9)), 0);
            assert_eq!(wfp_pend_operation(t, &key(1, 9), 0, 0), 0);
        }
    }

    #[test]
    fn operation_complete_means_reauthorize_and_ends_callout_hold() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = wfp_pend_operation(t, &key(1, 9), 0, 0);
            assert_eq!(wfp_pend_attach_waiter(t, h, 0x10), STATUS_SUCCESS);
            let mut w = 0usize;
            assert_eq!(wfp_pend_complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, &mut w), STATUS_SUCCESS);
            assert_eq!(w, 0x10);
            let mut a = 0u32;
            assert_eq!(wfp_pend_result(t, h, 0, &mut a, core::ptr::null_mut(), core::ptr::null_mut()), STATUS_SUCCESS);
            assert_eq!(a, ACTION_REAUTHORIZE);
            assert_eq!(wfp_pend_detach_waiter(t, h), STATUS_SUCCESS);
            assert_eq!(wfp_pend_used(t), 0);
            // second completion of the same context: no-op
            assert_eq!(wfp_pend_complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, &mut w), STATUS_INVALID_HANDLE);
        }
    }

    #[test]
    fn wrong_kind_is_refused() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = wfp_pend_operation(t, &key(1, 9), 0, 0);
            let mut w = 0usize;
            assert_eq!(wfp_pend_complete(t, h, KIND_CLASSIFY, 2, 0, &mut w), STATUS_INVALID_DEVICE_STATE);
            assert_eq!(wfp_pend_release(t, h), STATUS_INVALID_DEVICE_STATE);
        }
    }

    #[test]
    fn endpoint_close_cancels_and_late_completion_is_noop() {
        let mut b = Buf::new(4);
        let t = b.ptr();
        unsafe {
            let h = wfp_pend_acquire(t, &key(7, 9));
            wfp_pend_classify(t, h, 0, 0);
            wfp_pend_attach_waiter(t, h, 0x55);
            let other = wfp_pend_acquire(t, &key(8, 9));
            wfp_pend_classify(t, other, 0, 0);
            let mut ws = [0usize; 4];
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_ENDPOINT, 7, ws.as_mut_ptr(), 4), 1);
            assert_eq!(ws[0], 0x55);
            let mut reason = 0u8;
            assert_eq!(wfp_pend_result(t, h, 0, core::ptr::null_mut(), core::ptr::null_mut(), &mut reason), STATUS_CANCELLED);
            assert_eq!(reason, REASON_ENDPOINT_CLOSED);
            wfp_pend_detach_waiter(t, h);
            // the callout completes late: refused, nothing changes, then it releases
            let mut w = 1usize;
            assert_eq!(wfp_pend_complete(t, h, KIND_CLASSIFY, 2, 0, &mut w), STATUS_CANCELLED);
            assert_eq!(w, 0);
            assert_eq!(wfp_pend_release(t, h), STATUS_SUCCESS);
            // the other endpoint is untouched
            assert_eq!(wfp_pend_result(t, other, 0, core::ptr::null_mut(), core::ptr::null_mut(), core::ptr::null_mut()), STATUS_PENDING);
            assert_eq!(wfp_pend_used(t), 1);
        }
    }

    #[test]
    fn callout_unload_cancels_and_frees_after_waiter() {
        let mut b = Buf::new(4);
        let t = b.ptr();
        unsafe {
            let h = wfp_pend_acquire(t, &key(7, 3));
            wfp_pend_classify(t, h, 0, 0);
            wfp_pend_attach_waiter(t, h, 0x66);
            let op = wfp_pend_operation(t, &key(7, 3), 0, 0);
            wfp_pend_attach_waiter(t, op, 0x67);
            let mut ws = [0usize; 4];
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_CALLOUT, 3, ws.as_mut_ptr(), 4), 2);
            let mut reason = 0u8;
            assert_eq!(wfp_pend_result(t, h, 0, core::ptr::null_mut(), core::ptr::null_mut(), &mut reason), STATUS_CANCELLED);
            assert_eq!(reason, REASON_CALLOUT_GONE);
            wfp_pend_detach_waiter(t, h);
            wfp_pend_detach_waiter(t, op);
            assert_eq!(wfp_pend_used(t), 0);
            // completion after unload: stale handle, no-op
            let mut w = 0usize;
            assert_eq!(wfp_pend_complete(t, h, KIND_CLASSIFY, 2, 0, &mut w), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_complete(t, op, KIND_OPERATION, ACTION_REAUTHORIZE, 0, &mut w), STATUS_INVALID_HANDLE);
            assert_eq!(wfp_pend_release(t, h), STATUS_INVALID_HANDLE);
        }
    }

    #[test]
    fn cancel_respects_max_and_resumes() {
        let mut b = Buf::new(4);
        let t = b.ptr();
        unsafe {
            for i in 0..3u64 {
                let h = wfp_pend_acquire(t, &key(9, 1));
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
            let none = wfp_pend_acquire(t, &key(1, 1));
            wfp_pend_classify(t, none, 10, 0);
            wfp_pend_attach_waiter(t, none, 1);
            assert_eq!(wfp_pend_result(t, none, u64::MAX, core::ptr::null_mut(), core::ptr::null_mut(), core::ptr::null_mut()), STATUS_PENDING);
            let timed = wfp_pend_operation(t, &key(1, 1), 10, 50);
            wfp_pend_attach_waiter(t, timed, 2);
            assert_eq!(wfp_pend_result(t, timed, 59, core::ptr::null_mut(), core::ptr::null_mut(), core::ptr::null_mut()), STATUS_PENDING);
            let mut reason = 0u8;
            assert_eq!(wfp_pend_result(t, timed, 60, core::ptr::null_mut(), core::ptr::null_mut(), &mut reason), STATUS_CANCELLED);
            assert_eq!(reason, REASON_DEADLINE);
        }
    }

    #[test]
    fn inbound_find_by_tuple() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = wfp_pend_operation(t, &key(4, 1), 0, 0);
            assert_eq!(wfp_pend_find(t, 4, 77, 48), 0); // no waiter yet
            wfp_pend_attach_waiter(t, h, 0);
            assert_eq!(wfp_pend_find(t, 4, 77, 48), h);
            assert_eq!(wfp_pend_find(t, 4, 78, 48), 0);
            assert_eq!(wfp_pend_find(t, 5, 77, 48), 0);
        }
    }

    #[test]
    fn full_table_reclaims_abandoned_inbound_entries_only() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            // an inbound pend that completed but whose SYN never came back
            let inbound = wfp_pend_operation(t, &key(4, 1), 0, 0);
            wfp_pend_attach_waiter(t, inbound, 0);
            let mut w = 0usize;
            wfp_pend_complete(t, inbound, KIND_OPERATION, ACTION_REAUTHORIZE, 0, &mut w);
            // a live outbound pend with a real waiter
            let live = wfp_pend_acquire(t, &key(5, 1));
            wfp_pend_classify(t, live, 0, 0);
            wfp_pend_attach_waiter(t, live, 0x99);
            let fresh = wfp_pend_acquire(t, &key(6, 1));
            assert_ne!(fresh, 0);
            assert_eq!(wfp_pend_find(t, 4, 77, 48), 0); // the abandoned one is gone
            assert_eq!(wfp_pend_result(t, live, 0, core::ptr::null_mut(), core::ptr::null_mut(), core::ptr::null_mut()), STATUS_PENDING);
            assert_eq!(wfp_pend_acquire(t, &key(7, 1)), 0); // nothing else to reclaim
        }
    }

    #[test]
    fn endpoint_close_drops_polling_waiters() {
        let mut b = Buf::new(2);
        let t = b.ptr();
        unsafe {
            let h = wfp_pend_operation(t, &key(4, 1), 0, 0);
            wfp_pend_attach_waiter(t, h, 0);
            assert_eq!(wfp_pend_cancel(t, CANCEL_BY_ENDPOINT, 4, core::ptr::null_mut(), 0), 0);
            assert_eq!(wfp_pend_used(t), 1); // the callout still holds its completion context
            let mut w = 0usize;
            assert_eq!(wfp_pend_complete(t, h, KIND_OPERATION, ACTION_REAUTHORIZE, 0, &mut w), STATUS_CANCELLED);
            assert_eq!(wfp_pend_used(t), 0);
            assert_eq!(wfp_pend_layer(t, h), 0xFFFF);
        }
    }

    #[test]
    fn null_table_is_harmless() {
        unsafe {
            let n = core::ptr::null_mut();
            assert_eq!(wfp_pend_acquire(n, &key(1, 1)), 0);
            assert_eq!(wfp_pend_classify(n, 1, 0, 0), STATUS_INVALID_PARAMETER);
            assert_eq!(wfp_pend_cancel(n, CANCEL_BY_ENDPOINT, 1, core::ptr::null_mut(), 0), 0);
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
        }
    }
}
