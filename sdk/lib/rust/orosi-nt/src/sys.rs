// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! The only module that names ntoskrnl and HAL routines. Calling conventions per architecture:
//! ntoskrnl `Ex*` are stdcall (C on amd64), `Obf*` and the HAL `Kf*` spin lock routines are fastcall
//! on i386, `KeGetCurrentIrql` is stdcall. `extern "system"` is stdcall on i386 and the one amd64
//! convention elsewhere. The `host` feature swaps the whole module for a model used by unit tests.

#[cfg(not(feature = "host"))]
pub use real::*;

#[cfg(feature = "host")]
pub use host::*;

#[cfg(not(feature = "host"))]
mod real {
    use core::ffi::c_void;

    extern "system" {
        fn ExAllocatePoolWithTag(pool_type: u32, bytes: usize, tag: u32) -> *mut c_void;
        fn ExFreePoolWithTag(p: *mut c_void, tag: u32);
        fn KeGetCurrentIrql() -> u8;
    }
    #[cfg(target_arch = "x86")]
    extern "fastcall" {
        fn KfAcquireSpinLock(lock: *mut usize) -> u8;
        fn KfReleaseSpinLock(lock: *mut usize, old_irql: u8);
        fn ObfReferenceObject(object: *mut c_void) -> isize;
        fn ObfDereferenceObject(object: *mut c_void) -> isize;
    }
    #[cfg(not(target_arch = "x86"))]
    extern "system" {
        fn KfAcquireSpinLock(lock: *mut usize) -> u8;
        fn KfReleaseSpinLock(lock: *mut usize, old_irql: u8);
        fn ObfReferenceObject(object: *mut c_void) -> isize;
        fn ObfDereferenceObject(object: *mut c_void) -> isize;
    }

    /// # Safety
    /// Pool rules of `ExAllocatePoolWithTag` for `pool_type` at the current IRQL.
    pub unsafe fn pool_alloc(pool_type: u32, bytes: usize, tag: u32) -> *mut u8 {
        // SAFETY: forwarded; the caller holds the IRQL contract.
        unsafe { ExAllocatePoolWithTag(pool_type, bytes, tag) as *mut u8 }
    }
    /// # Safety
    /// `p` came from `pool_alloc` with the same `tag` and is freed once.
    pub unsafe fn pool_free(p: *mut u8, tag: u32) {
        // SAFETY: forwarded.
        unsafe { ExFreePoolWithTag(p as *mut c_void, tag) }
    }
    pub fn current_irql() -> u8 {
        // SAFETY: no arguments, callable at any IRQL.
        unsafe { KeGetCurrentIrql() }
    }
    /// # Safety
    /// `lock` points to an initialized `KSPIN_LOCK` in nonpaged memory; call at most DISPATCH_LEVEL.
    pub unsafe fn lock_acquire(lock: *mut usize) -> u8 {
        // SAFETY: forwarded.
        unsafe { KfAcquireSpinLock(lock) }
    }
    /// # Safety
    /// The lock is held by this thread; `old` is the value `lock_acquire` returned.
    pub unsafe fn lock_release(lock: *mut usize, old: u8) {
        // SAFETY: forwarded.
        unsafe { KfReleaseSpinLock(lock, old) }
    }
    /// # Safety
    /// `object` is a live referenceable kernel object; call at most DISPATCH_LEVEL.
    pub unsafe fn object_reference(object: *mut core::ffi::c_void) {
        // SAFETY: forwarded.
        unsafe { ObfReferenceObject(object) };
    }
    /// # Safety
    /// The caller owns one reference of `object`; call at most DISPATCH_LEVEL.
    pub unsafe fn object_dereference(object: *mut core::ffi::c_void) {
        // SAFETY: forwarded.
        unsafe { ObfDereferenceObject(object) };
    }
}

#[cfg(feature = "host")]
#[allow(dead_code)]
pub mod host {
    //! Model of the kernel for unit tests: pool with leak counters, an IRQL per thread, lock state.
    extern crate std;
    use core::cell::Cell;
    use core::ffi::c_void;
    use core::sync::atomic::{AtomicIsize, Ordering};
    use std::alloc::{alloc, dealloc, Layout};

    std::thread_local! {
        static IRQL: Cell<u8> = const { Cell::new(0) };
        static LIVE: Cell<isize> = const { Cell::new(0) };
        static FAIL_NEXT: Cell<bool> = const { Cell::new(false) };
        static PAGED_AT_HIGH: Cell<usize> = const { Cell::new(0) };
    }
    const HEADER: usize = 32;

    /// Sets the model IRQL of this thread.
    pub fn set_irql(v: u8) {
        IRQL.with(|c| c.set(v));
    }
    /// Pool blocks allocated and not freed on this thread.
    pub fn live_blocks() -> isize {
        LIVE.with(|c| c.get())
    }
    /// The next `pool_alloc` returns null (models pool exhaustion).
    pub fn fail_next_alloc() {
        FAIL_NEXT.with(|c| c.set(true));
    }
    /// Paged pool requests seen above APC_LEVEL (would be a bug check on a checked build).
    pub fn paged_at_high() -> usize {
        PAGED_AT_HIGH.with(|c| c.get())
    }

    /// # Safety
    /// Model; same contract as the real one.
    pub unsafe fn pool_alloc(pool_type: u32, bytes: usize, tag: u32) -> *mut u8 {
        if FAIL_NEXT.with(|c| c.replace(false)) {
            return core::ptr::null_mut();
        }
        if pool_type & 1 != 0 && IRQL.with(|c| c.get()) > 1 {
            PAGED_AT_HIGH.with(|c| c.set(c.get() + 1));
        }
        let total = bytes + HEADER;
        let Ok(layout) = Layout::from_size_align(total, 32) else { return core::ptr::null_mut() };
        // SAFETY: layout has non-zero size.
        let base = unsafe { alloc(layout) };
        if base.is_null() {
            return base;
        }
        // SAFETY: the header lies inside the block.
        unsafe {
            (base as *mut usize).write(total);
            (base.add(8) as *mut u32).write(tag);
            core::ptr::write_bytes(base.add(HEADER), 0, bytes);
        }
        LIVE.with(|c| c.set(c.get() + 1));
        // SAFETY: HEADER < total.
        unsafe { base.add(HEADER) }
    }
    /// # Safety
    /// Model; same contract as the real one.
    pub unsafe fn pool_free(p: *mut u8, tag: u32) {
        // SAFETY: p came from pool_alloc, the header precedes it.
        unsafe {
            let base = p.sub(HEADER);
            let total = (base as *const usize).read();
            assert_eq!((base.add(8) as *const u32).read(), tag, "pool tag mismatch");
            dealloc(base, Layout::from_size_align_unchecked(total, 32));
        }
        LIVE.with(|c| c.set(c.get() - 1));
    }
    pub fn current_irql() -> u8 {
        IRQL.with(|c| c.get())
    }
    /// The model level, for assertions in tests.
    pub fn current_irql_for_test() -> u8 {
        IRQL.with(|c| c.get())
    }
    /// # Safety
    /// Model.
    pub unsafe fn lock_acquire(lock: *mut usize) -> u8 {
        // SAFETY: the lock word is a live usize.
        unsafe {
            assert_eq!(lock.read(), 0, "spin lock already held (single thread model)");
            lock.write(1);
        }
        IRQL.with(|c| c.replace(2))
    }
    /// # Safety
    /// Model.
    pub unsafe fn lock_release(lock: *mut usize, old: u8) {
        // SAFETY: the lock word is a live usize.
        unsafe {
            assert_eq!(lock.read(), 1, "spin lock not held");
            lock.write(0);
        }
        IRQL.with(|c| c.set(old));
    }
    /// # Safety
    /// `object` points at an `AtomicIsize` reference count.
    pub unsafe fn object_reference(object: *mut c_void) {
        // SAFETY: by contract.
        unsafe { (*(object as *const AtomicIsize)).fetch_add(1, Ordering::SeqCst) };
    }
    /// # Safety
    /// `object` points at an `AtomicIsize` reference count.
    pub unsafe fn object_dereference(object: *mut c_void) {
        // SAFETY: by contract.
        unsafe { (*(object as *const AtomicIsize)).fetch_sub(1, Ordering::SeqCst) };
    }
}
