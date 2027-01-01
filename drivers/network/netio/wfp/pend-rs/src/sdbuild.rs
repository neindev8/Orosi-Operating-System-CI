//! Building the security descriptors the WFP engine puts on the objects it stores.
//!
//! What Windows 11 26100 actually does, measured rather than derived (the capture is filed with
//! this work; see the card's evidence):
//!
//! * the engine itself carries `O:LS G:LS` and a protected, auto-inherited DACL holding
//!   Administrators at 0xf07ff plus an inheritable generic-all ace, Network Config Operators at
//!   0x307ff, a pair of service SIDs, and Everyone at read/write-owner inheritable;
//! * an object added with NO descriptor gets `O:BA`, the caller's primary group, and a DACL that
//!   is exactly the engine's INHERITABLE aces, each marked inherited;
//! * an object added WITH an explicit DACL keeps those aces AND still has the inherited ones
//!   appended. The descriptor is auto-inherited, not protected.
//!
//! The third point is the one to keep in mind before "fixing" anything here: a caller that passes
//! `D:(A;;GA;;;SY)` does NOT get a SYSTEM-only object. Administrators and Network Config Operators
//! keep what they inherit from the engine. That is Windows behaviour and it is deliberate here.
//!
//! Nothing in this module decides access - it only lays out bytes. The decision stays with
//! `SeAccessCheck` on the C side, as in [`crate::sd`], and the memory is the caller's: every
//! function writes into a buffer it is given and reports how much it used.

use crate::sd::{
    ACE_HEADER_BYTES, ACL_BYTES, MIN_ACL_REVISION, SD_BYTES, SD_DACL, SD_GROUP, SD_OWNER,
    SD_REVISION, SD_SACL, SE_DACL_PRESENT, SE_SELF_RELATIVE,
};

/// `SE_DACL_AUTO_INHERITED`: the measured descriptors carry it. `SE_DACL_PROTECTED` is
/// deliberately NOT set on a stored object - that is what lets the engine's aces be appended.
const SE_DACL_AUTO_INHERITED: u16 = 0x0400;

const ACCESS_ALLOWED_ACE_TYPE: u8 = 0x00;
const INHERITED_ACE: u8 = 0x10;

/// The masks exactly as they were measured, read off the descriptor of a stored object:
///
/// ```text
/// O:BA G:<primary group> D:AI(A;ID;0xf07ff;;;BA)(A;ID;0x307ff;;;NO)
///                           ... six (A;ID;0x307ff|0x203f4;;;S-1-5-80-...) service aces ...
///                           (A;ID;RPDT;;;WD)
/// ```
///
/// They are NOT derived from the `FWPM_ACTRL_*` constants. A decomposition exists - 0xf07ff is
/// all eleven access rights plus DELETE, READ_CONTROL, WRITE_DAC and WRITE_OWNER; 0x307ff is the
/// same without the two write-security rights; RPDT is CLASSIFY|OPEN and nothing else - but that
/// is ARITHMETIC over the header constants, not something Windows reports: there is no API that
/// names the bits of a mask. So the numbers are what is measured and the names are a reading of
/// them, which is the wrong way round to build a firewall's access policy from.
const MASK_ADMINS: u32 = 0x000f_07ff;
const MASK_NETWORK_CONFIG_OPS: u32 = 0x0003_07ff;
/// `RPDT` in the measured descriptor: `FWPM_ACTRL_CLASSIFY | FWPM_ACTRL_OPEN`, nothing more. This
/// one ace is why opening the engine succeeds for any user at all while everything else is refused.
const MASK_EVERYONE: u32 = 0x0000_0050;

/// Well-known SIDs, self-relative: revision, sub-authority count, a six-byte big-endian identifier
/// authority, then each sub-authority little-endian.
/// `S-1-5-32-544`, Administrators.
const SID_ADMINS: [u8; 16] = [1, 2, 0, 0, 0, 0, 0, 5, 32, 0, 0, 0, 32, 2, 0, 0];
/// `S-1-5-32-556`, Network Configuration Operators.
const SID_NETWORK_CONFIG_OPS: [u8; 16] = [1, 2, 0, 0, 0, 0, 0, 5, 32, 0, 0, 0, 44, 2, 0, 0];
/// `S-1-1-0`, Everyone.
const SID_EVERYONE: [u8; 12] = [1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0];

/// One inherited ace: the mask and the SID it grants to.
struct Ace {
    mask: u32,
    sid: &'static [u8],
}

/// The aces a stored object inherits from the engine, in the order the capture prints them.
///
/// The measured descriptor holds six more, each for an `S-1-5-80-...` service account belonging to
/// a Windows service (the base filtering engine and its neighbours). They are deliberately not
/// reproduced: those services do not exist here, so the aces would name principals no token on
/// this system can ever present. An ace that can never match is not parity, it is noise in a
/// security descriptor - and a reader would reasonably take it for a granted right. When a service
/// of ours needs access, it gets an ace because of that, not because Windows has one.
const INHERITED_ACES: [Ace; 3] = [
    Ace { mask: MASK_ADMINS, sid: &SID_ADMINS },
    Ace { mask: MASK_NETWORK_CONFIG_OPS, sid: &SID_NETWORK_CONFIG_OPS },
    Ace { mask: MASK_EVERYONE, sid: &SID_EVERYONE },
];

/// A bounds-checked, panic-free writer over the caller's buffer.
///
/// Every write goes through `get_mut`, so nothing here can panic: the crate is built with
/// FORBID_PANIC and a reachable panic fails the build. Indexing with `out[i]` would insert exactly
/// such a panic, and a kernel driver has nowhere to unwind to anyway - a refusal is the only
/// sensible answer to a buffer that is too small.
///
/// The bytes go out through a volatile write. `copy_from_slice` lowers to a call to `memcpy` for
/// runs of this size, and the crate's permitted external symbols do not include it, so the build
/// fails rather than quietly pulling in a C runtime. A volatile write is never recognised as a
/// copy idiom. These descriptors are tens of bytes and are built once per object.
struct Writer<'a> {
    buf: &'a mut [u8],
    at: usize,
}

impl<'a> Writer<'a> {
    fn new(buf: &'a mut [u8]) -> Self {
        Writer { buf, at: 0 }
    }

    /// Writes one byte at an absolute offset, leaving the cursor alone.
    fn put_u8_at(&mut self, at: usize, value: u8) -> Option<()> {
        let slot = self.buf.get_mut(at)?;
        unsafe { core::ptr::write_volatile(slot, value) };
        Some(())
    }

    fn put_bytes_at(&mut self, at: usize, src: &[u8]) -> Option<()> {
        let mut i = 0;
        while i < src.len() {
            self.put_u8_at(at.checked_add(i)?, *src.get(i)?)?;
            i += 1;
        }
        Some(())
    }

    fn put_u16_at(&mut self, at: usize, value: u16) -> Option<()> {
        self.put_bytes_at(at, &value.to_le_bytes())
    }

    fn put_u32_at(&mut self, at: usize, value: u32) -> Option<()> {
        self.put_bytes_at(at, &value.to_le_bytes())
    }

    /// Appends at the cursor and advances it.
    fn append(&mut self, src: &[u8]) -> Option<()> {
        self.put_bytes_at(self.at, src)?;
        self.at = self.at.checked_add(src.len())?;
        Some(())
    }

    fn seek(&mut self, at: usize) {
        self.at = at;
    }
}

/// Bytes an ace with a SID of this length occupies: header, mask, SID.
const fn ace_bytes(sid_len: usize) -> usize {
    ACE_HEADER_BYTES + 4 + sid_len
}

/// Appends one access-allowed ace at the writer's cursor. Returns the bytes written, or `None` if
/// the buffer is too small - never a partial ace, so a caller that ignores `None` cannot publish a
/// half-written acl.
fn put_ace(w: &mut Writer, mask: u32, sid: &[u8], flags: u8) -> Option<usize> {
    let size = ace_bytes(sid.len());
    if size > u16::MAX as usize {
        return None;
    }
    // Checked up front: the whole ace must fit before any of it is written.
    if w.at.checked_add(size)? > w.buf.len() {
        return None;
    }

    let at = w.at;
    w.put_u8_at(at, ACCESS_ALLOWED_ACE_TYPE)?;
    w.put_u8_at(at.checked_add(1)?, flags)?;
    w.put_u16_at(at.checked_add(2)?, size as u16)?;
    w.put_u32_at(at.checked_add(4)?, mask)?;
    w.seek(at.checked_add(8)?);
    w.append(sid)?;
    Some(size)
}

/// Appends the aces a stored object inherits from the engine, as a bare ace list with no acl
/// header. Returns the bytes written and how many aces they are.
fn put_inherited_aces(w: &mut Writer) -> Option<(usize, u16)> {
    let start = w.at;
    let mut count = 0u16;
    let mut i = 0;

    while i < INHERITED_ACES.len() {
        let ace = INHERITED_ACES.get(i)?;
        // INHERITED_ACE alone. The measured aces on a stored object are all (A;ID;...): they are
        // marked as having come from the engine, but they do not propagate any further, because a
        // WFP object holds no objects of its own.
        put_ace(w, ace.mask, ace.sid, INHERITED_ACE)?;
        count = count.checked_add(1)?;
        i += 1;
    }
    Some((w.at.checked_sub(start)?, count))
}

/// Bytes the inherited aces need, so a caller can size its buffer without writing first.
pub const fn inherited_aces_bytes() -> usize {
    ace_bytes(SID_ADMINS.len()) + ace_bytes(SID_NETWORK_CONFIG_OPS.len())
        + ace_bytes(SID_EVERYONE.len())
}

/// Writes the fixed part of a self-relative descriptor: the header and the owner and group SIDs.
/// Returns the offset the dacl starts at.
fn put_header(
    w: &mut Writer,
    control: u16,
    owner: &[u8],
    group: &[u8],
) -> Option<usize> {
    let group_at = SD_BYTES.checked_add(owner.len())?;
    let dacl_at = group_at.checked_add(group.len())?;
    if dacl_at.checked_add(ACL_BYTES)? > w.buf.len() {
        return None;
    }

    w.put_u8_at(0, SD_REVISION)?;
    w.put_u8_at(1, 0)?;
    w.put_u16_at(2, control)?;
    w.put_u32_at(SD_OWNER, SD_BYTES as u32)?;
    w.put_u32_at(SD_GROUP, group_at as u32)?;
    // No sacl is stored, so its offset stays zero and SE_SACL_PRESENT is not set.
    w.put_u32_at(SD_SACL, 0)?;
    w.put_u32_at(SD_DACL, dacl_at as u32)?;

    w.seek(SD_BYTES);
    w.append(owner)?;
    w.append(group)?;
    Some(dacl_at)
}

/// Writes the acl header once its aces are in place.
fn put_acl_header(w: &mut Writer, dacl_at: usize, acl_len: usize, aces: u16) -> Option<()> {
    if acl_len > u16::MAX as usize {
        return None;
    }
    w.put_u8_at(dacl_at, MIN_ACL_REVISION)?;
    w.put_u8_at(dacl_at.checked_add(1)?, 0)?;
    w.put_u16_at(dacl_at.checked_add(2)?, acl_len as u16)?;
    w.put_u16_at(dacl_at.checked_add(4)?, aces)?;
    w.put_u16_at(dacl_at.checked_add(6)?, 0)?;
    Some(())
}

/// Builds the descriptor for a stored object into `out` and returns its length.
///
/// `explicit_aces` is the caller's own ace list, already validated, without its acl header; pass
/// an empty slice for the "added with no descriptor" case. `owner` and `group` are self-relative
/// SIDs; Windows uses Administrators as the owner and the adding caller's primary group.
///
/// The explicit aces come first and the engine's inherited ones are appended after them, which is
/// what makes a caller-supplied "SYSTEM only" dacl not actually SYSTEM-only. See the module note.
pub fn build_object_sd(
    out: &mut [u8],
    owner: &[u8],
    group: &[u8],
    explicit_aces: &[u8],
    explicit_count: u16,
) -> Option<usize> {
    let mut w = Writer::new(out);
    let control = SE_SELF_RELATIVE | SE_DACL_PRESENT | SE_DACL_AUTO_INHERITED;
    let dacl_at = put_header(&mut w, control, owner, group)?;

    w.seek(dacl_at.checked_add(ACL_BYTES)?);
    w.append(explicit_aces)?;
    let (_, inherited) = put_inherited_aces(&mut w)?;

    let end = w.at;
    let acl_len = end.checked_sub(dacl_at)?;
    let aces = explicit_count.checked_add(inherited)?;
    put_acl_header(&mut w, dacl_at, acl_len, aces)?;
    Some(end)
}

/// The owner Windows gives an object added with no descriptor: Administrators. The GROUP is the
/// adding caller's primary group, which only the caller knows, so it is passed in rather than
/// assumed here.
pub fn default_owner() -> &'static [u8] {
    &SID_ADMINS
}

const OBJECT_INHERIT_ACE: u8 = 0x01;
const CONTAINER_INHERIT_ACE: u8 = 0x02;

/// `S-1-5-19`, Local Service: the engine's own owner and group in the measured descriptor.
const SID_LOCAL_SERVICE: [u8; 12] = [1, 1, 0, 0, 0, 0, 0, 5, 19, 0, 0, 0];

/// Bytes the engine descriptor needs.
pub const fn engine_descriptor_bytes() -> usize {
    SD_BYTES + SID_LOCAL_SERVICE.len() * 2 + ACL_BYTES + inherited_aces_bytes()
}

/// Builds the engine's own descriptor into `out` and returns its length.
///
/// Measured: the engine carries `O:LS G:LS` and a dacl that is AUTO-INHERITED AND NOT PROTECTED -
/// the capture reads `D:AI`, not `D:PAI`. An earlier version of this set `SE_DACL_PROTECTED` on
/// the reasoning that the source of inheritance should not itself inherit. That reasoning is
/// plausible and it is not what Windows does, so it is gone: the bit is not set here.
///
/// Its aces are the SOURCE of what a stored object inherits, so here they carry the two inherit
/// flags and NOT the inherited flag - the object side is where `ID` appears.
///
/// KNOWN DIFFERENCE, in the representation rather than the effect. The measured engine spells
/// each principal as a PAIR: an effective ace with no inherit flags, plus a separate inherit-only
/// ace granting generic rights, such as `(A;;0xf07ff;;;BA)` beside `(A;OICIIO;GA;;;BA)`. One ace
/// carrying `OI|CI` and the specific mask is emitted instead. The rights that result are the
/// same both on the engine and on an object that inherits them - the generic rights in the
/// measured inherit-only ace map to exactly the specific mask its partner carries - and the
/// Everyone ace is already a single `(A;OICI;RPDT;;;WD)` in the capture. Nothing here grants more
/// than the capture does; it is written with fewer aces.
pub fn build_engine_sd(out: &mut [u8]) -> Option<usize> {
    let mut w = Writer::new(out);
    let owner = &SID_LOCAL_SERVICE[..];
    let control = SE_SELF_RELATIVE | SE_DACL_PRESENT | SE_DACL_AUTO_INHERITED;
    let dacl_at = put_header(&mut w, control, owner, owner)?;

    w.seek(dacl_at.checked_add(ACL_BYTES)?);
    let mut count = 0u16;
    let mut i = 0;
    while i < INHERITED_ACES.len() {
        let ace = INHERITED_ACES.get(i)?;
        put_ace(&mut w, ace.mask, ace.sid, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE)?;
        count = count.checked_add(1)?;
        i += 1;
    }

    let end = w.at;
    let acl_len = end.checked_sub(dacl_at)?;
    put_acl_header(&mut w, dacl_at, acl_len, count)?;
    Some(end)
}

/// `STATUS_SUCCESS`.
const STATUS_SUCCESS: i32 = 0;
/// `STATUS_INVALID_PARAMETER`.
const STATUS_INVALID_PARAMETER: i32 = 0xC000_000Du32 as i32;
/// `STATUS_BUFFER_TOO_SMALL`.
const STATUS_BUFFER_TOO_SMALL: i32 = 0xC000_0023u32 as i32;

/// Builds the descriptor for a stored object, for the C side of the engine.
///
/// `Out` receives a self-relative descriptor and `OutLen` its length. `ExplicitAces` is the
/// caller's ace list without its acl header, already validated by [`crate::sd`]; pass NULL with a
/// zero length for an object added without a descriptor. The engine's inheritable aces are
/// appended in either case - see the module note on why that is deliberate.
///
/// The buffer is the caller's and is never written past `OutCap`. On any failure nothing of value
/// is left behind: a descriptor is either complete or not produced at all.
///
/// # Safety
///
/// `Out` must be writable for `OutCap` bytes and `ExplicitAces` readable for `ExplicitLen`, both
/// for the duration of the call. `OutLen` must be writable.
#[no_mangle]
pub unsafe extern "C" fn WfpSdBuildObjectDescriptor(
    out: *mut u8,
    out_cap: u32,
    group: *const u8,
    group_len: u32,
    explicit_aces: *const u8,
    explicit_len: u32,
    explicit_count: u16,
    out_len: *mut u32,
) -> i32 {
    if out.is_null() || out_len.is_null() || group.is_null() || group_len == 0 {
        return STATUS_INVALID_PARAMETER;
    }
    // An ace list with a length but no buffer, or a buffer with neither, is a caller bug rather
    // than an empty list: refuse instead of guessing which was meant.
    if explicit_aces.is_null() != (explicit_len == 0) {
        return STATUS_INVALID_PARAMETER;
    }
    // A count with no bytes, or bytes with no count, would make the acl header disagree with what
    // follows it, and every reader of that acl would walk off the end of the aces.
    if (explicit_count == 0) != (explicit_len == 0) {
        return STATUS_INVALID_PARAMETER;
    }

    let buffer = core::slice::from_raw_parts_mut(out, out_cap as usize);
    let group = core::slice::from_raw_parts(group, group_len as usize);
    let explicit = if explicit_len == 0 {
        &[][..]
    } else {
        core::slice::from_raw_parts(explicit_aces, explicit_len as usize)
    };

    match build_object_sd(buffer, default_owner(), group, explicit, explicit_count) {
        Some(len) => {
            *out_len = len as u32;
            STATUS_SUCCESS
        }
        None => {
            *out_len = 0;
            STATUS_BUFFER_TOO_SMALL
        }
    }
}

/// How many bytes [`WfpSdBuildObjectDescriptor`] needs for a group SID of `GroupLen` bytes and an
/// ace list of `ExplicitLen`, so the C side can size its allocation before it builds.
#[no_mangle]
pub extern "C" fn WfpSdObjectDescriptorBytes(group_len: u32, explicit_len: u32) -> u32 {
    SD_BYTES as u32
        + default_owner().len() as u32
        + group_len
        + ACL_BYTES as u32
        + explicit_len
        + inherited_aces_bytes() as u32
}

/// Builds the engine's descriptor, for the C side to do once at WFP initialisation.
///
/// # Safety
///
/// `Out` must be writable for `OutCap` bytes and `OutLen` writable, for the duration of the call.
#[no_mangle]
pub unsafe extern "C" fn WfpSdBuildEngineDescriptor(
    out: *mut u8,
    out_cap: u32,
    out_len: *mut u32,
) -> i32 {
    if out.is_null() || out_len.is_null() {
        return STATUS_INVALID_PARAMETER;
    }
    let buffer = core::slice::from_raw_parts_mut(out, out_cap as usize);
    match build_engine_sd(buffer) {
        Some(len) => {
            *out_len = len as u32;
            STATUS_SUCCESS
        }
        None => {
            *out_len = 0;
            STATUS_BUFFER_TOO_SMALL
        }
    }
}

/// How many bytes [`WfpSdBuildEngineDescriptor`] needs.
#[no_mangle]
pub extern "C" fn WfpSdEngineDescriptorBytes() -> u32 {
    engine_descriptor_bytes() as u32
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::sd::relative_sd_is_valid;

    /// Where the dacl starts, given the owner and group used by [`build`].
    const DACL_AT: usize = SD_BYTES + SID_ADMINS.len() * 2;

    fn build(explicit: &[u8], count: u16) -> ([u8; 512], usize) {
        let mut out = [0u8; 512];
        let len = build_object_sd(&mut out, default_owner(), &SID_ADMINS, explicit, count)
            .expect("the buffer is large enough");
        (out, len)
    }

    /// The measured masks, pinned one by one. An earlier draft of this module carried a mask for
    /// Everyone that had been assembled from access-right names rather than read off the capture,
    /// and it granted far more than the measured RPDT. These assertions are what would have caught
    /// that, so they check the numbers themselves and not a name.
    #[test]
    fn the_masks_are_the_measured_ones() {
        assert_eq!(MASK_ADMINS, 0x000f_07ff);
        assert_eq!(MASK_NETWORK_CONFIG_OPS, 0x0003_07ff);
        assert_eq!(MASK_EVERYONE, 0x50, "RPDT is CLASSIFY|OPEN and nothing else");
        // Everyone must not be able to change what it may do, nor to see or alter the policy.
        const WRITE_DAC: u32 = 0x0004_0000;
        const WRITE_OWNER: u32 = 0x0008_0000;
        const FWPM_ACTRL_ADD: u32 = 0x0000_0001;
        const FWPM_ACTRL_WRITE: u32 = 0x0000_0400;
        assert_eq!(MASK_EVERYONE & (WRITE_DAC | WRITE_OWNER), 0);
        assert_eq!(MASK_EVERYONE & (FWPM_ACTRL_ADD | FWPM_ACTRL_WRITE), 0);
    }

    /// Renders the dacl of a built descriptor in the SDDL ace form, so it can be read against the
    /// captured descriptor directly rather than through byte offsets.
    fn dacl_as_sddl(out: &[u8], len: usize) -> String {
        let mut text = String::new();
        let mut at = DACL_AT + ACL_BYTES;

        while at < len {
            let size = u16::from_le_bytes([out[at + 2], out[at + 3]]) as usize;
            let mask = u32::from_le_bytes([out[at + 4], out[at + 5], out[at + 6], out[at + 7]]);
            let sid = &out[at + 8..at + size];
            let who = if sid == SID_ADMINS {
                "BA"
            } else if sid == SID_NETWORK_CONFIG_OPS {
                "NO"
            } else if sid == SID_EVERYONE {
                "WD"
            } else {
                "??"
            };
            let flags = if out[at + 1] == INHERITED_ACE { "ID" } else { "??" };
            text.push_str(&format!("(A;{flags};{mask:#x};;;{who})"));
            at += size;
        }
        text
    }

    /// The whole dacl, read as SDDL, against the measured descriptor with the six service aces
    /// removed. This is the check that the omission is the ONLY difference: a byte-offset test can
    /// pass while an ace is subtly wrong, and "??" here makes an unexpected SID or flag visible
    /// instead of silently matching.
    ///
    /// Measured on Windows 11 26100, the object's dacl was:
    ///   (A;ID;0xf07ff;;;BA)(A;ID;0x307ff;;;NO)
    ///   <six (A;ID;0x307ff or 0x203f4;;;S-1-5-80-...) service aces, deliberately not emitted>
    ///   (A;ID;RPDT;;;WD)            RPDT being 0x50
    #[test]
    fn the_emitted_aces_are_the_measured_ones_less_the_service_aces() {
        let (out, len) = build(&[], 0);
        assert_eq!(
            dacl_as_sddl(&out, len),
            "(A;ID;0xf07ff;;;BA)(A;ID;0x307ff;;;NO)(A;ID;0x50;;;WD)",
            "the emitted dacl must be the measured one minus the six service aces, in that order"
        );
    }

    /// Every inherited ace carries ID and nothing else: the measured aces on a stored object are
    /// all `(A;ID;...)`, so none of them propagates any further.
    #[test]
    fn inherited_aces_are_marked_inherited_only() {
        let (out, len) = build(&[], 0);
        let mut at = DACL_AT + ACL_BYTES;

        while at < len {
            assert_eq!(out[at], ACCESS_ALLOWED_ACE_TYPE);
            assert_eq!(out[at + 1], INHERITED_ACE, "ace at {at} carries more than ID");
            at += u16::from_le_bytes([out[at + 2], out[at + 3]]) as usize;
        }
        assert_eq!(at, len, "the aces must fill the acl exactly");
    }

    /// The descriptor we build must satisfy the validator the engine already uses on the
    /// descriptors it is handed. If these two ever disagree, one of them is wrong.
    #[test]
    fn a_built_descriptor_is_valid() {
        let (out, len) = build(&[], 0);
        assert!(relative_sd_is_valid(&out[..len]));
    }

    /// The case with no caller descriptor: the engine's inheritable aces and nothing else.
    #[test]
    fn no_descriptor_yields_the_inherited_aces() {
        let (out, len) = build(&[], 0);
        let count = u16::from_le_bytes([out[DACL_AT + 4], out[DACL_AT + 5]]);
        assert_eq!(count, 3, "administrators, network config operators and everyone");
        assert_eq!(len, DACL_AT + ACL_BYTES + inherited_aces_bytes());
    }

    /// The measured surprise, pinned: an explicit ace does NOT displace the inherited ones, so an
    /// object a caller meant to lock down still grants Administrators and Network Config Operators.
    #[test]
    fn an_explicit_ace_does_not_remove_the_inherited_ones() {
        // One access-allowed ace for Local Service, as a caller would pass it.
        let mut explicit = [0u8; 64];
        let n = {
            let mut w = Writer::new(&mut explicit);
            put_ace(&mut w, 0x000f_07ff, &SID_EVERYONE, 0).unwrap()
        };
        let (out, len) = build(&explicit[..n], 1);

        assert!(relative_sd_is_valid(&out[..len]));

        let count = u16::from_le_bytes([out[DACL_AT + 4], out[DACL_AT + 5]]);
        assert_eq!(count, 4, "the caller's one ace plus the engine's three");

        // The Administrators SID must still be in the acl: that is the whole point.
        let acl = &out[DACL_AT..len];
        assert!(
            acl.windows(SID_ADMINS.len()).any(|w| w == SID_ADMINS),
            "the inherited Administrators ace was dropped - a caller-supplied DACL must not be \
             able to lock the engine's own administrators out"
        );
    }

    /// The size the C side is told to allocate must be the size actually produced. If these drift
    /// apart, every caller either wastes bytes or, far worse, is told a buffer is big enough when
    /// it is not.
    #[test]
    fn the_advertised_size_matches_what_is_built() {
        let mut out = [0u8; 512];
        let mut len = 0u32;
        let status = unsafe {
            WfpSdBuildObjectDescriptor(out.as_mut_ptr(), out.len() as u32, SID_ADMINS.as_ptr(),
                                       SID_ADMINS.len() as u32, core::ptr::null(), 0, 0, &mut len)
        };
        assert_eq!(status, STATUS_SUCCESS);
        assert_eq!(len, WfpSdObjectDescriptorBytes(SID_ADMINS.len() as u32, 0));
        assert!(relative_sd_is_valid(&out[..len as usize]));
    }

    /// A buffer the advertised size minus one must be refused, not half-filled.
    #[test]
    fn the_ffi_refuses_a_buffer_below_the_advertised_size() {
        let need = WfpSdObjectDescriptorBytes(SID_ADMINS.len() as u32, 0) as usize;
        let mut out = vec![0u8; need - 1];
        let mut len = 7u32;
        let status = unsafe {
            WfpSdBuildObjectDescriptor(out.as_mut_ptr(), (need - 1) as u32, SID_ADMINS.as_ptr(),
                                       SID_ADMINS.len() as u32, core::ptr::null(), 0, 0, &mut len)
        };
        assert_eq!(status, STATUS_BUFFER_TOO_SMALL);
        assert_eq!(len, 0, "the length must be cleared, not left at what the caller passed");
    }

    /// Null pointers and a count that disagrees with the bytes are refused rather than trusted.
    #[test]
    fn the_ffi_refuses_inconsistent_arguments() {
        let mut out = [0u8; 512];
        let mut len = 0u32;
        let cap = out.len() as u32;

        let g = SID_ADMINS.as_ptr();
        let gl = SID_ADMINS.len() as u32;

        assert_eq!(
            unsafe { WfpSdBuildObjectDescriptor(core::ptr::null_mut(), cap, g, gl, core::ptr::null(), 0, 0, &mut len) },
            STATUS_INVALID_PARAMETER
        );
        assert_eq!(
            unsafe { WfpSdBuildObjectDescriptor(out.as_mut_ptr(), cap, g, gl, core::ptr::null(), 0, 0, core::ptr::null_mut()) },
            STATUS_INVALID_PARAMETER
        );
        // No group: the measured descriptor always carries one, so a missing one is a caller bug.
        assert_eq!(
            unsafe { WfpSdBuildObjectDescriptor(out.as_mut_ptr(), cap, core::ptr::null(), 0, core::ptr::null(), 0, 0, &mut len) },
            STATUS_INVALID_PARAMETER
        );
        // A length with no buffer.
        assert_eq!(
            unsafe { WfpSdBuildObjectDescriptor(out.as_mut_ptr(), cap, g, gl, core::ptr::null(), 8, 1, &mut len) },
            STATUS_INVALID_PARAMETER
        );
        // Bytes with a zero count: the acl header would then disagree with the aces after it.
        let ace = [0u8; 20];
        assert_eq!(
            unsafe { WfpSdBuildObjectDescriptor(out.as_mut_ptr(), cap, g, gl, ace.as_ptr(), ace.len() as u32, 0, &mut len) },
            STATUS_INVALID_PARAMETER
        );
    }

    /// The engine's own descriptor: owned by Local Service, protected, and carrying the aces that
    /// stored objects inherit.
    #[test]
    fn the_engine_descriptor_is_auto_inherited_not_protected_and_owned_by_local_service() {
        let mut out = [0u8; 512];
        let len = build_engine_sd(&mut out).expect("the buffer is large enough");

        assert!(relative_sd_is_valid(&out[..len]));
        assert_eq!(len, engine_descriptor_bytes());
        assert_eq!(len, WfpSdEngineDescriptorBytes() as usize);

        let control = u16::from_le_bytes([out[2], out[3]]);
        assert_ne!(control & SE_DACL_AUTO_INHERITED, 0, "the captured engine dacl is auto-inherited");
        // 0x1000 is SE_DACL_PROTECTED. The capture reads D:AI, so it must be CLEAR. This assertion
        // is the one that was wrong before: it required the bit to be SET, matching a prose
        // summary rather than the SDDL, so it passed while the descriptor diverged.
        assert_eq!(control & 0x1000, 0, "the captured engine dacl is D:AI, not D:PAI");

        let owner_at = u32::from_le_bytes([out[4], out[5], out[6], out[7]]) as usize;
        let group_at = u32::from_le_bytes([out[8], out[9], out[10], out[11]]) as usize;
        assert_eq!(&out[owner_at..owner_at + SID_LOCAL_SERVICE.len()], &SID_LOCAL_SERVICE[..]);
        assert_eq!(&out[group_at..group_at + SID_LOCAL_SERVICE.len()], &SID_LOCAL_SERVICE[..]);
    }

    /// The engine's aces are the SOURCE of inheritance, so they must propagate and must NOT be
    /// marked inherited. Getting this backwards is the difference between objects inheriting the
    /// engine's policy and inheriting nothing at all.
    #[test]
    fn the_engine_aces_propagate_and_are_not_themselves_inherited() {
        let mut out = [0u8; 512];
        let len = build_engine_sd(&mut out).unwrap();
        let dacl_at = u32::from_le_bytes([out[16], out[17], out[18], out[19]]) as usize;
        let mut at = dacl_at + ACL_BYTES;
        let mut seen = 0;

        while at < len {
            let flags = out[at + 1];
            assert_eq!(flags & INHERITED_ACE, 0, "an engine ace must not be marked inherited");
            assert_ne!(flags & OBJECT_INHERIT_ACE, 0, "an engine ace must propagate to objects");
            assert_ne!(flags & CONTAINER_INHERIT_ACE, 0);
            at += u16::from_le_bytes([out[at + 2], out[at + 3]]) as usize;
            seen += 1;
        }
        assert_eq!(seen, 3);
        assert_eq!(at, len, "the aces must fill the acl exactly");
    }

    /// A buffer one byte short must fail rather than write a truncated descriptor.
    #[test]
    fn a_short_buffer_is_refused_whole() {
        let mut out = [0u8; 512];
        let need = build_object_sd(&mut out, default_owner(), &SID_ADMINS, &[], 0).unwrap();
        let mut small = vec![0u8; need - 1];
        assert!(build_object_sd(&mut small, default_owner(), &SID_ADMINS, &[], 0).is_none());
    }
}
