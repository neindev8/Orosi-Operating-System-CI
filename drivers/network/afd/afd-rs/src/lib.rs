// The remote address of a datagram send request.
//
// The caller of the socket driver passes a plain sockaddr, as the Winsock provider of Windows
// does, and the driver still speaks TDI to the transport underneath, so the address has to be
// read from the caller's bytes and written out as a transport address. Both sides of that are
// bytes from outside this driver, so the reading and the writing live here, field by field, with
// every length checked before it is used: the crate never takes the size of a structure on trust
// and never copies one.

#![cfg_attr(not(feature = "std"), no_std)]

#[cfg(not(feature = "std"))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    loop {}
}

/// Address families, which are the TDI address types of the same name.
const AF_INET: u16 = 2;
const AF_INET6: u16 = 23;

/// What a sockaddr of each family must at least be.
const SOCKADDR_IN_LENGTH: u32 = 16;
const SOCKADDR_IN6_LENGTH: u32 = 28;

/// What the TDI address of each family is. The header that declares these packs them, so an
/// address of IPv4 is a port, an address and eight bytes that are not sent, which is fourteen,
/// and one of IPv6 is a port, a flow label, an address and a scope, which is twenty-six. Those
/// are the lengths every other caller in this tree puts in a transport address, and the C side
/// asserts them against the header itself.
const TDI_ADDRESS_LENGTH_IP: u16 = 14;
const TDI_ADDRESS_LENGTH_IP6: u16 = 26;

/// The fixed part of a transport address: the count, then the length and type of its one address.
const TRANSPORT_ADDRESS_HEADER: u32 = 8;

/// Results, mapped to NTSTATUS by the caller.
pub const AFD_ADDRESS_OK: i32 = 0;
/// The bytes are not a sockaddr this driver sends to.
pub const AFD_ADDRESS_INVALID: i32 = 1;
/// The output buffer is too small for the transport address of that family.
pub const AFD_ADDRESS_TOO_SMALL: i32 = 2;

#[inline]
unsafe fn read_u8(src: *const u8, offset: u32) -> u8 {
    core::ptr::read_unaligned(src.add(offset as usize))
}

#[inline]
unsafe fn write_u8(dst: *mut u8, offset: u32, value: u8) {
    core::ptr::write_unaligned(dst.add(offset as usize), value);
}

/// Reads a little-endian u16 out of the caller's bytes.
#[inline]
unsafe fn read_u16_le(src: *const u8, offset: u32) -> u16 {
    (read_u8(src, offset) as u16) | ((read_u8(src, offset + 1) as u16) << 8)
}

#[inline]
unsafe fn write_u16_le(dst: *mut u8, offset: u32, value: u16) {
    write_u8(dst, offset, (value & 0xff) as u8);
    write_u8(dst, offset + 1, (value >> 8) as u8);
}

#[inline]
unsafe fn write_u32_le(dst: *mut u8, offset: u32, value: u32) {
    write_u16_le(dst, offset, (value & 0xffff) as u16);
    write_u16_le(dst, offset + 2, (value >> 16) as u16);
}

/// Copies a run of bytes from the caller's address into the transport address, one at a time:
/// the port and the address itself keep their network order, so they are moved, not read.
#[inline]
unsafe fn move_bytes(src: *const u8, src_offset: u32, dst: *mut u8, dst_offset: u32, count: u32) {
    let mut i = 0;
    while i < count {
        write_u8(dst, dst_offset + i, read_u8(src, src_offset + i));
        i += 1;
    }
}

/// The address family of a sockaddr, if its bytes are long enough to hold one of this driver's.
///
/// # Safety
/// `src` must point to at least `src_len` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn AfdSockaddrFamily(src: *const u8, src_len: u32, family: *mut u16) -> i32 {
    if src.is_null() || family.is_null() || src_len < 2 {
        return AFD_ADDRESS_INVALID;
    }
    let read = read_u16_le(src, 0);
    let needed = match read {
        AF_INET => SOCKADDR_IN_LENGTH,
        AF_INET6 => SOCKADDR_IN6_LENGTH,
        _ => return AFD_ADDRESS_INVALID,
    };
    if src_len < needed {
        return AFD_ADDRESS_INVALID;
    }
    core::ptr::write_unaligned(family, read);
    AFD_ADDRESS_OK
}

/// Writes the transport address of the sockaddr in `src` into `dst`, and gives back its length.
///
/// A sockaddr longer than the family needs is accepted, as the measured driver accepts it; the
/// bytes past the family's own are not read.
///
/// # Safety
/// `src` must point to at least `src_len` readable bytes, `dst` to at least `dst_len` writable
/// ones, and they must not overlap. `out_len` must be writable.
#[no_mangle]
pub unsafe extern "C" fn AfdSockaddrToTdiAddress(
    src: *const u8,
    src_len: u32,
    dst: *mut u8,
    dst_len: u32,
    out_len: *mut u32,
) -> i32 {
    if src.is_null() || dst.is_null() || out_len.is_null() {
        return AFD_ADDRESS_INVALID;
    }

    let mut family: u16 = 0;
    let status = AfdSockaddrFamily(src, src_len, &mut family as *mut u16);
    if status != AFD_ADDRESS_OK {
        return status;
    }

    let address_length = match family {
        AF_INET => TDI_ADDRESS_LENGTH_IP,
        AF_INET6 => TDI_ADDRESS_LENGTH_IP6,
        _ => return AFD_ADDRESS_INVALID,
    };
    let total = TRANSPORT_ADDRESS_HEADER + address_length as u32;
    if dst_len < total {
        return AFD_ADDRESS_TOO_SMALL;
    }

    // One address, of this family, as long as that family's TDI address.
    write_u32_le(dst, 0, 1);
    write_u16_le(dst, 4, address_length);
    write_u16_le(dst, 6, family);

    let mut i = TRANSPORT_ADDRESS_HEADER;
    while i < total {
        write_u8(dst, i, 0);
        i += 1;
    }

    match family {
        AF_INET => {
            // sockaddr_in: family, port, address, then eight bytes that are not sent.
            move_bytes(src, 2, dst, 8, 2); // port
            move_bytes(src, 4, dst, 10, 4); // address
        }
        _ => {
            // sockaddr_in6: family, port, flow label, address, scope.
            move_bytes(src, 2, dst, 8, 2); // port
            move_bytes(src, 4, dst, 10, 4); // flow label
            move_bytes(src, 8, dst, 14, 16); // address
            move_bytes(src, 24, dst, 30, 4); // scope
        }
    }

    core::ptr::write_unaligned(out_len, total);
    AFD_ADDRESS_OK
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sockaddr_in(port: u16, addr: [u8; 4]) -> [u8; 16] {
        let mut a = [0u8; 16];
        a[0] = 2;
        a[2] = (port >> 8) as u8;
        a[3] = (port & 0xff) as u8;
        a[4..8].copy_from_slice(&addr);
        a
    }

    #[test]
    fn an_ipv4_sockaddr_becomes_a_transport_address() {
        let src = sockaddr_in(24700, [127, 0, 0, 1]);
        let mut dst = [0xccu8; 64];
        let mut len = 0u32;
        let status = unsafe {
            AfdSockaddrToTdiAddress(src.as_ptr(), 16, dst.as_mut_ptr(), 64, &mut len as *mut u32)
        };
        assert_eq!(status, AFD_ADDRESS_OK);
        assert_eq!(len, 22);
        assert_eq!(&dst[0..8], &[1, 0, 0, 0, 14, 0, 2, 0]);
        assert_eq!(&dst[8..14], &[(24700u16 >> 8) as u8, (24700u16 & 0xff) as u8, 127, 0, 0, 1]);
        assert_eq!(&dst[14..22], &[0u8; 8]);
    }

    #[test]
    fn the_length_an_address_carries_is_the_packed_one() {
        let mut out = [0u8; 64];
        let mut len: u32 = 0;

        let four = sockaddr_in(80, [10, 0, 2, 2]);
        assert_eq!(
            unsafe { AfdSockaddrToTdiAddress(four.as_ptr(), 16, out.as_mut_ptr(), 64, &mut len) },
            AFD_ADDRESS_OK
        );
        assert_eq!(len, 22, "eight bytes of header and fourteen of address");
        assert_eq!(u16::from_le_bytes([out[4], out[5]]), 14, "the length field");
        assert_eq!(u16::from_le_bytes([out[6], out[7]]), AF_INET, "the type field");

        let mut six = [0u8; 28];
        six[0] = AF_INET6 as u8;
        assert_eq!(
            unsafe { AfdSockaddrToTdiAddress(six.as_ptr(), 28, out.as_mut_ptr(), 64, &mut len) },
            AFD_ADDRESS_OK
        );
        assert_eq!(len, 34, "eight bytes of header and twenty-six of address");
        assert_eq!(u16::from_le_bytes([out[4], out[5]]), 26, "the length field");
    }

    #[test]
    fn a_longer_sockaddr_is_accepted_and_its_extra_bytes_are_not_read() {
        let src = sockaddr_in(1, [10, 0, 2, 15]);
        let mut dst = [0u8; 64];
        let mut len = 0u32;
        let status = unsafe {
            AfdSockaddrToTdiAddress(src.as_ptr(), 24, dst.as_mut_ptr(), 64, &mut len as *mut u32)
        };
        assert_eq!(status, AFD_ADDRESS_OK);
        /* the length of the address does not grow with the sockaddr it came from */
        assert_eq!(len, 22);
    }

    #[test]
    fn a_transport_address_is_not_a_sockaddr() {
        // What a caller used to pass: count 1, length 16, type 2.
        let mut src = [0u8; 24];
        src[0] = 1;
        src[4] = 16;
        src[6] = 2;
        let mut dst = [0u8; 64];
        let mut len = 0u32;
        let status = unsafe {
            AfdSockaddrToTdiAddress(src.as_ptr(), 24, dst.as_mut_ptr(), 64, &mut len as *mut u32)
        };
        assert_eq!(status, AFD_ADDRESS_INVALID);
        assert_eq!(len, 0);
    }

    #[test]
    fn a_short_sockaddr_is_refused() {
        let src = sockaddr_in(1, [1, 2, 3, 4]);
        let mut dst = [0u8; 64];
        let mut len = 0u32;
        for short in 0..16u32 {
            let status = unsafe {
                AfdSockaddrToTdiAddress(src.as_ptr(), short, dst.as_mut_ptr(), 64, &mut len as *mut u32)
            };
            assert_eq!(status, AFD_ADDRESS_INVALID, "length {}", short);
        }
    }

    #[test]
    fn an_output_buffer_that_is_too_small_is_refused() {
        let src = sockaddr_in(1, [1, 2, 3, 4]);
        let mut dst = [0u8; 16];
        let mut len = 0u32;
        let status = unsafe {
            AfdSockaddrToTdiAddress(src.as_ptr(), 16, dst.as_mut_ptr(), 16, &mut len as *mut u32)
        };
        assert_eq!(status, AFD_ADDRESS_TOO_SMALL);
    }
}
