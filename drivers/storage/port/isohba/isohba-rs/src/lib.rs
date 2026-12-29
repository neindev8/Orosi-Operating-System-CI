//! SCSI CD-ROM responses of a virtual DVD-ROM that holds an ISO image.
//! Every byte table is the Win11 26100 measurement in ISO-DEVICE-SPEC.md.
#![cfg_attr(not(feature = "std"), no_std)]

pub mod ffi;

pub const BLOCK: usize = 2048;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Sense {
    pub key: u8,
    pub asc: u8,
    pub ascq: u8,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Status {
    Good,
    /// CHECK CONDITION with sense data.
    Check(Sense),
    /// CHECK CONDITION that returns no sense bytes (measured for WRITE, SYNC CACHE, REPORT KEY).
    CheckNoSense,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Response {
    pub status: Status,
    /// Bytes written to the output buffer.
    pub len: usize,
    /// For READ: first block and block count the caller must copy from the image.
    pub read: Option<(u32, u32)>,
    /// START STOP UNIT asked to eject: the caller drops the media.
    pub eject: bool,
}

#[derive(Clone, Copy)]
pub struct Disc {
    pub blocks: u32,
    /// Per-attach identifier carried by VPD 0x83.
    pub id: [u8; 16],
    pub present: bool,
}

const fn chk(key: u8, asc: u8, ascq: u8) -> Status {
    Status::Check(Sense { key, asc, ascq })
}
const INVALID_FIELD: Status = chk(5, 0x24, 0);
const NOT_PRESENT: Status = chk(2, 0x3A, 2);

fn done(status: Status, len: usize) -> Response {
    Response { status, len, read: None, eject: false }
}

fn b(c: &[u8], at: usize) -> u8 {
    c.get(at).copied().unwrap_or(0)
}

fn be16(c: &[u8], at: usize) -> usize {
    ((b(c, at) as usize) << 8) | b(c, at + 1) as usize
}

/// Copy `src` into `dst` at `at`, ignoring whatever does not fit.
fn set(dst: &mut [u8], at: usize, src: &[u8]) {
    for (i, v) in src.iter().enumerate() {
        if let Some(d) = dst.get_mut(at + i) {
            *d = *v;
        }
    }
}

/// Copy `data` into `out`, cut to the CDB allocation length and the buffer size.
fn reply(out: &mut [u8], data: &[u8], alloc: usize) -> Response {
    let n = data.len().min(alloc).min(out.len());
    set(out, 0, data.get(..n).unwrap_or(&[]));
    done(Status::Good, n)
}

const INQUIRY_STD: [u8; 36] = [
    0x05, 0x80, 0x00, 0x02, 0x1f, 0x00, 0x00, 0x00, b'M', b's', b'f', b't', b' ', b' ', b' ', b' ', b'V', b'i', b'r',
    b't', b'u', b'a', b'l', b' ', b'D', b'V', b'D', b'-', b'R', b'O', b'M', b' ', b'1', b'.', b'0', b' ',
];

const GET_CONFIG: [u8; 96] = [
    0x00, 0x00, 0x00, 0x5c, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x03, 0x08, 0x00, 0x10, 0x01, 0x00, 0x00, 0x08, 0x00,
    0x00, 0x00, 0x01, 0x0b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x02, 0x07, 0x04, 0x02, 0x00,
    0x00, 0x00, 0x00, 0x03, 0x07, 0x04, 0x39, 0x00, 0x00, 0x00, 0x00, 0x10, 0x01, 0x08, 0x00, 0x00, 0x08, 0x00, 0x00,
    0x10, 0x01, 0x00, 0x00, 0x1e, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1f, 0x05, 0x04, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x03, 0x00, 0x01, 0x05, 0x07, 0x04, 0x01, 0x00, 0x02, 0x00, 0x01, 0x07, 0x15, 0x04, 0x10, 0x00, 0x00,
    0x00,
];

const DISC_INFO: [u8; 34] = [
    0x00, 0x20, 0x0e, 0x01, 0x01, 0x01, 0x01, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0,
];

const MODE_ALL: [u8; 44] = [
    0x00, 0x2a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0a, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x1a, 0x0a, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0x1d, 0x0a, 0, 0, 0, 0, 0, 0x05, 0x00, 0x14, 0x00, 0x0a,
];

fn put_be32(buf: &mut [u8], at: usize, v: u32) {
    set(buf, at, &v.to_be_bytes());
}

/// Execute one CDB against the disc. `out` receives the data-in bytes.
pub fn execute(cdb: &[u8], disc: &Disc, out: &mut [u8]) -> Response {
    if cdb.is_empty() {
        return done(INVALID_FIELD, 0);
    }
    let op = b(cdb, 0);
    let need = |n: usize| cdb.len() >= n;
    // Commands that work without media.
    match op {
        0x12 if need(5) => return inquiry(cdb, disc, out),
        0x46 if need(9) => return get_config(cdb, out),
        0x4A if need(9) => return gesn(cdb, disc, out),
        0x5A if need(9) => return mode_sense(cdb, out),
        0x2A | 0x35 | 0xA4 | 0xAA => return done(Status::CheckNoSense, 0),
        0x1E => return done(Status::Good, 0),
        0x1B => {
            let mut r = done(Status::Good, 0);
            r.eject = b(cdb, 4) & 3 == 2;
            return r;
        }
        _ => {}
    }
    if !disc.present {
        return done(NOT_PRESENT, 0);
    }
    let last = disc.blocks.saturating_sub(1);
    match op {
        0x00 => done(Status::Good, 0),
        0x25 => {
            let mut d = [0u8; 8];
            put_be32(&mut d, 0, last);
            put_be32(&mut d, 4, BLOCK as u32);
            reply(out, &d, 8)
        }
        0x43 if need(9) => read_toc(cdb, last, out),
        0x51 if need(9) => reply(out, &DISC_INFO, be16(cdb, 7)),
        0x52 if need(9) => {
            let mut d = [0u8; 40];
            d[1] = 0x2e;
            d[2] = 1;
            d[3] = 1;
            d[5] = 4;
            d[6] = 0x21;
            d[23] = 0x10;
            put_be32(&mut d, 24, last);
            reply(out, &d, be16(cdb, 7))
        }
        0xAD if need(10) => reply(out, &[0x08, 0x02, 0, 0], be16(cdb, 8)),
        0x28 if need(9) => do_read(be32(cdb, 2) as u64, be16(cdb, 7) as u64, disc),
        0xA8 if need(10) => do_read(be32(cdb, 2) as u64, be32(cdb, 6) as u64, disc),
        _ => done(INVALID_OPCODE, 0),
    }
}

const INVALID_OPCODE: Status = chk(5, 0x20, 0);

fn be32(c: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b(c, at), b(c, at + 1), b(c, at + 2), b(c, at + 3)])
}

fn do_read(lba: u64, count: u64, disc: &Disc) -> Response {
    if lba + count > disc.blocks as u64 {
        return done(chk(5, 0x21, 0), 0);
    }
    // The transfer length must fit the 32-bit length of the miniport and of usize on i386.
    if count * BLOCK as u64 > u32::MAX as u64 {
        return done(INVALID_FIELD, 0);
    }
    Response { status: Status::Good, len: (count as u32 as usize) * BLOCK, read: Some((lba as u32, count as u32)), eject: false }
}

fn inquiry(cdb: &[u8], disc: &Disc, out: &mut [u8]) -> Response {
    let alloc = be16(cdb, 3);
    if b(cdb, 1) & 1 == 0 {
        return reply(out, &INQUIRY_STD, alloc);
    }
    match b(cdb, 2) {
        0x00 => reply(out, &[0x05, 0x00, 0x00, 0x02, 0x00, 0x83], alloc),
        0x83 => {
            let mut d = [0u8; 32];
            set(&mut d, 0, &[0x05, 0x83, 0x00, 0x1c, 0x01, 0x01, 0x00, 0x18]);
            set(&mut d, 8, b"MSFT    ");
            set(&mut d, 16, &disc.id);
            reply(out, &d, alloc)
        }
        _ => done(INVALID_FIELD, 0),
    }
}

fn get_config(cdb: &[u8], out: &mut [u8]) -> Response {
    let alloc = be16(cdb, 7);
    let rt = b(cdb, 1) & 3;
    let start = be16(cdb, 2);
    if rt == 2 && start == 0 {
        return reply(out, GET_CONFIG.get(..20).unwrap_or(&[]), alloc).fix_len(out, 0x10);
    }
    if rt == 0 && start == 0 {
        return reply(out, &GET_CONFIG, alloc);
    }
    done(INVALID_FIELD, 0)
}

impl Response {
    /// Patch the data length field of a shortened GET CONFIGURATION reply.
    fn fix_len(self, out: &mut [u8], data_len: u8) -> Self {
        if let (true, Some(x)) = (self.len >= 4, out.get_mut(3)) {
            *x = data_len;
        }
        self
    }
}

fn read_toc(cdb: &[u8], last: u32, out: &mut [u8]) -> Response {
    let alloc = be16(cdb, 7);
    match b(cdb, 2) & 0x0f {
        0 => {
            let mut d = [0u8; 20];
            set(&mut d, 0, &[0x00, 0x12, 0x01, 0x01, 0x00, 0x14, 0x01, 0x00]);
            set(&mut d, 12, &[0x00, 0x14, 0xaa, 0x00]);
            put_be32(&mut d, 16, last);
            reply(out, &d, alloc)
        }
        1 => reply(out, &[0x00, 0x0a, 0x01, 0x01, 0x00, 0x14, 0x01, 0x00, 0, 0, 0, 0], alloc),
        _ => done(INVALID_FIELD, 0),
    }
}

fn mode_sense(cdb: &[u8], out: &mut [u8]) -> Response {
    match b(cdb, 2) & 0x3f {
        0x3f => reply(out, &MODE_ALL, be16(cdb, 7)),
        _ => done(INVALID_FIELD, 0),
    }
}

fn gesn(cdb: &[u8], disc: &Disc, out: &mut [u8]) -> Response {
    let media = if disc.present { 0x02 } else { 0x00 };
    reply(out, &[0x00, 0x06, 0x04, 0x7e, 0x00, media, 0x00, 0x00], be16(cdb, 7))
}
