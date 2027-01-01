//! Validation of the security descriptors WFP takes from its callers (the value of an
//! `ALE_USER_ID`-style condition): a self-relative descriptor, its owner and group
//! SIDs, its DACL and SACL and every ACE in them.
//!
//! The rules are those of `RtlValidRelativeSecurityDescriptor`, `RtlValidAcl` and `RtlValidSid`
//! (sdk/lib/rtl), in the same order, so both accept the same descriptors; the engine keeps the C
//! call as the oracle. Where the C code reads past the buffer under SEH and then fails the length
//! check that follows, this module fails first without reading: the result is the same, and an ACL
//! that claims more bytes than the descriptor holds is never walked, so nothing beyond the
//! descriptor is read.
//!
//! The descriptor is a condition value inside the I/O manager's system buffer of the filter add
//! request (METHOD_BUFFERED, see ioctl.rs): kernel memory the caller can no longer change, so this
//! check and the C one see the same bytes.
//!
//! The access decision itself stays `SeAccessCheck`; nothing here decides access.
//!
//! Every read is a bounds-checked `get`; panic-free.

/// `SECURITY_DESCRIPTOR_RELATIVE`: Revision, Sbz1, Control (u16), then the offsets of Owner,
/// Group, Sacl and Dacl (u32 each).
pub(crate) const SD_BYTES: usize = 20;
pub(crate) const SD_REVISION: u8 = 1;
pub(crate) const SE_DACL_PRESENT: u16 = 0x0004;
const SE_SACL_PRESENT: u16 = 0x0010;
pub(crate) const SE_SELF_RELATIVE: u16 = 0x8000;
pub(crate) const SD_OWNER: usize = 4;
pub(crate) const SD_GROUP: usize = 8;
pub(crate) const SD_SACL: usize = 12;
pub(crate) const SD_DACL: usize = 16;

/// `SID`: Revision, SubAuthorityCount, IdentifierAuthority[6], SubAuthority[]. `sizeof(SID)`
/// counts one sub-authority.
const SID_REVISION: u8 = 1;
const SID_MAX_SUB_AUTHORITIES: u8 = 15;
const SID_HEADER_BYTES: usize = 8;
const SID_BYTES: usize = 12;

/// `ACL`: AclRevision, Sbz1, AclSize (u16), AceCount (u16), Sbz2.
pub(crate) const ACL_BYTES: usize = 8;
pub(crate) const MIN_ACL_REVISION: u8 = 2;
const MAX_ACL_REVISION: u8 = 4;
const ACL_REVISION4: u8 = 4;

/// `ACE_HEADER`: AceType, AceFlags, AceSize (u16). A known ACE has the access mask after it,
/// then the SID; an object ACE has the mask, Flags (u32), the GUIDs Flags names, then the SID.
pub(crate) const ACE_HEADER_BYTES: usize = 4;
const KNOWN_ACE_SID: usize = 8;
const KNOWN_OBJECT_ACE_BYTES: usize = 16;
const OBJECT_ACE_FLAGS: usize = 8;
const OBJECT_ACE_OBJECT_TYPE: usize = 12;
const ACE_OBJECT_TYPE_PRESENT: u32 = 0x1;
const ACE_INHERITED_OBJECT_TYPE_PRESENT: u32 = 0x2;
const GUID_BYTES: usize = 16;

/// ACE types (winnt.h).
const ACCESS_MAX_MS_V2_ACE_TYPE: u8 = 0x3;
const ACCESS_ALLOWED_OBJECT_ACE_TYPE: u8 = 0x5;
const ACCESS_DENIED_OBJECT_ACE_TYPE: u8 = 0x6;
const SYSTEM_AUDIT_OBJECT_ACE_TYPE: u8 = 0x7;
const SYSTEM_ALARM_OBJECT_ACE_TYPE: u8 = 0x8;
const ACCESS_ALLOWED_CALLBACK_ACE_TYPE: u8 = 0x9;
const ACCESS_DENIED_CALLBACK_ACE_TYPE: u8 = 0xA;
const ACCESS_ALLOWED_CALLBACK_OBJECT_ACE_TYPE: u8 = 0xB;
const ACCESS_DENIED_CALLBACK_OBJECT_ACE_TYPE: u8 = 0xC;
const SYSTEM_AUDIT_CALLBACK_ACE_TYPE: u8 = 0xD;
const SYSTEM_ALARM_CALLBACK_ACE_TYPE: u8 = 0xE;
const SYSTEM_AUDIT_CALLBACK_OBJECT_ACE_TYPE: u8 = 0xF;
const SYSTEM_ALARM_CALLBACK_OBJECT_ACE_TYPE: u8 = 0x10;
const SYSTEM_MANDATORY_LABEL_ACE_TYPE: u8 = 0x11;
const SYSTEM_PROCESS_TRUST_LABEL_ACE_TYPE: u8 = 0x14;

fn byte(buffer: &[u8], at: usize) -> Option<u8> {
    buffer.get(at).copied()
}

fn read_u16(buffer: &[u8], at: usize) -> Option<u16> {
    let bytes: [u8; 2] = buffer.get(at..at.checked_add(2)?)?.try_into().ok()?;
    Some(u16::from_le_bytes(bytes))
}

fn read_u32(buffer: &[u8], at: usize) -> Option<u32> {
    let bytes: [u8; 4] = buffer.get(at..at.checked_add(4)?)?.try_into().ok()?;
    Some(u32::from_le_bytes(bytes))
}

/// `RtlLengthSid` of a SID whose count byte is `count`.
fn sid_length(count: u8) -> usize {
    SID_HEADER_BYTES + 4 * count as usize
}

/// `RtlValidSid`: the low nibble of the revision is 1, at most 15 sub-authorities. Needs the
/// first two bytes; the caller checks that the rest is there.
fn sid_header_is_valid(sid: &[u8]) -> bool {
    match (byte(sid, 0), byte(sid, 1)) {
        (Some(revision), Some(count)) => revision & 0xF == SID_REVISION && count <= SID_MAX_SUB_AUTHORITIES,
        _ => false,
    }
}

/// `RtlpValidateSDOffsetAndSize`: an offset past the header, inside the buffer, 4-aligned, with at
/// least `minimum` bytes after it. Returns the bytes from there to the end.
fn component(sd: &[u8], offset: u32, minimum: usize) -> Option<&[u8]> {
    let offset = offset as usize;
    if offset < SD_BYTES || offset >= sd.len() || sd.len() - offset < minimum || offset % 4 != 0 {
        return None;
    }
    sd.get(offset..)
}

/// One ACE at the start of `ace` (the rest of the ACL), in an ACL of revision `revision`.
/// Returns its size, or `None` if `RtlValidAcl` refuses it.
fn ace_size(ace: &[u8], revision: u8) -> Option<usize> {
    // The header must end before the ACL does (`>=` in RtlValidAcl)
    if ACE_HEADER_BYTES >= ace.len() {
        return None;
    }
    let kind = byte(ace, 0)?;
    let size = read_u16(ace, 2)? as usize;
    if size % 2 != 0 || size > ace.len() {
        return None;
    }

    let known = kind <= ACCESS_MAX_MS_V2_ACE_TYPE
        || kind == ACCESS_ALLOWED_CALLBACK_ACE_TYPE
        || kind == ACCESS_DENIED_CALLBACK_ACE_TYPE
        || kind == SYSTEM_AUDIT_CALLBACK_ACE_TYPE
        || kind == SYSTEM_ALARM_CALLBACK_ACE_TYPE
        || (SYSTEM_MANDATORY_LABEL_ACE_TYPE..=SYSTEM_PROCESS_TRUST_LABEL_ACE_TYPE).contains(&kind);
    let object = matches!(
        kind,
        ACCESS_ALLOWED_OBJECT_ACE_TYPE
            | ACCESS_DENIED_OBJECT_ACE_TYPE
            | SYSTEM_AUDIT_OBJECT_ACE_TYPE
            | SYSTEM_ALARM_OBJECT_ACE_TYPE
            | ACCESS_ALLOWED_CALLBACK_OBJECT_ACE_TYPE
            | ACCESS_DENIED_CALLBACK_OBJECT_ACE_TYPE
            | SYSTEM_AUDIT_CALLBACK_OBJECT_ACE_TYPE
            | SYSTEM_ALARM_CALLBACK_OBJECT_ACE_TYPE
    );

    if known {
        if size % 4 != 0 || size < ACE_HEADER_BYTES || size < KNOWN_ACE_SID + SID_HEADER_BYTES {
            return None;
        }
        let sid = ace.get(KNOWN_ACE_SID..size)?;
        // RtlValidAcl checks the revision exactly here, not its low nibble
        let (sid_revision, count) = (byte(sid, 0)?, byte(sid, 1)?);
        if sid_revision != SID_REVISION || count > SID_MAX_SUB_AUTHORITIES || size < KNOWN_ACE_SID + sid_length(count) {
            return None;
        }
    } else if object {
        if revision < ACL_REVISION4 || size % 4 != 0 || size < KNOWN_OBJECT_ACE_BYTES {
            return None;
        }
        let flags = read_u32(ace, OBJECT_ACE_FLAGS)?;
        let mut guids = 0;
        if flags & ACE_OBJECT_TYPE_PRESENT != 0 {
            guids += GUID_BYTES;
        }
        if flags & ACE_INHERITED_OBJECT_TYPE_PRESENT != 0 {
            guids += GUID_BYTES;
        }
        let sid_at = OBJECT_ACE_OBJECT_TYPE + guids;
        if size < sid_at + SID_HEADER_BYTES {
            return None;
        }
        let sid = ace.get(sid_at..size)?;
        let (sid_revision, count) = (byte(sid, 0)?, byte(sid, 1)?);
        if sid_revision != SID_REVISION || count > SID_MAX_SUB_AUTHORITIES || size < sid_at + sid_length(count) {
            return None;
        }
    } else if size < ACE_HEADER_BYTES {
        return None;
    }
    Some(size)
}

/// `RtlValidAcl`, on an ACL that has to fit in `available` (the bytes from its offset to the end
/// of the descriptor), followed by the descriptor's own `Length < AclSize` check.
fn acl_is_valid(available: &[u8]) -> bool {
    let (revision, size, count) = match (byte(available, 0), read_u16(available, 2), read_u16(available, 4)) {
        (Some(revision), Some(size), Some(count)) => (revision, size as usize, count),
        _ => return false,
    };
    if !(MIN_ACL_REVISION..=MAX_ACL_REVISION).contains(&revision) || size % 2 != 0 || size < ACL_BYTES {
        return false;
    }
    // The C code walks the ACL first and checks the size against the descriptor after; an ACL
    // larger than what is left fails either way
    let acl = match available.get(..size) {
        Some(acl) => acl,
        None => return false,
    };
    let mut at = ACL_BYTES;
    for _ in 0..count {
        let rest = match acl.get(at..) {
            Some(rest) => rest,
            None => return false,
        };
        match ace_size(rest, revision) {
            Some(ace) => at += ace,
            None => return false,
        }
    }
    true
}

/// `RtlValidRelativeSecurityDescriptor(sd, sd.len(), 0)`.
pub fn relative_sd_is_valid(sd: &[u8]) -> bool {
    if sd.len() < SD_BYTES {
        return false;
    }
    let (revision, control) = match (byte(sd, 0), read_u16(sd, 2)) {
        (Some(revision), Some(control)) => (revision, control),
        _ => return false,
    };
    if revision != SD_REVISION || control & SE_SELF_RELATIVE == 0 {
        return false;
    }
    let offsets = (read_u32(sd, SD_OWNER), read_u32(sd, SD_GROUP), read_u32(sd, SD_SACL), read_u32(sd, SD_DACL));
    let (owner, group, sacl, dacl) = match offsets {
        (Some(owner), Some(group), Some(sacl), Some(dacl)) => (owner, group, sacl, dacl),
        _ => return false,
    };

    for offset in [owner, group] {
        if offset == 0 {
            continue;
        }
        let sid = match component(sd, offset, SID_BYTES) {
            Some(sid) => sid,
            None => return false,
        };
        if !sid_header_is_valid(sid) {
            return false;
        }
        match byte(sid, 1) {
            Some(count) if sid.len() >= sid_length(count) => {}
            _ => return false,
        }
    }
    for (present, offset) in [(SE_DACL_PRESENT, dacl), (SE_SACL_PRESENT, sacl)] {
        if control & present == 0 || offset == 0 {
            continue;
        }
        match component(sd, offset, ACL_BYTES) {
            Some(acl) if acl_is_valid(acl) => {}
            _ => return false,
        }
    }
    true
}

/// C entry point (engine.c): `RtlValidRelativeSecurityDescriptor(buffer, length, 0)`.
///
/// # Safety
/// `buffer` must point to `length` readable bytes that do not change during the call.
#[no_mangle]
pub unsafe extern "C" fn wfp_sd_valid_relative(buffer: *const u8, length: u32) -> u8 {
    if buffer.is_null() || length as usize > isize::MAX as usize {
        return 0;
    }
    // SAFETY: the caller passes a buffer of `length` bytes (see above).
    let sd = unsafe { core::slice::from_raw_parts(buffer, length as usize) };
    relative_sd_is_valid(sd) as u8
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sid(count: u8) -> Vec<u8> {
        let mut sid = vec![1, count, 0, 0, 0, 0, 0, 5];
        for index in 0..count {
            sid.extend((18u32 + index as u32).to_le_bytes());
        }
        sid
    }

    fn known_ace(kind: u8, sid: &[u8]) -> Vec<u8> {
        let size = (8 + sid.len() + 3) & !3;
        let mut ace = vec![kind, 0];
        ace.extend((size as u16).to_le_bytes());
        ace.extend(0x1000_0000u32.to_le_bytes());
        ace.extend(sid);
        ace.resize(size, 0);
        ace
    }

    fn object_ace(kind: u8, flags: u32, sid: &[u8]) -> Vec<u8> {
        let guids = (flags & 1 != 0) as usize * 16 + (flags & 2 != 0) as usize * 16;
        let size = (12 + guids + sid.len() + 3) & !3;
        let mut ace = vec![kind, 0];
        ace.extend((size as u16).to_le_bytes());
        ace.extend(1u32.to_le_bytes());
        ace.extend(flags.to_le_bytes());
        ace.extend(std::iter::repeat(0xAB).take(guids));
        ace.extend(sid);
        ace.resize(size, 0);
        ace
    }

    fn acl(revision: u8, aces: &[Vec<u8>]) -> Vec<u8> {
        let body: Vec<u8> = aces.concat();
        let size = 8 + body.len();
        let mut acl = vec![revision, 0];
        acl.extend((size as u16).to_le_bytes());
        acl.extend((aces.len() as u16).to_le_bytes());
        acl.extend([0, 0]);
        acl.extend(body);
        acl
    }

    /// Header, then owner, group, DACL and SACL in that order, each 4-aligned.
    fn sd(control: u16, owner: Option<&[u8]>, group: Option<&[u8]>, dacl: Option<&[u8]>, sacl: Option<&[u8]>) -> Vec<u8> {
        let mut sd = vec![1, 0];
        sd.extend((control | SE_SELF_RELATIVE).to_le_bytes());
        sd.resize(SD_BYTES, 0);
        let place = |sd: &mut Vec<u8>, field: usize, part: Option<&[u8]>| {
            if let Some(part) = part {
                let at = sd.len() as u32;
                sd[field..field + 4].copy_from_slice(&at.to_le_bytes());
                sd.extend(part);
                sd.resize((sd.len() + 3) & !3, 0);
            }
        };
        place(&mut sd, SD_OWNER, owner);
        place(&mut sd, SD_GROUP, group);
        place(&mut sd, SD_DACL, dacl);
        place(&mut sd, SD_SACL, sacl);
        sd
    }

    fn put_u16(buffer: &mut [u8], at: usize, value: u16) {
        buffer[at..at + 2].copy_from_slice(&value.to_le_bytes());
    }

    fn put_u32(buffer: &mut [u8], at: usize, value: u32) {
        buffer[at..at + 4].copy_from_slice(&value.to_le_bytes());
    }

    #[test]
    fn header() {
        assert!(relative_sd_is_valid(&sd(0, None, None, None, None)));
        assert!(!relative_sd_is_valid(&sd(0, None, None, None, None)[..19]));
        let mut bad = sd(0, None, None, None, None);
        bad[0] = 2;
        assert!(!relative_sd_is_valid(&bad));
        let mut absolute = sd(0, None, None, None, None);
        put_u16(&mut absolute, 2, 0);
        assert!(!relative_sd_is_valid(&absolute));
    }

    #[test]
    fn owner_and_group() {
        let everyone = [1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0];
        assert!(relative_sd_is_valid(&sd(0, Some(&sid(2)), Some(&everyone), None, None)));
        // The low nibble of the revision is what counts for an owner, as in RtlValidSid
        let mut odd = sid(1);
        odd[0] = 0x11;
        assert!(relative_sd_is_valid(&sd(0, Some(&odd), None, None, None)));
        odd[0] = 2;
        assert!(!relative_sd_is_valid(&sd(0, Some(&odd), None, None, None)));
        let mut many = sid(1);
        many[1] = 16;
        assert!(!relative_sd_is_valid(&sd(0, None, Some(&many), None, None)));
        // Owner offset into the header, misaligned, at the end, too close to the end
        let good = sd(0, Some(&sid(1)), None, None, None);
        for offset in [4u32, 21, good.len() as u32, good.len() as u32 - 8] {
            let mut bad = good.clone();
            put_u32(&mut bad, SD_OWNER, offset);
            assert!(!relative_sd_is_valid(&bad), "owner at {offset}");
        }
        // A count that runs past the end
        let mut long = good.clone();
        long[SD_BYTES + 1] = 3;
        assert!(!relative_sd_is_valid(&long));
    }

    #[test]
    fn acls() {
        let allow = known_ace(0, &sid(1));
        let dacl = acl(2, &[allow.clone(), known_ace(1, &sid(3))]);
        assert!(relative_sd_is_valid(&sd(SE_DACL_PRESENT, None, None, Some(&dacl), None)));
        // Not present: its offset is not looked at
        let mut ignored = sd(0, None, None, None, None);
        put_u32(&mut ignored, SD_DACL, 0xFFFF_FFF0);
        assert!(relative_sd_is_valid(&ignored));
        // Present with offset 0: a NULL DACL
        assert!(relative_sd_is_valid(&sd(SE_DACL_PRESENT, None, None, None, None)));
        // Revisions
        for revision in [0u8, 1, 5] {
            let dacl = acl(revision, &[allow.clone()]);
            assert!(!relative_sd_is_valid(&sd(SE_DACL_PRESENT, None, None, Some(&dacl), None)), "revision {revision}");
        }
        // AclSize odd, too small, larger than the descriptor
        let good = sd(SE_DACL_PRESENT, None, None, Some(&dacl), None);
        for size in [9u16, 6, 0x400] {
            let mut bad = good.clone();
            put_u16(&mut bad, SD_BYTES + 2, size);
            assert!(!relative_sd_is_valid(&bad), "size {size}");
        }
        // More ACEs than the ACL holds
        let mut bad = good.clone();
        put_u16(&mut bad, SD_BYTES + 4, 3);
        assert!(!relative_sd_is_valid(&bad));
        // A SACL is checked the same way
        let sacl = acl(2, &[known_ace(2, &sid(1))]);
        assert!(relative_sd_is_valid(&sd(SE_SACL_PRESENT, None, None, None, Some(&sacl))));
        let mut bad = sd(SE_SACL_PRESENT, None, None, None, Some(&sacl));
        bad[SD_BYTES] = 9;
        assert!(!relative_sd_is_valid(&bad));
    }

    #[test]
    fn known_aces() {
        let check = |ace: Vec<u8>| relative_sd_is_valid(&sd(SE_DACL_PRESENT, None, None, Some(&acl(2, &[ace])), None));
        for kind in [0u8, 1, 2, 3, 9, 0xA, 0xD, 0xE, 0x11, 0x12, 0x13, 0x14] {
            assert!(check(known_ace(kind, &sid(1))), "type {kind}");
        }
        // The ACE's own SID must have revision 1 exactly
        let mut ace = known_ace(0, &sid(1));
        ace[8] = 0x11;
        assert!(!check(ace));
        // Too many sub-authorities, or more than the ACE holds
        let mut ace = known_ace(0, &sid(1));
        ace[9] = 16;
        assert!(!check(ace));
        let mut ace = known_ace(0, &sid(1));
        ace[9] = 2;
        assert!(!check(ace));
        // Size not a multiple of 4, or too small for a SID header
        let mut ace = known_ace(0, &sid(1));
        ace.extend([0, 0]);
        put_u16(&mut ace, 2, 22);
        assert!(!check(ace));
        let ace = vec![0, 0, 12, 0, 0, 0, 0, 0, 1, 0, 0, 0];
        assert!(!check(ace));
    }

    #[test]
    fn object_aces() {
        let check = |revision: u8, ace: Vec<u8>| {
            relative_sd_is_valid(&sd(SE_DACL_PRESENT, None, None, Some(&acl(revision, &[ace])), None))
        };
        for flags in [0u32, 1, 2, 3] {
            for kind in [5u8, 6, 7, 8, 0xB, 0xC, 0xF, 0x10] {
                assert!(check(4, object_ace(kind, flags, &sid(2))), "type {kind} flags {flags}");
                // Only in a revision 4 ACL
                assert!(!check(3, object_ace(kind, flags, &sid(2))), "type {kind} flags {flags}");
            }
        }
        // GUIDs named by Flags that are not there
        let mut ace = object_ace(5, 0, &sid(1));
        put_u32(&mut ace, 8, 3);
        assert!(!check(4, ace));
        let mut ace = object_ace(5, 1, &sid(1));
        ace[12 + 16] = 2;
        assert!(!check(4, ace));
    }

    #[test]
    fn unknown_aces_need_only_a_header() {
        let mut ace = vec![4u8, 0, 8, 0, 0, 0, 0, 0];
        assert!(relative_sd_is_valid(&sd(SE_DACL_PRESENT, None, None, Some(&acl(2, &[ace.clone()])), None)));
        // The header has to end before the ACL does
        ace.truncate(4);
        put_u16(&mut ace, 2, 4);
        assert!(!relative_sd_is_valid(&sd(SE_DACL_PRESENT, None, None, Some(&acl(2, &[ace])), None)));
    }

    #[test]
    fn null_from_c() {
        assert_eq!(unsafe { wfp_sd_valid_relative(core::ptr::null(), 20) }, 0);
        let good = sd(0, None, None, None, None);
        assert_eq!(unsafe { wfp_sd_valid_relative(good.as_ptr(), good.len() as u32) }, 1);
    }

    /// Mutation fuzzing: never a panic, and an accepted descriptor keeps its parts inside it.
    #[test]
    fn fuzz_mutations() {
        let mut seed: u64 = 0x9E37_79B9_7F4A_7C15;
        let mut next = move || {
            seed ^= seed << 13;
            seed ^= seed >> 7;
            seed ^= seed << 17;
            seed
        };
        let dacl = acl(4, &[known_ace(0, &sid(2)), object_ace(5, 3, &sid(1)), known_ace(0x11, &sid(1))]);
        let sacl = acl(2, &[known_ace(2, &sid(1))]);
        let base = sd(SE_DACL_PRESENT | SE_SACL_PRESENT, Some(&sid(3)), Some(&sid(1)), Some(&dacl), Some(&sacl));
        assert!(relative_sd_is_valid(&base));
        let mut accepted = 0;
        for _ in 0..200_000 {
            let mut sd = base.clone();
            for _ in 0..(1 + next() % 3) {
                let at = (next() % sd.len() as u64) as usize;
                sd[at] = next() as u8;
            }
            if next() % 8 == 0 {
                let keep = (next() % (sd.len() as u64 + 1)) as usize;
                sd.truncate(keep);
            }
            if relative_sd_is_valid(&sd) {
                accepted += 1;
                let control = read_u16(&sd, 2).unwrap();
                let parts = [
                    (SD_OWNER, true),
                    (SD_GROUP, true),
                    (SD_DACL, control & SE_DACL_PRESENT != 0),
                    (SD_SACL, control & SE_SACL_PRESENT != 0),
                ];
                for (field, used) in parts {
                    let offset = read_u32(&sd, field).unwrap() as usize;
                    if used && offset != 0 {
                        assert!(offset >= SD_BYTES && offset < sd.len() && offset % 4 == 0, "{field} at {offset}");
                    }
                }
            }
        }
        assert!(accepted > 1_000, "only {accepted} accepted");
    }
}
