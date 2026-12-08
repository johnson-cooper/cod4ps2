// SPDX-License-Identifier: GPL-3.0-only
//! Weapon sounds for the PS2: per weapon `w<index>_fire.adp` and `w<index>_reload.adp`, mono SPU ADPCM with the
//! 16-byte "APCM" header audsrv loads. The reload clip is the weapon's reload sound, or else the sounds its reload
//! animation's notetracks name, mixed at their times. Output is derived from the user's install: it stays local.

use assets::zone::sound::{LoadedSound, SoundAlias, SoundAliasList, SoundSource};
use std::collections::HashMap;
use std::sync::Arc;

pub const RATE: u32 = 22050;
const FIRE_MAX: usize = (RATE as usize) * 3 / 2;
const CLIP_MAX: usize = (RATE as usize) * 5;

/// Sound alias lists by lower-case name.
#[derive(Default)]
pub struct Aliases(pub HashMap<String, Arc<SoundAliasList>>);

/// Mono samples at [`RATE`].
pub type Pcm = Vec<f32>;

fn u16le(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}

fn u32le(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}

/// Interleaved integer PCM -> mono at [`RATE`] (linear interpolation).
fn convert(data: &[u8], bits: u32, channels: usize, rate: u32) -> Option<Pcm> {
    if channels == 0 || channels > 2 || rate == 0 || !(bits == 8 || bits == 16) {
        return None;
    }
    let step = channels * (bits as usize / 8);
    let mono: Vec<f32> = data
        .chunks_exact(step)
        .map(|f| {
            let s: f32 = (0..channels)
                .map(|c| if bits == 16 { f32::from(i16::from_le_bytes([f[2 * c], f[2 * c + 1]])) } else { (f32::from(f[c]) - 128.0) * 256.0 })
                .sum();
            s / channels as f32
        })
        .collect();
    if mono.is_empty() {
        return None;
    }
    let n = (mono.len() as u64 * u64::from(RATE) / u64::from(rate)) as usize;
    Some(
        (0..n.min(CLIP_MAX))
            .map(|i| {
                let at = i as f64 * f64::from(rate) / f64::from(RATE);
                let k = at as usize;
                let t = (at - k as f64) as f32;
                let a = mono[k.min(mono.len() - 1)];
                let b = mono[(k + 1).min(mono.len() - 1)];
                a + (b - a) * t
            })
            .collect(),
    )
}

fn wav(bytes: &[u8]) -> Option<Pcm> {
    if bytes.len() < 12 || &bytes[..4] != b"RIFF" || &bytes[8..12] != b"WAVE" {
        return None;
    }
    let (mut at, mut fmt, mut data) = (12usize, None, None);
    while at + 8 <= bytes.len() {
        let len = u32le(bytes, at + 4) as usize;
        let body = &bytes[at + 8..(at + 8 + len).min(bytes.len())];
        match &bytes[at..at + 4] {
            b"fmt " if body.len() >= 16 => fmt = Some((u16le(body, 0), usize::from(u16le(body, 2)), u32le(body, 4), u32::from(u16le(body, 14)))),
            b"data" => data = Some(body),
            _ => {}
        }
        at += 8 + len + (len & 1);
    }
    let (kind, channels, rate, bits) = fmt?;
    if kind != 1 { return None; }
    convert(data?, bits, channels, rate)
}

fn loaded(s: &LoadedSound) -> Option<Pcm> {
    if s.format != 1 { return None; }
    convert(&s.data, u32::try_from(s.bits).ok()?, usize::try_from(s.channels).ok()?, s.rate)
}

impl Aliases {
    fn first(&self, name: &str) -> Option<&SoundAlias> {
        let list = self.0.get(&name.trim_start_matches(',').to_ascii_lowercase())?;
        list.aliases.iter().find(|a| a.sound_file.is_some())
    }

    /// The first variant of an alias, scaled by its volume. `None` for a missing alias or a format not read here (MP3).
    pub fn pcm(&self, vfs: &assets::vfs::Vfs, name: &str) -> Option<Pcm> {
        let alias = self.first(name)?;
        let file = alias.sound_file.as_ref()?;
        let mut pcm = match &file.source {
            SoundSource::Loaded(Some(s)) => loaded(s)?,
            SoundSource::Streamed { dir, name } => {
                let (dir, name) = (dir.as_deref().unwrap_or(""), name.as_deref()?);
                let path = if dir.is_empty() { format!("sound/{name}") } else { format!("sound/{dir}/{name}") };
                wav(&vfs.read(&path).ok().flatten()?)?
            }
            _ => return None,
        };
        let vol = alias.vol_max.clamp(0.0, 1.0);
        for s in &mut pcm { *s *= vol; }
        Some(pcm)
    }
}

/// Adds `src` into `dst` starting at `at` samples, growing `dst` as needed.
pub fn mix(dst: &mut Pcm, src: &[f32], at: usize) {
    let end = (at + src.len()).min(CLIP_MAX);
    if dst.len() < end { dst.resize(end, 0.0); }
    for (i, s) in src.iter().enumerate().take(end.saturating_sub(at)) {
        dst[at + i] += s;
    }
}

const FILTERS: [(i32, i32); 5] = [(0, 0), (60, 0), (115, -52), (98, -55), (122, -60)];

/// One 28-sample block: tries every predictor and shift, keeps the one with the least squared error.
fn encode_block(samples: &[i32; 28], hist: &mut (i32, i32)) -> [u8; 16] {
    let mut best: Option<(i64, [u8; 16], (i32, i32))> = None;
    for (f, &(k1, k2)) in FILTERS.iter().enumerate() {
        for shift in 0..=12u32 {
            let mut out = [0u8; 16];
            out[0] = ((f as u8) << 4) | shift as u8;
            let (mut h1, mut h2) = *hist;
            let mut err = 0i64;
            for (i, &s) in samples.iter().enumerate() {
                let pred = (h1 * k1 + h2 * k2) >> 6;
                let unit = 1i32 << (12 - shift);
                let q = ((s - pred) + if s >= pred { unit / 2 } else { -unit / 2 }) / unit;
                let q = q.clamp(-8, 7);
                let dec = (pred + q * unit).clamp(-32768, 32767);
                err += i64::from(s - dec) * i64::from(s - dec);
                out[2 + i / 2] |= ((q & 15) as u8) << (4 * (i & 1));
                h2 = h1;
                h1 = dec;
            }
            if best.as_ref().is_none_or(|b| err < b.0) {
                best = Some((err, out, (h1, h2)));
            }
        }
    }
    let (_, out, h) = best.expect("at least one candidate");
    *hist = h;
    out
}

/// The file audsrv_load_adpcm takes: "APCM", version, channels, loop, 0, pitch, samples, then SPU ADPCM blocks.
pub fn adpcm(pcm: &[f32], limit: usize) -> Vec<u8> {
    let n = pcm.len().min(limit);
    let mut out = b"APCM".to_vec();
    out.extend_from_slice(&[1, 1, 0, 0]);
    out.extend_from_slice(&(RATE * 4096 / 48000).to_le_bytes());
    out.extend_from_slice(&(n as u32).to_le_bytes());
    let blocks = n.div_ceil(28).max(1);
    let mut hist = (0, 0);
    for b in 0..blocks {
        let mut s = [0i32; 28];
        for (i, v) in s.iter_mut().enumerate() {
            *v = pcm.get(b * 28 + i).copied().unwrap_or(0.0).clamp(-32768.0, 32767.0) as i32;
        }
        let mut block = encode_block(&s, &mut hist);
        block[1] = u8::from(b + 1 == blocks); // end flag: the voice stops here
        out.extend_from_slice(&block);
    }
    while out.len() % 64 != 16 { out.push(0); }
    out
}

pub fn fire_file(pcm: &[f32]) -> Vec<u8> {
    adpcm(pcm, FIRE_MAX)
}

pub fn reload_file(pcm: &[f32]) -> Vec<u8> {
    adpcm(pcm, CLIP_MAX)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Decodes the blocks the way the SPU does and compares with the input.
    #[test]
    fn adpcm_round_trip_is_close() {
        let input: Pcm = (0..2800).map(|i| (i as f32 * 0.13).sin() * 12000.0).collect();
        let file = adpcm(&input, input.len());
        assert_eq!(&file[..4], b"APCM");
        let (mut h1, mut h2) = (0i32, 0i32);
        let mut worst = 0i32;
        for (b, block) in file[16..].chunks_exact(16).take(100).enumerate() {
            let (f, shift) = (usize::from(block[0] >> 4), u32::from(block[0] & 15));
            for i in 0..28 {
                let nib = i32::from((block[2 + i / 2] >> (4 * (i & 1))) & 15);
                let q = if nib >= 8 { nib - 16 } else { nib };
                let dec = (((h1 * FILTERS[f].0 + h2 * FILTERS[f].1) >> 6) + q * (1 << (12 - shift))).clamp(-32768, 32767);
                worst = worst.max((dec - input[b * 28 + i] as i32).abs());
                h2 = h1;
                h1 = dec;
            }
            assert_eq!(block[1], u8::from(b == 99));
        }
        assert!(worst < 1200, "worst error {worst}");
    }
}
