//! Writes of the NSI IP interface table (tcpip.sys).
//!
//! NsiSetAllParameters hands the provider the read-write section of an interface row. A caller
//! reads the row, changes some fields and writes it back, so a field equal to what a read returns
//! now is left alone: only the fields that differ become settings. The C side (nsiprov.c) finds the
//! interface, fills [`InterfaceSettings`] with its current settings, and applies the result through
//! the same setters as the IOCTL path; this crate decides what the write means.
//!
//! Rules:
//! * Only `NsiSetDefault` is a write; the key and the section must have the row's sizes.
//! * The link-local address behaviour is fixed: a change to it is refused.
//! * A changed metric turns the automatic metric off.
//! * Zone indices written become the interface's zone overrides.
//! * An IPv6 site prefix is at most 128 bits.
//!
//! `no_std`, no heap, panic-free by construction: no indexing that can fail, no
//! `unwrap`/`expect`/`assert!`. Built with the FORBID_PANIC gate.

#![cfg_attr(not(feature = "std"), no_std)]

pub mod forward;
pub mod neighbour;
pub mod tcp_reset;

use core::mem::size_of;

/// NTSTATUS values returned through the C ABI.
pub const STATUS_SUCCESS: i32 = 0;
pub const STATUS_INVALID_PARAMETER: i32 = 0xC000_000D_u32 as i32;
pub const STATUS_NOT_SUPPORTED: i32 = 0xC000_00BB_u32 as i32;

/// `NsiSetDefault`: write the read-write section of an existing row.
pub const NSI_SET_DEFAULT: u32 = 0;
/// `ScopeLevelCount`
pub const SCOPE_LEVEL_COUNT: usize = 16;
/// Address families.
pub const AF_INET: u32 = 2;
pub const AF_INET6: u32 = 23;

/// The read-write section of an NSI IP interface row (`struct nsi_ip_interface_rw`).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct InterfaceRw {
    pub unk1: [u32; 5],
    pub router_discovery_behaviour: u32,
    pub unk2: u32,
    pub metric: u32,
    pub base_reachable_time: u32,
    pub retransmit_time: u32,
    pub path_mtu_discovery_timeout: u32,
    pub dad_transmits: u32,
    pub link_local_address_behavior: u32,
    pub link_local_address_timeout: u32,
    pub zone_indices: [u32; SCOPE_LEVEL_COUNT],
    pub mtu: u32,
    pub site_prefix_len: u32,
    pub unk3: [u32; 28],
}

/// The interface settings the C setters take (TI_NSI_INTERFACE_SETTINGS in nsiprov.c).
#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq, Eq, Debug)]
pub struct InterfaceSettings {
    pub metric: u32,
    pub use_automatic_metric: u32,
    pub mtu: u32,
    pub base_reachable_time: u32,
    pub retransmit_time: u32,
    pub path_mtu_discovery_timeout: u32,
    pub dad_transmits: u32,
    pub router_discovery_behavior: u32,
    pub link_local_address_timeout: u32,
    pub site_prefix_length: u32,
    pub zone_indices: [u32; SCOPE_LEVEL_COUNT],
}

/// The read-write section of an NSI IP unicast address row
/// (`struct nsi_ip_unicast_rw`).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct UnicastRw {
    pub preferred_lifetime: u32,
    pub valid_lifetime: u32,
    pub prefix_origin: u32,
    pub suffix_origin: u32,
    pub on_link_prefix: u32,
    pub unk: [u32; 2],
}

/// What the C side writes to an address (TI_NSI_UNICAST_SETTINGS in nsiprov.c).
#[repr(C)]
#[derive(Clone, Copy, Default, PartialEq, Eq, Debug)]
pub struct UnicastSettings {
    pub preferred_lifetime: u32,
    pub valid_lifetime: u32,
    pub prefix_origin: u32,
    pub suffix_origin: u32,
    pub on_link_prefix: u32,
}

/// A lifetime that never runs out.
pub const LIFETIME_INFINITE: u32 = u32::MAX;
/// The longest on-link prefix an IPv4 address can have.
const IPV4_MAX_PREFIX: u32 = 32;
/// `IpPrefixOriginUnchanged` / `IpSuffixOriginUnchanged`: leave the origin alone.
const ORIGIN_UNCHANGED: u32 = 0xffff_ffff;

/// Whether a write to a unicast address row can be applied at all.
pub fn unicast_check_set(action: u32, key_size: u32, expected_key_size: u32, rw_size: u32) -> i32 {
    if action != NSI_SET_DEFAULT {
        STATUS_NOT_SUPPORTED
    } else if key_size != expected_key_size || rw_size as usize != size_of::<UnicastRw>() {
        STATUS_INVALID_PARAMETER
    } else {
        STATUS_SUCCESS
    }
}

/// Applies the fields of `new` that differ from `old` (what a read returns now) to
/// `settings`. Returns whether anything changed; on an error `settings` is untouched.
///
/// The duplicate-address-detection state is not here on purpose: Windows 11 26100
/// ignores a caller-set DadState, so honouring one would be a difference from
/// Windows rather than a feature.
pub fn unicast_merge(
    new: &UnicastRw,
    old: &UnicastRw,
    settings: &mut UnicastSettings,
) -> Result<bool, i32> {
    let mut s = *settings;
    let mut any = false;

    if new.preferred_lifetime != old.preferred_lifetime {
        s.preferred_lifetime = new.preferred_lifetime;
        any = true;
    }
    if new.valid_lifetime != old.valid_lifetime {
        s.valid_lifetime = new.valid_lifetime;
        any = true;
    }
    // An address cannot be preferred for longer than it is valid.
    if s.valid_lifetime < s.preferred_lifetime {
        return Err(STATUS_INVALID_PARAMETER);
    }
    if new.prefix_origin != old.prefix_origin && new.prefix_origin != ORIGIN_UNCHANGED {
        s.prefix_origin = new.prefix_origin;
        any = true;
    }
    if new.suffix_origin != old.suffix_origin && new.suffix_origin != ORIGIN_UNCHANGED {
        s.suffix_origin = new.suffix_origin;
        any = true;
    }
    if new.on_link_prefix != old.on_link_prefix {
        // Measured on Windows 11 26100 (run j107): a prefix longer than
        // the family allows is refused with ERROR_INVALID_PARAMETER and the
        // address keeps what it had, while 0 and 32 are both accepted and
        // stored as given. So the only refusal that run found is below.
        if new.on_link_prefix > IPV4_MAX_PREFIX {
            return Err(STATUS_INVALID_PARAMETER);
        }
        s.on_link_prefix = new.on_link_prefix;
        any = true;
    }

    *settings = s;
    Ok(any)
}

/// Whether a write with these sizes and this action can be applied at all.
pub fn check_set(action: u32, key_size: u32, expected_key_size: u32, rw_size: u32) -> i32 {
    if action != NSI_SET_DEFAULT {
        STATUS_NOT_SUPPORTED
    } else if key_size != expected_key_size || rw_size as usize != size_of::<InterfaceRw>() {
        STATUS_INVALID_PARAMETER
    } else {
        STATUS_SUCCESS
    }
}

/// Applies the fields of `new` that differ from `old` (what a read returns now) to `settings`.
/// Returns whether anything changed; on an error `settings` is left as it was.
pub fn merge(
    new: &InterfaceRw,
    old: &InterfaceRw,
    settings: &mut InterfaceSettings,
    family: u32,
) -> Result<bool, i32> {
    if new.link_local_address_behavior != old.link_local_address_behavior {
        return Err(STATUS_NOT_SUPPORTED);
    }
    let mut s = *settings;
    let mut any = false;
    let mut take = |n: u32, o: u32, target: &mut u32| {
        if n != o {
            *target = n;
            any = true;
        }
    };
    take(new.mtu, old.mtu, &mut s.mtu);
    take(new.base_reachable_time, old.base_reachable_time, &mut s.base_reachable_time);
    take(new.retransmit_time, old.retransmit_time, &mut s.retransmit_time);
    take(new.path_mtu_discovery_timeout, old.path_mtu_discovery_timeout, &mut s.path_mtu_discovery_timeout);
    take(new.dad_transmits, old.dad_transmits, &mut s.dad_transmits);
    take(new.router_discovery_behaviour, old.router_discovery_behaviour, &mut s.router_discovery_behavior);
    take(new.link_local_address_timeout, old.link_local_address_timeout, &mut s.link_local_address_timeout);
    take(new.site_prefix_len, old.site_prefix_len, &mut s.site_prefix_length);
    if new.metric != old.metric {
        s.metric = new.metric;
        s.use_automatic_metric = 0;
        any = true;
    }
    // An OR of XORs rather than `!=` on the arrays, which would call memcmp (no imports here)
    let zones_differ = new
        .zone_indices
        .iter()
        .zip(old.zone_indices.iter())
        .fold(0u32, |acc, (n, o)| acc | (n ^ o))
        != 0;
    if zones_differ {
        s.zone_indices = new.zone_indices;
        any = true;
    }
    if any && family == AF_INET6 && s.site_prefix_length > 128 {
        return Err(STATUS_INVALID_PARAMETER);
    }
    *settings = s;
    Ok(any)
}

/// C ABI of [`check_set`].
#[no_mangle]
pub extern "C" fn tcpip_nsi_interface_check_set(
    action: u32,
    key_size: u32,
    expected_key_size: u32,
    rw_size: u32,
) -> i32 {
    check_set(action, key_size, expected_key_size, rw_size)
}

/// C ABI of [`unicast_check_set`].
#[no_mangle]
pub extern "C" fn tcpip_nsi_unicast_check_set(
    action: u32,
    key_size: u32,
    expected_key_size: u32,
    rw_size: u32,
) -> i32 {
    unicast_check_set(action, key_size, expected_key_size, rw_size)
}

/// C ABI of [`unicast_merge`]. `new` and `old` point to `rw_size` bytes each, which
/// must be one `struct nsi_ip_unicast_rw`; `*changed` is set to 1 when a field changed.
///
/// # Safety
/// `new` and `old` must be readable for `rw_size` bytes, `settings` and `changed` writable.
#[no_mangle]
pub unsafe extern "C" fn tcpip_nsi_unicast_merge(
    new: *const u8,
    old: *const u8,
    rw_size: u32,
    settings: *mut UnicastSettings,
    changed: *mut u8,
) -> i32 {
    if new.is_null() || old.is_null() || settings.is_null() || changed.is_null() {
        return STATUS_INVALID_PARAMETER;
    }
    if rw_size as usize != size_of::<UnicastRw>() {
        return STATUS_INVALID_PARAMETER;
    }
    // SAFETY: the caller guarantees the sizes checked above; unaligned reads need no alignment.
    let (n, o) = unsafe {
        (
            core::ptr::read_unaligned(new as *const UnicastRw),
            core::ptr::read_unaligned(old as *const UnicastRw),
        )
    };
    // SAFETY: the caller guarantees settings and changed are writable.
    let (s, c) = unsafe { (&mut *settings, &mut *changed) };
    *c = 0;
    match unicast_merge(&n, &o, s) {
        Ok(any) => {
            *c = u8::from(any);
            STATUS_SUCCESS
        }
        Err(e) => e,
    }
}

/// C ABI of [`merge`]. `new` and `old` point to `rw_size` bytes each, which must be one
/// `struct nsi_ip_interface_rw`; `*changed` is set to 1 when a setting changed.
///
/// # Safety
/// `new` and `old` must be readable for `rw_size` bytes, `settings` and `changed` writable.
#[no_mangle]
pub unsafe extern "C" fn tcpip_nsi_interface_merge(
    new: *const u8,
    old: *const u8,
    rw_size: u32,
    family: u32,
    settings: *mut InterfaceSettings,
    changed: *mut u8,
) -> i32 {
    if new.is_null() || old.is_null() || settings.is_null() || changed.is_null() {
        return STATUS_INVALID_PARAMETER;
    }
    if rw_size as usize != size_of::<InterfaceRw>() {
        return STATUS_INVALID_PARAMETER;
    }
    // SAFETY: the caller guarantees the sizes checked above; unaligned reads need no alignment.
    let (n, o) = unsafe {
        (
            core::ptr::read_unaligned(new as *const InterfaceRw),
            core::ptr::read_unaligned(old as *const InterfaceRw),
        )
    };
    // SAFETY: the caller guarantees settings and changed are writable.
    let (s, c) = unsafe { (&mut *settings, &mut *changed) };
    *c = 0;
    match merge(&n, &o, s, family) {
        Ok(any) => {
            *c = any as u8;
            STATUS_SUCCESS
        }
        Err(status) => status,
    }
}

#[cfg(not(feature = "std"))]
extern "C" {
    /// Provided by nsiprov.c: one controlled bug check. Never returns. Unreachable in a build that
    /// passes the FORBID_PANIC gate.
    fn TcpipNsiFatalStop(file: *const u8, file_len: usize, line: u32) -> !;
}

#[cfg(not(feature = "std"))]
#[panic_handler]
fn on_fatal(info: &core::panic::PanicInfo) -> ! {
    let (file, file_len, line) = match info.location() {
        Some(loc) => (loc.file().as_ptr(), loc.file().len(), loc.line()),
        None => (core::ptr::null(), 0usize, 0u32),
    };
    // SAFETY: nsiprov.c defines TcpipNsiFatalStop in every build that links this crate.
    unsafe { TcpipNsiFatalStop(file, file_len, line) }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn row() -> InterfaceRw {
        InterfaceRw {
            unk1: [0; 5],
            router_discovery_behaviour: 2,
            unk2: 0,
            metric: 25,
            base_reachable_time: 30000,
            retransmit_time: 1000,
            path_mtu_discovery_timeout: 600000,
            dad_transmits: 1,
            link_local_address_behavior: 1,
            link_local_address_timeout: 0,
            zone_indices: [3; SCOPE_LEVEL_COUNT],
            mtu: 1500,
            site_prefix_len: 48,
            unk3: [0; 28],
        }
    }

    fn current() -> InterfaceSettings {
        InterfaceSettings { metric: 25, use_automatic_metric: 1, mtu: 1500, site_prefix_length: 48, ..Default::default() }
    }

    #[test]
    fn layout_is_the_c_one() {
        assert_eq!(size_of::<InterfaceRw>(), 240);
        assert_eq!(size_of::<InterfaceSettings>(), 26 * 4);
    }

    #[test]
    fn offsets_are_the_c_ones() {
        use core::mem::offset_of;
        assert_eq!(offset_of!(InterfaceRw, router_discovery_behaviour), 20);
        assert_eq!(offset_of!(InterfaceRw, metric), 28);
        assert_eq!(offset_of!(InterfaceRw, base_reachable_time), 32);
        assert_eq!(offset_of!(InterfaceRw, retransmit_time), 36);
        assert_eq!(offset_of!(InterfaceRw, path_mtu_discovery_timeout), 40);
        assert_eq!(offset_of!(InterfaceRw, dad_transmits), 44);
        assert_eq!(offset_of!(InterfaceRw, link_local_address_behavior), 48);
        assert_eq!(offset_of!(InterfaceRw, link_local_address_timeout), 52);
        assert_eq!(offset_of!(InterfaceRw, zone_indices), 56);
        assert_eq!(offset_of!(InterfaceRw, mtu), 120);
        assert_eq!(offset_of!(InterfaceRw, site_prefix_len), 124);
    }

    #[test]
    fn unchanged_row_changes_nothing() {
        let mut s = current();
        assert_eq!(merge(&row(), &row(), &mut s, AF_INET), Ok(false));
        assert_eq!(s, current());
    }

    #[test]
    fn mtu_alone_is_written() {
        let mut n = row();
        n.mtu = 1400;
        let mut s = current();
        assert_eq!(merge(&n, &row(), &mut s, AF_INET), Ok(true));
        assert_eq!(s.mtu, 1400);
        assert_eq!(s.use_automatic_metric, 1);
        assert_eq!(s.metric, 25);
    }

    #[test]
    fn metric_turns_automatic_metric_off() {
        let mut n = row();
        n.metric = 5;
        let mut s = current();
        assert_eq!(merge(&n, &row(), &mut s, AF_INET), Ok(true));
        assert_eq!((s.metric, s.use_automatic_metric), (5, 0));
    }

    #[test]
    fn link_local_behaviour_is_refused_and_nothing_changes() {
        let mut n = row();
        n.link_local_address_behavior = 0;
        n.mtu = 1400;
        let mut s = current();
        assert_eq!(merge(&n, &row(), &mut s, AF_INET), Err(STATUS_NOT_SUPPORTED));
        assert_eq!(s, current());
    }

    #[test]
    fn ipv6_site_prefix_over_128_is_refused() {
        let mut n = row();
        n.site_prefix_len = 129;
        let mut s = current();
        assert_eq!(merge(&n, &row(), &mut s, AF_INET6), Err(STATUS_INVALID_PARAMETER));
        assert_eq!(s, current());
        let mut s4 = current();
        assert_eq!(merge(&n, &row(), &mut s4, AF_INET), Ok(true));
    }

    #[test]
    fn zones_are_taken_whole() {
        let mut n = row();
        n.zone_indices[1] = 9;
        let mut s = current();
        assert_eq!(merge(&n, &row(), &mut s, AF_INET6), Ok(true));
        assert_eq!(s.zone_indices, n.zone_indices);
    }

    #[test]
    fn sizes_and_action_are_checked() {
        assert_eq!(check_set(0, 8, 8, 240), STATUS_SUCCESS);
        assert_eq!(check_set(1, 8, 8, 240), STATUS_NOT_SUPPORTED);
        assert_eq!(check_set(0, 7, 8, 240), STATUS_INVALID_PARAMETER);
        assert_eq!(check_set(0, 8, 8, 236), STATUS_INVALID_PARAMETER);
    }

    #[test]
    fn c_abi_rejects_wrong_size_and_null() {
        let (n, o) = (row(), row());
        let mut s = current();
        let mut c = 7u8;
        let r = unsafe {
            tcpip_nsi_interface_merge(&n as *const _ as *const u8, &o as *const _ as *const u8, 236, AF_INET, &mut s, &mut c)
        };
        assert_eq!(r, STATUS_INVALID_PARAMETER);
        let r = unsafe { tcpip_nsi_interface_merge(core::ptr::null(), &o as *const _ as *const u8, 240, AF_INET, &mut s, &mut c) };
        assert_eq!(r, STATUS_INVALID_PARAMETER);
        let r = unsafe {
            tcpip_nsi_interface_merge(&n as *const _ as *const u8, &o as *const _ as *const u8, 240, AF_INET, &mut s, &mut c)
        };
        assert_eq!((r, c), (STATUS_SUCCESS, 0));
    }

    // The prefix cases below are Windows 11 26100, measured in
    // win11-26100-setunicastipaddressentry-prefix-change.txt run j107: a
    // changed prefix is applied and read back, a prefix past the family's
    // maximum is refused with ERROR_INVALID_PARAMETER, and 0 and 32 are
    // both stored as given.

    fn urow() -> UnicastRw {
        UnicastRw {
            preferred_lifetime: LIFETIME_INFINITE,
            valid_lifetime: LIFETIME_INFINITE,
            prefix_origin: 1,
            suffix_origin: 1,
            on_link_prefix: 24,
            unk: [0; 2],
        }
    }

    fn usettings() -> UnicastSettings {
        UnicastSettings {
            preferred_lifetime: LIFETIME_INFINITE,
            valid_lifetime: LIFETIME_INFINITE,
            prefix_origin: 1,
            suffix_origin: 1,
            on_link_prefix: 24,
        }
    }

    #[test]
    fn a_shorter_prefix_is_applied() {
        let mut n = urow();
        n.on_link_prefix = 16;
        let mut s = usettings();
        assert_eq!(unicast_merge(&n, &urow(), &mut s), Ok(true));
        assert_eq!(s.on_link_prefix, 16);
    }

    #[test]
    fn a_longer_prefix_is_applied_too() {
        let mut n = urow();
        n.on_link_prefix = 32;
        let mut s = usettings();
        assert_eq!(unicast_merge(&n, &urow(), &mut s), Ok(true));
        assert_eq!(s.on_link_prefix, 32);
    }

    #[test]
    fn a_zero_prefix_is_stored_as_given() {
        let mut n = urow();
        n.on_link_prefix = 0;
        let mut s = usettings();
        assert_eq!(unicast_merge(&n, &urow(), &mut s), Ok(true));
        assert_eq!(s.on_link_prefix, 0);
    }

    #[test]
    fn a_prefix_past_the_maximum_is_refused_and_nothing_changes() {
        let mut n = urow();
        n.on_link_prefix = 33;
        n.preferred_lifetime = 120;
        let mut s = usettings();
        assert_eq!(unicast_merge(&n, &urow(), &mut s), Err(STATUS_INVALID_PARAMETER));
        assert_eq!(s, usettings());
    }

    #[test]
    fn the_same_prefix_is_not_a_change() {
        let mut s = usettings();
        assert_eq!(unicast_merge(&urow(), &urow(), &mut s), Ok(false));
        assert_eq!(s, usettings());
    }
}
