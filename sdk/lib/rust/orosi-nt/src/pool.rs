// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! Typed pool memory: fallible, tagged, optionally budgeted.
//!
//! `NonPagedBox<T>` lives in `NonPagedPoolNx` (usable up to DISPATCH_LEVEL); `PagedBox<T>` lives in
//! `PagedPool` and can be created only with a token of level APC or lower. Allocation never aborts:
//! a null pool pointer or a spent budget is `Err(AllocError)`. A [`PoolBudget`] bounds the pool one
//! component may hold, charged per allocation and released on drop, so a flood of requests cannot
//! take all memory (the limit lives here, not in each caller).

use core::marker::PhantomData;
use core::mem::{align_of, size_of};
use core::ops::{Deref, DerefMut};
use core::ptr::NonNull;
use core::sync::atomic::{AtomicUsize, Ordering};

use crate::irql::{AtMostApc, AtMostDispatch, Irql};
use crate::sys;

const PAGED_POOL: u32 = 1;
const NON_PAGED_POOL_NX: u32 = 512;

/// Alignment the pool guarantees: 16 bytes on amd64, 8 on i386.
#[cfg(target_pointer_width = "64")]
pub const POOL_ALIGN: usize = 16;
/// Alignment the pool guarantees: 16 bytes on amd64, 8 on i386.
#[cfg(not(target_pointer_width = "64"))]
pub const POOL_ALIGN: usize = 8;

/// A pool tag: four ASCII bytes, shown by the debugger in reading order.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Tag(u32);

impl Tag {
    /// `Tag::new(*b"NrXx")`.
    pub const fn new(chars: [u8; 4]) -> Tag {
        Tag(u32::from_le_bytes(chars))
    }
    /// The `ULONG` the pool routines take.
    pub const fn value(self) -> u32 {
        self.0
    }
}

/// The pool did not give the memory, or the component budget is spent.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct AllocError;

/// A limit on the pool bytes one component holds.
pub struct PoolBudget {
    limit: usize,
    used: AtomicUsize,
}

impl PoolBudget {
    /// A budget of `limit` bytes.
    pub const fn new(limit: usize) -> PoolBudget {
        PoolBudget { limit, used: AtomicUsize::new(0) }
    }
    /// Bytes charged now.
    pub fn used(&self) -> usize {
        self.used.load(Ordering::Acquire)
    }
    /// The limit in bytes.
    pub const fn limit(&self) -> usize {
        self.limit
    }
    pub(crate) fn charge(&self, bytes: usize) -> bool {
        let limit = self.limit;
        self.used
            .fetch_update(Ordering::AcqRel, Ordering::Acquire, |u| u.checked_add(bytes).filter(|v| *v <= limit))
            .is_ok()
    }
    pub(crate) fn release(&self, bytes: usize) {
        let _ = self
            .used
            .fetch_update(Ordering::AcqRel, Ordering::Acquire, |u| Some(u.saturating_sub(bytes)));
    }
}

/// Compile-time rule: the type has a size and needs no more alignment than the pool gives.
pub(crate) struct Fits<T>(PhantomData<T>);
impl<T> Fits<T> {
    pub(crate) const OK: () = assert!(size_of::<T>() > 0 && align_of::<T>() <= POOL_ALIGN);
}

/// Allocates and fills one `T`. Returns the pointer; the caller owns the pool block and the charge.
///
/// # Safety
/// `pool_type` must be allowed at the current IRQL (the callers' tokens say so).
pub(crate) unsafe fn alloc_value<T>(
    pool_type: u32,
    tag: Tag,
    budget: Option<&PoolBudget>,
    value: T,
) -> Result<NonNull<T>, AllocError> {
    let () = Fits::<T>::OK;
    let bytes = size_of::<T>();
    if let Some(b) = budget {
        if !b.charge(bytes) {
            return Err(AllocError);
        }
    }
    // SAFETY: by the caller's contract.
    let raw = unsafe { sys::pool_alloc(pool_type, bytes, tag.value()) } as *mut T;
    match NonNull::new(raw) {
        Some(p) => {
            // SAFETY: fresh block of `size_of::<T>()` bytes, aligned for T (`Fits`).
            unsafe { p.as_ptr().write(value) };
            Ok(p)
        }
        None => {
            if let Some(b) = budget {
                b.release(bytes);
            }
            Err(AllocError)
        }
    }
}

macro_rules! pool_box {
    ($(#[$m:meta])* $name:ident, $pool:expr, $bound:ident, $free:expr) => {
        $(#[$m])*
        pub struct $name<'b, T> {
            ptr: NonNull<T>,
            tag: Tag,
            budget: Option<&'b PoolBudget>,
        }

        impl<'b, T> $name<'b, T> {
            /// Allocates a block and moves `value` into it; `Err` when the pool or the budget is spent.
            pub fn try_new<L: $bound>(
                _irql: &Irql<L>,
                tag: Tag,
                budget: Option<&'b PoolBudget>,
                value: T,
            ) -> Result<Self, AllocError> {
                // SAFETY: the token proves an IRQL at which this pool type may be allocated.
                let ptr = unsafe { alloc_value($pool, tag, budget, value) }?;
                Ok(Self { ptr, tag, budget })
            }
            /// The raw pointer, still owned by the box.
            pub fn as_ptr(&self) -> *mut T {
                self.ptr.as_ptr()
            }
        }

        // SAFETY: the box owns its `T`.
        unsafe impl<T: Send> Send for $name<'_, T> {}
        // SAFETY: shared access to the box is shared access to `T`.
        unsafe impl<T: Sync> Sync for $name<'_, T> {}

        impl<T> Drop for $name<'_, T> {
            fn drop(&mut self) {
                let release: fn(&mut Self) -> bool = $free;
                if release(self) {
                    if let Some(b) = self.budget {
                        b.release(size_of::<T>());
                    }
                }
            }
        }
    };
}

pool_box!(
    /// One `T` in `NonPagedPoolNx`.
    NonPagedBox, NON_PAGED_POOL_NX, AtMostDispatch,
    |b| {
        // SAFETY: the block holds an initialized T that this box owns; it came from `pool_alloc` with
        // this tag and is freed once (Drop).
        unsafe {
            core::ptr::drop_in_place(b.ptr.as_ptr());
            sys::pool_free(b.ptr.as_ptr() as *mut u8, b.tag.value());
        }
        true
    }
);

impl<T> Deref for NonPagedBox<'_, T> {
    type Target = T;
    fn deref(&self) -> &T {
        // SAFETY: `ptr` is a live, initialized block owned by this box; nonpaged memory is always resident.
        unsafe { self.ptr.as_ref() }
    }
}
impl<T> DerefMut for NonPagedBox<'_, T> {
    fn deref_mut(&mut self) -> &mut T {
        // SAFETY: unique access through `&mut self`.
        unsafe { self.ptr.as_mut() }
    }
}

static PAGED_LEAKED: AtomicUsize = AtomicUsize::new(0);

/// Paged blocks that were dropped above APC_LEVEL and therefore kept (a paged free there is a bug
/// check). Zero in a correct driver; a test asserts it.
pub fn paged_leaked() -> usize {
    PAGED_LEAKED.load(Ordering::Relaxed)
}

pool_box!(
    /// One `T` in `PagedPool`. Needs an APC-or-lower token to be created. Freeing above APC_LEVEL is
    /// not allowed; such a drop keeps the block and counts it in [`paged_leaked`] instead of corrupting.
    PagedBox, PAGED_POOL, AtMostApc,
    |b| {
        // The check comes first: above APC_LEVEL the block may be paged out, so neither the value's
        // destructor nor the free may touch it. The block and the budget charge are kept.
        if sys::current_irql() > 1 {
            PAGED_LEAKED.fetch_add(1, Ordering::Relaxed);
            false
        } else {
            // SAFETY: at an IRQL where paged pool may be touched; the block holds an initialized T that
            // this box owns, came from `pool_alloc` with this tag and is freed once.
            unsafe {
                core::ptr::drop_in_place(b.ptr.as_ptr());
                sys::pool_free(b.ptr.as_ptr() as *mut u8, b.tag.value());
            }
            true
        }
    }
);

impl<T> PagedBox<'_, T> {
    /// Shared access to the value. Reading paged memory needs a token of level APC or lower, so a
    /// `PagedBox` held inside a spin lock or a DPC cannot be read there.
    pub fn get<L: AtMostApc>(&self, _irql: &Irql<L>) -> &T {
        // SAFETY: `ptr` is a live, initialized block owned by this box; the token proves the level.
        unsafe { self.ptr.as_ref() }
    }
    /// Unique access to the value, under the same level rule as [`PagedBox::get`].
    pub fn get_mut<L: AtMostApc>(&mut self, _irql: &Irql<L>) -> &mut T {
        // SAFETY: unique access through `&mut self`; the token proves the level.
        unsafe { self.ptr.as_mut() }
    }
}
