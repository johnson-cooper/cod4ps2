// SPDX-License-Identifier: GPL-3.0-only
//! Render-mesh export ("RMS" sections in a C4PK pack). See docs/ASSET_FORMAT.md.
//!
//! Reads the decoded `GfxWorld` (client consumer) and writes a PS2-sized mesh: only drawable
//! materials, vertices quantised to u16 inside each batch's bounds, triangles as u16 local indices,
//! batches = (material x spatial cell). This module does not decimate; it removes degenerate and
//! duplicate geometry and reports counts so the remaining budget gap is visible.

use assets::zone::gfxworld::GfxWorld;

pub const VERT_STRIDE: usize = 44;

/// UVs are decoded but not exported yet (textures are the next export step).
#[allow(dead_code)]
pub struct RawVert {
    pub pos: [f32; 3],
    pub color: [u8; 4],
    pub uv: [f32; 2],
    pub lm_uv: [f32; 2],
    /// Unit normal decoded from the packed form (direction only is relied on).
    pub normal: [f32; 3],
}

/// Decodes one packed world vertex (44 B): xyz f32 x3, binormal sign f32, rgba u8 x4, uv f32 x2, lightmap uv f32 x2,
/// packed normal u32, packed tangent u32.
/// CoD4 PackedUnitVec: three biased bytes and a scale byte. This returns the INWARD direction at about half length (the
/// game's own scale is `(s + 192) / 32385`, as viewmodel.rs reads it); the winding and occluder code rely on that sign.
pub fn unpack_normal(p: [u8; 4]) -> [f32; 3] {
    let k = (p[3] as f32 - 192.0) / 32767.0;
    [(p[0] as f32 - 127.0) * k, (p[1] as f32 - 127.0) * k, (p[2] as f32 - 127.0) * k]
}

/// Direction of the smooth light, world axes (z up).
const LIGHT_DIR: [f32; 3] = [0.45, 0.30, 0.84];

/// Directional light of one vertex, multiplied into its tint: the PS2 blends it across each triangle (Gouraud), so curved
/// surfaces shade smoothly. `face` is the cross product of the triangle as wound in the pack, which points into the
/// surface; the vertex normal is turned to the other side of it, whatever sign it was stored with.
pub fn smooth_light(colour: [u8; 4], normal: [f32; 3], face: [f32; 3]) -> [u8; 4] {
    let len = (0..3).map(|k| normal[k] * normal[k]).sum::<f32>().sqrt();
    if !(len > 1e-6) { return colour; }
    let side = if (0..3).map(|k| normal[k] * face[k]).sum::<f32>() > 0.0 { -1.0 } else { 1.0 };
    let dir = (0..3).map(|k| LIGHT_DIR[k] * LIGHT_DIR[k]).sum::<f32>().sqrt();
    let ndl = side * (0..3).map(|k| normal[k] * LIGHT_DIR[k]).sum::<f32>() / (len * dir);
    let f = 0.84 + 0.28 * ndl;   // 0.56 facing away .. 1.12 facing the light
    let mut out = colour;
    for c in 0..3 { out[c] = (colour[c] as f32 * f + 0.5).min(255.0) as u8; }
    out
}

pub fn raw_vert(b: &[u8]) -> RawVert {
    let f = |o: usize| f32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]);
    RawVert {
        pos: [f(0), f(4), f(8)],
        color: [b[16], b[17], b[18], b[19]],
        uv: [f(20), f(24)],
        lm_uv: [f(28), f(32)],
        normal: unpack_normal([b[36], b[37], b[38], b[39]]),
    }
}

pub fn survey(w: &GfxWorld) -> String {
    use std::collections::BTreeMap;
    let mut out = String::new();
    let nv = w.vertex_count as usize;
    assert_eq!(w.vertices.len(), nv * VERT_STRIDE, "vertex payload size");
    let mut bad_pos = 0;
    let (mut mn, mut mx) = ([f32::MAX; 3], [f32::MIN; 3]);
    for i in 0..nv {
        let v = raw_vert(&w.vertices[i * VERT_STRIDE..(i + 1) * VERT_STRIDE]);
        for k in 0..3 {
            if !v.pos[k].is_finite() { bad_pos += 1; continue; }
            mn[k] = mn[k].min(v.pos[k]);
            mx[k] = mx[k].max(v.pos[k]);
        }
    }
    out += &format!("vertices {nv}: non-finite coords {bad_pos}, bounds {mn:?}..{mx:?} (world {:?}..{:?})\n", w.mins, w.maxs);
    let mut rel_ok = 0;
    let mut abs_ok = 0;
    let mut mats: BTreeMap<String, (usize, usize, usize, u8)> = BTreeMap::new();
    for s in &w.dpvs.surfaces {
        let idx = &w.indices[s.base_index as usize..s.base_index as usize + 3 * s.tri_count as usize];
        let m = idx.iter().copied().max().unwrap_or(0) as usize;
        if m < s.vertex_count as usize { rel_ok += 1; }
        if s.first_vertex as usize + m < nv { abs_ok += 1; }
        let name = s.material.as_ref().and_then(|m| m.name.as_deref().map(str::to_string)).unwrap_or("<none>".into());
        let sk = s.material.as_ref().map(|m| m.sort_key).unwrap_or(0);
        let e = mats.entry(name).or_insert((0, 0, 0, sk));
        e.0 += 1; e.1 += s.tri_count as usize; e.2 += s.vertex_count as usize;
    }
    out += &format!("surfaces {}: index<vertex_count (relative) {rel_ok}, first_vertex+index<total {abs_ok}\n", w.dpvs.surfaces.len());
    out += &format!("materials {}\n", mats.len());
    let mut v: Vec<_> = mats.into_iter().collect();
    v.sort_by_key(|(_, (_, t, _, _))| std::cmp::Reverse(*t));
    for (n, (s, t, vc, sk)) in v { out += &format!("  {n:<48} surfaces {s:>4} tris {t:>6} verts {vc:>6} sort {sk}\n"); }
    out
}

// ---------------------------------------------------------------------------------------------
// Export (RMS version 2: geometry + UVs + per-material PSMT8 colour textures)

use crate::pak::{PakReader, PakWriter};
use std::collections::{BTreeMap, HashMap, HashSet};

pub const RMS_VERSION: u32 = 6;
pub const K_RMS_INFO: u32 = 0x200;
pub const K_RMS_ARRAY: u32 = 0x201;
pub const K_RMS_STRINGS: u32 = 0x202;

pub const MF_DECAL: u32 = 1;
pub const MF_BLEND: u32 = 2;
/// The colour map has a mostly-binary alpha channel (cut-out geometry such as fences). The PS2 viewer does not alpha-test yet.
pub const MF_ATEST: u32 = 4;
/// The material has a PSMT8 texture in `rms/texdata`.
pub const MF_TEXTURED: u32 = 8;
/// Additive blend (source + destination), from the material's state bits. Multiply materials are exported as alpha blends of a darkening texture.
pub const MF_ADD: u32 = 1 << 16;
/// Bits 8..15 of the flags hold the material's sort key (the order decals and blends must be drawn in).
pub const MF_SORT_SHIFT: u32 = 8;

pub const MAT_STRIDE: usize = 24;
pub const BATCH_STRIDE: usize = 48;
/// `rms/props`: first batch u32, batch count u16, flags u16, bounding centre f32 x3, radius f32 (all in model space).
pub const PROP_STRIDE: usize = 24;
/// `rms/inst`: origin f32 x3, the three model axes in world space as s16 / INST_AXIS_ONE, model u16.
pub const INST_STRIDE: usize = 32;
pub const INST_AXIS_ONE: f32 = 8192.0;
/// Largest texture edge of a material only props use.
const PROP_TEX_MAX: usize = 64;
pub const OUT_VERT_STRIDE: usize = 14;
pub const INFO_SIZE: usize = 48;
pub const PALETTE_BYTES: usize = 1024;
pub const TEX_ALIGN: usize = 64;

/// Spatial batch cell edge of solid surfaces, in world units. A large cell means fewer batches, and the PS2 pays for every
/// batch; it still culls inside a batch, cluster by cluster.
pub const SOLID_CELL: f32 = 384.0;
/// Cell edge of cut-outs, blended surfaces and decals. It stays small: the PS2 sets their draw distance from the number of
/// their triangles in view, so larger batches would pull it closer and drop far ground layers.
pub const LAYER_CELL: f32 = 128.0;
/// A batch stops taking further surfaces at this many vertices: the PS2 keeps a scratch as large as the largest batch.
const SOFT_BATCH_VERTS: usize = 10000;
/// (solid, layer) cell edges of this run; COD4PS2_CELL and COD4PS2_LAYER_CELL override them (for experiments).
fn cells() -> (f32, f32) {
    let get = |name: &str, or: f32| std::env::var(name).ok().and_then(|v| v.parse::<f32>().ok()).filter(|c| c.is_finite() && *c >= 16.0).unwrap_or(or);
    (get("COD4PS2_CELL", SOLID_CELL), get("COD4PS2_LAYER_CELL", LAYER_CELL))
}
/// Triangles smaller than this (world units squared) are dropped before quantisation.
pub const MIN_TRI_AREA: f32 = 0.25;
/// Carentan's world does not fit the PS2's map memory with the default.
const CARENTAN_TRI_AREA: f32 = 30.0;

/// The smallest triangle kept for a map; COD4PS2_MIN_TRI_AREA overrides it.
pub fn min_tri_area_for(map: &str) -> f32 {
    std::env::var("COD4PS2_MIN_TRI_AREA").ok().and_then(|v| v.parse().ok()).unwrap_or(if map == "mp_carentan" { CARENTAN_TRI_AREA } else { MIN_TRI_AREA })
}
/// World triangle budget (0 = none, the default). `--tri-budget N` or COD4PS2_TRI_BUDGET=N raises the minimum triangle area until
/// about N world triangles remain. An experiment, not recommended: it removes the smallest triangles first, which are thin parts
/// (wires, window frames, railings) rather than far geometry, and on the console it gave no frame rate gain (see OPTIMIZATION_REPORT).
pub fn tri_budget_for(_map: &str) -> usize {
    std::env::var("COD4PS2_TRI_BUDGET").ok().and_then(|v| v.parse().ok()).unwrap_or(0)
}
/// A batch never holds more vertices than this (indices are u16).
pub const MAX_BATCH_VERTS: usize = 60000;
/// Vertex tint of prop meshes (they have no baked light of their own).
const PROP_TINT: u8 = 220;
/// Largest exported texture edge in texels.
pub const TEX_MAX: usize = 128;

#[derive(Default, Debug, Clone)]
pub struct Stats {
    pub vis_cells: usize,
    pub vis_bytes: usize,
    pub prop_models: usize,
    pub prop_instances: usize,
    pub prop_tris: usize,
    pub surfaces_in: usize,
    pub surfaces_skipped_sky: usize,
    pub tris_in: usize,
    pub tris_sky: usize,
    /// Triangles dropped by the offline visibility cull (never visible from the playable area).
    pub tris_vis_culled: usize,
    pub tris_degenerate: usize,
    pub tris_tiny: usize,
    pub tris_duplicate: usize,
    /// Triangles that lie wholly just behind a solid surface and can never be seen.
    pub tris_behind: usize,
    /// Second, reversed copies added for two-sided materials (included in tris_out).
    pub tris_two_sided: usize,
    /// Triangles whose winding disagreed with the vertex normals and were flipped (winding normalisation).
    pub tris_flipped: usize,
    /// Triangles whose geometric normal is perpendicular to the vertex normals (no decision possible; kept as is).
    pub tris_unsure: usize,
    pub tris_out: usize,
    pub tris_decal_out: usize,
    pub tris_atest_out: usize,
    pub verts_in: usize,
    pub verts_out: usize,
    pub batches: usize,
    pub materials: usize,
    pub textured_materials: usize,
    pub atest_materials: usize,
    pub textures_missing: usize,
    pub tex_bytes: usize,
    pub max_quant_err: f32,
    /// Worst UV quantisation error in texels of a TEX_MAX-wide texture.
    pub max_uv_err_texels: f32,
}

/// How the original draws a material, decoded from the loadBits of its lit (technique 7) or unlit (4) state-bit entry.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Blend { Unknown, Opaque, AlphaTest, Alpha, Add, Mul }

/// State word 0: source factor in the low nibble, destination in the next (1 ZERO, 2 ONE, 3 SRCCOLOR, 5 SRCALPHA, 6 INVSRCALPHA,
/// 9 DESTCOLOR); alpha-test mode in bits 12..13 (0 none, 1 GT_0, 2 LT_128, 3 GE_128).
pub fn classify_state(w0: u32) -> Blend {
    let (src, dst, at) = (w0 & 0xf, (w0 >> 4) & 0xf, (w0 >> 12) & 3);
    match (src, dst) {
        (2, 1) => if at == 3 { Blend::AlphaTest } else { Blend::Opaque },
        (_, 2) if src == 2 || src == 5 => Blend::Add,
        (_, 6) => Blend::Alpha,
        (1, 3) | (9, 1) | (9, 3) => Blend::Mul,
        _ => Blend::Unknown,
    }
}

struct Mat {
    /// Seen from both sides in the original (no face culling): each triangle is stored facing both ways.
    two_sided: bool,
    name: String,
    sort_key: u8,
    blend: Blend,
    image: Option<String>,
    tris: usize,
    // filled after batching
    flags: u32,
    avg: [u8; 4],
    orig: (u16, u16),
}

struct Batch {
    mat: usize,
    verts: Vec<([f32; 3], [f32; 2], [u8; 4])>,
    lookup: HashMap<([u32; 3], [u32; 2], [u8; 4]), u16>,
    tris: Vec<[u16; 3]>,
    seen: HashSet<[u16; 3]>,
}

/// Face culling in state word 0, bits 14..15: 1 = none, 2 = back, 3 = front.
fn is_two_sided(w0: u32) -> bool { (w0 >> 14) & 3 == 1 }

/// The same triangle with the same facing always gives the same key; the opposite facing gives another.
fn facing_key(t: [u16; 3]) -> [u16; 3] {
    let k = if t[0] <= t[1] && t[0] <= t[2] { 0 } else if t[1] <= t[2] { 1 } else { 2 };
    [t[k], t[(k + 1) % 3], t[(k + 2) % 3]]
}

fn is_sky(name: &str, sort: u8) -> bool { sort == 5 || name.contains("/sky") }

/// Materials the original never shows as surfaces: lighting helpers (shadow casters, exposure portals) and light
/// shafts and flares, which its shaders fade by viewing angle. Drawn as ordinary surfaces they are black or white slabs.
pub fn is_hidden(name: &str) -> bool {
    let base = name.rsplit('/').next().unwrap_or(name);
    base.starts_with("hdrportal")
        || base.contains("shadowcaster")
        || base.contains("shadow_caster")
        || base == "caulk_shadow"
        || base.contains("godray") || base.contains("glass_shattered")
        || base.starts_with("gfx_floodlight")
        || base.starts_with("gfx_spotlight")
}

fn cross_area(a: [f32; 3], b: [f32; 3], c: [f32; 3]) -> f32 {
    let (u, v) = ([b[0] - a[0], b[1] - a[1], b[2] - a[2]], [c[0] - a[0], c[1] - a[1], c[2] - a[2]]);
    let n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
    0.5 * (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt()
}

/// GS CSM1 palette order: entries 8..15 and 16..23 of every group of 32 are swapped.
pub fn csm1_swizzle(i: usize) -> usize { if (i >> 3) & 1 != (i >> 4) & 1 { i ^ 0x18 } else { i } }

/// Median-cut quantiser to at most 256 colours (RGBA). Deterministic: no hashing order leaks into the result.
pub fn quantise(px: &[[u8; 4]]) -> (Vec<[u8; 4]>, Vec<u8>) {
    let mut count: BTreeMap<[u8; 4], u32> = BTreeMap::new();
    for p in px { *count.entry(*p).or_insert(0) += 1; }
    let uniq: Vec<([u8; 4], u32)> = count.into_iter().collect();
    let mut boxes: Vec<Vec<([u8; 4], u32)>> = vec![uniq];
    while boxes.len() < 256 {
        // Split the box with the widest channel range (ties: lowest index).
        let mut best: Option<(usize, usize, u32)> = None; // box, channel, range
        for (bi, b) in boxes.iter().enumerate() {
            if b.len() < 2 { continue; }
            for c in 0..4 {
                let (lo, hi) = b.iter().fold((255u8, 0u8), |a, (p, _)| (a.0.min(p[c]), a.1.max(p[c])));
                let range = (hi - lo) as u32;
                if range > 0 && best.map_or(true, |x| range > x.2) { best = Some((bi, c, range)); }
            }
        }
        let Some((bi, ch, _)) = best else { break };
        let mut b = std::mem::take(&mut boxes[bi]);
        b.sort_by_key(|(p, _)| (p[ch], *p));
        let total: u64 = b.iter().map(|(_, n)| *n as u64).sum();
        let (mut acc, mut cut) = (0u64, 1usize);
        for (i, (_, n)) in b.iter().enumerate() {
            acc += *n as u64;
            if acc * 2 >= total { cut = (i + 1).min(b.len() - 1); break; }
        }
        let hi = b.split_off(cut);
        boxes[bi] = b;
        boxes.push(hi);
    }
    let pal: Vec<[u8; 4]> = boxes.iter().map(|b| {
        let tot: u64 = b.iter().map(|(_, n)| *n as u64).sum::<u64>().max(1);
        let mut s = [0u64; 4];
        for (p, n) in b { for c in 0..4 { s[c] += p[c] as u64 * *n as u64; } }
        [(s[0] / tot) as u8, (s[1] / tot) as u8, (s[2] / tot) as u8, (s[3] / tot) as u8]
    }).collect();
    let nearest = |p: [u8; 4]| -> u8 {
        let mut best = (u32::MAX, 0usize);
        for (i, q) in pal.iter().enumerate() {
            let d: u32 = (0..4).map(|c| { let d = p[c] as i32 - q[c] as i32; (d * d) as u32 }).sum();
            if d < best.0 { best = (d, i); }
        }
        best.1 as u8
    };
    let mut memo: HashMap<[u8; 4], u8> = HashMap::new();
    let idx = px.iter().map(|p| *memo.entry(*p).or_insert_with(|| nearest(*p))).collect();
    (pal, idx)
}

/// Smallest mip level that is exported (the GS block size is 16x16 for PSMT8) and the most levels below the base.
pub const MIP_MIN: usize = 16;
pub const MIP_MAX_LEVELS: usize = 6;

/// Number of mip levels below the base for a w x h texture: halve while both sides stay >= MIP_MIN. The PS2 runtime derives the
/// same count from the material size (rms.c rms_tex_mip_count), so it is not stored.
pub fn mip_count(w: usize, h: usize) -> usize {
    let mut n = 0;
    while n < MIP_MAX_LEVELS && (w >> (n + 1)) >= MIP_MIN && (h >> (n + 1)) >= MIP_MIN { n += 1; }
    n
}

/// Byte offset (after the palette) of mip level `k` (0 = base) inside a material's texture blob; every level starts 64-aligned.
pub fn mip_offset(w: usize, h: usize, k: usize) -> usize {
    let mut off = PALETTE_BYTES;
    for i in 0..k { off = (off + (w >> i) * (h >> i) + 63) & !63; }
    off
}

pub(crate) struct Decoded { pub(crate) w: usize, pub(crate) h: usize, pub(crate) rgba: Vec<u8>, orig: (u16, u16) }

impl Decoded {
    /// Box-filtered down until neither side exceeds `max`.
    pub(crate) fn fit(mut self, max: usize) -> Self {
        while (self.w > max || self.h > max) && self.w % 2 == 0 && self.h % 2 == 0 {
            let px: Vec<[u8; 4]> = self.rgba.chunks_exact(4).map(|p| [p[0], p[1], p[2], p[3]]).collect();
            self.rgba = box_down(&px, self.w, self.h).concat();
            self.w /= 2;
            self.h /= 2;
        }
        self
    }
}

/// 2x2 box filter of an RGBA8 image (w, h even).
fn box_down(src: &[[u8; 4]], w: usize, h: usize) -> Vec<[u8; 4]> {
    let (nw, nh) = (w / 2, h / 2);
    let mut out = Vec::with_capacity(nw * nh);
    for y in 0..nh { for x in 0..nw {
        let mut s = [0u32; 4];
        for (dx, dy) in [(0, 0), (1, 0), (0, 1), (1, 1)] { let p = src[(2 * y + dy) * w + 2 * x + dx]; for c in 0..4 { s[c] += p[c] as u32; } }
        out.push([((s[0] + 2) / 4) as u8, ((s[1] + 2) / 4) as u8, ((s[2] + 2) / 4) as u8, ((s[3] + 2) / 4) as u8]);
    } }
    out
}

/// Colour map image: the largest mip that fits TEX_MAX in both directions.
pub(crate) fn load_image(vfs: &assets::vfs::Vfs, name: &str) -> Option<Decoded> {
    // A leading ',' marks an asset the map's zone only references (it lives in a shared zone); the file name has no comma.
    let name = name.trim_start_matches(',');
    // Water materials carry only a pure blue code-driven placeholder as colour map: use a flat murky, half-transparent colour.
    if name == "case64blue" {
        return Some(Decoded { w: 8, h: 8, rgba: [82u8, 74, 56, 200].repeat(64), orig: (64, 64) });
    }
    let img = assets::iwi::load(vfs, name).ok()?;
    let orig = (img.header.width as u16, img.header.height as u16);
    let mut pick = img.mip_count() - 1;
    for m in 0..img.mip_count() {
        let l = img.level(m, 0);
        if l.width <= TEX_MAX && l.height <= TEX_MAX { pick = m; break; }
    }
    let l = img.level(pick, 0);
    let rgba = l.to_rgba8(img.texels).into_owned();
    Some(Decoded { w: l.width, h: l.height, rgba, orig })
}

pub(crate) fn encode_texture(d: &Decoded, blend: Blend) -> (Vec<u8>, [u8; 4], bool) {
    let mut px: Vec<[u8; 4]> = d.rgba.chunks_exact(4).map(|p| [p[0], p[1], p[2], p[3]]).collect();
    if blend == Blend::Mul {
        // The GS cannot multiply per channel: darken instead. Black with alpha = 1 - luminance gives dst * luminance on grey.
        for p in px.iter_mut() { let l = (p[0] as u32 * 30 + p[1] as u32 * 59 + p[2] as u32 * 11) / 100; *p = [0, 0, 0, (255 - l) as u8]; }
    }
    let n = px.len().max(1) as u64;
    let (mut s, mut low, mut high) = ([0u64; 3], 0u64, 0u64);
    for p in &px { for c in 0..3 { s[c] += p[c] as u64; } if p[3] < 32 { low += 1; } if p[3] > 224 { high += 1; } }
    let avg = [(s[0] / n) as u8, (s[1] / n) as u8, (s[2] / n) as u8, 255];
    // The state bits decide when they are known; the alpha histogram is only a fallback.
    let atest = match blend { Blend::AlphaTest => true, Blend::Unknown => low * 100 >= n * 3 && high * 100 >= n * 30, _ => false };
    let (pal, idx) = quantise(&px);
    let mut blob = vec![0u8; PALETTE_BYTES];
    for (i, p) in pal.iter().enumerate() {
        let a = ((p[3] as u32 * 128 + 127) / 255) as u8;   // GS alpha scale: 0x80 = opaque
        let o = csm1_swizzle(i) * 4;
        blob[o..o + 4].copy_from_slice(&[p[0], p[1], p[2], a]);
    }
    blob.extend_from_slice(&idx);
    // Mip chain: box-filtered in RGBA, then mapped to the base palette (one palette per material on the GS).
    let (mut cur, mut cw, mut ch) = (px, d.w, d.h);
    for _ in 0..mip_count(d.w, d.h) {
        cur = box_down(&cur, cw, ch);
        cw /= 2; ch /= 2;
        while blob.len() % TEX_ALIGN != 0 { blob.push(0); }
        let mut memo: HashMap<[u8; 4], u8> = HashMap::new();
        for p in &cur {
            let i = *memo.entry(*p).or_insert_with(|| {
                let mut best = (u32::MAX, 0usize);
                for (i, q) in pal.iter().enumerate() {
                    let dd: u32 = (0..4).map(|c| { let e = p[c] as i32 - q[c] as i32; (e * e) as u32 }).sum();
                    if dd < best.0 { best = (dd, i); }
                }
                best.1 as u8
            });
            blob.push(i);
        }
    }
    (blob, avg, atest)
}

struct W(Vec<u8>);
impl W {
    fn u8(&mut self, v: u8) { self.0.push(v) }
    fn i16(&mut self, v: i16) { self.0.extend_from_slice(&v.to_le_bytes()) }
    fn u16(&mut self, v: u16) { self.0.extend_from_slice(&v.to_le_bytes()) }
    fn u32(&mut self, v: u32) { self.0.extend_from_slice(&v.to_le_bytes()) }
    fn f32(&mut self, v: f32) { self.0.extend_from_slice(&v.to_le_bytes()) }
}

/// Upper 512x512 half of the secondary lightmap (A8R8G8B8, BGRA bytes): the lit-colour map, same UV layout as the primary.
fn lightmap_top(w: &GfxWorld, index: usize) -> Option<Vec<u8>> {
    let lm = w.lightmaps.get(index)?;
    let d = lm.secondary.as_ref()?.load_def.as_ref()?;
    if d.format != 21 || d.data.len() < 512 * 512 * 4 { return None; }
    Some(d.data[..512 * 512 * 4].to_vec())
}

/// Lightmap light at an atlas coordinate as a per-channel factor in [LM_FLOOR, 1] (RGB order): a 3x3 luxel average that skips
/// unfilled (all-zero) texels, divided by LM_REF, mixed half-way towards its luminance and mapped onto LM_FLOOR..1 so the tint stays subtle.
/// None when every texel around the point is unfilled (the caller falls back to the occlusion bake).
fn lightmap_factor(top: &[u8], uv: [f32; 2]) -> Option<[f32; 3]> {
    const LM_REF: f32 = 150.0;
    const LM_FLOOR: f32 = 0.55; // the baked range is kept gentle: the runtime static light already shades by normal
    let (cx, cy) = ((uv[0] * 512.0).floor() as i32, (uv[1] * 512.0).floor() as i32);
    let (mut acc, mut n) = ([0.0f32; 3], 0.0f32);
    for dy in -1..=1 { for dx in -1..=1 {
        let (x, y) = ((cx + dx).clamp(0, 511) as usize, (cy + dy).clamp(0, 511) as usize);
        let o = (y * 512 + x) * 4;
        if top[o] == 0 && top[o + 1] == 0 && top[o + 2] == 0 { continue; }
        acc[0] += top[o + 2] as f32; acc[1] += top[o + 1] as f32; acc[2] += top[o] as f32; n += 1.0;
    } }
    if n == 0.0 { return None; }
    let c = [acc[0] / n / LM_REF, acc[1] / n / LM_REF, acc[2] / n / LM_REF];
    let lum = 0.30 * c[0] + 0.59 * c[1] + 0.11 * c[2];
    let mut f = [0.0f32; 3];
    for i in 0..3 { let m = ((c[i] + lum) * 0.5).clamp(0.0, 1.0); f[i] = LM_FLOOR + (1.0 - LM_FLOOR) * m; }
    Some(f)
}

/// `keep`: optional per-triangle mask indexed by global triangle number (surface.base_index / 3 + k); false = culled offline (vis.rs).
/// `light`: optional baked occlusion factor per vertex (position, normal) -> [0, 1], multiplied into the vertex tint (vis::LightBaker).
pub fn build(w: &GfxWorld, vfs: Option<&assets::vfs::Vfs>, pack: &mut PakWriter, keep: Option<&[bool]>, light: Option<&dyn Fn([f32; 3], [f32; 3]) -> f32>, use_lightmap: bool, props: &crate::props::Props, min_tri_area: f32, floors: &[[f32; 3]], smooth: bool, tri_budget: usize) -> Stats {
    let mut light_cache: HashMap<([u32; 3], [u32; 3]), f32> = HashMap::new();
    let lm_tops: Vec<Option<Vec<u8>>> = (0..w.lightmaps.len()).map(|i| lightmap_top(w, i)).collect();
    let mut st = Stats::default();
    let nv = w.vertex_count as usize;
    let vert = |i: usize| raw_vert(&w.vertices[i * VERT_STRIDE..(i + 1) * VERT_STRIDE]);

    // Register drawable materials alphabetically (deterministic), remember each surface's material.
    let mut mats: Vec<Mat> = Vec::new();
    let mut mat_ix: BTreeMap<String, usize> = BTreeMap::new();
    let mut surf_mat: Vec<Option<usize>> = Vec::new();
    let mut prop_only: HashSet<String> = HashSet::new();
    {
        let mut uniq: BTreeMap<String, (u8, Option<String>, Blend, bool)> = BTreeMap::new();
        let mut surf_name: Vec<String> = Vec::new();
        for s in &w.dpvs.surfaces {
            let m = s.material.as_ref();
            let name = m.and_then(|m| m.name.as_deref().map(str::to_string)).unwrap_or("<none>".into());
            let sort = m.map(|m| m.sort_key).unwrap_or(0);
            // The colour map: first semantic-2 texture (later ones are detail maps), else the first image texture.
            let img = m.and_then(|m| {
                let pick = m.textures.iter().find(|t| t.semantic == 2).or_else(|| m.textures.first());
                pick.and_then(|t| match &t.source {
                    assets::zone::gfx::TextureSource::Image(Some(i)) => i.name.as_deref().map(str::to_string),
                    _ => None,
                })
            });
            let blend = m.map(|m| {
                [7usize, 4].iter().find_map(|&t| m.state_bits.get(m.state_bits_entry[t] as usize).map(|b| classify_state(b[0]))).unwrap_or(Blend::Unknown)
            }).unwrap_or(Blend::Unknown);
            let two_sided = m.is_some_and(|m| [7usize, 4].iter().find_map(|&t| m.state_bits.get(m.state_bits_entry[t] as usize)).is_some_and(|b| is_two_sided(b[0])));
            uniq.entry(name.clone()).or_insert((sort, img, blend, two_sided));
            surf_name.push(name);
        }
        let world_names: HashSet<String> = uniq.keys().cloned().collect();
        for m in &props.models {
            for s in &m.surfs {
                let blend = s.state.map(classify_state).unwrap_or(Blend::Unknown);
                uniq.entry(s.material.clone()).or_insert((s.sort_key, s.image.clone(), blend, s.state.is_some_and(is_two_sided)));
            }
        }
        for (n, (sk, im, bl, two_sided)) in uniq {
            if is_sky(&n, sk) || is_hidden(&n) { continue; }
            if !world_names.contains(&n) { prop_only.insert(n.clone()); }
            mat_ix.insert(n.clone(), mats.len());
            mats.push(Mat { two_sided, name: n, sort_key: sk, blend: bl, image: im, tris: 0, flags: 0, avg: [128, 128, 128, 255], orig: (0, 0) });
        }
        for n in surf_name { surf_mat.push(mat_ix.get(&n).copied()); }
    }

    // min_tri_area (square units): above the default it drops small triangles, to fit very large maps in the client's memory.
    // tri_budget (0 = off): raise min_tri_area until about that many world triangles remain, smallest triangles first. The
    // count is taken before the hidden-surface and sky tests, so the finished pack holds somewhat fewer.
    let min_tri_area = if tri_budget == 0 { min_tri_area } else {
        let mut areas: Vec<f32> = Vec::new();
        for s in w.dpvs.surfaces.iter() {
            let idx = &w.indices[s.base_index as usize..s.base_index as usize + 3 * s.tri_count as usize];
            for (k, t) in idx.chunks_exact(3).enumerate() {
                if let Some(m) = keep { if !m.get(s.base_index as usize / 3 + k).copied().unwrap_or(true) { continue; } }
                let v = [0, 1, 2].map(|j| vert(s.first_vertex as usize + t[j] as usize));
                let a = cross_area(v[0].pos, v[1].pos, v[2].pos);
                if a >= min_tri_area { areas.push(a); }
            }
        }
        if areas.len() > tri_budget {
            areas.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
            let thr = areas[areas.len() - tri_budget];
            println!("tri budget {tri_budget}: {} candidate triangles, minimum area raised {min_tri_area} -> {thr:.2}", areas.len());
            thr.max(min_tri_area)
        } else {
            println!("tri budget {tri_budget}: {} candidate triangles already within it", areas.len());
            min_tri_area
        }
    };
    let mut batches: BTreeMap<(usize, [i32; 3], u32), Batch> = BTreeMap::new();
    // The solid surfaces that will be drawn, for finding what they hide. In the pack's winding the cross product points
    // into a surface; after the normalisation below it agrees with the vertex normals, so those point inwards too.
    let mut solid = crate::occlude::Occluders::default();
    for (si, s) in w.dpvs.surfaces.iter().enumerate() {
        let Some(mi) = surf_mat[si] else { continue };
        if mats[mi].blend != Blend::Opaque || mats[mi].sort_key >= 9 { continue; }
        let idx = &w.indices[s.base_index as usize..s.base_index as usize + 3 * s.tri_count as usize];
        for (k, t) in idx.chunks_exact(3).enumerate() {
            if let Some(m) = keep { if !m.get(s.base_index as usize / 3 + k).copied().unwrap_or(true) { continue; } }
            let v = [0, 1, 2].map(|j| vert(s.first_vertex as usize + t[j] as usize));
            if cross_area(v[0].pos, v[1].pos, v[2].pos) < min_tri_area { continue; }
            solid.add([v[0].pos, v[1].pos, v[2].pos], [0, 1, 2].map(|a| -(v[0].normal[a] + v[1].normal[a] + v[2].normal[a])));
        }
    }
    let (solid_cell, layer_cell) = cells();
    println!("batch cells: {solid_cell} units, cut-outs and blended {layer_cell}");
    for (si, s) in w.dpvs.surfaces.iter().enumerate() {
        st.surfaces_in += 1;
        st.tris_in += s.tri_count as usize;
        st.verts_in += s.vertex_count as usize;
        let Some(mi) = surf_mat[si] else {
            st.surfaces_skipped_sky += 1;
            st.tris_sky += s.tri_count as usize;
            continue;
        };
        let centre = [(s.bounds[0][0] + s.bounds[1][0]) * 0.5, (s.bounds[0][1] + s.bounds[1][1]) * 0.5, (s.bounds[0][2] + s.bounds[1][2]) * 0.5];
        let layer = mats[mi].sort_key >= 9 || !matches!(mats[mi].blend, Blend::Opaque | Blend::Unknown);
        let edge = if layer { layer_cell } else { solid_cell };
        let cell = [(centre[0] / edge).floor() as i32, (centre[1] / edge).floor() as i32, (centre[2] / edge).floor() as i32];
        let idx = &w.indices[s.base_index as usize..s.base_index as usize + 3 * s.tri_count as usize];
        let mut seq = 0u32;
        loop {
            let b = batches.entry((mi, cell, seq)).or_insert_with(|| Batch { mat: mi, verts: vec![], lookup: HashMap::new(), tris: vec![], seen: Default::default() });
            let more = b.verts.len() + 3 * s.tri_count as usize;
            if more <= MAX_BATCH_VERTS && (b.verts.is_empty() || more <= SOFT_BATCH_VERTS) { break; }
            seq += 1;
        }
        let b = batches.get_mut(&(mi, cell, seq)).unwrap();
        for (k, t) in idx.chunks_exact(3).enumerate() {
            if let Some(m) = keep { if !m.get(s.base_index as usize / 3 + k).copied().unwrap_or(true) { st.tris_vis_culled += 1; continue; } }
            let mut vs: Vec<RawVert> = t.iter().map(|&i| { let g = s.first_vertex as usize + i as usize; assert!(g < nv); vert(g) }).collect();
            let lm_top = if use_lightmap { lm_tops.get(s.lightmap_index as usize).and_then(|o| o.as_ref()) } else { None };
            if let Some(lf) = light {
                for v in vs.iter_mut() {
                    if let Some(top) = lm_top {
                        if let Some(f) = lightmap_factor(top, v.lm_uv) { for c in 0..3 { v.color[c] = (v.color[c] as f32 * f[c] + 0.5) as u8; } continue; }
                    }
                    let key = ([v.pos[0].to_bits(), v.pos[1].to_bits(), v.pos[2].to_bits()], [v.normal[0].to_bits(), v.normal[1].to_bits(), v.normal[2].to_bits()]);
                    // the baker wants the outward direction; unpack_normal gives the opposite one
                    let f = *light_cache.entry(key).or_insert_with(|| lf(v.pos, v.normal.map(|c| -c)));
                    for c in 0..3 { v.color[c] = (v.color[c] as f32 * f + 0.5) as u8; }
                }
            }
            if t[0] == t[1] || t[1] == t[2] || t[0] == t[2] { st.tris_degenerate += 1; continue; }
            if cross_area(vs[0].pos, vs[1].pos, vs[2].pos) < min_tri_area { st.tris_tiny += 1; continue; }
            let outward = [0, 1, 2].map(|a| -(vs[0].normal[a] + vs[1].normal[a] + vs[2].normal[a]));
            if solid.hides(&[vs[0].pos, vs[1].pos, vs[2].pos], outward) { st.tris_behind += 1; continue; }
            // Winding normalisation: make the geometric normal agree with the vertex normals, so the viewer can back-face cull.
            let gn = {
                let (u, v) = ([vs[1].pos[0] - vs[0].pos[0], vs[1].pos[1] - vs[0].pos[1], vs[1].pos[2] - vs[0].pos[2]], [vs[2].pos[0] - vs[0].pos[0], vs[2].pos[1] - vs[0].pos[1], vs[2].pos[2] - vs[0].pos[2]]);
                [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]
            };
            let vn = [vs[0].normal[0] + vs[1].normal[0] + vs[2].normal[0], vs[0].normal[1] + vs[1].normal[1] + vs[2].normal[1], vs[0].normal[2] + vs[1].normal[2] + vs[2].normal[2]];
            let dot = gn[0] * vn[0] + gn[1] * vn[1] + gn[2] * vn[2];
            let gl = (gn[0] * gn[0] + gn[1] * gn[1] + gn[2] * gn[2]).sqrt();
            let vl = (vn[0] * vn[0] + vn[1] * vn[1] + vn[2] * vn[2]).sqrt();
            let flip = dot < 0.0;
            if dot.abs() < 0.05 * gl * vl { st.tris_unsure += 1; } else if flip { st.tris_flipped += 1; }
            if smooth {
                let face = if flip && dot.abs() >= 0.05 * gl * vl { gn.map(|c| -c) } else { gn };
                for v in vs.iter_mut() { v.color = smooth_light(v.color, v.normal, face); }
            }
            let mut ids = [0u16; 3];
            for k in 0..3 {
                let uv = if vs[k].uv[0].is_finite() && vs[k].uv[1].is_finite() { vs[k].uv } else { [0.0, 0.0] };
                let key = ([vs[k].pos[0].to_bits(), vs[k].pos[1].to_bits(), vs[k].pos[2].to_bits()], [uv[0].to_bits(), uv[1].to_bits()], vs[k].color);
                ids[k] = *b.lookup.entry(key).or_insert_with(|| { b.verts.push((vs[k].pos, uv, vs[k].color)); (b.verts.len() - 1) as u16 });
            }
            let faced = if flip && dot.abs() >= 0.05 * gl * vl { [ids[0], ids[2], ids[1]] } else { ids };
            if !b.seen.insert(facing_key(faced)) { st.tris_duplicate += 1; continue; }
            b.tris.push(faced);
            let back = [faced[0], faced[2], faced[1]];
            if mats[mi].two_sided && b.seen.insert(facing_key(back)) { b.tris.push(back); st.tris_two_sided += 1; }
        }
        let _ = si;
    }
    for b in batches.values() { mats[b.mat].tris += b.tris.len(); }
    // Prop meshes: one batch per model and surface, in model space, after all the world batches.
    let mut uses = vec![0usize; props.models.len()];
    for i in &props.instances { uses[i.model] += 1; }
    let mut prop_batches: Vec<Batch> = Vec::new();
    let mut prop_ranges: Vec<(usize, usize)> = Vec::new();
    for (pi, m) in props.models.iter().enumerate() {
        let first = prop_batches.len();
        for s in &m.surfs {
            let Some(&mi) = mat_ix.get(&s.material) else { continue };
            let mut b = Batch { mat: mi, verts: vec![], lookup: HashMap::new(), tris: vec![], seen: Default::default() };
            for t in &s.tris {
                let v = t.map(|i| s.verts[i as usize]);
                if v.iter().any(|v| v.0.iter().any(|c| !c.is_finite())) || cross_area(v[0].0, v[1].0, v[2].0) < MIN_TRI_AREA { continue; }
                let u = [0, 1, 2].map(|k| v[1].0[k] - v[0].0[k]);
                let w2 = [0, 1, 2].map(|k| v[2].0[k] - v[0].0[k]);
                let gn = [u[1] * w2[2] - u[2] * w2[1], u[2] * w2[0] - u[0] * w2[2], u[0] * w2[1] - u[1] * w2[0]];
                let dot: f32 = (0..3).map(|k| gn[k] * (v[0].2[k] + v[1].2[k] + v[2].2[k])).sum();
                let mut ids = [0u16; 3];
                for k in 0..3 {
                    let uv = if v[k].1.iter().all(|c| c.is_finite()) { v[k].1 } else { [0.0, 0.0] };
                    let mut colour = [PROP_TINT, PROP_TINT, PROP_TINT, 255];
                    // model space: a placement's turn is not taken into account (one mesh serves every placement)
                    if smooth { colour = smooth_light(colour, v[k].2, if dot < 0.0 { gn.map(|c| -c) } else { gn }); }
                    let key = (v[k].0.map(f32::to_bits), uv.map(f32::to_bits), colour);
                    ids[k] = *b.lookup.entry(key).or_insert_with(|| { b.verts.push((v[k].0, uv, colour)); (b.verts.len() - 1) as u16 });
                }
                let faced = if dot < 0.0 { [ids[0], ids[2], ids[1]] } else { ids };
                if !b.seen.insert(facing_key(faced)) { continue; }
                b.tris.push(faced);
                let back = [faced[0], faced[2], faced[1]];
                if mats[mi].two_sided && b.seen.insert(facing_key(back)) { b.tris.push(back); }
            }
            if !b.tris.is_empty() {
                // Textures are uploaded most-used first: count a prop surface as often as it is placed (within reason).
                mats[mi].tris += b.tris.len() * uses[pi].min(16);
                prop_batches.push(b);
            }
        }
        prop_ranges.push((first, prop_batches.len() - first));
    }

    // Keep only used materials, most-used first (the viewer uploads textures in this order until VRAM is full).
    let mut order: Vec<usize> = (0..mats.len()).filter(|&i| mats[i].tris > 0).collect();
    order.sort_by(|&a, &b| mats[b].tris.cmp(&mats[a].tris).then_with(|| mats[a].name.cmp(&mats[b].name)));
    let mut new_ix = vec![usize::MAX; mats.len()];
    for (n, &o) in order.iter().enumerate() { new_ix[o] = n; }

    let mut texdata: Vec<u8> = Vec::new();
    let mut strings: Vec<u8> = vec![0];
    let mut w_mat = W(vec![]);
    for &o in &order {
        let m = &mut mats[o];
        let sk = m.sort_key;
        if (9..=12).contains(&sk) { m.flags |= MF_DECAL; } else if sk > 12 { m.flags |= MF_BLEND; }
        match m.blend {
            Blend::Add => { m.flags |= MF_ADD; if m.flags & (MF_DECAL | MF_BLEND) == 0 { m.flags |= MF_BLEND; } }
            Blend::Mul | Blend::Alpha => { if m.flags & (MF_DECAL | MF_BLEND) == 0 { m.flags |= MF_BLEND; } }
            _ => {}
        }
        m.flags |= (sk as u32) << MF_SORT_SHIFT;   // the material's sort key: decals are drawn in ascending key order
        let mut tex_off = 0u32;
        let (mut tw, mut th) = (0u16, 0u16);
        let decoded = match (vfs, m.image.as_deref()) { (Some(v), Some(n)) => load_image(v, n), _ => None };
        let decoded = if prop_only.contains(&m.name) { decoded.map(|d| d.fit(PROP_TEX_MAX)) } else { decoded };
        match decoded {
            Some(d) => {
                let (blob, avg, atest) = encode_texture(&d, m.blend);
                m.avg = avg;
                m.orig = d.orig;
                if atest { m.flags |= MF_ATEST; st.atest_materials += 1; }
                m.flags |= MF_TEXTURED;
                while texdata.len() % TEX_ALIGN != 0 { texdata.push(0); }
                tex_off = texdata.len() as u32;
                texdata.extend_from_slice(&blob);
                tw = d.w as u16; th = d.h as u16;
                st.textured_materials += 1;
            }
            None => st.textures_missing += 1,
        }
        let name_off = strings.len() as u32;
        strings.extend_from_slice(m.name.as_bytes()); strings.push(0);
        for c in m.avg { w_mat.u8(c); }
        w_mat.u32(m.flags); w_mat.u32(name_off);
        w_mat.u16(m.orig.0); w_mat.u16(m.orig.1); w_mat.u16(tw); w_mat.u16(th);
        w_mat.u32(tex_off);
    }
    while texdata.len() % TEX_ALIGN != 0 { texdata.push(0); }
    st.tex_bytes = texdata.len();
    st.materials = order.len();
    let final_flags: Vec<u32> = order.iter().map(|&o| mats[o].flags).collect();

    // Geometry: quantise each batch to u16 positions inside its own tight bounds, s16 UVs with a per-batch scale.
    let (mut w_bat, mut w_vert, mut w_idx) = (W(vec![]), W(vec![]), W(vec![]));
    let (mut wmin, mut wmax) = ([f32::MAX; 3], [f32::MIN; 3]);
    let (mut first_vert, mut first_idx) = (0u32, 0u32);
    let mut n_world = 0usize;
    let mut written = vec![0u32; 0];
    for (bi, b) in batches.values().map(|b| (None, b)).chain(prop_batches.iter().enumerate().map(|(i, b)| (Some(i), b))) {
        if b.tris.is_empty() { continue; }
        if bi.is_none() { n_world += 1; } else { written.push(0); }
        let mut used = vec![u16::MAX; b.verts.len()];
        let mut vorder: Vec<usize> = vec![];
        for t in &b.tris { for &i in t { if used[i as usize] == u16::MAX { used[i as usize] = vorder.len() as u16; vorder.push(i as usize); } } }
        let (mut mn, mut mx) = ([f32::MAX; 3], [f32::MIN; 3]);
        let mut uvmax = [0f32; 2];
        for &i in &vorder {
            for k in 0..3 { mn[k] = mn[k].min(b.verts[i].0[k]); mx[k] = mx[k].max(b.verts[i].0[k]); }
            for k in 0..2 { uvmax[k] = uvmax[k].max(b.verts[i].1[k].abs()); }
        }
        if bi.is_none() { for k in 0..3 { wmin[k] = wmin[k].min(mn[k]); wmax[k] = wmax[k].max(mx[k]); } }
        let uvscale = [uvmax[0].max(1e-4) / 32767.0, uvmax[1].max(1e-4) / 32767.0];
        for &i in &vorder {
            let (p, uv, c) = b.verts[i];
            for k in 0..3 {
                let ext = mx[k] - mn[k];
                let q = if ext > 0.0 { (((p[k] - mn[k]) / ext) * 65535.0).round().clamp(0.0, 65535.0) as u16 } else { 0 };
                let back = if ext > 0.0 { mn[k] + q as f32 / 65535.0 * ext } else { mn[k] };
                st.max_quant_err = st.max_quant_err.max((back - p[k]).abs());
                w_vert.u16(q);
            }
            for k in 0..2 {
                let q = (uv[k] / uvscale[k]).round().clamp(-32767.0, 32767.0) as i16;
                st.max_uv_err_texels = st.max_uv_err_texels.max((q as f32 * uvscale[k] - uv[k]).abs() * TEX_MAX as f32);
                w_vert.i16(q);
            }
            for ch in c { w_vert.u8(ch); }
        }
        for t in &b.tris { for &i in t { w_idx.u16(used[i as usize]); } }
        for k in 0..3 { w_bat.f32(mn[k]); }
        for k in 0..3 { w_bat.f32(mx[k]); }
        w_bat.f32(uvscale[0]); w_bat.f32(uvscale[1]);
        w_bat.u32(first_vert); w_bat.u32(first_idx);
        let nm = new_ix[b.mat];
        w_bat.u16(vorder.len() as u16); w_bat.u16(nm as u16);
        w_bat.u32(3 * b.tris.len() as u32);
        first_vert += vorder.len() as u32;
        first_idx += 3 * b.tris.len() as u32;
        st.batches += 1;
        st.tris_out += b.tris.len();
        if final_flags[nm] & MF_DECAL != 0 { st.tris_decal_out += b.tris.len(); }
        if final_flags[nm] & MF_ATEST != 0 { st.tris_atest_out += b.tris.len(); }
    }
    st.verts_out = first_vert as usize;
    // Every prop batch has triangles, so batch `n_world + i` is prop batch `i`.
    assert_eq!(written.len(), prop_batches.len());
    let (mut w_prop, mut w_inst) = (W(vec![]), W(vec![]));
    for (m, &(first, count)) in props.models.iter().zip(&prop_ranges) {
        w_prop.u32((n_world + first) as u32);
        w_prop.u16(count as u16);
        w_prop.u16(0);
        for k in 0..3 { w_prop.f32(m.centre[k]); }
        w_prop.f32(m.radius);
    }
    for i in &props.instances {
        for k in 0..3 { w_inst.f32(i.origin[k]); }
        for a in i.axis { for v in a { w_inst.i16((v * INST_AXIS_ONE).round().clamp(-32767.0, 32767.0) as i16); } }
        w_inst.u16(i.model as u16);
    }
    st.prop_models = props.models.len();
    st.prop_instances = props.instances.len();
    st.prop_tris = prop_batches.iter().map(|b| b.tris.len()).sum();

    let mut info = W(vec![]);
    for v in [RMS_VERSION, st.batches as u32, first_vert, first_idx, order.len() as u32, texdata.len() as u32] { info.u32(v); }
    for k in 0..3 { info.f32(wmin[k]); }
    for k in 0..3 { info.f32(wmax[k]); }
    // Precalculated occlusion, from the geometry just written (pvs.rs). Without floor positions there is none.
    let vis = if floors.is_empty() { None } else {
        let has_props = !props.instances.is_empty();
        let scene = crate::pvs::Scene::from_sections(&w_mat.0, &w_bat.0, &w_vert.0, &w_idx.0, has_props.then_some(&w_prop.0[..]), has_props.then_some(&w_inst.0[..]));
        let cells = crate::pvs::compute(&scene, floors);
        let bytes = crate::pvs::encode(&scene, &cells);
        st.vis_cells = cells.cells.iter().filter(|c| c.is_some()).count();
        st.vis_bytes = bytes.len();
        Some(bytes)
    };
    pack.add("rms/info", K_RMS_INFO, info.0);
    pack.add("rms/materials", K_RMS_ARRAY, w_mat.0);
    pack.add("rms/batches", K_RMS_ARRAY, w_bat.0);
    pack.add("rms/verts", K_RMS_ARRAY, w_vert.0);
    pack.add("rms/indices", K_RMS_ARRAY, w_idx.0);
    pack.add("rms/strings", K_RMS_STRINGS, strings);
    if !props.instances.is_empty() {
        pack.add("rms/props", K_RMS_ARRAY, w_prop.0);
        pack.add("rms/inst", K_RMS_ARRAY, w_inst.0);
    }
    if let Some(v) = vis { pack.add("rms/vis", K_RMS_ARRAY, v); }
    pack.add("rms/texdata", K_RMS_ARRAY, texdata);   // last: the client frees it after the VRAM upload (the pack buffer ends here)
    st
}

pub struct Report { pub batches: usize, pub verts: usize, pub tris: usize, pub materials: usize, pub textured: usize }

fn rd_u32(b: &[u8], o: usize) -> u32 { u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]) }
fn rd_u16(b: &[u8], o: usize) -> u16 { u16::from_le_bytes([b[o], b[o + 1]]) }
fn rd_f32(b: &[u8], o: usize) -> f32 { f32::from_bits(rd_u32(b, o)) }

/// Structural validation, same rules the PS2 loader enforces.
pub fn validate(p: &PakReader) -> Result<Report, String> {
    let get = |n: &str| p.get(n).ok_or_else(|| format!("missing section {n}"));
    let info = get("rms/info")?;
    if info.len() != INFO_SIZE { return Err("rms/info size".into()); }
    if rd_u32(info, 0) != RMS_VERSION { return Err("rms version".into()); }
    let (nb, nv, ni, nm, ntex) = (rd_u32(info, 4) as usize, rd_u32(info, 8) as usize, rd_u32(info, 12) as usize, rd_u32(info, 16) as usize, rd_u32(info, 20) as usize);
    let (mats, bats, verts, idx, tex, strs) = (get("rms/materials")?, get("rms/batches")?, get("rms/verts")?, get("rms/indices")?, get("rms/texdata")?, get("rms/strings")?);
    for (name, len, stride, cnt) in [("materials", mats.len(), MAT_STRIDE, nm), ("batches", bats.len(), BATCH_STRIDE, nb), ("verts", verts.len(), OUT_VERT_STRIDE, nv), ("indices", idx.len(), 2, ni), ("texdata", tex.len(), 1, ntex)] {
        if len != stride * cnt { return Err(format!("rms/{name}: size {len} != {stride} x {cnt}")); }
    }
    if ni % 3 != 0 { return Err("index count not a multiple of 3".into()); }
    let mut textured = 0;
    for i in 0..nm {
        let o = i * MAT_STRIDE;
        let off = rd_u32(mats, o + 8) as usize;
        if off == 0 || off >= strs.len() || !strs[off..].contains(&0) { return Err(format!("material {i}: bad name offset")); }
        let (flags, tw, th, toff) = (rd_u32(mats, o + 4), rd_u16(mats, o + 16) as usize, rd_u16(mats, o + 18) as usize, rd_u32(mats, o + 20) as usize);
        if (flags & MF_TEXTURED != 0) != (tw != 0) || (tw == 0) != (th == 0) { return Err(format!("material {i}: texture flag and size disagree")); }
        if tw != 0 {
            if !tw.is_power_of_two() || !th.is_power_of_two() || tw > 256 || th > 256 { return Err(format!("material {i}: bad texture size {tw}x{th}")); }
            if toff % TEX_ALIGN != 0 || toff.checked_add(mip_offset(tw, th, mip_count(tw, th)) + (tw >> mip_count(tw, th)) * (th >> mip_count(tw, th))).map_or(true, |e| e > tex.len()) { return Err(format!("material {i}: texture out of range")); }
            textured += 1;
        }
    }
    let (mut fv, mut fi) = (0usize, 0usize);
    for i in 0..nb {
        let o = i * BATCH_STRIDE;
        let (bfv, bfi, bnv, bm, bni) = (rd_u32(bats, o + 32) as usize, rd_u32(bats, o + 36) as usize, rd_u16(bats, o + 40) as usize, rd_u16(bats, o + 42) as usize, rd_u32(bats, o + 44) as usize);
        if bfv != fv || bfi != fi { return Err(format!("batch {i}: ranges are not contiguous")); }
        if bm >= nm { return Err(format!("batch {i}: material {bm} out of range")); }
        if bni == 0 || bni % 3 != 0 || bnv == 0 { return Err(format!("batch {i}: empty or non-triangle")); }
        if fv + bnv > nv || fi + bni > ni { return Err(format!("batch {i}: past the end of the arrays")); }
        for k in 0..3 { let (lo, hi) = (rd_f32(bats, o + 4 * k), rd_f32(bats, o + 12 + 4 * k)); if !(lo.is_finite() && hi.is_finite() && lo <= hi) { return Err(format!("batch {i}: bad bounds")); } }
        for k in 0..2 { let s = rd_f32(bats, o + 24 + 4 * k); if !(s.is_finite() && s > 0.0) { return Err(format!("batch {i}: bad uv scale")); } }
        for j in 0..bni { if rd_u16(idx, 2 * (fi + j)) as usize >= bnv { return Err(format!("batch {i}: index out of range")); } }
        fv += bnv; fi += bni;
    }
    if fv != nv || fi != ni { return Err("batches do not cover the arrays".into()); }
    if let (Some(pr), Some(inst)) = (p.get("rms/props"), p.get("rms/inst")) {
        if pr.len() % PROP_STRIDE != 0 || inst.len() % INST_STRIDE != 0 || pr.is_empty() { return Err("prop section size".into()); }
        let n_props = pr.len() / PROP_STRIDE;
        let mut next = rd_u32(pr, 0) as usize;
        for i in 0..n_props {
            let o = i * PROP_STRIDE;
            if rd_u32(pr, o) as usize != next { return Err(format!("prop {i}: batch ranges are not contiguous")); }
            next += rd_u16(pr, o + 4) as usize;
        }
        if next != nb { return Err("prop batches do not end the batch list".into()); }
        for i in 0..inst.len() / INST_STRIDE {
            if rd_u16(inst, i * INST_STRIDE + 30) as usize >= n_props { return Err(format!("instance {i}: model out of range")); }
        }
    }
    if let Some(vis) = p.get("rms/vis") {
        let n_world = p.get("rms/props").filter(|p| !p.is_empty()).map_or(nb, |p| rd_u32(p, 0) as usize);
        let n_items = n_world + p.get("rms/inst").map_or(0, |i| i.len() / INST_STRIDE);
        crate::pvs::check(vis, n_items)?;
    }
    Ok(Report { batches: nb, verts: nv, tris: ni / 3, materials: nm, textured })
}

/// Debug probe: lightmaps and technique-set names.
pub fn probe_lightmaps(w: &GfxWorld) -> String {
    let mut out = String::new();
    for (i, l) in w.lightmaps.iter().enumerate() {
        for (n, im) in [("primary", &l.primary), ("secondary", &l.secondary)] {
            match im {
                Some(im) => {
                    let ld = im.load_def.as_ref();
                    if let Some(d) = ld { let _ = std::fs::create_dir_all("build/shots"); let _ = std::fs::write(format!("build/shots/lm{i}_{n}.bin"), &d.data); }
                    out += &format!("lightmap {i} {n}: name {:?} {}x{} map_type {} load_def {:?}\n", im.name, im.width, im.height, im.map_type,
                        ld.map(|d| (d.level_count, d.flags, d.dimensions, d.format, d.data.len())));
                }
                None => out += &format!("lightmap {i} {n}: none\n"),
            }
        }
    }
    let mut lm_used = std::collections::BTreeMap::new();
    for s in &w.dpvs.surfaces { *lm_used.entry(s.lightmap_index).or_insert(0usize) += 1; }
    out += &format!("surface lightmap indices: {lm_used:?}\n");
    // Per-vertex sample probe: atlas values at the first triangle's vertices.
    if let Some(lm) = w.lightmaps.first() {
        let prim = lm.primary.as_ref().and_then(|i| i.load_def.as_ref()).map(|d| d.data.clone()).unwrap_or_default();
        let sec = lm.secondary.as_ref().and_then(|i| i.load_def.as_ref()).map(|d| d.data.clone()).unwrap_or_default();
        let nv = w.vertex_count as usize;
        let mut shown = 0;
        for (si, sf) in w.dpvs.surfaces.iter().enumerate() {
            if si % 23 != 0 || shown >= 70 || sf.tri_count == 0 { continue; }
            let idx = &w.indices[sf.base_index as usize..sf.base_index as usize + 3];
            let name = sf.material.as_ref().and_then(|m| m.name.as_deref().map(str::to_string)).unwrap_or("?".into());
            let mut line = format!("sample surf {si} {name}:");
            for &i in idx {
                let g = (sf.first_vertex as usize + i as usize).min(nv - 1);
                let v = raw_vert(&w.vertices[g * VERT_STRIDE..(g + 1) * VERT_STRIDE]);
                let px = (v.lm_uv[0] * 1024.0) as usize; let py = (v.lm_uv[1] * 1024.0) as usize;
                let p = prim.get(py.min(1023) * 1024 + px.min(1023)).copied().unwrap_or(0);
                let sx = (v.lm_uv[0] * 512.0) as usize; let sy = (v.lm_uv[1] * 512.0) as usize;
                let at = |row: usize| { let o = (row.min(1023) * 512 + sx.min(511)) * 4; if o + 3 < sec.len() { [sec[o], sec[o + 1], sec[o + 2], sec[o + 3]] } else { [0; 4] } };
                let (t, b) = (at(sy.min(511)), at(512 + sy.min(511)));
                line += &format!(" | z {:.0} nz {:.2} p {} top {:?} bot {:?}", v.pos[2], v.normal[2], p, t, b);
            }
            out += &line; out += "
";
            shown += 1;
        }
    }
    let mut seen = std::collections::BTreeSet::new();
    for s in &w.dpvs.surfaces {
        if let Some(m) = &s.material {
            let ts = m.technique_set.as_ref().and_then(|t| t.name.as_deref().map(str::to_string)).unwrap_or("?".into());
            let tex: Vec<String> = m.textures.iter().map(|t| match &t.source {
                assets::zone::gfx::TextureSource::Image(Some(i)) => format!("{}:{}", t.semantic, i.name.as_deref().unwrap_or("?")),
                _ => format!("{}:-", t.semantic),
            }).collect();
            if seen.insert(m.name.clone()) && seen.len() <= 14 { out += &format!("{} -> techset {ts} state_flags {} textures {:?}\n", m.name.as_deref().unwrap_or("?"), m.state_flags, tex); }
        }
    }
    out
}
#[cfg(test)]
mod tests {
    #[test]
    fn smooth_light_is_brighter_towards_the_light_whatever_the_stored_sign() {
        let up_face = [0.0, 0.0, -1.0];   // the pack winding of a floor: into the ground
        let (floor, ceiling) = (super::smooth_light([200, 200, 200, 255], [0.0, 0.0, 0.5], up_face), super::smooth_light([200, 200, 200, 255], [0.0, 0.0, 1.0], [0.0, 0.0, 1.0]));
        assert!(floor[0] > ceiling[0]);
        assert_eq!(floor, super::smooth_light([200, 200, 200, 255], [0.0, 0.0, -0.5], up_face));
        assert_eq!(floor[3], 255);
    }

    use super::*;

    /// Builds a tiny pack by hand so the validator can be tested without the install.
    fn tiny_pack() -> Vec<u8> {
        let mut info = W(vec![]);
        for v in [RMS_VERSION, 1, 3, 3, 1, (PALETTE_BYTES + 64) as u32] { info.u32(v); }
        for v in [0f32, 0.0, 0.0, 10.0, 10.0, 0.0] { info.f32(v); }
        let mut mat = W(vec![]);
        for c in [10u8, 20, 30, 255] { mat.u8(c); }
        mat.u32(MF_TEXTURED); mat.u32(1); mat.u16(64); mat.u16(64); mat.u16(8); mat.u16(8); mat.u32(0);
        let mut bat = W(vec![]);
        for v in [0f32, 0.0, 0.0, 10.0, 10.0, 0.0] { bat.f32(v); }
        bat.f32(0.001); bat.f32(0.001);
        bat.u32(0); bat.u32(0); bat.u16(3); bat.u16(0); bat.u32(3);
        let mut vs = W(vec![]);
        for (x, y) in [(0u16, 0u16), (65535, 0), (0, 65535)] { vs.u16(x); vs.u16(y); vs.u16(0); vs.i16(100); vs.i16(-100); for c in [255u8; 4] { vs.u8(c); } }
        let mut ix = W(vec![]);
        for i in [0u16, 1, 2] { ix.u16(i); }
        let mut p = PakWriter::new();
        p.add("rms/info", K_RMS_INFO, info.0);
        p.add("rms/materials", K_RMS_ARRAY, mat.0);
        p.add("rms/batches", K_RMS_ARRAY, bat.0);
        p.add("rms/verts", K_RMS_ARRAY, vs.0);
        p.add("rms/indices", K_RMS_ARRAY, ix.0);
        p.add("rms/texdata", K_RMS_ARRAY, vec![0u8; PALETTE_BYTES + 64]);
        p.add("rms/strings", K_RMS_STRINGS, b"\0test\0".to_vec());
        p.finish()
    }

    fn with_section(name: &str, f: impl Fn(&mut Vec<u8>)) -> Vec<u8> {
        let good = tiny_pack();
        let r = PakReader::open(&good).unwrap();
        let mut p = PakWriter::new();
        for e in &r.entries {
            let mut d = r.get(&e.name).unwrap().to_vec();
            if e.name == name { f(&mut d); }
            p.add(&e.name, e.kind, d);
        }
        p.finish()
    }

    #[test]
    fn tiny_pack_validates() {
        let b = tiny_pack();
        let r = validate(&PakReader::open(&b).unwrap()).unwrap();
        assert_eq!((r.batches, r.verts, r.tris, r.materials, r.textured), (1, 3, 1, 1, 1));
    }

    #[test]
    fn corrupt_structure_is_rejected() {
        let check = |name: &str, f: &dyn Fn(&mut Vec<u8>)| {
            let b = with_section(name, f);
            assert!(validate(&PakReader::open(&b).unwrap()).is_err(), "{name} corruption accepted");
        };
        check("rms/indices", &|d| d[0] = 3);                  // index >= n_verts
        check("rms/batches", &|d| d[42] = 5);                 // material out of range
        check("rms/batches", &|d| d[44] = 4);                 // index count not a multiple of 3
        check("rms/batches", &|d| d[0..4].copy_from_slice(&f32::NAN.to_le_bytes())); // non-finite bounds
        check("rms/batches", &|d| d[24..28].copy_from_slice(&0f32.to_le_bytes()));   // zero uv scale
        check("rms/materials", &|d| d[8] = 99);               // name offset out of range
        check("rms/materials", &|d| d[16] = 100);             // texture width not a power of two
        check("rms/materials", &|d| d[20] = 64);              // texture offset past the data
        check("rms/materials", &|d| d[4] = 0);                // textured flag cleared but size set
        check("rms/verts", &|d| d.truncate(13));              // size mismatch
        check("rms/texdata", &|d| d.truncate(10));            // size mismatch
    }

    #[test]
    fn quantiser_is_exact_for_few_colours_and_bounded_otherwise() {
        // <= 256 distinct colours: reproduced exactly.
        let px: Vec<[u8; 4]> = (0..1000u32).map(|i| { let v = (i % 7) as u8 * 30; [v, 255 - v, v / 2, 255] }).collect();
        let (pal, idx) = quantise(&px);
        for (p, &i) in px.iter().zip(&idx) { assert_eq!(*p, pal[i as usize]); }
        // A smooth gradient with 4096 colours: mean error stays small, result is deterministic.
        let grad: Vec<[u8; 4]> = (0..4096u32).map(|i| [(i % 64) as u8 * 4, (i / 64) as u8 * 4, 128, 255]).collect();
        let (p1, i1) = quantise(&grad);
        let (p2, i2) = quantise(&grad);
        assert_eq!((p1.clone(), i1.clone()), (p2, i2));
        assert!(p1.len() <= 256);
        let err: u32 = grad.iter().zip(&i1).map(|(a, &i)| (0..3).map(|c| (a[c] as i32 - p1[i as usize][c] as i32).unsigned_abs()).sum::<u32>()).sum();
        assert!(err / (grad.len() as u32) < 12, "mean error {}", err / grad.len() as u32);
    }

    #[test]
    fn light_effects_are_hidden_and_ordinary_surfaces_are_not() {
        for n in ["mc/gfx_floodlight_beam_godray75", "wc/hdrportal_lighten", "wc/shadowcaster", "mc/mtl_tree_shadow_caster", "wc/ch_godray01"] {
            assert!(is_hidden(n), "{n}");
        }
        for n in ["mc/mtl_industrial_lamp_on", "wc/gfx_impact_concrete_rebar", "wc/me_glassdirt", "wc/com_stain_01"] {
            assert!(!is_hidden(n), "{n}");
        }
    }

    #[test]
    fn csm1_swizzle_is_an_involution() {
        for i in 0..256 { assert_eq!(csm1_swizzle(csm1_swizzle(i)), i); }
        assert_eq!((csm1_swizzle(8), csm1_swizzle(16), csm1_swizzle(7), csm1_swizzle(24)), (16, 8, 7, 24));
    }

    /// Needs the install: exports mp_shipment and checks the export against the decoded world.
    #[test]
    fn shipment_export_is_consistent() {
        let Ok(root) = crate::install::locate(None) else { eprintln!("skipped: no CoD4 install"); return; };
        use assets::zone::{Asset, Consumer, Zone};
        let f = std::fs::File::open(root.join("zone/english/mp_shipment.ff")).unwrap();
        let zone = Zone::open(std::io::BufReader::new(f)).unwrap();
        let mut world = None;
        zone.decode(&Consumer::Client, |a| if let Asset::GfxWorld(w) = a { world = Some(w); }).unwrap();
        let w = world.unwrap();
        let vfs = assets::vfs::Vfs::open_stock(&root, 0).unwrap();
        let mut pack = PakWriter::new();
        let st = build(&w, Some(&vfs), &mut pack, None, None, false, &Default::default(), MIN_TRI_AREA, &[], false, 0);
        let bytes = pack.finish();
        let rep = validate(&PakReader::open(&bytes).unwrap()).unwrap();
        assert_eq!(st.tris_in + st.tris_two_sided, st.tris_out + st.tris_sky + st.tris_degenerate + st.tris_tiny + st.tris_duplicate + st.tris_behind);
        assert_eq!(rep.tris, st.tris_out);
        assert_eq!(rep.textured, st.textured_materials);
        assert!(st.textured_materials > 0 && st.textures_missing == 0, "textures: {} ok, {} missing", st.textured_materials, st.textures_missing);
        assert!(st.max_quant_err < 0.25, "position quantisation error {}", st.max_quant_err);
        assert!(st.max_uv_err_texels < 1.0, "uv quantisation error {} texels", st.max_uv_err_texels);
        let mut pack2 = PakWriter::new();
        build(&w, Some(&vfs), &mut pack2, None, None, false, &Default::default(), MIN_TRI_AREA, &[], false, 0);
        assert_eq!(bytes, pack2.finish(), "export is not deterministic");
    }
}
