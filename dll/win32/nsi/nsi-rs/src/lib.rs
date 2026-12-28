//! NsiSetAllParameters of nsi.dll: the checks of its arguments and the layout of the request it
//! sends to the NSI device (`struct nsiproxy_set_all_parameters`: the module, five 32-bit fields
//! store, action, table, key size and section size, then the key and the section back to back).
//! The C side (nsi.c) allocates the request, opens the device for writing and sends it.
//!
//! Rules:
//! * The module must be named; a key or a section of nonzero size must be present.
//! * Neither the key nor the section may be larger than 64 KB (the device takes far less).
//! * The request is exactly the header plus the key plus the section.
//!
//! `no_std`, no heap, panic-free by construction (FORBID_PANIC): bounds are checked before raw
//! copies, arithmetic cannot overflow (each part is at most 64 KB).

#![cfg_attr(not(feature = "std"), no_std)]

/// Win32 errors returned through the C ABI.
pub const ERROR_SUCCESS: u32 = 0;
pub const ERROR_INVALID_PARAMETER: u32 = 87;
/// The largest key or section accepted.
pub const MAX_PART: u32 = 0x1_0000;
/// The five 32-bit fields after the module.
pub const FIELDS_SIZE: u32 = 20;

/// The size of the request, or the error for these arguments.
pub fn request_size(
    module_present: bool,
    key_present: bool,
    key_size: u32,
    rw_present: bool,
    rw_size: u32,
    data_offset: u32,
) -> Result<u32, u32> {
    if !module_present
        || (!key_present && key_size != 0)
        || (!rw_present && rw_size != 0)
        || key_size > MAX_PART
        || rw_size > MAX_PART
        || data_offset > MAX_PART
    {
        return Err(ERROR_INVALID_PARAMETER);
    }
    Ok(data_offset + key_size + rw_size)
}

/// Writes the request into `out`.
pub fn build(
    out: &mut [u8],
    module: &[u8],
    store: u32,
    action: u32,
    table: u32,
    key: &[u8],
    rw: &[u8],
    data_offset: usize,
) -> Result<(), u32> {
    let fields_end = module.len().wrapping_add(FIELDS_SIZE as usize);
    if module.len() > MAX_PART as usize
        || module.len() % 4 != 0
        || data_offset != fields_end
        || key.len() > MAX_PART as usize
        || rw.len() > MAX_PART as usize
        || out.len() != data_offset + key.len() + rw.len()
    {
        return Err(ERROR_INVALID_PARAMETER);
    }
    let mut at = 0usize;
    put(out, &mut at, module);
    for v in [store, action, table, key.len() as u32, rw.len() as u32] {
        put(out, &mut at, &v.to_le_bytes());
    }
    put(out, &mut at, key);
    put(out, &mut at, rw);
    Ok(())
}

/// Copies `src` to `out` at `*at` if it fits, and moves `*at` on.
fn put(out: &mut [u8], at: &mut usize, src: &[u8]) {
    let end = at.wrapping_add(src.len());
    if end >= *at && end <= out.len() {
        // SAFETY: [*at, end) lies inside `out`, and `src` is a distinct slice of that length.
        unsafe { core::ptr::copy_nonoverlapping(src.as_ptr(), out.as_mut_ptr().add(*at), src.len()) };
        *at = end;
    }
}

/// C ABI of [`request_size`]: `*size` receives the request size on success.
///
/// # Safety
/// `size` must be writable.
#[no_mangle]
pub unsafe extern "C" fn nsi_set_all_request_size(
    module_present: u8,
    key_present: u8,
    key_size: u32,
    rw_present: u8,
    rw_size: u32,
    data_offset: u32,
    size: *mut u32,
) -> u32 {
    if size.is_null() {
        return ERROR_INVALID_PARAMETER;
    }
    match request_size(module_present != 0, key_present != 0, key_size, rw_present != 0, rw_size, data_offset) {
        Ok(n) => {
            // SAFETY: checked non-null; the caller guarantees it is writable.
            unsafe { *size = n };
            ERROR_SUCCESS
        }
        Err(e) => e,
    }
}

/// C ABI of [`build`].
///
/// # Safety
/// Each pointer must be valid for its size (`out` writable); a null pointer is allowed only with
/// a size of zero.
#[no_mangle]
pub unsafe extern "C" fn nsi_set_all_build(
    out: *mut u8,
    out_size: u32,
    module: *const u8,
    module_size: u32,
    store: u32,
    action: u32,
    table: u32,
    key: *const u8,
    key_size: u32,
    rw: *const u8,
    rw_size: u32,
    data_offset: u32,
) -> u32 {
    if out.is_null() || module.is_null() || (key.is_null() && key_size != 0) || (rw.is_null() && rw_size != 0) {
        return ERROR_INVALID_PARAMETER;
    }
    // SAFETY: the caller guarantees each pointer covers its size; empty parts use a dangling slice.
    let (o, m, k, r) = unsafe {
        (
            core::slice::from_raw_parts_mut(out, out_size as usize),
            core::slice::from_raw_parts(module, module_size as usize),
            if key_size == 0 { &[][..] } else { core::slice::from_raw_parts(key, key_size as usize) },
            if rw_size == 0 { &[][..] } else { core::slice::from_raw_parts(rw, rw_size as usize) },
        )
    };
    match build(o, m, store, action, table, k, r, data_offset as usize) {
        Ok(()) => ERROR_SUCCESS,
        Err(e) => e,
    }
}

#[cfg(not(feature = "std"))]
#[panic_handler]
fn on_fatal(_: &core::panic::PanicInfo) -> ! {
    // Unreachable in a build that passes the FORBID_PANIC gate.
    loop {
        core::hint::spin_loop();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sizes() {
        assert_eq!(request_size(true, true, 8, true, 240, 44), Ok(292));
        assert_eq!(request_size(false, true, 8, true, 240, 44), Err(87));
        assert_eq!(request_size(true, false, 8, true, 240, 44), Err(87));
        assert_eq!(request_size(true, true, 8, false, 4, 44), Err(87));
        assert_eq!(request_size(true, true, 0x1_0001, true, 4, 44), Err(87));
        assert_eq!(request_size(true, false, 0, false, 0, 44), Ok(44));
    }

    #[test]
    fn layout() {
        let module = [0xAAu8; 24];
        let key = [1u8, 2, 3, 4, 5, 6, 7, 8];
        let rw = [9u8; 12];
        let mut out = vec![0u8; 44 + 8 + 12];
        assert_eq!(build(&mut out, &module, 1, 0, 2, &key, &rw, 44), Ok(()));
        assert_eq!(&out[..24], &module[..]);
        assert_eq!(&out[24..28], &1u32.to_le_bytes());
        assert_eq!(&out[28..32], &0u32.to_le_bytes());
        assert_eq!(&out[32..36], &2u32.to_le_bytes());
        assert_eq!(&out[36..40], &8u32.to_le_bytes());
        assert_eq!(&out[40..44], &12u32.to_le_bytes());
        assert_eq!(&out[44..52], &key[..]);
        assert_eq!(&out[52..], &rw[..]);
    }

    #[test]
    fn wrong_layout_is_refused() {
        let module = [0u8; 24];
        let mut out = vec![0u8; 60];
        assert_eq!(build(&mut out, &module, 1, 0, 2, &[0; 8], &[0; 8], 40), Err(87));
        assert_eq!(build(&mut out, &module, 1, 0, 2, &[0; 8], &[0; 9], 44), Err(87));
        assert_eq!(build(&mut out, &[0u8; 22], 1, 0, 2, &[0; 8], &[0; 8], 42), Err(87));
        let big = vec![0u8; 0x1_0004];
        assert_eq!(build(&mut out, &big, 1, 0, 2, &[0; 8], &[0; 8], 0x1_0004 + 20), Err(87));
    }
}
