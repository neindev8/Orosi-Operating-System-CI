// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! Kernel structure layouts, identical in size and field offsets to the NT headers on amd64 and i386.
//! Every layout is asserted at compile time for the architecture being built, so a wrong table is a
//! build error on that architecture, not a wrong offset at run time.

use core::ffi::c_void;

/// `LIST_ENTRY`.
#[repr(C)]
pub struct ListEntry {
    /// `Flink`.
    pub flink: *mut ListEntry,
    /// `Blink`.
    pub blink: *mut ListEntry,
}

/// `UNICODE_STRING`. `Length` and `MaximumLength` are in bytes.
#[repr(C)]
pub struct UnicodeString {
    /// Bytes in use.
    pub length: u16,
    /// Bytes available.
    pub maximum_length: u16,
    /// `Buffer`.
    pub buffer: *mut u16,
}

/// `IO_STATUS_BLOCK` (without the union spelling: `Status` and `Pointer` share the first field).
#[repr(C)]
pub struct IoStatusBlock {
    /// `Status`.
    pub status: i32,
    /// `Information`.
    pub information: usize,
}

/// `DISPATCHER_HEADER`, the head of `KEVENT`, `KMUTANT` and friends.
#[repr(C)]
pub struct DispatcherHeader {
    /// `Type`.
    pub kind: u8,
    /// `Absolute`.
    pub absolute: u8,
    /// `Size`.
    pub size: u8,
    /// `Inserted`.
    pub inserted: u8,
    /// `SignalState`.
    pub signal_state: i32,
    /// `WaitListHead`.
    pub wait_list_head: ListEntry,
}

/// `KEVENT`.
#[repr(C)]
pub struct KEvent {
    /// `Header`.
    pub header: DispatcherHeader,
}

/// `GUID`.
#[repr(C)]
pub struct Guid {
    /// `Data1`.
    pub data1: u32,
    /// `Data2`.
    pub data2: u16,
    /// `Data3`.
    pub data3: u16,
    /// `Data4`.
    pub data4: [u8; 8],
}

/// A kernel handle value.
pub type Handle = *mut c_void;

#[cfg(target_pointer_width = "64")]
const P: usize = 8;
#[cfg(not(target_pointer_width = "64"))]
const P: usize = 4;

use core::mem::{align_of, offset_of, size_of};

const _: () = {
    assert!(size_of::<ListEntry>() == 2 * P);
    assert!(offset_of!(ListEntry, blink) == P);

    assert!(size_of::<UnicodeString>() == 2 * P);
    assert!(offset_of!(UnicodeString, buffer) == P);
    assert!(offset_of!(UnicodeString, maximum_length) == 2);

    assert!(size_of::<IoStatusBlock>() == 2 * P);
    assert!(offset_of!(IoStatusBlock, information) == P);

    assert!(size_of::<DispatcherHeader>() == 8 + 2 * P);
    assert!(offset_of!(DispatcherHeader, signal_state) == 4);
    assert!(offset_of!(DispatcherHeader, wait_list_head) == 8);
    assert!(size_of::<KEvent>() == size_of::<DispatcherHeader>());

    assert!(size_of::<Guid>() == 16);
    assert!(align_of::<Guid>() == 4);
    assert!(align_of::<ListEntry>() == P);
};
