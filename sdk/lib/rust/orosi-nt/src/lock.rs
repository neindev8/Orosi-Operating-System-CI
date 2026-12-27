// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! `SpinLock<T>` over an NT `KSPIN_LOCK`, with the IRQL change in the type.
//!
//! `lock` takes the caller's `&mut Irql<L>`: while the guard lives that token is borrowed, so code
//! that needs the lower level cannot run, and the guard offers an [`Irql<Dispatch>`] to code inside
//! the lock. Drop releases the lock and restores the level the acquire returned, on every exit.
//!
//! Paged pool inside the lock does not compile, because the guard's token is a `Dispatch` token:
//!
//! ```compile_fail
//! use orosi_nt::{Irql, Passive, PagedBox, SpinLock, Tag};
//! let mut p = unsafe { Irql::<Passive>::assume() };
//! let lock = SpinLock::new(0u32);
//! let g = lock.lock(&mut p);
//! let _ = PagedBox::try_new(g.irql(), Tag::new(*b"Test"), None, 1u32);
//! ```
//!
//! nor does reading a `PagedBox` from inside the lock:
//!
//! ```compile_fail
//! use orosi_nt::{Irql, Passive, PagedBox, SpinLock, Tag};
//! let mut p = unsafe { Irql::<Passive>::assume() };
//! let b = PagedBox::try_new(&p, Tag::new(*b"Test"), None, 1u32).unwrap();
//! let lock = SpinLock::new(());
//! let g = lock.lock(&mut p);
//! let _ = b.get(g.irql());
//! ```
//!
//! and neither does using the original token while the lock is held:
//!
//! ```compile_fail
//! use orosi_nt::{Irql, Passive, PagedBox, SpinLock, Tag};
//! let mut p = unsafe { Irql::<Passive>::assume() };
//! let lock = SpinLock::new(0u32);
//! let _g = lock.lock(&mut p);
//! let _ = PagedBox::try_new(&p, Tag::new(*b"Test"), None, 1u32);
//! ```

use core::cell::UnsafeCell;
use core::marker::PhantomData;
use core::ops::{Deref, DerefMut};

use crate::irql::{AtMostDispatch, Dispatch, Irql};
use crate::sys;

/// A lock around `T`. Must live in nonpaged memory (a static or a [`crate::NonPagedBox`]).
pub struct SpinLock<T> {
    lock: UnsafeCell<usize>,
    data: UnsafeCell<T>,
}

// SAFETY: the spin lock serializes all access to `data`.
unsafe impl<T: Send> Sync for SpinLock<T> {}
// SAFETY: moving the lock moves the data; no thread keeps a reference.
unsafe impl<T: Send> Send for SpinLock<T> {}

impl<T> SpinLock<T> {
    /// An unowned lock; a zeroed `KSPIN_LOCK` is what `KeInitializeSpinLock` produces.
    pub const fn new(data: T) -> Self {
        SpinLock { lock: UnsafeCell::new(0), data: UnsafeCell::new(data) }
    }

    /// Raises to DISPATCH_LEVEL and takes the lock.
    pub fn lock<'a, L: AtMostDispatch>(&'a self, _irql: &'a mut Irql<L>) -> SpinGuard<'a, T> {
        // SAFETY: the lock word is live nonpaged memory; the token proves IRQL <= DISPATCH_LEVEL.
        let old = unsafe { sys::lock_acquire(self.lock.get()) };
        SpinGuard {
            parent: self,
            old,
            // SAFETY: holding a spin lock means running at DISPATCH_LEVEL.
            irql: unsafe { Irql::<Dispatch>::assume() },
            _not_send: PhantomData,
        }
    }

    /// Access without locking, when the caller has exclusive ownership.
    pub fn get_mut(&mut self) -> &mut T {
        self.data.get_mut()
    }
}

/// Holds the lock. `!Send`: it must be released by the thread that took it.
pub struct SpinGuard<'a, T> {
    parent: &'a SpinLock<T>,
    old: u8,
    irql: Irql<Dispatch>,
    _not_send: PhantomData<*mut ()>,
}

impl<T> SpinGuard<'_, T> {
    /// The token for code that runs inside the lock.
    pub fn irql(&self) -> &Irql<Dispatch> {
        &self.irql
    }
}

impl<T> Deref for SpinGuard<'_, T> {
    type Target = T;
    fn deref(&self) -> &T {
        // SAFETY: the lock is held while the guard exists.
        unsafe { &*self.parent.data.get() }
    }
}
impl<T> DerefMut for SpinGuard<'_, T> {
    fn deref_mut(&mut self) -> &mut T {
        // SAFETY: the lock is held and the guard is borrowed uniquely.
        unsafe { &mut *self.parent.data.get() }
    }
}
impl<T> Drop for SpinGuard<'_, T> {
    fn drop(&mut self) {
        // SAFETY: this thread holds the lock; `old` is what the acquire returned.
        unsafe { sys::lock_release(self.parent.lock.get(), self.old) };
    }
}
