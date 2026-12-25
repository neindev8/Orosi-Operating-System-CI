// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Text and security descriptors for system functions
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! Nothing here uses the heap, because the service must not end when memory runs out.

use crate::ffi::{self, Raw};
use crate::handle::SystemError;
use core::fmt::{self, Write};
use core::ptr::null_mut;

const TOO_LONG: SystemError = SystemError(206);

/// UTF-16 text that ends with zero. Text that does not fit makes `pointer` fail.
pub struct Text<const N: usize> {
    units: [u16; N],
    len: usize,
    whole: bool,
}

impl<const N: usize> Text<N> {
    pub fn new(s: &str) -> Self {
        let mut t = Self { units: [0; N], len: 0, whole: true };
        t.add(s);
        t
    }

    pub fn add(&mut self, s: &str) {
        s.encode_utf16().for_each(|u| self.push(u));
    }

    pub fn push(&mut self, u: u16) {
        // the last place stays zero
        match self.units.get_mut(self.len) {
            Some(p) if self.len.saturating_add(1) < N => {
                *p = u;
                self.len = self.len.saturating_add(1);
            }
            _ => self.whole = false,
        }
    }

    pub fn units(&self) -> &[u16] {
        self.units.get(..self.len).unwrap_or(&[])
    }

    pub fn pointer(&self) -> Result<*const u16, SystemError> {
        if self.whole { Ok(self.units.as_ptr()) } else { Err(TOO_LONG) }
    }

    pub fn pointer_mut(&mut self) -> Result<*mut u16, SystemError> {
        if self.whole { Ok(self.units.as_mut_ptr()) } else { Err(TOO_LONG) }
    }

    /// Lets a system function fill the text. It gets the buffer and its length and returns the length of the text.
    pub(crate) fn fill(f: impl FnOnce(*mut u16, u32) -> u32) -> Result<Self, SystemError> {
        let mut t = Self { units: [0; N], len: 0, whole: true };
        let n = f(t.units.as_mut_ptr(), N as u32) as usize;
        if n == 0 {
            return Err(SystemError::last());
        }
        if n >= N {
            return Err(TOO_LONG);
        }
        t.len = n;
        Ok(t)
    }
}

impl<const N: usize> Write for Text<N> {
    fn write_str(&mut self, s: &str) -> fmt::Result {
        self.add(s);
        Ok(())
    }
}

/// A security descriptor made from its text form.
pub struct Descriptor(Raw);

impl Descriptor {
    pub fn new(text: &str) -> Result<Self, SystemError> {
        let text = Text::<400>::new(text);
        let mut d = null_mut();
        // SAFETY: a string that ends with zero, and a place for the result.
        if unsafe { ffi::ConvertStringSecurityDescriptorToSecurityDescriptorW(text.pointer()?, 1, &mut d, null_mut()) } == 0 {
            return Err(SystemError::last());
        }
        Ok(Self(d))
    }

    pub(crate) fn raw(&self) -> Raw {
        self.0
    }

    pub(crate) fn attributes(&self, inherit: bool) -> ffi::SecurityAttributes {
        ffi::SecurityAttributes { bytes: size_of::<ffi::SecurityAttributes>() as u32, descriptor: self.0, inherit: i32::from(inherit) }
    }
}

impl Drop for Descriptor {
    fn drop(&mut self) {
        // SAFETY: made by the system with LocalAlloc.
        unsafe { ffi::LocalFree(self.0) };
    }
}
