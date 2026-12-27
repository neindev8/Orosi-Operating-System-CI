// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! The `Rtl*TimerWheel*` exports of netio.sys: thin C ABI wrappers over `orosi_nt::timerwheel`.
//!
//! Calling convention is stdcall on x86 and the single x64 convention elsewhere (`extern "system"`).
//! BOOLEAN results are 0 or 1.

// Each export is an `unsafe extern` function whose `# Safety` is the spec contract; its body is one call.
#![allow(unsafe_op_in_unsafe_fn, clippy::undocumented_unsafe_blocks)]

use orosi_nt::timerwheel as tw;
use tw::{Entry, Wheel};

fn b(v: bool) -> u8 {
    u8::from(v)
}

/// # Safety
/// The caller passes a writable wheel of the right size (see the spec).
#[no_mangle]
pub unsafe extern "system" fn RtlInitializeTimerWheel(
    wheel: *mut Wheel,
    bucket_count: u16,
    timers_per_entry: u16,
    _reserved: u32,
    start_tick: u32,
) -> u8 {
    b(tw::initialize(wheel, bucket_count, timers_per_entry, start_tick))
}

/// # Safety
/// Nothing is touched.
#[no_mangle]
pub unsafe extern "system" fn RtlCleanupTimerWheel(_wheel: *mut Wheel) {}

/// # Safety
/// Valid initialized wheel and entry memory.
#[no_mangle]
pub unsafe extern "system" fn RtlInitializeTimerWheelEntry(wheel: *mut Wheel, entry: *mut Entry, due_tick: u32, queue: u8) -> u8 {
    b(tw::initialize_entry(wheel, entry, due_tick, queue != 0))
}

/// # Safety
/// Valid initialized wheel and entry.
#[no_mangle]
pub unsafe extern "system" fn RtlIndicateTimerWheelEntryTimerStart(wheel: *mut Wheel, entry: *mut Entry) -> u8 {
    b(tw::indicate_timer_start(wheel, entry))
}

/// # Safety
/// Valid initialized wheel and entry, writable `hint_changed`.
#[no_mangle]
pub unsafe extern "system" fn RtlCleanupTimerWheelEntry(wheel: *mut Wheel, entry: *mut Entry, hint_changed: *mut u8) -> u8 {
    b(tw::cleanup_entry(wheel, entry, hint_changed))
}

/// # Safety
/// Valid initialized wheel.
#[no_mangle]
pub unsafe extern "system" fn RtlUpdateCurrentTimerWheelTick(wheel: *mut Wheel, tick: u32) -> u8 {
    b(tw::update_current_tick(wheel, tick))
}

/// # Safety
/// Valid initialized wheel.
#[no_mangle]
pub unsafe extern "system" fn RtlGetNextExpiredTimerWheelEntry(wheel: *mut Wheel) -> *mut Entry {
    tw::get_next_expired(wheel)
}

/// # Safety
/// Valid initialized wheel and an entry obtained from the expiry walk.
#[no_mangle]
pub unsafe extern "system" fn RtlReturnTimerWheelEntry(wheel: *mut Wheel, entry: *mut Entry) -> u8 {
    b(tw::return_entry(wheel, entry))
}

/// # Safety
/// Valid initialized wheel.
#[no_mangle]
pub unsafe extern "system" fn RtlGetNextExpirationTimerWheelTick(wheel: *mut Wheel) -> u32 {
    tw::next_expiration_tick(wheel)
}

/// # Safety
/// Valid initialized wheel.
#[no_mangle]
pub unsafe extern "system" fn RtlSuspendTimerWheel(wheel: *mut Wheel) -> u8 {
    b(tw::suspend(wheel))
}

/// # Safety
/// Valid initialized wheel.
#[no_mangle]
pub unsafe extern "system" fn RtlResumeTimerWheel(wheel: *mut Wheel, tick: u32) -> u8 {
    b(tw::resume(wheel, tick))
}

/// # Safety
/// Valid initialized wheel.
#[no_mangle]
pub unsafe extern "system" fn RtlIsTimerWheelSuspended(wheel: *mut Wheel) -> u8 {
    b(tw::is_suspended(wheel))
}

/// # Safety
/// Valid initialized wheel.
#[no_mangle]
pub unsafe extern "system" fn RtlInitializeTimerWheelEnumeration(wheel: *mut Wheel) -> u8 {
    b(tw::enum_init(wheel))
}

/// # Safety
/// Valid initialized wheel with an active enumeration.
#[no_mangle]
pub unsafe extern "system" fn RtlEnumerateNextTimerWheelEntry(wheel: *mut Wheel) -> *mut Entry {
    tw::enum_next(wheel)
}

/// # Safety
/// Valid initialized wheel.
#[no_mangle]
pub unsafe extern "system" fn RtlEndTimerWheelEnumeration(wheel: *mut Wheel) {
    tw::enum_end(wheel)
}
