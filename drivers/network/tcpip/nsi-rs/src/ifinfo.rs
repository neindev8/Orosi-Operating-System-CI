//! Writes of the NSI NDIS interface-information table (tcpip.sys).
//!
//! Win11 26100.1742 was measured for this (job j116, filed as
//! net/win11-26100-setifentry-adminstatus.txt). SetIfEntry reaches this table and changes one
//! thing: the administrative status. Everything else in the row it is handed is ignored, a
//! dwMtu of 1 included, and the value it stores is stored verbatim - 0, 3 and 7 are all kept and
//! all reported back, so there is no range check to copy. The adapter is not touched: after a
//! write of DOWN the interface is still operational, still connected and still addressed. It is
//! a recorded intention, not a device operation.
//!
//! What a write of any OTHER field of this row means was not measured, so this module refuses
//! one rather than inventing it. That is the whole of the decision here: the shape of the write
//! is checked, and what survives the check is stored as given. The C side (nsiprov.c) finds the
//! interface, fills the current row and applies the result.
//!
//! Rules:
//! * Only `NsiSetDefault` is a write; the key and the section must have the row's sizes.
//! * The only field a write may differ in is the administrative status - except the
//!   alias, which user mode rewrites on every read and which nothing here stores.
//! * That value is not range-checked, because Windows does not range-check it.
//!
//! `no_std`, no heap, panic-free by construction: no indexing that can fail, no
//! `unwrap`/`expect`/`assert!`.

use crate::{STATUS_INVALID_PARAMETER, STATUS_NOT_SUPPORTED, STATUS_SUCCESS};
use core::mem::size_of;

/// `NsiSetDefault`
pub const NSI_SET_DEFAULT: u32 = 0;
/// `IF_MAX_STRING_SIZE` + 1, in WCHARs
pub const COUNTED_STRING_CHARS: usize = 257;
/// `sizeof(GUID)`
pub const GUID_LENGTH: usize = 16;
/// `IF_MAX_PHYS_ADDRESS_LENGTH`
pub const PHYS_ADDRESS_LENGTH: usize = 32;
/// `sizeof(NET_LUID)`
pub const NET_LUID_SIZE: usize = 8;

/// `IF_COUNTED_STRING`: a length in bytes and the characters behind it.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct CountedString {
    pub length: u16,
    pub string: [u16; COUNTED_STRING_CHARS],
}

/// `IF_PHYSICAL_ADDRESS`
#[repr(C)]
#[derive(Clone, Copy)]
pub struct PhysicalAddress {
    pub length: u16,
    pub address: [u8; PHYS_ADDRESS_LENGTH],
}

/// The read-write section of an NSI NDIS interface row (`struct nsi_ndis_ifinfo_rw`).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct IfInfoRw {
    pub network_guid: [u8; GUID_LENGTH],
    pub admin_status: u32,
    pub alias: CountedString,
    pub phys_addr: PhysicalAddress,
    pub pad: u16,
    pub name2: CountedString,
    pub unk: u32,
}

/// The row is 1092 bytes and nothing else: 26100 refuses any other size for this table, so a
/// mismatch here would be a silently wrong write. A failed length makes this a compile error
/// rather than a runtime check.
const _ROW_IS_1092: [(); 1092] = [(); size_of::<IfInfoRw>()];

/// Whether two counted strings say the same thing.
///
/// Only the bytes the length covers are compared. The tail of the array is whatever the caller's
/// buffer happened to hold, and refusing a write over uninitialised padding would refuse writes
/// that mean no change at all.
fn same_string(a: &CountedString, b: &CountedString) -> bool {
    if a.length != b.length {
        return false;
    }
    /* A length is a count of bytes over an array of characters, so an odd one covers half a
     * character that no comparison below can reach. Nothing produces one today; saying so here
     * rather than relying on that keeps the function total. */
    if a.length % 2 != 0 {
        return false;
    }
    let chars = (a.length as usize) / 2;
    if chars > COUNTED_STRING_CHARS {
        return false;
    }
    let mut i = 0;
    while i < chars {
        match (a.string.get(i), b.string.get(i)) {
            (Some(x), Some(y)) if x == y => i += 1,
            _ => return false,
        }
    }
    true
}

/// Whether two network GUIDs are the same.
/* Comparing the two arrays with == reads well but compiles, on i686 at least, to a call to
 * memcmp, which a kernel crate with an allowed-externs list does not have. The loop says the
 * same thing in symbols the crate is allowed to reference on every target. */
fn same_guid(a: &[u8; GUID_LENGTH], b: &[u8; GUID_LENGTH]) -> bool {
    let mut i = 0;
    while i < GUID_LENGTH {
        match (a.get(i), b.get(i)) {
            (Some(x), Some(y)) if x == y => i += 1,
            _ => return false,
        }
    }
    true
}

/// Whether two physical addresses say the same thing, by the same reasoning.
fn same_phys(a: &PhysicalAddress, b: &PhysicalAddress) -> bool {
    if a.length != b.length {
        return false;
    }
    let used = a.length as usize;
    if used > PHYS_ADDRESS_LENGTH {
        return false;
    }
    let mut i = 0;
    while i < used {
        match (a.address.get(i), b.address.get(i)) {
            (Some(x), Some(y)) if x == y => i += 1,
            _ => return false,
        }
    }
    true
}

/// Whether the write changes anything other than the administrative status.
///
/// The alias is not compared, because an alias difference is not a change to anything: nothing
/// on this path stores an alias. It could not be compared in any case - nsi.dll replaces that
/// field from the registry on the way out of every read of this table (its nsi_overlay.c), so
/// no caller can produce a row that matches the one the provider holds.
///
/// `pad` is not compared either, for a plainer reason: it is structure padding, and a caller
/// who left it as their buffer found it means nothing by it.
fn only_admin_differs(current: &IfInfoRw, new: &IfInfoRw) -> bool {
    same_guid(&current.network_guid, &new.network_guid)
        && same_phys(&current.phys_addr, &new.phys_addr)
        && same_string(&current.name2, &new.name2)
        && current.unk == new.unk
}

/// Decide what a write of this row means.
///
/// Returns the administrative status to store through `admin_out`, or an error and no store.
/// `pad` is not compared: it is padding, and Windows does not carry a meaning in it.
pub fn ifinfo_set(
    action: u32,
    key_size: usize,
    rw_size: usize,
    current: &IfInfoRw,
    new: &IfInfoRw,
    admin_out: &mut u32,
) -> i32 {
    if action != NSI_SET_DEFAULT {
        return STATUS_NOT_SUPPORTED;
    }
    if key_size != NET_LUID_SIZE || rw_size != size_of::<IfInfoRw>() {
        return STATUS_INVALID_PARAMETER;
    }
    if !only_admin_differs(current, new) {
        /* Measured: SetIfEntry changes the administrative status and nothing else. What a write
         * of the alias, the physical address or the name would mean here was never measured, so
         * it is refused rather than guessed at. */
        return STATUS_NOT_SUPPORTED;
    }
    /* Stored as given. 0, 3 and 7 are not valid administrative statuses and Windows keeps them
     * all, so a range check here would refuse writes Windows accepts. */
    *admin_out = new.admin_status;
    STATUS_SUCCESS
}

/// Whether a write of this shape can be looked at at all.
///
/// The C side asks this before it touches the key or the section, so a wrong size is answered
/// without reading past a caller's buffer. [`ifinfo_set`] asks the same questions again on the
/// way in; they are cheap and the order of the two calls is the caller's business.
pub fn ifinfo_check_set(action: u32, key_size: usize, rw_size: usize) -> i32 {
    if action != NSI_SET_DEFAULT {
        return STATUS_NOT_SUPPORTED;
    }
    if key_size != NET_LUID_SIZE || rw_size != size_of::<IfInfoRw>() {
        return STATUS_INVALID_PARAMETER;
    }
    STATUS_SUCCESS
}

/// C entry point for the size and action check.
#[no_mangle]
pub extern "C" fn tcpip_nsi_ifinfo_check_set(action: u32, key_size: u32, rw_size: u32) -> i32 {
    ifinfo_check_set(action, key_size as usize, rw_size as usize)
}

/// C entry point. `current` and `new` are one row each; `admin_out` receives the value to store.
///
/// # Safety
/// The caller passes three non-null, correctly aligned pointers to objects of these types.
#[no_mangle]
pub unsafe extern "C" fn tcpip_nsi_ifinfo_set(
    action: u32,
    key_size: u32,
    rw_size: u32,
    current: *const IfInfoRw,
    new: *const IfInfoRw,
    admin_out: *mut u32,
) -> i32 {
    if current.is_null() || new.is_null() || admin_out.is_null() {
        return STATUS_INVALID_PARAMETER;
    }
    ifinfo_set(
        action,
        key_size as usize,
        rw_size as usize,
        &*current,
        &*new,
        &mut *admin_out,
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    fn counted(text: &[u16]) -> CountedString {
        let mut s = CountedString { length: 0, string: [0; COUNTED_STRING_CHARS] };
        let mut i = 0;
        while i < text.len() && i < COUNTED_STRING_CHARS {
            if let (Some(dst), Some(src)) = (s.string.get_mut(i), text.get(i)) {
                *dst = *src;
            }
            i += 1;
        }
        s.length = (i * 2) as u16;
        s
    }

    fn row() -> IfInfoRw {
        let mut phys = PhysicalAddress { length: 6, address: [0; PHYS_ADDRESS_LENGTH] };
        phys.address[..6].copy_from_slice(&[0x52, 0x54, 0, 0x12, 0x34, 0x56]);
        IfInfoRw {
            network_guid: [7; 16],
            admin_status: 1,
            alias: counted(&[b'E' as u16, b't' as u16, b'h' as u16]),
            phys_addr: phys,
            pad: 0,
            name2: counted(&[]),
            unk: 0,
        }
    }

    fn set(current: &IfInfoRw, new: &IfInfoRw) -> (i32, u32) {
        let mut admin = 0xDEAD_BEEF;
        let status = ifinfo_set(NSI_SET_DEFAULT, NET_LUID_SIZE, size_of::<IfInfoRw>(),
                                current, new, &mut admin);
        (status, admin)
    }

    #[test]
    fn down_is_stored() {
        let current = row();
        let mut new = current;
        new.admin_status = 2;
        assert_eq!(set(&current, &new), (STATUS_SUCCESS, 2));
    }

    #[test]
    fn a_value_that_is_not_a_status_is_stored_too() {
        /* Measured on 26100: 0, 3 and 7 all return success and all read back. */
        for value in [0u32, 3, 7] {
            let current = row();
            let mut new = current;
            new.admin_status = value;
            assert_eq!(set(&current, &new), (STATUS_SUCCESS, value));
        }
    }

    #[test]
    fn writing_the_same_status_is_still_a_write() {
        let current = row();
        let new = current;
        assert_eq!(set(&current, &new), (STATUS_SUCCESS, 1));
    }

    #[test]
    fn a_changed_alias_is_dropped_rather_than_refused() {
        /* Every caller's row has a different alias in it than this provider holds, because
         * user mode rewrites that field on the way out of a read. Refusing on it would refuse
         * every write there is. */
        let current = row();
        let mut new = current;
        new.alias = counted(&[b'W' as u16, b'i' as u16, b'f' as u16, b'i' as u16]);
        new.admin_status = 2;
        assert_eq!(set(&current, &new), (STATUS_SUCCESS, 2));
    }

    #[test]
    fn a_changed_physical_address_is_refused() {
        let current = row();
        let mut new = current;
        new.phys_addr.address[0] = 0xAA;
        assert_eq!(set(&current, &new).0, STATUS_NOT_SUPPORTED);
    }

    #[test]
    fn a_changed_guid_is_refused() {
        let current = row();
        let mut new = current;
        new.network_guid[0] = 9;
        assert_eq!(set(&current, &new).0, STATUS_NOT_SUPPORTED);
    }

    #[test]
    fn rubbish_after_the_length_is_not_a_change() {
        /* The tail of the array is whatever the caller's buffer held. */
        let current = row();
        let mut new = current;
        new.string_tail_rubbish();
        new.admin_status = 2;
        assert_eq!(set(&current, &new), (STATUS_SUCCESS, 2));
    }

    #[test]
    fn an_odd_length_is_refused_rather_than_half_compared() {
        let current = row();
        let mut new = current;
        new.alias.length = 7;
        new.name2.length = 7;
        let mut other = new;
        /* The byte the odd length half-covers, and nothing else. */
        other.name2.string[3] = 0x0041;
        other.admin_status = 2;
        let mut admin = 0;
        assert_eq!(ifinfo_set(NSI_SET_DEFAULT, NET_LUID_SIZE, size_of::<IfInfoRw>(),
                              &new, &other, &mut admin), STATUS_NOT_SUPPORTED);
    }

    #[test]
    fn padding_is_not_a_change() {
        let current = row();
        let mut new = current;
        new.pad = 0x1234;
        assert_eq!(set(&current, &new).0, STATUS_SUCCESS);
    }

    #[test]
    fn only_the_default_action_writes() {
        let current = row();
        let new = current;
        let mut admin = 0;
        for action in [1u32, 3, 4] {
            assert_eq!(ifinfo_set(action, NET_LUID_SIZE, size_of::<IfInfoRw>(),
                                  &current, &new, &mut admin), STATUS_NOT_SUPPORTED);
        }
    }

    #[test]
    fn the_sizes_have_to_be_the_rows() {
        let current = row();
        let new = current;
        let mut admin = 0;
        assert_eq!(ifinfo_set(NSI_SET_DEFAULT, 4, size_of::<IfInfoRw>(),
                              &current, &new, &mut admin), STATUS_INVALID_PARAMETER);
        assert_eq!(ifinfo_set(NSI_SET_DEFAULT, NET_LUID_SIZE, 16,
                              &current, &new, &mut admin), STATUS_INVALID_PARAMETER);
    }

    #[test]
    fn the_check_answers_before_anything_is_read() {
        assert_eq!(ifinfo_check_set(NSI_SET_DEFAULT, NET_LUID_SIZE, size_of::<IfInfoRw>()),
                   STATUS_SUCCESS);
        assert_eq!(ifinfo_check_set(1, NET_LUID_SIZE, size_of::<IfInfoRw>()), STATUS_NOT_SUPPORTED);
        assert_eq!(ifinfo_check_set(NSI_SET_DEFAULT, 4, size_of::<IfInfoRw>()),
                   STATUS_INVALID_PARAMETER);
        assert_eq!(ifinfo_check_set(NSI_SET_DEFAULT, NET_LUID_SIZE, 1091),
                   STATUS_INVALID_PARAMETER);
    }

    impl IfInfoRw {
        fn string_tail_rubbish(&mut self) {
            let used = (self.alias.length as usize) / 2;
            let mut i = used;
            while i < COUNTED_STRING_CHARS {
                if let Some(c) = self.alias.string.get_mut(i) {
                    *c = 0x4242;
                }
                i += 1;
            }
        }
    }
}
