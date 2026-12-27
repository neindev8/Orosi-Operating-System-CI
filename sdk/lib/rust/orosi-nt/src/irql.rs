// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 Leeway Open Software
//! IRQL tokens: the level a piece of code runs at, as a type.
//!
//! An [`Irql<L>`] value is a zero-sized proof that the caller runs at level `L`. Functions that must
//! not run above APC_LEVEL (paged pool, waits) ask for `&Irql<L>` with `L: AtMostApc`; a spin lock
//! guard offers only an `Irql<Dispatch>`, so inside the lock a paged allocation does not type-check.
//! The token is created either from the driver's contract (`assume`, unsafe) or from the live level
//! (`current`, which checks `KeGetCurrentIrql`).

use core::marker::PhantomData;

use crate::sys;

mod sealed {
    pub trait Sealed {}
}

/// An IRQL the crate knows.
pub trait Level: sealed::Sealed {
    /// The `KIRQL` value.
    const VALUE: u8;
}
/// Levels at which paged pool may be touched and waits are allowed (PASSIVE_LEVEL, APC_LEVEL).
pub trait AtMostApc: Level {}
/// Levels at which nonpaged pool and spin locks may be used (up to DISPATCH_LEVEL).
pub trait AtMostDispatch: Level {}

/// PASSIVE_LEVEL (0).
pub struct Passive;
/// APC_LEVEL (1).
pub struct Apc;
/// DISPATCH_LEVEL (2).
pub struct Dispatch;

impl sealed::Sealed for Passive {}
impl sealed::Sealed for Apc {}
impl sealed::Sealed for Dispatch {}
impl Level for Passive {
    const VALUE: u8 = 0;
}
impl Level for Apc {
    const VALUE: u8 = 1;
}
impl Level for Dispatch {
    const VALUE: u8 = 2;
}
impl AtMostApc for Passive {}
impl AtMostApc for Apc {}
impl AtMostDispatch for Passive {}
impl AtMostDispatch for Apc {}
impl AtMostDispatch for Dispatch {}

/// Proof that the caller runs at IRQL `L`. Not `Send`, not `Sync`, not `Clone`: it belongs to the
/// thread that holds it and cannot be duplicated, so a borrow of it can stand for "no level change".
pub struct Irql<L: Level> {
    _level: PhantomData<*mut L>,
}

impl<L: Level> Irql<L> {
    /// Takes the level from the caller's contract (a dispatch routine at PASSIVE_LEVEL, a DPC at
    /// DISPATCH_LEVEL).
    ///
    /// # Safety
    /// The code that holds the token must really run at level `L` for as long as the token lives.
    pub const unsafe fn assume() -> Self {
        Irql { _level: PhantomData }
    }

    /// Takes the level from `KeGetCurrentIrql`: `Some` only when the current level is exactly `L`.
    pub fn current() -> Option<Self> {
        if sys::current_irql() == L::VALUE {
            // SAFETY: the level was just read and equals `L`; the token is tied to this thread.
            Some(unsafe { Self::assume() })
        } else {
            None
        }
    }

    /// The level as a number.
    pub const fn level(&self) -> u8 {
        L::VALUE
    }
}

impl Irql<Passive> {
    /// PASSIVE_LEVEL is also APC_LEVEL-safe: a `Passive` token can be lent where `AtMostApc` is asked,
    /// no conversion needed. This is the entry point for a dispatch routine that checks its level.
    pub fn current_passive() -> Option<Self> {
        Self::current()
    }
}

/// The current IRQL as a number (`KeGetCurrentIrql`). For assertions and tests; code decides with tokens.
pub fn current_level() -> u8 {
    sys::current_irql()
}
