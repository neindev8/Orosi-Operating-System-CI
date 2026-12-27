// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! `NTSTATUS` as a newtype.

/// An NT status code (`NTSTATUS`).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
#[repr(transparent)]
pub struct NtStatus(pub i32);

impl NtStatus {
    /// `STATUS_SUCCESS`.
    pub const SUCCESS: NtStatus = NtStatus(0);
    /// `STATUS_INVALID_PARAMETER`.
    pub const INVALID_PARAMETER: NtStatus = NtStatus(0xC000_000Du32 as i32);
    /// `STATUS_INSUFFICIENT_RESOURCES`.
    pub const INSUFFICIENT_RESOURCES: NtStatus = NtStatus(0xC000_009Au32 as i32);
    /// `STATUS_NOT_SUPPORTED`.
    pub const NOT_SUPPORTED: NtStatus = NtStatus(0xC000_00BBu32 as i32);

    /// `NT_SUCCESS`: success and informational codes (severity bits 00 and 01).
    pub const fn is_success(self) -> bool {
        self.0 >= 0
    }
}
