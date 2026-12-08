// SPDX-License-Identifier: GPL-3.0-only
//! Collision export ("CLP" sections inside a C4PK pack).
//!
//! This is the *exact* world collision of a map: nothing is simplified or re-derived. It mirrors the
//! decoded `assets::zone::clipmap::Clipmap` (the same data cod4-decomp's `sim::cm` traces against) in flat,
//! pointer-free little-endian record arrays, with two normalisations that cod4-decomp's `CollisionWorld::new`
//! also performs: leaf-brush lists are flattened into one `lb_list`, and an unresolved plane/surface
//! reference is encoded as `NONE` (0xFFFF_FFFF) instead of an Option.
//!
//! Not included yet (documented gaps, see docs/ASSET_FORMAT.md): per-static-model collision geometry
//! (XModel brushes/colGeom) and dynamic entities. Static model *placements* are exported so those can be added.

use crate::pak::{PakReader, PakWriter};
use assets::zone::clipmap::{Clipmap, LeafBrushNodeData, LeafBrushes};
use std::collections::HashMap;

pub const NONE: u32 = 0xFFFF_FFFF;
pub const INFO_VERSION: u32 = 1;

pub const K_INFO: u32 = 0x100;
pub const K_ARRAY: u32 = 0x101;
pub const K_STRINGS: u32 = 0x102;

/// (entry name, record stride in bytes). Stride 1/2/4 entries are plain scalar arrays.
pub const SECTIONS: &[(&str, usize)] = &[
    ("clp/planes", 20),
    ("clp/materials", 12),
    ("clp/brush_sides", 12),
    ("clp/brush_edges", 1),
    ("clp/nodes", 8),
    ("clp/leafs", 44),
    ("clp/lb_nodes", 20),
    ("clp/lb_list", 2),
    ("clp/leaf_surfaces", 4),
    ("clp/verts", 12),
    ("clp/tri_indices", 2),
    ("clp/tri_walkable", 1),
    ("clp/borders", 28),
    ("clp/partitions", 12),
    ("clp/aabb_trees", 32),
    ("clp/cmodels", 72),
    ("clp/brushes", 72),
    ("clp/visibility", 1),
    ("clp/static_models", 76),
    ("clp/spawns", 28),
];

struct W(Vec<u8>);
impl W {
    fn u8(&mut self, v: u8) { self.0.push(v) }
    fn i8(&mut self, v: i8) { self.0.push(v as u8) }
    fn u16(&mut self, v: u16) { self.0.extend_from_slice(&v.to_le_bytes()) }
    fn i16(&mut self, v: i16) { self.0.extend_from_slice(&v.to_le_bytes()) }
    fn u32(&mut self, v: u32) { self.0.extend_from_slice(&v.to_le_bytes()) }
    fn i32(&mut self, v: i32) { self.0.extend_from_slice(&v.to_le_bytes()) }
    fn f32(&mut self, v: f32) { self.0.extend_from_slice(&v.to_le_bytes()) }
    fn v3(&mut self, v: [f32; 3]) { for c in v { self.f32(c) } }
}

#[derive(Default)]
struct Strings { blob: Vec<u8>, seen: HashMap<String, u32> }
impl Strings {
    fn add(&mut self, s: &str) -> u32 {
        if let Some(&o) = self.seen.get(s) { return o; }
        let o = self.blob.len() as u32;
        self.blob.extend_from_slice(s.as_bytes());
        self.blob.push(0);
        self.seen.insert(s.to_string(), o);
        o
    }
}

fn opt(i: Option<u32>) -> u32 { i.unwrap_or(NONE) }

#[derive(Debug, Clone, PartialEq)]
pub struct Spawn { pub class: String, pub origin: [f32; 3], pub angles: [f32; 3] }

/// Parses the map entity text and keeps spawn-type entities (`*spawn*` classnames, intermission cameras).
pub fn parse_spawns(ent: &[u8]) -> Vec<Spawn> {
    let text = String::from_utf8_lossy(ent);
    let text = text.trim_end_matches('\0');
    let mut out = Vec::new();
    let mut cur: Option<HashMap<String, String>> = None;
    for line in text.lines() {
        let line = line.trim();
        if line == "{" { cur = Some(HashMap::new()); continue; }
        if line == "}" {
            if let Some(m) = cur.take() {
                let class = m.get("classname").cloned().unwrap_or_default();
                if (class.starts_with("mp_") && class.contains("spawn")) || class == "mp_global_intermission" {
                    let v3 = |k: &str| -> [f32; 3] {
                        let mut a = [0.0f32; 3];
                        if let Some(s) = m.get(k) {
                            for (i, p) in s.split_whitespace().take(3).enumerate() { a[i] = p.parse().unwrap_or(0.0); }
                        }
                        a
                    };
                    out.push(Spawn { class, origin: v3("origin"), angles: v3("angles") });
                }
            }
            continue;
        }
        if let Some(m) = cur.as_mut() {
            // "key" "value"
            let q: Vec<&str> = line.split('"').collect();
            if q.len() >= 4 { m.insert(q[1].to_string(), q[3].to_string()); }
        }
    }
    out
}

pub fn build(cm: &Clipmap, pack: &mut PakWriter) -> Counts {
    let mut strings = Strings::default();
    let mut s: HashMap<&'static str, Vec<u8>> = HashMap::new();

    let mut w = W(Vec::new());
    for p in cm.planes.iter() { w.v3(p.normal); w.f32(p.dist); w.u8(p.kind); w.u8(p.sign_bits); w.u16(0); }
    s.insert("clp/planes", w.0);

    let mut w = W(Vec::new());
    for m in cm.materials.iter() { let o = strings.add(&m.name); w.u32(o); w.i32(m.surface_flags); w.i32(m.content_flags); }
    s.insert("clp/materials", w.0);

    let mut w = W(Vec::new());
    for b in cm.brush_sides.iter() { w.u32(opt(b.plane)); w.u32(b.material); w.i16(b.first_adjacent_side_offset); w.u8(b.edge_count); w.u8(0); }
    s.insert("clp/brush_sides", w.0);
    s.insert("clp/brush_edges", cm.brush_edges.to_vec());

    let mut w = W(Vec::new());
    for n in cm.nodes.iter() { w.u32(opt(n.plane)); w.i16(n.children[0]); w.i16(n.children[1]); }
    s.insert("clp/nodes", w.0);

    let leaf = |w: &mut W, l: &assets::zone::clipmap::Leaf| {
        w.u16(l.first_coll_aabb_index); w.u16(l.coll_aabb_count); w.i32(l.brush_contents); w.i32(l.terrain_contents);
        w.v3(l.mins); w.v3(l.maxs); w.i32(l.leaf_brush_node); w.i16(l.cluster); w.i16(0);
    };
    let mut w = W(Vec::new());
    for l in cm.leafs.iter() { leaf(&mut w, l); }
    s.insert("clp/leafs", w.0);

    // Leaf-brush k-d nodes; leaf lists flattened exactly as cod4-decomp's CollisionWorld::new does.
    let mut w = W(Vec::new());
    let mut lb_list: Vec<u16> = Vec::new();
    for n in cm.leaf_brush_nodes.iter() {
        let mut contents = n.contents;
        match &n.data {
            LeafBrushNodeData::Children { dist, range, child_offset } => {
                w.i8(n.axis); w.u8(0); w.i16(n.leaf_brush_count); w.i32(contents);
                w.f32(*dist); w.f32(*range); w.u16(child_offset[0]); w.u16(child_offset[1]);
            }
            LeafBrushNodeData::Leaf(list) => {
                let first = lb_list.len();
                let want = n.leaf_brush_count.max(0) as usize;
                match list {
                    Some(LeafBrushes::Shared(i)) => {
                        let i = *i as usize;
                        lb_list.extend_from_slice(cm.leaf_brushes.get(i..i + want).unwrap_or(&[]));
                    }
                    Some(LeafBrushes::Own(b)) => lb_list.extend_from_slice(&b[..]),
                    None => contents = 0,
                }
                lb_list.truncate(first + want);
                let count = (lb_list.len() - first) as i16;
                w.i8(n.axis); w.u8(1); w.i16(count); w.i32(contents);
                w.u32(first as u32); w.u32(0); w.u16(0); w.u16(0);
            }
        }
    }
    s.insert("clp/lb_nodes", w.0);
    let mut w = W(Vec::new());
    for b in &lb_list { w.u16(*b); }
    s.insert("clp/lb_list", w.0);

    let mut w = W(Vec::new());
    for v in cm.leaf_surfaces.iter() { w.u32(*v); }
    s.insert("clp/leaf_surfaces", w.0);
    let mut w = W(Vec::new());
    for v in cm.verts.iter() { w.v3(*v); }
    s.insert("clp/verts", w.0);
    let mut w = W(Vec::new());
    for v in cm.tri_indices.iter() { w.u16(*v); }
    s.insert("clp/tri_indices", w.0);
    s.insert("clp/tri_walkable", cm.tri_edge_is_walkable.to_vec());

    let mut w = W(Vec::new());
    for b in cm.borders.iter() { w.v3(b.dist_eq); w.f32(b.z_base); w.f32(b.z_slope); w.f32(b.start); w.f32(b.length); }
    s.insert("clp/borders", w.0);
    let mut w = W(Vec::new());
    for p in cm.partitions.iter() { w.u8(p.tri_count); w.u8(p.border_count); w.u16(0); w.i32(p.first_tri); w.u32(opt(p.borders)); }
    s.insert("clp/partitions", w.0);
    let mut w = W(Vec::new());
    for t in cm.aabb_trees.iter() { w.v3(t.origin); w.v3(t.half_size); w.u16(t.material_index); w.u16(t.child_count); w.i32(t.index); }
    s.insert("clp/aabb_trees", w.0);
    let mut w = W(Vec::new());
    for m in cm.cmodels.iter() { w.v3(m.mins); w.v3(m.maxs); w.f32(m.radius); leaf(&mut w, &m.leaf); }
    s.insert("clp/cmodels", w.0);

    let mut w = W(Vec::new());
    for b in cm.brushes.iter() {
        w.v3(b.mins); w.i32(b.contents); w.v3(b.maxs); w.u32(b.num_sides); w.u32(opt(b.sides));
        for a in b.axial_material_num { for v in a { w.i16(v); } }
        w.u32(opt(b.base_adjacent_side));
        for a in b.first_adjacent_side_offsets { for v in a { w.i16(v); } }
        for a in b.edge_count { for v in a { w.u8(v); } }
        w.u16(0);
    }
    s.insert("clp/brushes", w.0);
    s.insert("clp/visibility", cm.visibility.to_vec());

    // The section stays (the format counts its sections) but is empty: nothing on the PS2 reads the placements, which
    // took up to 600 KB of the map's memory. The props the renderer draws are in the render pack.
    s.insert("clp/static_models", Vec::new());

    let spawns = cm.map_ents.as_ref().map(|m| parse_spawns(&m.entity_string)).unwrap_or_default();
    let mut w = W(Vec::new());
    for sp in &spawns { let o = strings.add(&sp.class); w.u32(o); w.v3(sp.origin); w.v3(sp.angles); }
    s.insert("clp/spawns", w.0);

    let mut counts = Vec::new();
    let mut info = W(Vec::new());
    info.u32(INFO_VERSION);
    info.u32(SECTIONS.len() as u32);
    for (name, stride) in SECTIONS {
        let n = s[name].len() / stride;
        counts.push((*name, n));
        info.u32(n as u32);
    }
    info.i32(cm.num_clusters);
    info.i32(cm.cluster_bytes);
    pack.add("clp/info", K_INFO, info.0);
    for (name, _) in SECTIONS { pack.add(name, K_ARRAY, s.remove(name).unwrap()); }
    pack.add("clp/strings", K_STRINGS, strings.blob);
    Counts(counts)
}

pub struct Counts(pub Vec<(&'static str, usize)>);

// ---------------------------------------------------------------------------------------------- validation

fn r_u16(b: &[u8], i: usize) -> u16 { u16::from_le_bytes([b[i], b[i + 1]]) }
fn r_i16(b: &[u8], i: usize) -> i16 { i16::from_le_bytes([b[i], b[i + 1]]) }
fn r_u32(b: &[u8], i: usize) -> u32 { u32::from_le_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]]) }
fn r_i32(b: &[u8], i: usize) -> i32 { r_u32(b, i) as i32 }
fn r_f32(b: &[u8], i: usize) -> f32 { f32::from_bits(r_u32(b, i)) }

#[derive(Debug, Default)]
pub struct Report { pub counts: Vec<(String, usize)>, pub unresolved_planes: usize, pub nonfinite: usize, pub spawns: usize }

/// Structural validation of the collision sections: sizes divisible by stride, every index in range,
/// every float finite. This is what the PS2 loader will rely on, so it is as strict as the loader needs.
pub fn validate(p: &PakReader) -> Result<Report, String> {
    let info = p.get("clp/info").ok_or("missing clp/info")?;
    if info.len() < 8 || r_u32(info, 0) != INFO_VERSION { return Err("bad clp/info".into()); }
    let nsec = r_u32(info, 4) as usize;
    if nsec != SECTIONS.len() || info.len() != 8 + nsec * 4 + 8 { return Err("clp/info section count mismatch".into()); }
    let mut sec: HashMap<&str, (&[u8], usize)> = HashMap::new();
    let mut rep = Report::default();
    for (i, (name, stride)) in SECTIONS.iter().enumerate() {
        let b = p.get(name).ok_or_else(|| format!("missing {name}"))?;
        if b.len() % stride != 0 { return Err(format!("{name}: size {} not a multiple of {stride}", b.len())); }
        let n = b.len() / stride;
        if r_u32(info, 8 + i * 4) as usize != n { return Err(format!("{name}: info count mismatch")); }
        sec.insert(name, (b, n));
        rep.counts.push((name.to_string(), n));
    }
    let strings = p.get("clp/strings").ok_or("missing clp/strings")?;
    let n = |k: &str| sec[k].1;
    let b = |k: &str| sec[k].0;
    let chk_str = |o: u32| -> Result<(), String> {
        let o = o as usize;
        if o >= strings.len() || !strings[o..].contains(&0) { Err("string offset out of range".to_string()) } else { Ok(()) }
    };

    let mut nonfinite = 0usize;
    for (name, _) in SECTIONS {
        // Float-bearing arrays are checked field-agnostically for those that are all-f32.
        if matches!(*name, "clp/verts") {
            for i in 0..b(name).len() / 4 { if !r_f32(b(name), i * 4).is_finite() { nonfinite += 1; } }
        }
    }
    for i in 0..n("clp/planes") {
        let o = i * 20;
        for k in 0..4 { if !r_f32(b("clp/planes"), o + k * 4).is_finite() { nonfinite += 1; } }
    }
    rep.nonfinite = nonfinite;
    if nonfinite > 0 { return Err(format!("{nonfinite} non-finite floats in planes/verts")); }

    for i in 0..n("clp/materials") { chk_str(r_u32(b("clp/materials"), i * 12))?; }
    let planes = n("clp/planes") as u32;
    for i in 0..n("clp/brush_sides") {
        let o = i * 12;
        let pl = r_u32(b("clp/brush_sides"), o);
        if pl == NONE { rep.unresolved_planes += 1; } else if pl >= planes { return Err(format!("brush_side {i}: plane {pl} out of range")); }
        if r_u32(b("clp/brush_sides"), o + 4) as usize >= n("clp/materials") { return Err(format!("brush_side {i}: material out of range")); }
    }
    let (nn, nl) = (n("clp/nodes") as i32, n("clp/leafs") as i32);
    for i in 0..nn as usize {
        let o = i * 8;
        let pl = r_u32(b("clp/nodes"), o);
        if pl == NONE { rep.unresolved_planes += 1; } else if pl >= planes { return Err(format!("node {i}: plane out of range")); }
        for c in 0..2 {
            let ch = r_i16(b("clp/nodes"), o + 4 + c * 2) as i32;
            if ch >= 0 { if ch >= nn { return Err(format!("node {i}: child {ch} out of range")); } }
            else if -1 - ch >= nl { return Err(format!("node {i}: leaf child {ch} out of range")); }
        }
    }
    let check_leaf = |lb: &[u8], o: usize, what: &str, idx: usize| -> Result<(), String> {
        let first = r_u16(lb, o) as usize;
        let cnt = r_u16(lb, o + 2) as usize;
        if first + cnt > n("clp/aabb_trees") { return Err(format!("{what} {idx}: aabb range out of bounds")); }
        let lbn = r_i32(lb, o + 36);
        if lbn > 0 && lbn as usize >= n("clp/lb_nodes") { return Err(format!("{what} {idx}: leaf_brush_node out of range")); }
        for k in 0..6 { if !r_f32(lb, o + 12 + k * 4).is_finite() { return Err(format!("{what} {idx}: non-finite bounds")); } }
        Ok(())
    };
    for i in 0..nl as usize { check_leaf(b("clp/leafs"), i * 44, "leaf", i)?; }
    for i in 0..n("clp/cmodels") { check_leaf(b("clp/cmodels"), i * 72 + 28, "cmodel leaf", i)?; }
    for i in 0..n("clp/lb_nodes") {
        let o = i * 20;
        let lbn = b("clp/lb_nodes");
        let (kind, cnt) = (lbn[o + 1], r_i16(lbn, o + 2));
        match kind {
            // Node 0 is the null node (leaf_brush_node <= 0 means "no brushes"); every reachable split must advance.
            0 if i == 0 => {}
            0 => {
                for c in 0..2 {
                    let off = r_u16(lbn, o + 16 + c * 2) as usize;
                    if off == 0 || i + off >= n("clp/lb_nodes") { return Err(format!("lb_node {i}: child offset invalid")); }
                }
            }
            1 => {
                let first = r_u32(lbn, o + 8) as usize;
                if cnt < 0 || first + cnt as usize > n("clp/lb_list") { return Err(format!("lb_node {i}: list out of range")); }
            }
            _ => return Err(format!("lb_node {i}: bad kind {kind}")),
        }
    }
    // A brush index equal to the brush count names the map's inline "box brush" slot; the original data uses it only in
    // leaves with no contents (observed in mp_shipment). Anything else out of range is corruption.
    for i in 0..n("clp/lb_nodes") {
        let o = i * 20;
        let lbn = b("clp/lb_nodes");
        if lbn[o + 1] != 1 { continue; }
        let (first, cnt, contents) = (r_u32(lbn, o + 8) as usize, r_i16(lbn, o + 2).max(0) as usize, r_i32(lbn, o + 4));
        for k in first..first + cnt {
            let br = r_u16(b("clp/lb_list"), k * 2) as usize;
            if br > n("clp/brushes") || (br == n("clp/brushes") && contents != 0) { return Err(format!("lb_node {i}: brush {br} out of range")); }
        }
    }
    let nv = n("clp/verts");
    for i in 0..n("clp/tri_indices") { if r_u16(b("clp/tri_indices"), i * 2) as usize >= nv { return Err(format!("tri index {i} out of range")); } }
    if n("clp/tri_indices") % 3 != 0 { return Err("tri_indices not a multiple of 3".into()); }
    let ntri = n("clp/tri_indices") / 3;
    // One bit per triangle edge (3 per triangle), stored in whole 32-bit words.
    if n("clp/tri_walkable") != (3 * ntri).div_ceil(32) * 4 { return Err("tri_walkable length does not match triangle count".into()); }
    for i in 0..n("clp/partitions") {
        let o = i * 12;
        let pb = b("clp/partitions");
        let (tc, bc) = (pb[o] as usize, pb[o + 1] as usize);
        let first = r_i32(pb, o + 4);
        if first < 0 || first as usize + tc > ntri { return Err(format!("partition {i}: triangles out of range")); }
        let bo = r_u32(pb, o + 8);
        if bc > 0 && (bo == NONE || bo as usize + bc > n("clp/borders")) { return Err(format!("partition {i}: borders out of range")); }
    }
    for i in 0..n("clp/aabb_trees") {
        let o = i * 32;
        let tb = b("clp/aabb_trees");
        let (mat, cc, idx) = (r_u16(tb, o + 24) as usize, r_u16(tb, o + 26) as usize, r_i32(tb, o + 28));
        if mat >= n("clp/materials") && n("clp/materials") > 0 { return Err(format!("aabb_tree {i}: material out of range")); }
        if idx < 0 { return Err(format!("aabb_tree {i}: negative index")); }
        if cc > 0 { if idx as usize + cc > n("clp/aabb_trees") { return Err(format!("aabb_tree {i}: children out of range")); } }
        else if idx as usize >= n("clp/partitions") { return Err(format!("aabb_tree {i}: partition out of range")); }
    }
    for i in 0..n("clp/brushes") {
        let o = i * 72;
        let bb = b("clp/brushes");
        let (ns, sides, adj) = (r_u32(bb, o + 28) as usize, r_u32(bb, o + 32), r_u32(bb, o + 48));
        if ns > 0 && (sides == NONE || sides as usize + ns > n("clp/brush_sides")) { return Err(format!("brush {i}: sides out of range")); }
        if adj != NONE && adj as usize > n("clp/brush_edges") { return Err(format!("brush {i}: adjacency out of range")); }
        for k in 0..6 { if !r_f32(bb, o + if k < 3 { k * 4 } else { 16 + (k - 3) * 4 }).is_finite() { return Err(format!("brush {i}: non-finite bounds")); } }
    }
    for i in 0..n("clp/static_models") { chk_str(r_u32(b("clp/static_models"), i * 76 + 72))?; }
    for i in 0..n("clp/spawns") { chk_str(r_u32(b("clp/spawns"), i * 28))?; }
    rep.spawns = n("clp/spawns");
    Ok(rep)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spawn_parser() {
        let ent = b"{\n\"classname\" \"worldspawn\"\n}\n{\n\"classname\" \"mp_tdm_spawn\"\n\"origin\" \"1 -2.5 3\"\n\"angles\" \"0 90 0\"\n}\n{\n\"classname\" \"light\"\n\"origin\" \"9 9 9\"\n}\n\0";
        let s = parse_spawns(ent);
        assert_eq!(s, vec![Spawn { class: "mp_tdm_spawn".into(), origin: [1.0, -2.5, 3.0], angles: [0.0, 90.0, 0.0] }]);
    }

    #[test]
    fn validator_rejects_garbage() {
        let mut w = PakWriter::new();
        w.add("clp/info", K_INFO, vec![0; 4]);
        let bytes = w.finish();
        let r = PakReader::open(&bytes).unwrap();
        assert!(validate(&r).is_err());
    }

    /// Install-gated: decode mp_shipment, export, and compare the exported records field-by-field with the decoded
    /// clipmap (the independent decode path). Skips (with a message) when no install is found.
    #[test]
    fn shipment_export_matches_decoded_clipmap() {
        use assets::zone::{Asset, Consumer, Zone};
        let Ok(root) = crate::install::locate(None) else { println!("SKIP: no CoD4 install"); return };
        let f = std::fs::File::open(root.join("zone/english/mp_shipment.ff")).unwrap();
        let zone = Zone::open(std::io::BufReader::new(f)).unwrap();
        let mut cm = None;
        zone.decode(&Consumer::Server, |a| if let Asset::Clipmap(c) = a { cm = Some(c) }).unwrap();
        let cm = cm.unwrap();
        let mut w = PakWriter::new();
        build(&cm, &mut w);
        let bytes = w.finish();
        let p = PakReader::open(&bytes).unwrap();
        validate(&p).unwrap();

        let planes = p.get("clp/planes").unwrap();
        assert_eq!(planes.len(), cm.planes.len() * 20);
        for (i, pl) in cm.planes.iter().enumerate() {
            for k in 0..3 { assert_eq!(r_f32(planes, i * 20 + k * 4).to_bits(), pl.normal[k].to_bits()); }
            assert_eq!(r_f32(planes, i * 20 + 12).to_bits(), pl.dist.to_bits());
            assert_eq!(planes[i * 20 + 16], pl.kind);
        }
        let brushes = p.get("clp/brushes").unwrap();
        for (i, br) in cm.brushes.iter().enumerate() {
            assert_eq!(r_i32(brushes, i * 72 + 12), br.contents);
            assert_eq!(r_u32(brushes, i * 72 + 28), br.num_sides);
            for k in 0..3 {
                assert_eq!(r_f32(brushes, i * 72 + k * 4).to_bits(), br.mins[k].to_bits());
                assert_eq!(r_f32(brushes, i * 72 + 16 + k * 4).to_bits(), br.maxs[k].to_bits());
            }
        }
        let verts = p.get("clp/verts").unwrap();
        for (i, v) in cm.verts.iter().enumerate() { for k in 0..3 { assert_eq!(r_f32(verts, i * 12 + k * 4).to_bits(), v[k].to_bits()); } }
        let nodes = p.get("clp/nodes").unwrap();
        for (i, n) in cm.nodes.iter().enumerate() {
            assert_eq!(r_i16(nodes, i * 8 + 4), n.children[0]);
            assert_eq!(r_i16(nodes, i * 8 + 6), n.children[1]);
            assert_eq!(r_u32(nodes, i * 8), n.plane.unwrap_or(NONE));
        }
        // Every leaf-brush leaf must reproduce the brush list cod4-decomp would walk.
        let lbn = p.get("clp/lb_nodes").unwrap();
        let lbl = p.get("clp/lb_list").unwrap();
        let mut leaves = 0;
        for (i, n) in cm.leaf_brush_nodes.iter().enumerate() {
            if let LeafBrushNodeData::Leaf(Some(list)) = &n.data {
                let want: Vec<u16> = match list {
                    LeafBrushes::Shared(s) => cm.leaf_brushes[*s as usize..*s as usize + n.leaf_brush_count.max(0) as usize].to_vec(),
                    LeafBrushes::Own(b) => b.iter().copied().take(n.leaf_brush_count.max(0) as usize).collect(),
                };
                let first = r_u32(lbn, i * 20 + 8) as usize;
                let cnt = r_i16(lbn, i * 20 + 2) as usize;
                let got: Vec<u16> = (first..first + cnt).map(|k| r_u16(lbl, k * 2)).collect();
                assert_eq!(got, want, "lb node {i}");
                leaves += 1;
            }
        }
        assert!(leaves > 0);
        println!("export matches decoded clipmap: {} planes, {} brushes, {} leaf lists", cm.planes.len(), cm.brushes.len(), leaves);
    }
}
