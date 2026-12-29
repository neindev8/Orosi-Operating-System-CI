//! C entry for the miniport: one call per CDB. All pointers are checked for null only; the
//! miniport owns their lifetime.
use crate::{execute, Disc, Status};

#[repr(C)]
pub struct IsoDisc {
    pub blocks: u32,
    pub present: u32,
    pub id: [u8; 16],
}

/// status: 0 good, 1 check condition with sense, 2 check condition without sense.
#[repr(C)]
pub struct IsoResponse {
    pub status: u32,
    pub key: u8,
    pub asc: u8,
    pub ascq: u8,
    pub reserved: u8,
    pub len: u32,
    pub read_valid: u32,
    pub read_lba: u32,
    pub read_count: u32,
}

/// # Safety
/// `cdb`/`out` must be valid for `cdb_len`/`out_len` bytes, `disc` and `resp` valid objects.
#[no_mangle]
pub unsafe extern "C" fn IsoHbaExecute(
    cdb: *const u8,
    cdb_len: u32,
    disc: *const IsoDisc,
    out: *mut u8,
    out_len: u32,
    resp: *mut IsoResponse,
) -> u32 {
    if cdb.is_null() || disc.is_null() || resp.is_null() || (out.is_null() && out_len != 0) {
        return 1;
    }
    let c = core::slice::from_raw_parts(cdb, cdb_len as usize);
    let o: &mut [u8] = if out.is_null() { &mut [] } else { core::slice::from_raw_parts_mut(out, out_len as usize) };
    let d = &*disc;
    let r = execute(c, &Disc { blocks: d.blocks, id: d.id, present: d.present != 0 }, o);
    let w = &mut *resp;
    (w.status, w.key, w.asc, w.ascq) = match r.status {
        Status::Good => (0, 0, 0, 0),
        Status::Check(s) => (1, s.key, s.asc, s.ascq),
        Status::CheckNoSense => (2, 0, 0, 0),
    };
    w.reserved = r.eject as u8;
    w.len = r.len as u32;
    (w.read_valid, w.read_lba, w.read_count) = match r.read {
        Some((l, n)) => (1, l, n),
        None => (0, 0, 0),
    };
    0
}

#[cfg(not(feature = "std"))]
#[panic_handler]
fn on_fatal(_: &core::panic::PanicInfo) -> ! {
    // Unreachable by construction (FORBID_PANIC gate); a stop would need the miniport's bugcheck.
    loop {}
}
