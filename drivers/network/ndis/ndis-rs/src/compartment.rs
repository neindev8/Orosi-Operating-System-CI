//! Which network compartment a thread, a process or a job is in.
//!
//! Compartments are undocumented. The user-mode sibling `SetCurrentThreadCompartmentId` is
//! published only as "reserved for future use. Do not use this function", and these kernel calls
//! appear publicly nowhere but crash-dump frames. Their shapes were read off ndis.sys
//! 10.0.26100.10251: each getter RETURNS the id, it does not write it through a pointer.
//!
//! netio.sys imports the thread getter and setter; tcpip.sys also imports the process getter.
//!
//! WHAT THIS SYSTEM HONESTLY HAS: exactly one compartment. Nothing here creates a second one, and
//! no part of the stack routes by compartment. So every thread, process and job is in the default
//! compartment, and that is what the getters say. The setter is where honesty costs something: a
//! request to move into a compartment that does not exist is REFUSED. Reporting success would be
//! the dangerous answer - a caller would then believe its traffic is isolated when nothing
//! isolates it, and it would never find out from us.

use crate::{NDIS_STATUS_NOT_SUPPORTED, NDIS_STATUS_SUCCESS};

/// COMPARTMENT_ID meaning "no compartment named": not a compartment anything can be in.
pub const UNSPECIFIED_COMPARTMENT_ID: u32 = 0;
/// The one compartment this system has.
pub const DEFAULT_COMPARTMENT_ID: u32 = 1;

/// The compartment every thread, process and job is in, because there is only one.
pub const fn current_id() -> u32 {
    DEFAULT_COMPARTMENT_ID
}

/// Whether a request to move into `requested` can be honoured.
///
/// Only the compartment that exists can be "moved" into, which is not a move at all. Everything
/// else, UNSPECIFIED included, is refused. The status is ours rather than measured: Windows's
/// refusal code for an absent compartment has not been read off a running system, so this is the
/// interim answer and a measurement may replace it.
pub const fn set_verdict(requested: u32) -> i32 {
    if requested == DEFAULT_COMPARTMENT_ID {
        NDIS_STATUS_SUCCESS
    } else {
        NDIS_STATUS_NOT_SUPPORTED
    }
}

/// How the C getters answer.
#[no_mangle]
pub extern "C" fn NdisRsCompartmentCurrentId() -> u32 {
    current_id()
}

/// How the C setter decides. The C assigns nothing unless this returns success, which is what
/// keeps a refused request from moving a thread anywhere.
#[no_mangle]
pub extern "C" fn NdisRsCompartmentSetVerdict(requested: u32) -> i32 {
    set_verdict(requested)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_thread_is_in_the_one_compartment() {
        assert_eq!(current_id(), DEFAULT_COMPARTMENT_ID);
    }

    /// Answering UNSPECIFIED would tell netio.sys we do not know where a thread belongs, which is
    /// a different and worse claim than "the default one".
    #[test]
    fn the_answer_is_never_unspecified() {
        assert_ne!(current_id(), UNSPECIFIED_COMPARTMENT_ID);
    }

    #[test]
    fn asking_for_the_compartment_you_are_in_succeeds() {
        assert_eq!(set_verdict(DEFAULT_COMPARTMENT_ID), NDIS_STATUS_SUCCESS);
    }

    #[test]
    fn the_unspecified_compartment_is_not_a_destination() {
        assert_ne!(set_verdict(UNSPECIFIED_COMPARTMENT_ID), NDIS_STATUS_SUCCESS);
    }

    /// The whole point: nothing but the one compartment may be entered, so nobody can be told it
    /// was isolated into a compartment that was never created.
    #[test]
    fn no_absent_compartment_can_be_entered() {
        for requested in 0u32..=64 {
            if requested == DEFAULT_COMPARTMENT_ID {
                continue;
            }
            assert_eq!(set_verdict(requested), NDIS_STATUS_NOT_SUPPORTED);
        }
        assert_eq!(set_verdict(u32::MAX), NDIS_STATUS_NOT_SUPPORTED);
    }

    #[test]
    fn the_ffi_entry_points_agree_with_the_policy() {
        assert_eq!(NdisRsCompartmentCurrentId(), current_id());
        assert_eq!(NdisRsCompartmentSetVerdict(1), NDIS_STATUS_SUCCESS);
        assert_eq!(NdisRsCompartmentSetVerdict(2), set_verdict(2));
    }
}
