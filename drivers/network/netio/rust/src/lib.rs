// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! Rust in netio.sys: a self-test of the shared `orosi-nt` crate, run inside the real kernel.
//!
//! It changes nothing about networking. Its job is to prove, on every build, that the crate links into
//! a network driver on amd64 and i386, that pool, budget, IRQL and lock behave on the real ntoskrnl, and
//! that the panic-free build gate holds for code that uses them. `NetioRsSelfTest` returns 0 when all
//! checks pass, otherwise the number of the first check that failed.
#![cfg_attr(not(feature = "host"), no_std)]

mod timerwheel;

use core::sync::atomic::{AtomicUsize, Ordering};

use orosi_nt::irql::current_level;
use orosi_nt::{Dispatch, Irql, NonPagedBox, PagedBox, Passive, PoolArc, PoolBudget, SpinLock, Tag};

#[cfg(not(feature = "host"))]
extern "C" {
    /// Provided by netio.sys (netio_rs.c): raises the bug check for a Rust panic. Never returns.
    fn NetioRsFatalStop(reason: u32, file: *const u8, file_len: usize, line: u32) -> !;
}
#[cfg(not(feature = "host"))]
orosi_nt::kernel_panic_handler!(NetioRsFatalStop);

const TAG: Tag = Tag::new(*b"NrRs");
static BUDGET: PoolBudget = PoolBudget::new(64);
static ARC_BUDGET: PoolBudget = PoolBudget::new(256);
static DROPS: AtomicUsize = AtomicUsize::new(0);

struct Counted(#[allow(dead_code)] u32);
impl Drop for Counted {
    fn drop(&mut self) {
        DROPS.fetch_add(1, Ordering::SeqCst);
    }
}

fn run() -> u32 {
    let mut irql = match Irql::<Passive>::current() {
        Some(t) => t,
        None => return 1,
    };

    match NonPagedBox::try_new(&irql, TAG, None, [1u32, 2, 3, 4]) {
        Ok(b) if b[3] == 4 => {}
        _ => return 2,
    }
    match PagedBox::try_new(&irql, TAG, None, 0x1234_5678u32) {
        Ok(b) if *b.get(&irql) == 0x1234_5678 => {}
        _ => return 3,
    }

    // budget: two 32-byte boxes fit in 64, the third is refused, and the budget comes back on drop
    {
        let a = NonPagedBox::try_new(&irql, TAG, Some(&BUDGET), [0u8; 32]);
        let b = NonPagedBox::try_new(&irql, TAG, Some(&BUDGET), [0u8; 32]);
        if a.is_err() || b.is_err() {
            return 4;
        }
        if NonPagedBox::try_new(&irql, TAG, Some(&BUDGET), 0u8).is_ok() {
            return 5;
        }
    }
    if BUDGET.used() != 0 {
        return 6;
    }

    // spin lock: DISPATCH_LEVEL inside, the old level after; a nonpaged box inside the lock
    let lock = SpinLock::new(10u32);
    {
        let mut g = lock.lock(&mut irql);
        if current_level() != 2 {
            return 7;
        }
        *g += 1;
        if Irql::<Dispatch>::current().is_none() {
            return 8;
        }
        if NonPagedBox::try_new(g.irql(), TAG, None, 1u8).is_err() {
            return 9;
        }
    }
    if current_level() != 0 {
        return 10;
    }
    if *lock.lock(&mut irql) != 11 {
        return 11;
    }

    // counted object: value dropped once, when the last handle goes
    DROPS.store(0, Ordering::SeqCst);
    {
        let a = match PoolArc::try_new(&irql, TAG, Some(&ARC_BUDGET), Counted(7)) {
            Ok(a) => a,
            Err(_) => return 12,
        };
        let b = match a.try_clone() {
            Some(b) => b,
            None => return 13,
        };
        if a.strong_count() != 2 || !a.ptr_eq(&b) {
            return 14;
        }
        drop(a);
        if DROPS.load(Ordering::SeqCst) != 0 {
            return 15;
        }
    }
    if DROPS.load(Ordering::SeqCst) != 1 || ARC_BUDGET.used() != 0 {
        return 16;
    }
    0
}

/// Runs the checks at PASSIVE_LEVEL; 0 = all passed, else the first failed check.
#[no_mangle]
pub extern "C" fn NetioRsSelfTest() -> u32 {
    run()
}

#[cfg(all(test, feature = "host"))]
mod tests {
    #[test]
    fn self_test_passes_on_the_host_model() {
        assert_eq!(super::NetioRsSelfTest(), 0);
    }
}
