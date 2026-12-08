// SPDX-License-Identifier: GPL-3.0-only
//! The HUD and menu art, the two text fonts and the rank, item and class tables, taken from the user's install into one
//! "HUD1" file. Everything in it is derived from the install: it stays local.
//!
//! HUD1 (little-endian), read by src/ui/art.c:
//!   header  : "HUD1", u16 sprites, u16 previews, u16 atlas width, u16 atlas height, u32 atlas offset, u32 sprite table,
//!             u32 font table, u32 preview table, u32 tables offset, u32 tables bytes, u32 resident bytes, u32 file bytes
//!   cluts   : 16 x RGBA (alpha 0x80 = opaque), each 64 B aligned
//!   atlas   : 4-bit pixels, low nibble first
//!   sprite  : char name[24], u16 x, y, w, h, u32 clut offset                                                  (36 B)
//!   fonts   : u32 clut offset, then 2 x { u16 line height, u16 0, 95 x { u16 x, y; u8 w, h; i8 left, top; u8 advance, 0 } }
//!   preview : char name[24], u32 offset of a 64 B clut followed by 128 x 64 4-bit pixels                      (28 B)
//!   tables  : text, see `tables`
//! "Resident" is the part before the first preview; previews are read from the file when a menu shows them.

use assets::zone::gfx::TextureSource;
use assets::zone::text::{Font, StringTable};
use assets::zone::{Asset, Consumer, Zone};
use std::collections::HashMap;
use std::fs::File;
use std::path::Path;
use std::sync::Arc;

const ATLAS_W: usize = 512;
const ATLAS_MAX_H: usize = 512;
const PREVIEW_W: usize = 128;
const PREVIEW_H: usize = 64;
const GLYPHS: usize = 95;
const FONTS: [&str; 2] = ["fonts/normalfont", "fonts/bigfont"];

type Rgba = [u8; 4];

#[derive(Default)]
struct Library {
    materials: HashMap<String, String>,
    fonts: HashMap<String, Arc<Font>>,
    tables: HashMap<String, Arc<StringTable>>,
    words: HashMap<String, String>,
}

impl Library {
    fn load(root: &Path) -> Result<Library, String> {
        let mut lib = Library::default();
        for zone in ["code_post_gfx_mp", "localized_code_post_gfx_mp", "ui_mp", "common_mp", "localized_common_mp"] {
            let path = root.join("zone/english").join(format!("{zone}.ff"));
            let f = File::open(&path).map_err(|e| format!("{}: {e}", path.display()))?;
            let z = Zone::open(std::io::BufReader::new(f)).map_err(|e| format!("{zone}: {e}"))?;
            z.decode(&Consumer::Client, |a| match a {
                Asset::Material(m) => {
                    let image = m.textures.iter().find_map(|t| match &t.source {
                        TextureSource::Image(Some(i)) => i.name.as_deref().map(|n| n.trim_start_matches(',').to_string()),
                        _ => None,
                    });
                    if let (Some(name), Some(image)) = (m.name.as_deref(), image) {
                        lib.materials.entry(name.trim_start_matches(',').to_ascii_lowercase()).or_insert(image);
                    }
                }
                Asset::Font(f) => {
                    if let Some(n) = f.name.as_deref() { lib.fonts.entry(n.to_ascii_lowercase()).or_insert(f.clone()); }
                }
                Asset::StringTable(t) => {
                    if let Some(n) = t.name.as_deref() { lib.tables.entry(n.to_ascii_lowercase()).or_insert(t.clone()); }
                }
                Asset::Localize(l) => {
                    if let (Some(k), Some(v)) = (l.name.as_deref(), l.value.as_deref()) { lib.words.insert(k.to_string(), v.to_string()); }
                }
                _ => {}
            })
            .map_err(|e| format!("decode {zone}: {e}"))?;
        }
        Ok(lib)
    }

    fn rows(&self, name: &str) -> Result<Vec<Vec<String>>, String> {
        let t = self.tables.get(name).ok_or_else(|| format!("{name} was not found"))?;
        let c = t.column_count as usize;
        Ok((0..t.row_count as usize).map(|r| (0..c).map(|k| t.values[r * c + k].as_deref().unwrap_or("").to_string()).collect()).collect())
    }

    /// The English text of a string key, as plain capitals-friendly ASCII on one line.
    fn word(&self, key: &str) -> String {
        let s = self.words.get(key).map(String::as_str).unwrap_or("");
        s.chars().filter(|c| (' '..='~').contains(c) && *c != '|' && *c != '^').collect::<String>().trim().to_string()
    }
}

/// An image of the install at its largest size, as RGBA.
fn image(vfs: &assets::vfs::Vfs, name: &str) -> Option<(usize, usize, Vec<Rgba>)> {
    let img = assets::iwi::load(vfs, name).ok()?;
    let l = img.level(0, 0);
    let px = l.to_rgba8(img.texels);
    Some((l.width as usize, l.height as usize, px.chunks_exact(4).map(|p| [p[0], p[1], p[2], p[3]]).collect()))
}

/// Area average to a new size, colours weighted by their alpha.
fn resize(src: &[Rgba], w: usize, h: usize, nw: usize, nh: usize) -> Vec<Rgba> {
    let mut out = Vec::with_capacity(nw * nh);
    for y in 0..nh {
        let (y0, y1) = (y * h / nh, ((y + 1) * h).div_ceil(nh).min(h));
        for x in 0..nw {
            let (x0, x1) = (x * w / nw, ((x + 1) * w).div_ceil(nw).min(w));
            let (mut rgb, mut a, mut n) = ([0u64; 3], 0u64, 0u64);
            for sy in y0..y1 {
                for sx in x0..x1 {
                    let p = src[sy * w + sx];
                    for c in 0..3 { rgb[c] += u64::from(p[c]) * u64::from(p[3]); }
                    a += u64::from(p[3]);
                    n += 1;
                }
            }
            let d = a.max(1);
            out.push([(rgb[0] / d) as u8, (rgb[1] / d) as u8, (rgb[2] / d) as u8, (a / n.max(1)) as u8]);
        }
    }
    out
}

fn distance(a: Rgba, b: Rgba) -> u32 {
    (0..4).map(|c| { let d = i32::from(a[c]) - i32::from(b[c]); (d * d) as u32 }).sum()
}

/// Sixteen colours for an image (median cut, then a few rounds of k-means) and each pixel's index.
fn quantise16(px: &[Rgba]) -> ([Rgba; 16], Vec<u8>) {
    let clean: Vec<Rgba> = px.iter().map(|p| if p[3] < 8 { [0, 0, 0, 0] } else { *p }).collect();
    let mut boxes: Vec<Vec<Rgba>> = vec![clean.clone()];
    while boxes.len() < 16 {
        let mut best: Option<(u32, usize, usize)> = None;
        for (i, b) in boxes.iter().enumerate() {
            for c in 0..4 {
                let (lo, hi) = b.iter().fold((255u8, 0u8), |(l, h), p| (l.min(p[c]), h.max(p[c])));
                let score = u32::from(hi.saturating_sub(lo)) * (b.len() as u32).min(4096);
                if hi > lo && best.is_none_or(|(s, _, _)| score > s) { best = Some((score, i, c)); }
            }
        }
        let Some((_, i, c)) = best else { break };
        let mut b = boxes.swap_remove(i);
        b.sort_by_key(|p| p[c]);
        let mid = (b[0][c] as u16 + b[b.len() - 1][c] as u16).div_ceil(2) as u8;
        let cut = b.partition_point(|p| p[c] < mid).clamp(1, b.len() - 1);
        let right = b.split_off(cut);
        boxes.push(b);
        boxes.push(right);
    }
    let mean = |set: &[Rgba]| -> Rgba {
        let n = set.len().max(1) as u64;
        let mut s = [0u64; 4];
        for p in set { for c in 0..4 { s[c] += u64::from(p[c]); } }
        [(s[0] / n) as u8, (s[1] / n) as u8, (s[2] / n) as u8, (s[3] / n) as u8]
    };
    let mut pal = [[0u8; 4]; 16];
    for (i, b) in boxes.iter().enumerate() { pal[i] = mean(b); }
    let used = boxes.len();
    let nearest = |pal: &[Rgba], p: Rgba| (0..used).min_by_key(|&i| distance(pal[i], p)).unwrap_or(0);
    for _ in 0..4 {
        let mut sets: Vec<Vec<Rgba>> = vec![Vec::new(); used];
        for &p in &clean { sets[nearest(&pal, p)].push(p); }
        for (i, s) in sets.iter().enumerate() { if !s.is_empty() { pal[i] = mean(s); } }
    }
    let idx = clean.iter().map(|&p| nearest(&pal, p) as u8).collect();
    (pal, idx)
}

fn clut_bytes(pal: &[Rgba; 16]) -> Vec<u8> {
    pal.iter().flat_map(|p| [p[0], p[1], p[2], ((u32::from(p[3]) * 128 + 127) / 255) as u8]).collect()
}

fn pack4(idx: &[u8]) -> Vec<u8> {
    idx.chunks(2).map(|p| p[0] | p.get(1).map_or(0, |&b| b << 4)).collect()
}

struct Piece {
    name: String,
    w: usize,
    h: usize,
    idx: Vec<u8>,
    clut: usize,
    at: (usize, usize),
}

/// Sprites to export: our name, the material of the install, and the size on the PS2.
fn wanted(ranks: &[Vec<String>]) -> Vec<(String, String, usize, usize)> {
    let mut list = Vec::new();
    let mut add = |name: &str, mat: &str, w: usize, h: usize| list.push((name.to_string(), mat.to_string(), w, h));
    for (r, mat) in [
        ("ak47", "ak47"), ("ak74u", "ak74u"), ("barrett", "barrett50cal"), ("beretta", "m9beretta"), ("c4", "c4"), ("claymore", "claymore"),
        ("colt45", "colt_45"), ("deserteagle", "desert_eagle"), ("dragunov", "dragunov"), ("g3", "g3"), ("g36c", "g36c"), ("m1014", "benelli_m4"),
        ("m14", "m14"), ("m16", "m16a4"), ("m21", "m14_scoped"), ("m4", "m4carbine"), ("m40a3", "m40a3"), ("m60e4", "m60e4"), ("mp44", "mp44"),
        ("mp5", "mp5"), ("p90", "p90"), ("remington700", "remington700"), ("rpd", "rpd"), ("rpg", "rpg"), ("saw", "m249saw"),
        ("skorpion", "skorpian"), ("usp", "usp_45"), ("uzi", "mini_uzi"), ("winchester1200", "winchester_1200"),
    ] {
        add(&format!("w:{r}"), &format!("hud_icon_{mat}"), 64, 32);
    }
    add("w:frag", "hud_us_grenade", 32, 32);
    add("w:stun", "hud_us_stungrenade", 32, 32);
    for k in ["died", "melee", "headshot", "suicide", "falling", "crush", "impact"] { add(&format!("k:{k}"), &format!("killicon{k}"), 24, 24); }
    for s in ["stand", "crouch", "prone"] { add(&format!("stance:{s}"), &format!("stance_{s}"), 48, 48); }
    add("team:allies", "headicon_american", 32, 32);
    add("team:axis", "headicon_opfor", 32, 32);
    add("team:sas", "headicon_british", 32, 32);
    add("team:russian", "headicon_russian", 32, 32);
    for p in [
        "parabolic", "gpsjammer", "holdbreath", "quieter", "longersprint", "detectexplosive", "explosivedamage", "pistoldeath", "grenadepulldeath",
        "bulletdamage", "bulletpenetration", "bulletaccuracy", "rof", "fastreload", "extraammo", "twoprimaries", "armorvest", "fraggrenade",
        "specialgrenade", "null", "locked",
    ] {
        add(&format!("specialty_{p}"), &format!("specialty_{p}"), 40, if p == "locked" { 20 } else { 40 });
    }
    add("specialty_weapon_rpg", "specialty_weapon_rpg", 40, 40);
    add("specialty_weapon_c4", "specialty_weapon_c4", 40, 40);
    add("specialty_weapon_claymore", "specialty_weapon_claymore", 40, 40);
    for (n, skin) in ["brock", "bshdwl", "bwmrpt", "cmdtgr", "stagger", "gold"].iter().enumerate() {
        add(&format!("camo:{}", n + 1), &format!("ui_camoskin_{skin}"), 48, 24);
    }
    let mut seen = Vec::new();
    for r in ranks {
        let icon = r.get(6).map(String::as_str).unwrap_or("");
        if !icon.starts_with("rank_") { continue; }
        // three levels of a rank share one picture
        let base = icon.trim_end_matches(|c: char| c.is_ascii_digit()).to_string();
        if !seen.contains(&base) { add(&base, icon, 32, 32); seen.push(base); }
    }
    list
}

/// The weapons with a gold finish: those whose view models include one (gun_models[6], as `viewmodels` converts).
const GOLD: [&str; 5] = ["ak47", "dragunov", "m1014", "m60e4", "uzi"];

/// The tables as text, one record a line, fields separated by `|`:
///   R|rank|first xp|next rank's xp|icon sprite|short name|full name
///   W|id|P or S|reference|unlock rank|attachment bits|preview|name|description
///   G|id|reference|unlock rank|name
///   K|id|slot|reference|unlock rank|name|description
///   A|weapon reference|attachment number|unlock rank
///   F|feature|unlock rank
///   M|camouflage number|name
///   C|weapon reference|category|headshot stat|rank for desert and woodland|headshots for digital|blue|red|has gold
fn tables(lib: &Library, previews: &mut Vec<(String, String)>) -> Result<String, String> {
    let ranks = lib.rows("mp/ranktable.csv")?;
    let stats = lib.rows("mp/statstable.csv")?;
    let mut text = String::new();
    // what each rank unlocks: columns 8 weapons, 9 perks, 12 attachments ("weapon attachment"), 15 features
    let mut unlock: HashMap<String, u32> = HashMap::new();
    let mut attach: Vec<(String, usize, u32)> = Vec::new();
    let mut camo_ranks: HashMap<String, u32> = HashMap::new();   // column 11: "weapon camouflage" pairs
    for r in &ranks {
        if r.len() < 16 { continue; }
        let Ok(rank) = r[0].trim().parse::<u32>() else { continue };
        let (Ok(lo), Ok(hi)) = (r[2].trim().parse::<u32>(), r[7].trim().parse::<u32>()) else { continue };
        let icon = r[6].trim_end_matches(|c: char| c.is_ascii_digit());
        text.push_str(&format!("R|{rank}|{lo}|{hi}|{icon}|{}|{}\n", lib.word(&r[4]), lib.word(&r[5])));
        for cell in [&r[8], &r[9], &r[15]] {
            for item in cell.split([';', ' ']).filter(|s| !s.is_empty()) { unlock.entry(item.to_string()).or_insert(rank); }
        }
        for pair in r[11].split(';') {
            if let Some((weapon, camo)) = pair.trim().split_once(' ') && camo.starts_with("camo_") {
                camo_ranks.entry(weapon.to_string()).or_insert(rank);
            }
        }
        for pair in r[12].split(';') {
            let mut w = pair.split_whitespace();
            let (Some(weapon), Some(a)) = (w.next(), w.next()) else { continue };
            let n = match a { "acog" => 1, "reflex" => 2, "silencer" => 3, "grip" => 4, "gl" => 5, _ => continue };
            attach.push((weapon.to_string(), n, rank));
        }
    }
    for r in &stats {
        if r.len() < 9 { continue; }
        let (Ok(id), group, reference) = (r[0].trim().parse::<u32>(), r[2].as_str(), r[4].as_str()) else { continue };
        if reference.is_empty() { continue; }
        let name = lib.word(&r[3]);
        let about = lib.word(&r[7]);
        let level = |key: &str| unlock.get(key).copied().unwrap_or(0);
        match group {
            "weapon_pistol" | "weapon_smg" | "weapon_assault" | "weapon_sniper" | "weapon_shotgun" | "weapon_lmg" => {
                let mask = r[8].split_whitespace().fold(0u32, |m, a| m | match a { "acog" => 2, "reflex" => 4, "silencer" => 8, "grip" => 16, "gl" => 32, _ => 0 });
                let preview = r[6].trim().to_string();
                if !preview.is_empty() && !previews.iter().any(|p| p.0 == preview) { previews.push((preview.clone(), preview.clone())); }
                let slot = if group == "weapon_pistol" { "S" } else { "P" };
                text.push_str(&format!("W|{id}|{slot}|{reference}|{}|{mask}|{preview}|{name}|{about}\n", level(reference)));
            }
            "weapon_grenade" if reference != "frag_grenade" => text.push_str(&format!("G|{id}|{reference}|{}|{name}\n", level(reference))),
            _ => {
                let slot = match r[8].trim() { "perk1" => 1, "perk2" => 2, "perk3" => 3, _ => continue };
                let key = if reference.ends_with("_mp") || reference.starts_with("specialty_") { reference } else { "" };
                let rank = unlock.get(key).or_else(|| unlock.get(&format!("{}_mp", reference.trim_start_matches("specialty_weapon_")))).copied().unwrap_or(0);
                text.push_str(&format!("K|{id}|{slot}|{reference}|{rank}|{name}|{about}\n"));
            }
        }
    }
    for (weapon, n, rank) in attach { text.push_str(&format!("A|{weapon}|{n}|{rank}\n")); }
    for f in ["feature_demolitions", "feature_sniper", "feature_cac"] {
        if let Some(rank) = unlock.get(f) { text.push_str(&format!("F|{}|{rank}\n", f.trim_start_matches("feature_"))); }
    }
    for r in lib.rows("mp/attachmenttable.csv")? {
        if r.len() < 12 || r[2] != "camo" { continue; }
        if let Ok(n @ 1..=6) = r[11].trim().parse::<u32>() { text.push_str(&format!("M|{n}|{}\n", lib.word(&r[3]))); }
    }
    // the camouflages a weapon's headshots open: the expert challenges of the five weapon categories
    for tier in 1..=5u32 {
        let mut weapons: Vec<(String, u32, [u32; 3])> = Vec::new();
        for r in lib.rows(&format!("mp/challengetable_tier{tier}.csv"))? {
            if r.len() < 13 || !r[7].starts_with("ch_expert_") { continue; }
            let mut pair = r[12].split_whitespace();
            let (Some(weapon), Some(camo)) = (pair.next(), pair.next()) else { continue };
            let k = match camo { "camo_blackwhitemarpat" => 0, "camo_stagger" => 1, "camo_tigerred" => 2, _ => continue };
            let (Ok(stat), Ok(count)) = (r[3].trim().parse::<u32>(), r[4].trim().parse::<u32>()) else { continue };
            match weapons.iter_mut().find(|w| w.0 == weapon) {
                Some(w) => w.2[k] = count,
                None => { let mut c = [0; 3]; c[k] = count; weapons.push((weapon.to_string(), stat, c)); }
            }
        }
        for (weapon, stat, c) in weapons {
            let rank = camo_ranks.get(&weapon).copied().unwrap_or(0);
            let gold = u32::from(GOLD.contains(&weapon.as_str()));
            text.push_str(&format!("C|{weapon}|{tier}|{stat}|{rank}|{}|{}|{}|{gold}\n", c[0], c[1], c[2]));
        }
    }
    Ok(text)
}

pub struct Export {
    pub bytes: Vec<u8>,
    pub summary: Vec<String>,
}

fn align(out: &mut Vec<u8>) {
    while out.len() % 64 != 0 { out.push(0); }
}

fn name24(out: &mut Vec<u8>, name: &str) {
    let mut n = [0u8; 24];
    let len = name.len().min(23);
    n[..len].copy_from_slice(&name.as_bytes()[..len]);
    out.extend_from_slice(&n);
}

pub fn export(root: &Path) -> Result<Export, String> {
    let lib = Library::load(root)?;
    let vfs = assets::vfs::Vfs::open_stock(root, 0).map_err(|e| format!("vfs: {e}"))?;
    let mut summary = Vec::new();
    let mut missing = Vec::new();
    let mut cluts: Vec<[Rgba; 16]> = Vec::new();
    let mut pieces: Vec<Piece> = Vec::new();

    for (name, material, w, h) in wanted(&lib.rows("mp/ranktable.csv")?) {
        let file = lib.materials.get(&material).cloned().unwrap_or_else(|| material.clone());
        let Some((sw, sh, px)) = image(&vfs, &file) else { missing.push(material); continue };
        let (pal, idx) = quantise16(&resize(&px, sw, sh, w, h));
        cluts.push(pal);
        pieces.push(Piece { name, w, h, idx, clut: cluts.len() - 1, at: (0, 0) });
    }

    // the fonts: white glyphs, coverage in sixteen steps
    let ramp: [Rgba; 16] = std::array::from_fn(|i| [255, 255, 255, (i * 17) as u8]);
    cluts.push(ramp);
    let font_clut = cluts.len() - 1;
    let font_file = lib.materials.get("fonts/gamefonts_pc").cloned().unwrap_or_else(|| "gamefonts_pc".into());
    let (fw, fh, fpx) = image(&vfs, &font_file).ok_or_else(|| format!("font image {font_file} could not be read"))?;
    let alpha_used = fpx.iter().any(|p| p[3] < 255);
    let sprites = pieces.len();
    let mut glyphs: Vec<(u16, Vec<(Option<usize>, i8, i8, u8)>)> = Vec::new();
    for font_name in FONTS {
        let font = lib.fonts.get(font_name).ok_or_else(|| format!("{font_name} was not found"))?;
        let mut list = Vec::with_capacity(GLYPHS);
        for code in 32..32 + GLYPHS as u16 {
            let Some(g) = font.glyphs.iter().find(|g| g.letter == code) else { list.push((None, 0, 0, 0)); continue };
            let (w, h) = (usize::from(g.pixel_width), usize::from(g.pixel_height));
            let (x0, y0) = ((g.s0 * fw as f32).round() as usize, (g.t0 * fh as f32).round() as usize);
            let (rw, rh) = ((((g.s1 - g.s0) * fw as f32).round() as usize).max(1), (((g.t1 - g.t0) * fh as f32).round() as usize).max(1));
            let mut piece = None;
            if w > 0 && h > 0 && x0 + rw <= fw && y0 + rh <= fh {
                let rect: Vec<Rgba> = (0..rh).flat_map(|y| (0..rw).map(move |x| (x, y))).map(|(x, y)| {
                    let p = fpx[(y0 + y) * fw + x0 + x];
                    let a = if alpha_used { p[3] } else { p[0] };
                    [255, 255, 255, a]
                }).collect();
                let rect = if (rw, rh) == (w, h) { rect } else { resize(&rect, rw, rh, w, h) };
                let idx = rect.iter().map(|p| ((u32::from(p[3]) + 8) / 17).min(15) as u8).collect();
                piece = Some(pieces.len());
                pieces.push(Piece { name: String::new(), w, h, idx, clut: font_clut, at: (0, 0) });
            }
            list.push((piece, g.x0, g.y0, g.dx));
        }
        glyphs.push((font.pixel_height as u16, list));
    }

    // shelf packing, tallest first, a texel between neighbours
    let mut order: Vec<usize> = (0..pieces.len()).collect();
    order.sort_by_key(|&i| std::cmp::Reverse((pieces[i].h, pieces[i].w)));
    let (mut x, mut y, mut shelf) = (0usize, 0usize, 0usize);
    for i in order {
        let (w, h) = (pieces[i].w, pieces[i].h);
        if x + w > ATLAS_W { x = 0; y += shelf + 1; shelf = 0; }
        pieces[i].at = (x, y);
        x += w + 1;
        shelf = shelf.max(h);
    }
    let used_h = y + shelf;
    if used_h > ATLAS_MAX_H { return Err(format!("the art needs {used_h} lines of a {ATLAS_MAX_H} line atlas")); }
    let atlas_h = used_h.next_multiple_of(32);
    let mut atlas = vec![0u8; ATLAS_W * atlas_h];
    for p in &pieces {
        // the atlas has one palette per draw, not per pixel: pixels outside a piece are never sampled with its palette
        for row in 0..p.h {
            let at = (p.at.1 + row) * ATLAS_W + p.at.0;
            atlas[at..at + p.w].copy_from_slice(&p.idx[row * p.w..(row + 1) * p.w]);
        }
    }

    let mut previews: Vec<(String, String)> = Vec::new();
    let text = tables(&lib, &mut previews)?;
    let mut preview_data: Vec<(String, Vec<u8>)> = Vec::new();
    for (name, material) in &previews {
        let file = lib.materials.get(material).cloned().unwrap_or_else(|| material.clone());
        let Some((sw, sh, px)) = image(&vfs, &file) else { missing.push(material.clone()); continue };
        let (pal, idx) = quantise16(&resize(&px, sw, sh, PREVIEW_W, PREVIEW_H));
        let mut blob = clut_bytes(&pal);
        blob.extend(pack4(&idx));
        preview_data.push((name.clone(), blob));
    }

    let mut out = vec![0u8; 44];
    let mut clut_at = Vec::new();
    for c in &cluts {
        align(&mut out);
        clut_at.push(out.len() as u32);
        out.extend(clut_bytes(c));
    }
    align(&mut out);
    let atlas_at = out.len() as u32;
    out.extend(pack4(&atlas));
    let sprites_at = out.len() as u32;
    for p in &pieces[..sprites] {
        name24(&mut out, &p.name);
        for v in [p.at.0, p.at.1, p.w, p.h] { out.extend_from_slice(&(v as u16).to_le_bytes()); }
        out.extend_from_slice(&clut_at[p.clut].to_le_bytes());
    }
    let fonts_at = out.len() as u32;
    out.extend_from_slice(&clut_at[font_clut].to_le_bytes());
    for (height, list) in &glyphs {
        out.extend_from_slice(&height.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        for &(piece, left, top, advance) in list {
            let (at, w, h) = piece.map_or(((0, 0), 0, 0), |i| (pieces[i].at, pieces[i].w, pieces[i].h));
            out.extend_from_slice(&(at.0 as u16).to_le_bytes());
            out.extend_from_slice(&(at.1 as u16).to_le_bytes());
            out.extend_from_slice(&[w as u8, h as u8, left as u8, top as u8, advance, 0]);
        }
    }
    let previews_at = out.len() as u32;
    let table_start = out.len();
    out.resize(table_start + 28 * preview_data.len(), 0);
    let tables_at = out.len() as u32;
    out.extend_from_slice(text.as_bytes());
    let resident = out.len() as u32;
    let mut entries = Vec::new();
    for (name, blob) in &preview_data {
        align(&mut out);
        name24(&mut entries, name);
        entries.extend_from_slice(&(out.len() as u32).to_le_bytes());
        out.extend_from_slice(blob);
    }
    out[table_start..table_start + entries.len()].copy_from_slice(&entries);

    let mut head = b"HUD1".to_vec();
    for v in [sprites, preview_data.len(), ATLAS_W, atlas_h] { head.extend_from_slice(&(v as u16).to_le_bytes()); }
    for v in [atlas_at, sprites_at, fonts_at, previews_at, tables_at, text.len() as u32, resident, out.len() as u32] {
        head.extend_from_slice(&v.to_le_bytes());
    }
    out[..44].copy_from_slice(&head);
    summary.push(format!("{sprites} sprites, {} previews, atlas {ATLAS_W}x{atlas_h} ({} lines used), tables {} B, resident {resident} B",
        preview_data.len(), used_h, text.len()));
    if !missing.is_empty() { summary.push(format!("not found: {}", missing.join(", "))); }
    Ok(Export { bytes: out, summary })
}
