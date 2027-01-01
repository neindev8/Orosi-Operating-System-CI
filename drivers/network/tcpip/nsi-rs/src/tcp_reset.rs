//! SetTcpEntry's MIB_TCP_STATE_DELETE_TCB through NSI (tcpip.sys).
//!
//! On Win11 26100 SetTcpEntry with MIB_TCP_STATE_DELETE_TCB is one NsiSetAllParameters call:
//! action 2 on the TCP module, object 0x10, with the connection's local and remote SOCKADDR_INET
//! (28 bytes each, 56 in all) as the key and no read-write section. The connection is reset and
//! its peer sees WSAECONNRESET. This module decides what such a write names; the C side
//! (nsisnap.c) finds the connection and aborts it.
//!
//! Rules:
//! * Only action 2 is a write of this table; any other action is not supported.
//! * The key is exactly two SOCKADDR_INETs and there is no section.
//! * Both addresses are of one family, AF_INET or AF_INET6, and both ports are nonzero.

use crate::{STATUS_INVALID_PARAMETER, STATUS_NOT_SUPPORTED, STATUS_SUCCESS};

pub const NSI_SET_DELETE_TCB: u32 = 2;
pub const AF_INET: u16 = 2;
pub const AF_INET6: u16 = 23;
/// sizeof(SOCKADDR_INET)
pub const SOCKADDR_INET_SIZE: usize = 28;
pub const KEY_SIZE: usize = 2 * SOCKADDR_INET_SIZE;

/// What the C side applies (TI_TCP_RESET in ifinfo.h). Ports in network byte order.
#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct TcpReset {
    pub family: u32,
    pub local_port: u16,
    pub remote_port: u16,
    pub local: [u8; 16],
    pub remote: [u8; 16],
    pub local_scope: u32,
    pub remote_scope: u32,
}

struct Endpoint {
    family: u16,
    port: u16,
    addr: [u8; 16],
    scope: u32,
}

fn endpoint(b: &[u8]) -> Endpoint {
    let family = u16::from_le_bytes([b[0], b[1]]);
    // The port stays in network byte order, as the C side compares it.
    let port = u16::from_ne_bytes([b[2], b[3]]);
    let mut addr = [0u8; 16];
    let mut scope = 0;
    if family == AF_INET {
        addr[..4].copy_from_slice(&b[4..8]);
    } else {
        addr.copy_from_slice(&b[8..24]);
        scope = u32::from_le_bytes([b[24], b[25], b[26], b[27]]);
    }
    Endpoint { family, port, addr, scope }
}

/// Decides the reset named by `key` (two SOCKADDR_INETs: local, then remote).
pub fn decide(action: u32, key: &[u8], rw_size: u32) -> Result<TcpReset, i32> {
    if action != NSI_SET_DELETE_TCB {
        return Err(STATUS_NOT_SUPPORTED);
    }
    if key.len() != KEY_SIZE || rw_size != 0 {
        return Err(STATUS_INVALID_PARAMETER);
    }
    let local = endpoint(&key[..SOCKADDR_INET_SIZE]);
    let remote = endpoint(&key[SOCKADDR_INET_SIZE..]);
    if local.family != remote.family || (local.family != AF_INET && local.family != AF_INET6) {
        return Err(STATUS_INVALID_PARAMETER);
    }
    if local.port == 0 || remote.port == 0 {
        return Err(STATUS_INVALID_PARAMETER);
    }
    Ok(TcpReset {
        family: local.family as u32,
        local_port: local.port,
        remote_port: remote.port,
        local: local.addr,
        remote: remote.addr,
        local_scope: local.scope,
        remote_scope: remote.scope,
    })
}

/// C ABI of [`decide`].
///
/// # Safety
/// `key` must be readable for `key_size` bytes and `out` writable.
#[no_mangle]
pub unsafe extern "C" fn tcpip_nsi_tcp_reset_decide(
    action: u32,
    key: *const u8,
    key_size: u32,
    rw_size: u32,
    out: *mut TcpReset,
) -> i32 {
    if key.is_null() || out.is_null() {
        return STATUS_INVALID_PARAMETER;
    }
    // SAFETY: the caller guarantees key is readable for key_size bytes.
    let key = unsafe { core::slice::from_raw_parts(key, key_size as usize) };
    match decide(action, key, rw_size) {
        Ok(r) => {
            // SAFETY: the caller guarantees out is writable.
            unsafe { *out = r };
            STATUS_SUCCESS
        }
        Err(status) => status,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The key captured on Win11 26100: 127.0.0.1:49698 to 127.0.0.1:49697.
    const CAPTURED: [u8; 56] = [
        0x02, 0x00, 0xc2, 0x22, 0x7f, 0x00, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x02, 0x00, 0xc2, 0x21, 0x7f, 0x00, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    ];

    #[test]
    fn layout_matches_the_c_struct() {
        assert_eq!(core::mem::size_of::<TcpReset>(), 48);
    }

    #[test]
    fn the_captured_key() {
        let r = decide(2, &CAPTURED, 0).unwrap();
        assert_eq!(r.family, 2);
        assert_eq!(r.local_port.to_ne_bytes(), [0xc2, 0x22]);
        assert_eq!(r.remote_port.to_ne_bytes(), [0xc2, 0x21]);
        assert_eq!(&r.local[..4], &[127, 0, 0, 1]);
        assert_eq!(&r.remote[..4], &[127, 0, 0, 1]);
    }

    #[test]
    fn other_actions_and_shapes() {
        assert_eq!(decide(0, &CAPTURED, 0), Err(STATUS_NOT_SUPPORTED));
        assert_eq!(decide(3, &CAPTURED, 0), Err(STATUS_NOT_SUPPORTED));
        assert_eq!(decide(2, &CAPTURED[..48], 0), Err(STATUS_INVALID_PARAMETER));
        assert_eq!(decide(2, &CAPTURED, 4), Err(STATUS_INVALID_PARAMETER));
        let mut k = CAPTURED;
        k[28] = 23;
        assert_eq!(decide(2, &k, 0), Err(STATUS_INVALID_PARAMETER));
        let mut k = CAPTURED;
        k[2] = 0;
        k[3] = 0;
        assert_eq!(decide(2, &k, 0), Err(STATUS_INVALID_PARAMETER));
        let mut k = CAPTURED;
        k[0] = 7;
        k[28] = 7;
        assert_eq!(decide(2, &k, 0), Err(STATUS_INVALID_PARAMETER));
    }

    #[test]
    fn ipv6_takes_address_and_scope() {
        let mut k = [0u8; 56];
        for (o, last, port) in [(0usize, 1u8, 0x1234u16), (28, 2, 0x5678)] {
            k[o..o + 2].copy_from_slice(&AF_INET6.to_le_bytes());
            k[o + 2..o + 4].copy_from_slice(&port.to_be_bytes());
            k[o + 8] = 0xfe;
            k[o + 9] = 0x80;
            k[o + 23] = last;
            k[o + 24] = 3;
        }
        let r = decide(2, &k, 0).unwrap();
        assert_eq!((r.family, r.local[0], r.local[15], r.remote[15], r.local_scope, r.remote_scope), (23, 0xfe, 1, 2, 3, 3));
        let mut out = r;
        unsafe {
            assert_eq!(tcpip_nsi_tcp_reset_decide(2, k.as_ptr(), 56, 0, &mut out), STATUS_SUCCESS);
            assert_eq!(tcpip_nsi_tcp_reset_decide(2, k.as_ptr(), 55, 0, &mut out), STATUS_INVALID_PARAMETER);
        }
    }
}
