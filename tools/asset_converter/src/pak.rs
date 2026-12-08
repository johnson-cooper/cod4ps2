// SPDX-License-Identifier: GPL-3.0-only
//! The CoD4PS2 pack container ("C4PK" v1). The PS2 runtime reads the same layout in C.
//!
//! ```text
//! header (32 B)   magic "C4PK", version, entry_count, table_off, strings_off, strings_size, file_size, header_crc
//! table  (32 B each) kind, flags, name_off, offset, stored_size, raw_size, align, crc32
//! strings         NUL-terminated entry names
//! data            each entry at an `align`-aligned offset (64)
//! ```
//! All integers little-endian. No pointers; offsets are file-relative and validated before use.
//! `flags` bit 0 is reserved for compression (unused in v1: stored_size == raw_size).

use assets::crc::crc32;

pub const MAGIC: [u8; 4] = *b"C4PK";
pub const VERSION: u32 = 1;
pub const ALIGN: usize = 64;
pub const HEADER_SIZE: usize = 32;
pub const ENTRY_SIZE: usize = 32;
/// Upper bound the reader accepts, so a corrupt count cannot cause a huge allocation.
pub const MAX_ENTRIES: u32 = 4096;

#[derive(Debug, Clone)]
pub struct Entry {
    pub name: String,
    pub kind: u32,
    pub flags: u32,
    pub offset: u32,
    pub stored_size: u32,
    pub raw_size: u32,
    pub align: u32,
    pub crc: u32,
}

pub struct PakWriter {
    items: Vec<(String, u32, Vec<u8>)>,
}

/// CRC over header[0..28] followed by the entry table and string table.
fn meta_crc(head: &[u8], rest: &[u8]) -> u32 {
    let mut c = assets::crc::Crc32::default();
    c.update(head);
    c.update(rest);
    c.finish()
}

fn put32(v: &mut Vec<u8>, x: u32) {
    v.extend_from_slice(&x.to_le_bytes());
}

impl PakWriter {
    pub fn new() -> Self {
        Self { items: Vec::new() }
    }

    pub fn add(&mut self, name: &str, kind: u32, data: Vec<u8>) {
        assert!(!self.items.iter().any(|(n, _, _)| n == name), "duplicate entry {name}");
        self.items.push((name.to_string(), kind, data));
    }

    /// Serialises deterministically: identical inputs give identical bytes.
    pub fn finish(&self) -> Vec<u8> {
        let n = self.items.len();
        let table_off = HEADER_SIZE;
        let strings_off = table_off + n * ENTRY_SIZE;
        let mut strings = Vec::new();
        let mut name_offs = Vec::new();
        for (name, _, _) in &self.items {
            name_offs.push(strings.len() as u32);
            strings.extend_from_slice(name.as_bytes());
            strings.push(0);
        }
        let mut cursor = (strings_off + strings.len()).next_multiple_of(ALIGN);
        let mut offsets = Vec::new();
        for (_, _, data) in &self.items {
            offsets.push(cursor as u32);
            cursor = (cursor + data.len()).next_multiple_of(ALIGN);
        }
        let file_size = cursor;

        let mut out = Vec::with_capacity(file_size);
        out.extend_from_slice(&MAGIC);
        put32(&mut out, VERSION);
        put32(&mut out, n as u32);
        put32(&mut out, table_off as u32);
        put32(&mut out, strings_off as u32);
        put32(&mut out, strings.len() as u32);
        put32(&mut out, file_size as u32);
        put32(&mut out, 0); // header_crc placeholder, filled in below
        for (i, (_, kind, data)) in self.items.iter().enumerate() {
            put32(&mut out, *kind);
            put32(&mut out, 0);
            put32(&mut out, name_offs[i]);
            put32(&mut out, offsets[i]);
            put32(&mut out, data.len() as u32);
            put32(&mut out, data.len() as u32);
            put32(&mut out, ALIGN as u32);
            put32(&mut out, crc32(data));
        }
        out.extend_from_slice(&strings);
        let hc = meta_crc(&out[..28], &out[HEADER_SIZE..strings_off + strings.len()]);
        out[28..32].copy_from_slice(&hc.to_le_bytes());
        for (i, (_, _, data)) in self.items.iter().enumerate() {
            out.resize(offsets[i] as usize, 0);
            out.extend_from_slice(data);
        }
        out.resize(file_size, 0);
        out
    }
}

pub struct PakReader<'a> {
    bytes: &'a [u8],
    pub entries: Vec<Entry>,
}

fn rd32(b: &[u8], off: usize) -> Result<u32, String> {
    b.get(off..off + 4)
        .map(|s| u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
        .ok_or_else(|| format!("read past end at {off}"))
}

impl<'a> PakReader<'a> {
    /// Parses and fully validates structure and checksums (the same checks the PS2 loader performs).
    pub fn open(bytes: &'a [u8]) -> Result<Self, String> {
        if bytes.len() < HEADER_SIZE || bytes[..4] != MAGIC {
            return Err("not a C4PK file".into());
        }
        let version = rd32(bytes, 4)?;
        if version != VERSION {
            return Err(format!("unsupported version {version}"));
        }
        let count = rd32(bytes, 8)?;
        let table_off = rd32(bytes, 12)? as usize;
        let strings_off = rd32(bytes, 16)? as usize;
        let strings_size = rd32(bytes, 20)? as usize;
        let file_size = rd32(bytes, 24)? as usize;
        if file_size != bytes.len() {
            return Err(format!("file size {} != header {}", bytes.len(), file_size));
        }
        if count > MAX_ENTRIES {
            return Err(format!("entry count {count} exceeds {MAX_ENTRIES}"));
        }
        let table_end = table_off
            .checked_add(count as usize * ENTRY_SIZE)
            .ok_or("table overflow")?;
        let strings_end = strings_off.checked_add(strings_size).ok_or("strings overflow")?;
        if table_off != HEADER_SIZE || strings_off != table_end || strings_end > bytes.len() {
            return Err("bad table/strings layout".into());
        }
        if meta_crc(&bytes[..28], &bytes[HEADER_SIZE..strings_end]) != rd32(bytes, 28)? {
            return Err("header/table/strings checksum mismatch".into());
        }
        let strings = &bytes[strings_off..strings_end];
        let mut entries: Vec<Entry> = Vec::new();
        for i in 0..count as usize {
            let o = table_off + i * ENTRY_SIZE;
            let name_off = rd32(bytes, o + 8)? as usize;
            let tail = strings.get(name_off..).ok_or("name offset out of range")?;
            let len = tail.iter().position(|&c| c == 0).ok_or("unterminated name")?;
            let name = String::from_utf8(tail[..len].to_vec()).map_err(|_| "non-UTF8 name")?;
            let e = Entry {
                name,
                kind: rd32(bytes, o)?,
                flags: rd32(bytes, o + 4)?,
                offset: rd32(bytes, o + 12)?,
                stored_size: rd32(bytes, o + 16)?,
                raw_size: rd32(bytes, o + 20)?,
                align: rd32(bytes, o + 24)?,
                crc: rd32(bytes, o + 28)?,
            };
            if e.flags != 0 || e.stored_size != e.raw_size {
                return Err(format!("{}: compression not supported in v1", e.name));
            }
            if e.align == 0 || !e.align.is_power_of_two() || e.offset % e.align != 0 {
                return Err(format!("{}: misaligned", e.name));
            }
            let end = (e.offset as usize)
                .checked_add(e.stored_size as usize)
                .ok_or("entry overflow")?;
            if (e.offset as usize) < strings_end || end > bytes.len() {
                return Err(format!("{}: out of bounds", e.name));
            }
            if crc32(&bytes[e.offset as usize..end]) != e.crc {
                return Err(format!("{}: checksum mismatch", e.name));
            }
            if entries.iter().any(|p| p.name == e.name) {
                return Err(format!("{}: duplicate name", e.name));
            }
            // Entries must not overlap.
            for p in &entries {
                let pe = p.offset as usize + p.stored_size as usize;
                if (e.offset as usize) < pe && (p.offset as usize) < end && e.stored_size > 0 && p.stored_size > 0 {
                    return Err(format!("{} overlaps {}", e.name, p.name));
                }
            }
            entries.push(e);
        }
        Ok(Self { bytes, entries })
    }

    pub fn get(&self, name: &str) -> Option<&'a [u8]> {
        let e = self.entries.iter().find(|e| e.name == name)?;
        Some(&self.bytes[e.offset as usize..(e.offset + e.stored_size) as usize])
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample() -> Vec<u8> {
        let mut w = PakWriter::new();
        w.add("a", 1, vec![1, 2, 3]);
        w.add("b/c", 2, vec![9; 100]);
        w.add("empty", 3, vec![]);
        w.finish()
    }

    #[test]
    fn roundtrip_and_determinism() {
        let a = sample();
        assert_eq!(a, sample());
        let r = PakReader::open(&a).unwrap();
        assert_eq!(r.get("a").unwrap(), &[1, 2, 3]);
        assert_eq!(r.get("b/c").unwrap().len(), 100);
        assert_eq!(r.get("empty").unwrap().len(), 0);
        assert!(r.get("zzz").is_none());
        assert_eq!(r.entries[1].offset % 64, 0);
    }

    #[test]
    fn corruption_is_rejected() {
        let good = sample();
        let r = PakReader::open(&good).unwrap();
        // Bytes that carry meaning: header, table, strings, and each entry's data. Padding is never read.
        let strings_end = rd32(&good, 16).unwrap() as usize + rd32(&good, 20).unwrap() as usize;
        let mut meaningful = vec![false; good.len()];
        for m in meaningful.iter_mut().take(strings_end) {
            *m = true;
        }
        for e in &r.entries {
            for m in meaningful.iter_mut().skip(e.offset as usize).take(e.stored_size as usize) {
                *m = true;
            }
        }
        for i in 0..good.len() {
            let mut bad = good.clone();
            bad[i] ^= 0xFF;
            let res = PakReader::open(&bad);
            if meaningful[i] {
                assert!(res.is_err(), "flip at byte {i} was accepted");
            }
        }
        assert!(PakReader::open(&good[..good.len() - 1]).is_err());
        assert!(PakReader::open(&[]).is_err());
    }
}
