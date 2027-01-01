//! What `NdisIfUpdateInterface` answers.
//!
//! An interface provider calls it to report that an interface of its own has changed. The ABI was
//! read off ndis.sys 10.0.26100.10251: two arguments, a provider handle and a NET_IFINDEX, with no
//! NET_IF_INFORMATION argument - the caller reports a change, it does not hand over new values.
//!
//! Three answers, and the distinction between the last two is the point of this module. An index
//! nobody registered is NOT the same failure as an index that belongs to somebody else: answering
//! "not found" for another provider's interface would tell a caller it may claim that index, and
//! answering "invalid parameter" for an unknown one would hide a plain lookup miss. Windows keeps
//! them apart, so we keep them apart.

use crate::{
    NDIS_STATUS_INTERFACE_NOT_FOUND, NDIS_STATUS_INVALID_PARAMETER, NDIS_STATUS_SUCCESS,
};

/// What the interface list says about the index a provider asked to update.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Claim {
    /// No interface carries this index.
    NoSuchIndex,
    /// An interface carries it, and its provider is somebody else.
    OwnedByAnother,
    /// An interface carries it, and the caller registered it.
    OwnedByCaller,
}

/// The status an update of that index answers.
///
/// Success says the request was accepted, not that anything has been published: a second call with
/// an update already pending also succeeds on Windows, so acceptance is deliberately not a promise
/// about when a consumer sees it.
pub const fn verdict(claim: Claim) -> i32 {
    match claim {
        Claim::NoSuchIndex => NDIS_STATUS_INTERFACE_NOT_FOUND,
        Claim::OwnedByAnother => NDIS_STATUS_INVALID_PARAMETER,
        Claim::OwnedByCaller => NDIS_STATUS_SUCCESS,
    }
}

/// How 60ifprov.c asks, once it has walked the interface list under its lock.
///
/// `found` and `owned_by_caller` are the two facts the walk establishes. `owned_by_caller` is only
/// meaningful when `found` is non-zero; a caller that reports ownership of an interface that was
/// not found is answering about nothing, and gets the not-found status rather than success.
#[no_mangle]
pub extern "C" fn NdisRsIfUpdateVerdict(found: u8, owned_by_caller: u8) -> i32 {
    let claim = match (found != 0, owned_by_caller != 0) {
        (false, _) => Claim::NoSuchIndex,
        (true, false) => Claim::OwnedByAnother,
        (true, true) => Claim::OwnedByCaller,
    };
    verdict(claim)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_providers_own_interface_is_accepted() {
        assert_eq!(verdict(Claim::OwnedByCaller), NDIS_STATUS_SUCCESS);
    }

    #[test]
    fn an_index_nobody_registered_is_not_found() {
        assert_eq!(verdict(Claim::NoSuchIndex), 0xC023_002Bu32 as i32);
    }

    #[test]
    fn somebody_elses_interface_is_refused() {
        assert_eq!(verdict(Claim::OwnedByAnother), 0xC000_000Du32 as i32);
    }

    /// The whole reason this is a module and not an if-chain in the C: a caller must be able to
    /// tell "that index is free" from "that index is not yours".
    #[test]
    fn the_two_refusals_are_different_answers() {
        assert_ne!(verdict(Claim::NoSuchIndex), verdict(Claim::OwnedByAnother));
    }

    #[test]
    fn nothing_but_the_owner_succeeds() {
        for claim in [Claim::NoSuchIndex, Claim::OwnedByAnother] {
            assert_ne!(verdict(claim), NDIS_STATUS_SUCCESS);
        }
    }

    /// Ownership of an interface that was not found is a claim about nothing.
    #[test]
    fn owned_is_ignored_when_nothing_was_found() {
        assert_eq!(NdisRsIfUpdateVerdict(0, 1), 0xC023_002Bu32 as i32);
        assert_eq!(NdisRsIfUpdateVerdict(0, 0), 0xC023_002Bu32 as i32);
    }

    #[test]
    fn the_c_side_asks_with_any_non_zero() {
        assert_eq!(NdisRsIfUpdateVerdict(1, 1), NDIS_STATUS_SUCCESS);
        assert_eq!(NdisRsIfUpdateVerdict(0xFF, 0xFF), NDIS_STATUS_SUCCESS);
        assert_eq!(NdisRsIfUpdateVerdict(1, 0), 0xC000_000Du32 as i32);
    }
}
