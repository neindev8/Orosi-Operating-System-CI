// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! Shared support for NT kernel-mode Rust: the one place that talks to ntoskrnl and the HAL.
//!
//! Rules of the crate (see README.md for the unsafe boundary):
//! * `no_std`, no `alloc`, no global allocator. Memory comes from typed pool boxes that return an
//!   error when the pool or the component budget is exhausted, never abort.
//! * No panic path: no `unwrap`, `expect`, indexing or arithmetic that can overflow in the code that
//!   a kernel driver reaches (clippy denies the first four). A kernel staticlib is built with
//!   `FORBID_PANIC`, which fails the build when a panic relocation survives.
//! * IRQL is a type: [`irql::Irql`] tokens say at which level code runs; allocation of paged pool
//!   and waits need a token of level at most APC, a held spin lock hands out only a DISPATCH token.
//! * Layouts are checked at compile time for amd64 and i386 ([`layout`]).
#![cfg_attr(not(feature = "host"), no_std)]
#![warn(missing_docs)]

pub mod irql;
pub mod layout;
pub mod lock;
pub mod pool;
pub mod refcount;
pub mod status;
pub mod timerwheel;
mod sys;
#[cfg(all(test, feature = "host"))]
mod tests;
#[cfg(all(test, feature = "host"))]
mod timerwheel_tests;

pub use irql::{Apc, Dispatch, Irql, Level, Passive};
pub use lock::{SpinGuard, SpinLock};
pub use pool::{AllocError, NonPagedBox, PagedBox, PoolBudget, Tag};
pub use refcount::{ObjRef, PoolArc};
pub use status::NtStatus;

/// Defines the `#[panic_handler]` of a kernel staticlib. `$stop` is an `extern "C"` function of the
/// driver, `fn(reason: u32, file: *const u8, file_len: usize, line: u32) -> !`, that raises the
/// bug check. With `FORBID_PANIC` the handler is dead code; it exists because `no_std` requires one.
#[macro_export]
macro_rules! kernel_panic_handler {
    ($stop:path) => {
        #[cfg(not(any(test, feature = "host")))]
        #[panic_handler]
        fn on_panic(info: &core::panic::PanicInfo) -> ! {
            let (file, file_len, line) = match info.location() {
                Some(loc) => (loc.file().as_ptr(), loc.file().len(), loc.line()),
                None => (core::ptr::null(), 0usize, 0u32),
            };
            // SAFETY: `$stop` is the driver's bug-check shim; it never returns and takes plain values.
            unsafe { $stop(0x01, file, file_len, line) }
        }
    };
}
