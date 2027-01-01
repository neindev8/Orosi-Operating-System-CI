//! What undocumented NDIS calls answer.
//!
//! Windows documents none of the calls decided here: they are in no public ndis.h, in no function
//! index and in no IRQL rule page, and what they answer was read off ndis.sys on 26100.10251 rather
//! than guessed. Keeping those answers in one panic-free place, instead of spread through the C,
//! means a contract can be unit-tested on the host before any of it runs in a kernel.
#![cfg_attr(not(feature = "std"), no_std)]

pub mod compartment;
pub mod ifupdate;

/// NDIS_STATUS_SUCCESS.
pub const NDIS_STATUS_SUCCESS: i32 = 0;
/// NDIS_STATUS_NOT_SUPPORTED (STATUS_NOT_SUPPORTED).
pub const NDIS_STATUS_NOT_SUPPORTED: i32 = 0xC000_00BBu32 as i32;
/// STATUS_INVALID_PARAMETER, which is what an interface owned by another provider answers.
pub const NDIS_STATUS_INVALID_PARAMETER: i32 = 0xC000_000Du32 as i32;
/// NDIS_STATUS_INTERFACE_NOT_FOUND, which is what an index nobody registered answers.
pub const NDIS_STATUS_INTERFACE_NOT_FOUND: i32 = 0xC023_002Bu32 as i32;

#[cfg(not(feature = "std"))]
extern "C" {
    /// Provided by 60ifprov.c: one controlled bug check. Never returns. Unreachable in a build that
    /// passes the FORBID_PANIC gate.
    fn NdisRsFatalStop(file: *const u8, file_len: usize, line: u32) -> !;
}

#[cfg(not(feature = "std"))]
#[panic_handler]
fn on_fatal(info: &core::panic::PanicInfo) -> ! {
    let (file, file_len, line) = match info.location() {
        Some(loc) => (loc.file().as_ptr(), loc.file().len(), loc.line()),
        None => (core::ptr::null(), 0usize, 0u32),
    };
    // SAFETY: 60ifprov.c defines NdisRsFatalStop in every build that links this crate.
    unsafe { NdisRsFatalStop(file, file_len, line) }
}
