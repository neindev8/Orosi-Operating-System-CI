// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! Reference counting: `PoolArc<T>` for the crate's own objects, `ObjRef` for Ob-managed kernel objects.
//!
//! Destruction is deterministic: the last `PoolArc` drops the value and frees the pool block at the
//! point the last handle goes away, at any IRQL up to DISPATCH_LEVEL (the block is nonpaged).

use core::ffi::c_void;
use core::mem::size_of;
use core::ops::Deref;
use core::ptr::NonNull;
use core::sync::atomic::{fence, AtomicUsize, Ordering};

use crate::irql::{AtMostDispatch, Irql};
use crate::pool::{alloc_value, AllocError, PoolBudget, Tag};
use crate::sys;

const NON_PAGED_POOL_NX: u32 = 512;

struct Inner<T> {
    count: AtomicUsize,
    tag: Tag,
    budget: Option<&'static PoolBudget>,
    value: T,
}

/// A shared, nonpaged, counted `T`. No weak references and no interior mutation through the handle.
pub struct PoolArc<T> {
    ptr: NonNull<Inner<T>>,
}

impl<T> PoolArc<T> {
    /// Allocates the counted block (count 1) and moves `value` into it.
    pub fn try_new<L: AtMostDispatch>(
        _irql: &Irql<L>,
        tag: Tag,
        budget: Option<&'static PoolBudget>,
        value: T,
    ) -> Result<Self, AllocError> {
        let inner = Inner { count: AtomicUsize::new(1), tag, budget, value };
        // SAFETY: the token proves an IRQL at which nonpaged pool may be allocated.
        let ptr = unsafe { alloc_value(NON_PAGED_POOL_NX, tag, budget, inner) }?;
        Ok(PoolArc { ptr })
    }

    fn inner(&self) -> &Inner<T> {
        // SAFETY: the block lives while this handle exists.
        unsafe { self.ptr.as_ref() }
    }

    /// Another handle to the same value; `None` only if the count would overflow.
    pub fn try_clone(&self) -> Option<Self> {
        self.inner()
            .count
            .fetch_update(Ordering::Relaxed, Ordering::Relaxed, |c| c.checked_add(1))
            .ok()?;
        Some(PoolArc { ptr: self.ptr })
    }

    /// Handles alive now.
    pub fn strong_count(&self) -> usize {
        self.inner().count.load(Ordering::Acquire)
    }

    /// Whether both handles name the same block.
    pub fn ptr_eq(&self, other: &Self) -> bool {
        self.ptr == other.ptr
    }
}

impl<T> Deref for PoolArc<T> {
    type Target = T;
    fn deref(&self) -> &T {
        &self.inner().value
    }
}

// SAFETY: like `Arc`: handles on several threads share `&T` and the last one drops `T`.
unsafe impl<T: Send + Sync> Send for PoolArc<T> {}
// SAFETY: as above.
unsafe impl<T: Send + Sync> Sync for PoolArc<T> {}

impl<T> Drop for PoolArc<T> {
    fn drop(&mut self) {
        if self.inner().count.fetch_sub(1, Ordering::Release) != 1 {
            return;
        }
        fence(Ordering::Acquire);
        let (tag, budget) = (self.inner().tag, self.inner().budget);
        // SAFETY: the count reached zero, so this handle is the last user of the block.
        unsafe {
            core::ptr::drop_in_place(self.ptr.as_ptr());
            sys::pool_free(self.ptr.as_ptr() as *mut u8, tag.value());
        }
        if let Some(b) = budget {
            b.release(size_of::<Inner<T>>());
        }
    }
}

/// One counted reference to a kernel object managed by the Object Manager (`ObfDereferenceObject` on drop).
pub struct ObjRef {
    ptr: NonNull<c_void>,
}

impl ObjRef {
    /// Takes ownership of a reference the caller already holds (for example from `ObReferenceObjectByHandle`).
    ///
    /// # Safety
    /// `ptr` is a live object body and the caller owns one reference that this value now owns.
    pub unsafe fn from_referenced(ptr: *mut c_void) -> Option<Self> {
        NonNull::new(ptr).map(|ptr| ObjRef { ptr })
    }

    /// Adds a reference to `ptr` and owns it.
    ///
    /// # Safety
    /// `ptr` is a live object body; call at most DISPATCH_LEVEL.
    pub unsafe fn new_referencing(ptr: *mut c_void) -> Option<Self> {
        let p = NonNull::new(ptr)?;
        // SAFETY: by the caller's contract.
        unsafe { sys::object_reference(p.as_ptr()) };
        Some(ObjRef { ptr: p })
    }

    /// The object body pointer; the reference stays owned by `self`.
    pub fn as_ptr(&self) -> *mut c_void {
        self.ptr.as_ptr()
    }

    /// Gives the reference back to the caller without releasing it.
    pub fn into_raw(self) -> *mut c_void {
        let p = self.ptr.as_ptr();
        core::mem::forget(self);
        p
    }
}

impl Clone for ObjRef {
    fn clone(&self) -> Self {
        // SAFETY: `self` holds a reference, so the object is alive and may gain another.
        unsafe { sys::object_reference(self.ptr.as_ptr()) };
        ObjRef { ptr: self.ptr }
    }
}

impl Drop for ObjRef {
    fn drop(&mut self) {
        // SAFETY: this value owns one reference.
        unsafe { sys::object_dereference(self.ptr.as_ptr()) };
    }
}
