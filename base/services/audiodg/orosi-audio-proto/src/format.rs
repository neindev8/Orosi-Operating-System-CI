// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Checks a wave format from a program
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! Input is the memory image of WAVEFORMATEX or WAVEFORMATEXTENSIBLE. Every field is compared with the others.

use orosi_audio_dsp::format::Sample;

/// One frame in a period of 10 ms. Windows 11 converts from here too.
pub const MIN_RATE: u32 = 100;
pub const MAX_RATE: u32 = 384_000;
pub const MAX_CHANNELS: u16 = 8;
/// Size of WAVEFORMATEXTENSIBLE.
pub const MAX_BYTES: usize = 40;

const TAG_PCM: u16 = 1;
const TAG_FLOAT: u16 = 3;
const TAG_EXTENSIBLE: u16 = 0xFFFE;
/// The part that all subformats made from a tag have in common.
const SUBFORMAT_TAIL: [u8; 14] = [0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71];

/// A format the engine can use.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Format {
    sample: Sample,
    channels: u16,
    rate: u32,
    mask: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FormatError {
    /// Fewer bytes than the format says it has, or more than any known format.
    Size,
    /// A kind of data that is not PCM or 32-bit float.
    Kind,
    Channels,
    Rate,
    Bits,
    /// Block size or bytes per second do not match the other fields.
    Derived,
}

impl Format {
    pub fn parse(b: &[u8]) -> Result<Self, FormatError> {
        if b.len() < 16 || b.len() > MAX_BYTES {
            return Err(FormatError::Size);
        }
        let (tag, channels, rate, per_second, block, bits) = (u16_at(b, 0)?, u16_at(b, 2)?, u32_at(b, 4)?, u32_at(b, 8)?, u16_at(b, 12)?, u16_at(b, 14)?);
        let extra = if b.len() >= 18 { usize::from(u16_at(b, 16)?) } else { 0 };
        // programs leave anything in the extra size of plain PCM, and it has no meaning there
        if tag != TAG_PCM && b.len() >= 18 && b.len() - 18 < extra {
            return Err(FormatError::Size);
        }
        let (kind, valid, mask) = match tag {
            TAG_PCM | TAG_FLOAT => (tag, bits, 0),
            TAG_EXTENSIBLE => {
                if extra < 22 {
                    return Err(FormatError::Size);
                }
                if b.get(26..40) != Some(&SUBFORMAT_TAIL[..]) {
                    return Err(FormatError::Kind);
                }
                let valid = u16_at(b, 18)?;
                (u16_at(b, 24)?, if valid == 0 { bits } else { valid }, u32_at(b, 20)?)
            }
            _ => return Err(FormatError::Kind),
        };
        if !(1..=MAX_CHANNELS).contains(&channels) {
            return Err(FormatError::Channels);
        }
        if !(MIN_RATE..=MAX_RATE).contains(&rate) {
            return Err(FormatError::Rate);
        }
        if valid > bits {
            return Err(FormatError::Bits);
        }
        let sample = match (kind, bits) {
            (TAG_PCM, 8) => Sample::U8,
            (TAG_PCM, 16) => Sample::S16,
            (TAG_PCM, 24) => Sample::S24,
            (TAG_PCM, 32) => Sample::S32(valid as u8),
            (TAG_FLOAT, 32) if valid == 32 => Sample::F32,
            (TAG_PCM | TAG_FLOAT, _) => return Err(FormatError::Bits),
            _ => return Err(FormatError::Kind),
        };
        let f = Self { sample, channels, rate, mask };
        if u32::from(block) != f.frame_bytes() || rate.checked_mul(f.frame_bytes()) != Some(per_second) {
            return Err(FormatError::Derived);
        }
        Ok(f)
    }

    /// Writes the extensible form. `parse` has made sure that the bytes per second fit.
    pub fn to_bytes(self) -> [u8; MAX_BYTES] {
        let bits = (self.sample.bytes() * 8) as u16;
        let valid = if let Sample::S32(v) = self.sample { u16::from(v) } else { bits };
        let kind = if self.sample == Sample::F32 { TAG_FLOAT } else { TAG_PCM };
        let mut b = [0; MAX_BYTES];
        b[0..2].copy_from_slice(&TAG_EXTENSIBLE.to_le_bytes());
        b[2..4].copy_from_slice(&self.channels.to_le_bytes());
        b[4..8].copy_from_slice(&self.rate.to_le_bytes());
        b[8..12].copy_from_slice(&self.rate.wrapping_mul(self.frame_bytes()).to_le_bytes());
        b[12..14].copy_from_slice(&(self.frame_bytes() as u16).to_le_bytes());
        b[14..16].copy_from_slice(&bits.to_le_bytes());
        b[16..18].copy_from_slice(&22u16.to_le_bytes());
        b[18..20].copy_from_slice(&valid.to_le_bytes());
        b[20..24].copy_from_slice(&self.mask.to_le_bytes());
        b[24..26].copy_from_slice(&kind.to_le_bytes());
        b[26..40].copy_from_slice(&SUBFORMAT_TAIL);
        b
    }

    pub fn sample(self) -> Sample {
        self.sample
    }

    pub fn channels(self) -> usize {
        usize::from(self.channels)
    }

    pub fn rate(self) -> u32 {
        self.rate
    }

    /// Speaker positions, 0 if the format names none.
    pub fn mask(self) -> u32 {
        self.mask
    }

    /// At most 32.
    pub fn frame_bytes(self) -> u32 {
        u32::from(self.channels) * self.sample.bytes() as u32
    }
}

fn u16_at(b: &[u8], at: usize) -> Result<u16, FormatError> {
    match b.get(at..) {
        Some([x, y, ..]) => Ok(u16::from_le_bytes([*x, *y])),
        _ => Err(FormatError::Size),
    }
}

fn u32_at(b: &[u8], at: usize) -> Result<u32, FormatError> {
    Ok(u32::from(u16_at(b, at)?) | u32::from(u16_at(b, at + 2)?) << 16)
}

/// For a format of which only the known fields were copied: says that nothing follows them.
pub fn known_fields_only(mut b: [u8; MAX_BYTES]) -> [u8; MAX_BYTES] {
    const MOST: u16 = MAX_BYTES as u16 - 18;
    [b[16], b[17]] = u16::from_le_bytes([b[16], b[17]]).min(MOST).to_le_bytes();
    b
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::vec::Vec;

    fn simple(tag: u16, channels: u16, rate: u32, bits: u16) -> Vec<u8> {
        let block = channels.wrapping_mul(bits / 8);
        let mut b = Vec::new();
        b.extend(tag.to_le_bytes());
        b.extend(channels.to_le_bytes());
        b.extend(rate.to_le_bytes());
        b.extend(rate.wrapping_mul(u32::from(block)).to_le_bytes());
        b.extend(block.to_le_bytes());
        b.extend(bits.to_le_bytes());
        b
    }

    fn put(mut b: Vec<u8>, at: usize, v: &[u8]) -> Vec<u8> {
        b[at..at + v.len()].copy_from_slice(v);
        b
    }

    #[test]
    fn good_formats() {
        for (tag, bits, want) in [(1, 8, Sample::U8), (1, 16, Sample::S16), (1, 24, Sample::S24), (1, 32, Sample::S32(32)), (3, 32, Sample::F32)] {
            for channels in 1..=8 {
                for rate in [100, 44100, 384000] {
                    let mut b = simple(tag, channels, rate, bits);
                    let f = Format::parse(&b).unwrap();
                    assert_eq!((f.sample(), f.channels(), f.rate()), (want, usize::from(channels), rate));
                    b.extend([0, 0]);
                    assert_eq!(Format::parse(&b), Ok(f));
                    assert_eq!(Format::parse(&f.to_bytes()), Ok(f));
                }
            }
        }
    }

    #[test]
    fn a_format_with_more_bytes_than_known_is_still_the_same_format() {
        let good = Format::parse(&simple(3, 2, 48000, 32)).unwrap().to_bytes();
        for extra in [0, 21, 22, 23, 300, u16::MAX] {
            let mut b = good;
            b[16..18].copy_from_slice(&extra.to_le_bytes());
            let known = known_fields_only(b);
            assert_eq!(known[16..18], extra.min(22).to_le_bytes(), "{extra}");
            assert_eq!((&known[..16], &known[18..]), (&good[..16], &good[18..]), "{extra}");
            if extra >= 22 {
                assert_eq!(Format::parse(&known), Format::parse(&good), "{extra}");
            }
        }
    }

    #[test]
    fn plain_pcm_ignores_the_extra_size() {
        let good = simple(1, 2, 48000, 16);
        for extra in [1, 22, u16::MAX] {
            assert_eq!(Format::parse(&[good.clone(), extra.to_le_bytes().to_vec()].concat()), Format::parse(&good), "{extra}");
        }
    }

    #[test]
    fn extensible_with_padding_bits() {
        let mut b = Format::parse(&simple(1, 6, 48000, 32)).unwrap().to_bytes().to_vec();
        b = put(put(b, 18, &24u16.to_le_bytes()), 20, &0x3Fu32.to_le_bytes());
        let f = Format::parse(&b).unwrap();
        assert_eq!((f.sample(), f.mask()), (Sample::S32(24), 0x3F));
        assert_eq!(Format::parse(&put(b.clone(), 18, &[0, 0])).unwrap().sample(), Sample::S32(32));
        assert_eq!(Format::parse(&put(b, 18, &33u16.to_le_bytes())), Err(FormatError::Bits));
    }

    #[test]
    fn bad_formats() {
        use FormatError::*;
        let good = simple(1, 2, 48000, 16);
        let ext = Format::parse(&good).unwrap().to_bytes().to_vec();
        let table: Vec<(&str, Vec<u8>, FormatError)> = std::vec![
            ("empty", Vec::new(), Size),
            ("15 bytes", good[..15].to_vec(), Size),
            ("41 bytes", std::vec![0; 41], Size),
            ("extra size past the end", [simple(3, 2, 48000, 32), std::vec![1, 0]].concat(), Size),
            ("largest extra size", [simple(3, 2, 48000, 32), std::vec![255, 255]].concat(), Size),
            ("extensible without its part", put(good.clone(), 0, &[0xFE, 0xFF]), Size),
            ("extensible, extra size too small", put(ext.clone(), 16, &[21, 0]), Size),
            ("extensible cut short", ext[..39].to_vec(), Size),
            ("unknown tag", put(good.clone(), 0, &[0x55, 0]), Kind),
            ("unknown subformat", put(ext.clone(), 24, &[0x55, 0]), Kind),
            ("subformat of another family", put(ext.clone(), 39, &[0]), Kind),
            ("extensible inside extensible", put(ext, 24, &[0xFE, 0xFF]), Kind),
            ("no channels", simple(1, 0, 48000, 16), Channels),
            ("9 channels", simple(1, 9, 48000, 16), Channels),
            ("65535 channels", simple(1, 65535, 48000, 16), Channels),
            ("rate 0", simple(1, 2, 0, 16), Rate),
            ("rate 99", simple(1, 2, 99, 16), Rate),
            ("rate 384001", simple(1, 2, 384001, 16), Rate),
            ("largest rate", simple(1, 2, u32::MAX, 16), Rate),
            ("0 bits", simple(1, 2, 48000, 0), Bits),
            ("12 bits", simple(1, 2, 48000, 12), Bits),
            ("16-bit float", simple(3, 2, 48000, 16), Bits),
            ("64-bit float", simple(3, 2, 48000, 64), Bits),
            ("block size 0", put(good.clone(), 12, &[0, 0]), Derived),
            ("block size wrong", put(good.clone(), 12, &[5, 0]), Derived),
            ("bytes per second wrong", put(good, 8, &[1, 0, 0, 0]), Derived),
        ];
        for (name, bytes, want) in table {
            assert_eq!(Format::parse(&bytes), Err(want), "{name}");
        }
    }

    /// Every value in every single byte: no panic, and whatever is accepted is consistent.
    #[test]
    fn one_changed_byte() {
        let good = Format::parse(&simple(1, 2, 48000, 16)).unwrap().to_bytes();
        for at in 0..good.len() {
            for v in 0..=255 {
                let mut b = good;
                b[at] = v;
                if let Ok(f) = Format::parse(&b) {
                    assert!(f.frame_bytes() <= 32 && f.channels() <= 8);
                    assert_eq!(Format::parse(&f.to_bytes()), Ok(f), "byte {at} = {v}");
                }
            }
        }
    }
}
