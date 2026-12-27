// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! Host unit tests against the model in `sys::host`. Each test runs on its own thread, and the model
//! keeps pool, IRQL and lock state per thread, so the tests do not disturb each other.

#![allow(clippy::unwrap_used, clippy::expect_used, clippy::indexing_slicing)]

use core::sync::atomic::{AtomicIsize, AtomicUsize, Ordering};

use crate::irql::{Apc, Dispatch, Irql, Passive};
use crate::pool::{paged_leaked, PoolBudget};
use crate::sys::host as model;
use crate::{AllocError, NonPagedBox, ObjRef, PagedBox, PoolArc, SpinLock, Tag};

const T: Tag = Tag::new(*b"OnTs");

fn passive() -> Irql<Passive> {
    model::set_irql(0);
    Irql::<Passive>::current().expect("passive")
}

#[test]
fn tag_is_read_in_order() {
    assert_eq!(T.value(), 0x7354_6e4f);
}

#[test]
fn boxes_allocate_and_free() {
    let p = passive();
    {
        let a = NonPagedBox::try_new(&p, T, None, 7u32).unwrap();
        let b = PagedBox::try_new(&p, T, None, [1u8, 2, 3, 4]).unwrap();
        let b = (b, &p);
        assert_eq!(*a, 7);
        assert_eq!(b.0.get(b.1)[2], 3);
        assert_eq!(model::live_blocks(), 2);
    }
    assert_eq!(model::live_blocks(), 0);
}

#[test]
fn pool_exhaustion_is_an_error_not_an_abort() {
    let p = passive();
    model::fail_next_alloc();
    assert!(matches!(NonPagedBox::try_new(&p, T, None, 1u64), Err(AllocError)));
    assert_eq!(model::live_blocks(), 0);
}

#[test]
fn budget_bounds_and_is_returned() {
    let p = passive();
    let budget = PoolBudget::new(16);
    let a = NonPagedBox::try_new(&p, T, Some(&budget), [0u8; 8]).unwrap();
    let b = NonPagedBox::try_new(&p, T, Some(&budget), [0u8; 8]).unwrap();
    assert_eq!(budget.used(), 16);
    assert!(NonPagedBox::try_new(&p, T, Some(&budget), 0u8).is_err());
    drop(a);
    assert_eq!(budget.used(), 8);
    let c = NonPagedBox::try_new(&p, T, Some(&budget), [0u8; 8]).unwrap();
    drop((b, c));
    assert_eq!(budget.used(), 0);
}

#[test]
fn a_failed_pool_call_gives_the_budget_back() {
    let p = passive();
    let budget = PoolBudget::new(64);
    model::fail_next_alloc();
    assert!(NonPagedBox::try_new(&p, T, Some(&budget), [0u8; 8]).is_err());
    assert_eq!(budget.used(), 0);
}

#[test]
fn drop_runs_for_the_value() {
    static DROPS: AtomicUsize = AtomicUsize::new(0);
    struct D(#[allow(dead_code)] u8);
    impl Drop for D {
        fn drop(&mut self) {
            DROPS.fetch_add(1, Ordering::SeqCst);
        }
    }
    let p = passive();
    drop(NonPagedBox::try_new(&p, T, None, D(0)).unwrap());
    assert_eq!(DROPS.load(Ordering::SeqCst), 1);
}

#[test]
fn lock_raises_and_restores_the_level() {
    let mut p = passive();
    let lock = SpinLock::new(5u32);
    {
        let mut g = lock.lock(&mut p);
        assert_eq!(model::current_irql_for_test(), 2);
        *g += 1;
        // a token for code in the lock: nonpaged allocation type-checks here
        let b = NonPagedBox::try_new(g.irql(), T, None, 1u8).unwrap();
        assert_eq!(*b, 1);
    }
    assert_eq!(model::current_irql_for_test(), 0);
    assert_eq!(*lock.lock(&mut p), 6);
}

#[test]
fn lock_taken_at_dispatch_restores_dispatch() {
    model::set_irql(2);
    let mut d = Irql::<Dispatch>::current().unwrap();
    let lock = SpinLock::new(());
    drop(lock.lock(&mut d));
    assert_eq!(model::current_irql_for_test(), 2);
}

#[test]
fn paged_drop_at_dispatch_touches_nothing() {
    static DROPS: AtomicUsize = AtomicUsize::new(0);
    struct D(#[allow(dead_code)] u32);
    impl Drop for D {
        fn drop(&mut self) {
            DROPS.fetch_add(1, Ordering::SeqCst);
        }
    }
    let p = passive();
    let budget = PoolBudget::new(64);
    let b = PagedBox::try_new(&p, T, Some(&budget), D(1)).unwrap();
    let before = paged_leaked();
    model::set_irql(2);
    drop(b);
    model::set_irql(0);
    assert_eq!(paged_leaked(), before + 1, "kept and counted");
    assert_eq!(DROPS.load(Ordering::SeqCst), 0, "no destructor on paged memory at DISPATCH");
    assert_eq!(budget.used(), 4, "the charge stays with the kept block");
    assert_eq!(model::paged_at_high(), 0);
}

#[test]
fn paged_drop_at_passive_runs_the_destructor() {
    static DROPS: AtomicUsize = AtomicUsize::new(0);
    struct D(#[allow(dead_code)] u32);
    impl Drop for D {
        fn drop(&mut self) {
            DROPS.fetch_add(1, Ordering::SeqCst);
        }
    }
    let p = passive();
    drop(PagedBox::try_new(&p, T, None, D(1)).unwrap());
    assert_eq!(DROPS.load(Ordering::SeqCst), 1);
}

#[test]
fn irql_token_checks_the_live_level() {
    model::set_irql(1);
    assert!(Irql::<Passive>::current().is_none());
    assert!(Irql::<Apc>::current().is_some());
    model::set_irql(0);
}

#[test]
fn pool_arc_counts_and_destroys_once() {
    static BUDGET: PoolBudget = PoolBudget::new(1024);
    static DROPS: AtomicUsize = AtomicUsize::new(0);
    struct D(u32);
    impl Drop for D {
        fn drop(&mut self) {
            DROPS.fetch_add(1, Ordering::SeqCst);
        }
    }
    let p = passive();
    let a = PoolArc::try_new(&p, T, Some(&BUDGET), D(9)).unwrap();
    let b = a.try_clone().unwrap();
    assert_eq!(a.strong_count(), 2);
    assert!(a.ptr_eq(&b));
    assert_eq!(b.0, 9);
    assert!(BUDGET.used() > 0);
    drop(a);
    assert_eq!(DROPS.load(Ordering::SeqCst), 0);
    drop(b);
    assert_eq!(DROPS.load(Ordering::SeqCst), 1);
    assert_eq!(BUDGET.used(), 0);
    assert_eq!(model::live_blocks(), 0);
}

#[test]
fn obj_ref_follows_the_object_count() {
    let obj = AtomicIsize::new(1);
    let ptr = &obj as *const AtomicIsize as *mut core::ffi::c_void;
    // SAFETY: `obj` stands in for a referenceable object and outlives the references.
    let r = unsafe { ObjRef::new_referencing(ptr) }.unwrap();
    assert_eq!(obj.load(Ordering::SeqCst), 2);
    let r2 = r.clone();
    assert_eq!(obj.load(Ordering::SeqCst), 3);
    drop(r);
    drop(r2);
    assert_eq!(obj.load(Ordering::SeqCst), 1);
}
