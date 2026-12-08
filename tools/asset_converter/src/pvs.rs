// SPDX-License-Identifier: GPL-3.0-only
//! Precalculated occlusion: which world surface batches and prop placements can be seen from each part of the playable
//! area. The test uses the geometry the PS2 draws (not the collision brushes, whose hulls differ from it): from sample eye
//! positions in a cell the opaque triangles are drawn into six depth buffers, and whatever passes the depth test is kept.
//!
//! Cut-outs, blended layers and props never hide anything. Each cell also takes in what its four neighbours see. The result
//! is still a sampling method: `measure` re-tests it from random positions that were not sampled and reports what would
//! have been missing there.

use std::collections::HashMap;
use std::sync::atomic::{AtomicUsize, Ordering};

use crate::pak::PakReader;

/// Cell edge on the ground plane, world units (inches).
pub const CELL: f32 = 256.0;
/// Spacing of eye positions inside a cell, and how far outside it they may lie.
const EYE_STEP: f32 = 80.0;
const EYE_MARGIN: f32 = 40.0;
/// Eye heights above the floor: prone, crouched, standing, jumping.
const HEIGHTS: [f32; 4] = [12.0, 40.0, 62.0, 100.0];
/// Material flags of surfaces that hide nothing: decal, blended, cut-out, additive.
const NOT_SOLID: u32 = 1 | 2 | 4 | 1 << 16;
const VIS_VERSION: u32 = 1;
const NO_ROW: u16 = 0xFFFF;
/// Pixels across one 90 degree face.
const RES: usize = 320;
const NEAR: f32 = 2.0;

type V3 = [f32; 3];

struct Item {
    tris: Vec<[V3; 3]>,
    mn: V3,
    mx: V3,
    occludes: bool,
    two_sided_box: bool,
}

/// What can be seen or hidden: the world batches in pack order, then one box per prop placement.
pub struct Scene {
    items: Vec<Item>,
    pub n_batches: usize,
}

fn u32at(b: &[u8], o: usize) -> u32 { u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]) }
fn u16at(b: &[u8], o: usize) -> u16 { u16::from_le_bytes([b[o], b[o + 1]]) }
fn f32at(b: &[u8], o: usize) -> f32 { f32::from_bits(u32at(b, o)) }
fn i16at(b: &[u8], o: usize) -> i16 { u16at(b, o) as i16 }

fn bounds(tris: &[[V3; 3]]) -> (V3, V3) {
    let (mut mn, mut mx) = ([f32::MAX; 3], [f32::MIN; 3]);
    for t in tris { for p in t { for k in 0..3 { mn[k] = mn[k].min(p[k]); mx[k] = mx[k].max(p[k]); } } }
    (mn, mx)
}

fn box_tris(c: V3, r: f32) -> Vec<[V3; 3]> {
    let p = |i: usize| [c[0] + if i & 1 != 0 { r } else { -r }, c[1] + if i & 2 != 0 { r } else { -r }, c[2] + if i & 4 != 0 { r } else { -r }];
    let faces = [[0, 1, 3, 2], [4, 6, 7, 5], [0, 4, 5, 1], [2, 3, 7, 6], [0, 2, 6, 4], [1, 5, 7, 3]];
    faces.iter().flat_map(|f| [[p(f[0]), p(f[1]), p(f[2])], [p(f[0]), p(f[2]), p(f[3])]]).collect()
}

impl Scene {
    /// Reads the geometry back from a finished render pack.
    pub fn from_pack(p: &PakReader) -> Result<Scene, String> {
        let get = |n: &str| p.get(n).ok_or_else(|| format!("missing section {n}"));
        let (mats, bats, verts, idx) = (get("rms/materials")?, get("rms/batches")?, get("rms/verts")?, get("rms/indices")?);
        Ok(Scene::from_sections(mats, bats, verts, idx, p.get("rms/props"), p.get("rms/inst")))
    }

    /// The same from the sections' bytes, as the pack writer holds them.
    pub fn from_sections(mats: &[u8], bats: &[u8], verts: &[u8], idx: &[u8], props: Option<&[u8]>, inst: Option<&[u8]>) -> Scene {
        let n_all = bats.len() / 48;
        let n_world = props.filter(|p| !p.is_empty()).map_or(n_all, |p| u32at(p, 0) as usize);
        let mut items = Vec::new();
        for i in 0..n_world {
            let o = i * 48;
            let mn = [0, 1, 2].map(|k| f32at(bats, o + 4 * k));
            let mx = [0, 1, 2].map(|k| f32at(bats, o + 12 + 4 * k));
            let (fv, fi, mat, ni) = (u32at(bats, o + 32) as usize, u32at(bats, o + 36) as usize, u16at(bats, o + 42) as usize, u32at(bats, o + 44) as usize);
            let pos = |j: usize| {
                let v = (fv + u16at(idx, 2 * (fi + j)) as usize) * 14;
                [0, 1, 2].map(|k| mn[k] + u16at(verts, v + 2 * k) as f32 / 65535.0 * (mx[k] - mn[k]))
            };
            let tris: Vec<[V3; 3]> = (0..ni / 3).map(|t| [pos(3 * t), pos(3 * t + 1), pos(3 * t + 2)]).collect();
            let flags = u32at(mats, mat * 24 + 4);
            items.push(Item { tris, mn, mx, occludes: flags & NOT_SOLID == 0, two_sided_box: false });
        }
        let n_batches = items.len();
        if let (Some(pr), Some(inst)) = (props, inst) {
            for i in 0..inst.len() / 32 {
                let o = i * 32;
                let m = u16at(inst, o + 30) as usize * 24;
                let centre = [0, 1, 2].map(|k| f32at(pr, m + 8 + 4 * k));
                let radius = f32at(pr, m + 20);
                let axis = |a: usize, k: usize| i16at(inst, o + 12 + 2 * (3 * a + k)) as f32 / 8192.0;
                let c = [0, 1, 2].map(|k| f32at(inst, o + 4 * k) + (0..3).map(|a| centre[a] * axis(a, k)).sum::<f32>());
                let scale = (0..3).map(|k| axis(0, k) * axis(0, k)).sum::<f32>().sqrt();
                let tris = box_tris(c, radius * scale);
                let (mn, mx) = bounds(&tris);
                items.push(Item { tris, mn, mx, occludes: false, two_sided_box: true });
            }
        }
        Scene { items, n_batches }
    }
}

struct Buffer {
    depth: Vec<f32>,   // 1 / z, larger is nearer
}

/// Face space: x right, y up, z forward, all relative to the eye.
fn to_face(face: usize, p: V3, eye: V3) -> V3 {
    let (x, y, z) = (p[0] - eye[0], p[1] - eye[1], p[2] - eye[2]);
    match face {
        0 => [-y, z, x],
        1 => [y, z, -x],
        2 => [x, z, y],
        3 => [-x, z, -y],
        4 => [-y, -x, z],
        _ => [-y, x, -z],
    }
}

/// The pack's winding: seen from the front, the cross product points away from the eye (the renderer culls the rest).
fn front(t: &[V3; 3], eye: V3) -> bool {
    let u = [0, 1, 2].map(|k| t[1][k] - t[0][k]);
    let v = [0, 1, 2].map(|k| t[2][k] - t[0][k]);
    let n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
    (0..3).map(|k| n[k] * (t[0][k] - eye[k])).sum::<f32>() > 0.0
}

/// Could any of the box be inside this face's quarter of the world?
fn box_on_face(face: usize, mn: V3, mx: V3, eye: V3) -> bool {
    let (a, b) = (to_face(face, mn, eye), to_face(face, mx, eye));
    let lo = [0, 1, 2].map(|k| a[k].min(b[k]));
    let hi = [0, 1, 2].map(|k| a[k].max(b[k]));
    hi[2] >= NEAR && hi[0] >= -hi[2] && lo[0] <= hi[2] && hi[1] >= -hi[2] && lo[1] <= hi[2]
}

/// Calls `pixel(index, 1/z)` for the pixels of a triangle (already in face space) until it returns true. With `grow` the
/// edges are pushed out half a pixel, so that a sliver between pixel centres is not lost.
fn raster(t: &[V3; 3], grow: bool, mut pixel: impl FnMut(usize, f32) -> bool) -> bool {
    let mut poly = [[0.0f32; 3]; 4];
    let mut n = 0;
    for i in 0..3 {
        let (a, b) = (t[i], t[(i + 1) % 3]);
        if a[2] >= NEAR { poly[n] = a; n += 1; }
        if (a[2] >= NEAR) != (b[2] >= NEAR) {
            let f = (NEAR - a[2]) / (b[2] - a[2]);
            poly[n] = [a[0] + f * (b[0] - a[0]), a[1] + f * (b[1] - a[1]), NEAR];
            n += 1;
        }
    }
    if n < 3 { return false; }
    let half = RES as f32 * 0.5;
    let s: Vec<V3> = poly[..n].iter().map(|p| { let w = 1.0 / p[2]; [half + p[0] * w * half, half - p[1] * w * half, w] }).collect();
    for k in 1..n - 1 {
        let (a, mut b, mut c) = (s[0], s[k], s[k + 1]);
        let mut area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
        if area.abs() < 1e-9 { continue; }
        if area < 0.0 { std::mem::swap(&mut b, &mut c); area = -area; }
        let pad = if grow { 0.5 } else { 0.0 };
        let x0 = (a[0].min(b[0]).min(c[0]) - pad).floor().max(0.0);
        let x1 = (a[0].max(b[0]).max(c[0]) + pad).ceil().min(RES as f32);
        let y0 = (a[1].min(b[1]).min(c[1]) - pad).floor().max(0.0);
        let y1 = (a[1].max(b[1]).max(c[1]) + pad).ceil().min(RES as f32);
        if x1 <= x0 || y1 <= y0 { continue; }
        // edge functions: e(x, y) = ex * x + ey * y + e0, inside when all three are >= -slack
        let edge = |p: V3, q: V3| { let (ex, ey) = (p[1] - q[1], q[0] - p[0]); (ex, ey, -(ex * p[0] + ey * p[1]), if grow { 0.5 * (ex.abs() + ey.abs()) } else { 0.0 }) };
        let e = [edge(a, b), edge(b, c), edge(c, a)];
        // 1/z is a plane over the screen
        let dzx = ((b[2] - a[2]) * (c[1] - a[1]) - (c[2] - a[2]) * (b[1] - a[1])) / area;
        let dzy = ((c[2] - a[2]) * (b[0] - a[0]) - (b[2] - a[2]) * (c[0] - a[0])) / area;
        let (zmin, zmax) = (a[2].min(b[2]).min(c[2]), a[2].max(b[2]).max(c[2]));
        for y in y0 as usize..y1 as usize {
            let py = y as f32 + 0.5;
            for x in x0 as usize..x1 as usize {
                let px = x as f32 + 0.5;
                if e.iter().any(|&(ex, ey, c0, slack)| ex * px + ey * py + c0 < -slack) { continue; }
                let w = (a[2] + dzx * (px - a[0]) + dzy * (py - a[1])).clamp(zmin, zmax);
                if pixel(y * RES + x, w) { return true; }
            }
        }
    }
    false
}

/// Marks in `seen` every item visible from `eye`. Items already marked are not tested again.
fn look(scene: &Scene, eye: V3, buf: &mut Buffer, seen: &mut [bool]) {
    for face in 0..6 {
        let on: Vec<usize> = (0..scene.items.len()).filter(|&i| box_on_face(face, scene.items[i].mn, scene.items[i].mx, eye)).collect();
        buf.depth.iter_mut().for_each(|d| *d = 0.0);
        for &i in &on {
            let it = &scene.items[i];
            if !it.occludes { continue; }
            for t in &it.tris {
                if !front(t, eye) { continue; }
                let f = t.map(|p| to_face(face, p, eye));
                let depth = &mut buf.depth;
                raster(&f, false, |px, w| { if w > depth[px] { depth[px] = w; } false });
            }
        }
        for &i in &on {
            if seen[i] { continue; }
            let it = &scene.items[i];
            for t in &it.tris {
                if !it.two_sided_box && !front(t, eye) { continue; }
                let f = t.map(|p| to_face(face, p, eye));
                let depth = &buf.depth;
                // a little in front of what the buffer holds counts too: decals and doubled surfaces share their depth
                if raster(&f, true, |px, w| w * 1.004 >= depth[px]) { seen[i] = true; break; }
            }
        }
        // an eye inside a prop's box sees it
        for &i in &on {
            let it = &scene.items[i];
            if it.two_sided_box && (0..3).all(|k| eye[k] >= it.mn[k] && eye[k] <= it.mx[k]) { seen[i] = true; }
        }
    }
}

pub struct Cells {
    pub origin: [f32; 2],
    pub nx: usize,
    pub ny: usize,
    /// Per cell: the visible items and the lowest and highest eye sampled, or None where no one can stand.
    pub cells: Vec<Option<(Vec<bool>, f32, f32)>>,
}

impl Cells {
    pub fn at(&self, p: V3) -> Option<&(Vec<bool>, f32, f32)> {
        let (i, j) = (((p[0] - self.origin[0]) / CELL).floor(), ((p[1] - self.origin[1]) / CELL).floor());
        if i < 0.0 || j < 0.0 || i as usize >= self.nx || j as usize >= self.ny { return None; }
        self.cells[j as usize * self.nx + i as usize].as_ref()
    }
}

/// `floors`: standing positions (feet) all over the playable area, a few tens of units apart or closer.
pub fn compute(scene: &Scene, floors: &[V3]) -> Cells {
    let (mut lo, mut hi) = ([f32::MAX; 2], [f32::MIN; 2]);
    for p in floors { for k in 0..2 { lo[k] = lo[k].min(p[k]); hi[k] = hi[k].max(p[k]); } }
    if floors.is_empty() { return Cells { origin: [0.0; 2], nx: 0, ny: 0, cells: vec![] }; }
    let origin = [(lo[0] / CELL).floor() * CELL, (lo[1] / CELL).floor() * CELL];
    let nx = ((hi[0] - origin[0]) / CELL).floor() as usize + 1;
    let ny = ((hi[1] - origin[1]) / CELL).floor() as usize + 1;
    // one floor position per EYE_STEP square and storey
    let mut spots: HashMap<(i32, i32, i32), V3> = HashMap::new();
    for p in floors {
        let key = ((p[0] / EYE_STEP).floor() as i32, (p[1] / EYE_STEP).floor() as i32, (p[2] / 64.0).floor() as i32);
        let centre = [(key.0 as f32 + 0.5) * EYE_STEP, (key.1 as f32 + 0.5) * EYE_STEP];
        let d = |q: &V3| (q[0] - centre[0]).powi(2) + (q[1] - centre[1]).powi(2);
        let e = spots.entry(key).or_insert(*p);
        if d(p) < d(e) { *e = *p; }
    }
    let mut eyes: Vec<Vec<V3>> = vec![Vec::new(); nx * ny];
    let mut has_floor = vec![false; nx * ny];
    for p in floors {
        let (i, j) = (((p[0] - origin[0]) / CELL) as usize, ((p[1] - origin[1]) / CELL) as usize);
        has_floor[j * nx + i] = true;
    }
    let mut sorted: Vec<_> = spots.into_iter().collect();
    sorted.sort_by_key(|(k, _)| *k);
    for (_, p) in sorted {
        let span = |v: f32, o: f32, n: usize| {
            let a = ((v - EYE_MARGIN - o) / CELL).floor().max(0.0) as usize;
            let b = (((v + EYE_MARGIN - o) / CELL).floor().max(0.0) as usize).min(n - 1);
            a..=b
        };
        for j in span(p[1], origin[1], ny) {
            for i in span(p[0], origin[0], nx) {
                for h in HEIGHTS { eyes[j * nx + i].push([p[0], p[1], p[2] + h]); }
            }
        }
    }
    let threads = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4);
    let next = AtomicUsize::new(0);
    let results: Vec<std::sync::Mutex<Option<(Vec<bool>, f32, f32)>>> = (0..nx * ny).map(|_| std::sync::Mutex::new(None)).collect();
    std::thread::scope(|sc| {
        for _ in 0..threads {
            sc.spawn(|| {
                let mut buf = Buffer { depth: vec![0.0; RES * RES] };
                loop {
                    let c = next.fetch_add(1, Ordering::Relaxed);
                    if c >= nx * ny { break; }
                    if !has_floor[c] || eyes[c].is_empty() { continue; }
                    let mut seen = vec![false; scene.items.len()];
                    let (mut zlo, mut zhi) = (f32::MAX, f32::MIN);
                    for &e in &eyes[c] {
                        zlo = zlo.min(e[2]);
                        zhi = zhi.max(e[2]);
                        look(scene, e, &mut buf, &mut seen);
                    }
                    *results[c].lock().unwrap() = Some((seen, zlo, zhi));
                }
            });
        }
    });
    let alone: Vec<Option<(Vec<bool>, f32, f32)>> = results.into_iter().map(|m| m.into_inner().unwrap()).collect();
    // a cell also keeps what its four neighbours see: this covers what the sample positions miss near its edges
    let mut cells = alone.clone();
    for j in 0..ny {
        for i in 0..nx {
            let Some(c) = cells[j * nx + i].as_mut() else { continue };
            let beside = [(i.wrapping_sub(1), j), (i + 1, j), (i, j.wrapping_sub(1)), (i, j + 1)];
            for (a, b) in beside {
                if a >= nx || b >= ny { continue; }
                if let Some(n) = &alone[b * nx + a] { for (x, y) in c.0.iter_mut().zip(&n.0) { *x |= *y; } }
            }
        }
    }
    Cells { origin, nx, ny, cells }
}

/// The `rms/vis` section (docs/ASSET_FORMAT.md): header, one record per cell, then the distinct visibility rows.
pub fn encode(scene: &Scene, cells: &Cells) -> Vec<u8> {
    let n_items = scene.items.len();
    let row_bytes = n_items.div_ceil(8);
    let mut rows: Vec<Vec<u8>> = Vec::new();
    let mut known: HashMap<Vec<u8>, u16> = HashMap::new();
    let mut records = Vec::new();
    for c in &cells.cells {
        let (mut row_at, mut lo, mut hi) = (NO_ROW, 0i16, 0i16);
        if let Some((set, zlo, zhi)) = c {
            let mut row = vec![0u8; row_bytes];
            for (i, &v) in set.iter().enumerate() { if v { row[i / 8] |= 1 << (i % 8); } }
            let next = rows.len();
            if let Some(&at) = known.get(&row) {
                row_at = at;
            } else if next < NO_ROW as usize {
                known.insert(row.clone(), next as u16);
                rows.push(row);
                row_at = next as u16;
            }
            lo = zlo.floor().clamp(-32768.0, 32767.0) as i16;
            hi = zhi.ceil().clamp(-32768.0, 32767.0) as i16;
        }
        records.extend_from_slice(&row_at.to_le_bytes());
        records.extend_from_slice(&lo.to_le_bytes());
        records.extend_from_slice(&hi.to_le_bytes());
    }
    while records.len() % 4 != 0 { records.push(0); }
    let mut out = Vec::new();
    for v in [VIS_VERSION, n_items as u32, rows.len() as u32] { out.extend_from_slice(&v.to_le_bytes()); }
    for v in [cells.origin[0], cells.origin[1], CELL] { out.extend_from_slice(&v.to_le_bytes()); }
    for v in [cells.nx as u16, cells.ny as u16] { out.extend_from_slice(&v.to_le_bytes()); }
    out.extend_from_slice(&records);
    for r in &rows { out.extend_from_slice(r); }
    out
}

pub struct Measure {
    pub cells: usize,
    pub bytes: usize,
    /// Of the world triangles inside the view (a 90 degree wedge, any height), the share the cell says cannot be seen.
    pub tris_hidden: f32,
    pub batches_hidden: f32,
    pub props_hidden: f32,
    /// The same for the worst tenth of views (the least that was hidden).
    pub heavy_tris_hidden: f32,
    /// From positions not sampled: views where something visible was marked hidden, and the batches missed per view.
    pub probes: usize,
    pub probes_wrong: usize,
    pub missed_per_probe: f32,
}

pub fn measure(scene: &Scene, cells: &Cells, floors: &[V3], probes: usize) -> Measure {
    let mut s = 0x9E37_79B9_7F4A_7C15u64;
    let mut rnd = move || { s ^= s << 13; s ^= s >> 7; s ^= s << 17; (s >> 11) as f32 / (1u64 << 53) as f32 };
    let mut buf = Buffer { depth: vec![0.0; RES * RES] };
    let (mut views, mut probes_done, mut wrong, mut missed) = (Vec::new(), 0usize, 0usize, 0usize);
    let (mut tri_sum, mut tri_hid, mut bat_sum, mut bat_hid, mut prop_sum, mut prop_hid) = (0f64, 0f64, 0f64, 0f64, 0f64, 0f64);
    while probes_done < probes && !floors.is_empty() {
        let f = floors[(rnd() * floors.len() as f32) as usize % floors.len()];
        let eye = [f[0] + (rnd() - 0.5) * 16.0, f[1] + (rnd() - 0.5) * 16.0, f[2] + 14.0 + rnd() * 70.0];
        let Some((set, _, _)) = cells.at(eye) else { continue };
        probes_done += 1;
        let mut seen = vec![false; scene.items.len()];
        look(scene, eye, &mut buf, &mut seen);
        let miss = (0..scene.items.len()).filter(|&i| seen[i] && !set[i]).count();
        if miss > 0 { wrong += 1; missed += miss; }
        let yaw = rnd() * std::f32::consts::TAU;
        let (fx, fy) = (yaw.cos(), yaw.sin());
        let (mut all, mut hid) = (0usize, 0usize);
        for (i, it) in scene.items.iter().enumerate() {
            let c = [0, 1, 2].map(|k| (it.mn[k] + it.mx[k]) * 0.5 - eye[k]);
            let r = (0..3).map(|k| (it.mx[k] - it.mn[k]).powi(2)).sum::<f32>().sqrt() * 0.5;
            let ahead = c[0] * fx + c[1] * fy;
            let side = (c[0] * fy - c[1] * fx).abs();
            if ahead + r < 0.0 || side - ahead > r * std::f32::consts::SQRT_2 || (0..3).map(|k| c[k] * c[k]).sum::<f32>().sqrt() > 5900.0 + r { continue; }
            if i < scene.n_batches {
                bat_sum += 1.0;
                all += it.tris.len();
                if !set[i] { bat_hid += 1.0; hid += it.tris.len(); }
            } else {
                prop_sum += 1.0;
                if !set[i] { prop_hid += 1.0; }
            }
        }
        tri_sum += all as f64;
        tri_hid += hid as f64;
        if all > 0 { views.push((all - hid, hid as f32 / all as f32)); }
    }
    views.sort_by(|a, b| b.0.cmp(&a.0));   // the views that still have the most to draw
    let heavy = &views[..(views.len() / 10).max(1).min(views.len())];
    let used = cells.cells.iter().filter(|c| c.is_some()).count();
    Measure {
        cells: used,
        bytes: used * scene.items.len().div_ceil(8) + cells.nx * cells.ny * 6,
        tris_hidden: (tri_hid / tri_sum.max(1.0)) as f32,
        batches_hidden: (bat_hid / bat_sum.max(1.0)) as f32,
        props_hidden: (prop_hid / prop_sum.max(1.0)) as f32,
        heavy_tris_hidden: heavy.iter().map(|v| v.1).sum::<f32>() / heavy.len().max(1) as f32,
        probes: probes_done,
        probes_wrong: wrong,
        missed_per_probe: missed as f32 / probes_done.max(1) as f32,
    }
}

/// The structural rules of `rms/vis`, the same as the PS2 loader's.
pub fn check(v: &[u8], n_items: usize) -> Result<(), String> {
    if v.len() < 28 || u32at(v, 0) != VIS_VERSION { return Err("rms/vis: header".into()); }
    let (items, n_rows) = (u32at(v, 4) as usize, u32at(v, 8) as usize);
    let (cell, nx, ny) = (f32at(v, 20), u16at(v, 24) as usize, u16at(v, 26) as usize);
    if items != n_items { return Err(format!("rms/vis: made for {items} items, the pack has {n_items}")); }
    if !(f32at(v, 12).is_finite() && f32at(v, 16).is_finite() && cell > 0.0) || n_rows >= NO_ROW as usize { return Err("rms/vis: grid".into()); }
    let records = (nx * ny * 6).div_ceil(4) * 4;
    if v.len() != 28 + records + n_rows * items.div_ceil(8) { return Err("rms/vis: size".into()); }
    for c in 0..nx * ny {
        let row = u16at(v, 28 + 6 * c);
        if row != NO_ROW && row as usize >= n_rows { return Err("rms/vis: row out of range".into()); }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A wall seen from the origin looking along +x, wound as the pack winds it.
    fn wall(x: f32, half: f32, occludes: bool) -> Item {
        let p = |y: f32, z: f32| [x, y, z];
        let mut tris = vec![[p(-half, -half), p(half, -half), p(half, half)], [p(-half, -half), p(half, half), p(-half, half)]];
        for t in &mut tris { if !front(t, [0.0; 3]) { t.swap(1, 2); } }
        let (mn, mx) = bounds(&tris);
        Item { tris, mn, mx, occludes, two_sided_box: false }
    }

    #[test]
    fn a_wall_hides_what_is_behind_it_and_a_cutout_does_not() {
        for (occludes, hidden) in [(true, false), (false, true)] {
            let scene = Scene { items: vec![wall(100.0, 200.0, occludes), wall(300.0, 50.0, true)], n_batches: 2 };
            let mut buf = Buffer { depth: vec![0.0; RES * RES] };
            let mut seen = vec![false; 2];
            look(&scene, [0.0; 3], &mut buf, &mut seen);
            assert!(seen[0]);
            assert_eq!(seen[1], hidden);
        }
    }

    #[test]
    fn what_sticks_out_past_a_wall_is_kept() {
        let scene = Scene { items: vec![wall(100.0, 40.0, true), wall(300.0, 200.0, true)], n_batches: 2 };
        let mut buf = Buffer { depth: vec![0.0; RES * RES] };
        let mut seen = vec![false; 2];
        look(&scene, [0.0; 3], &mut buf, &mut seen);
        assert!(seen[0] && seen[1]);
    }

    #[test]
    fn the_section_passes_its_own_checks_and_shares_equal_rows() {
        let scene = Scene { items: vec![wall(100.0, 40.0, true), wall(300.0, 200.0, true)], n_batches: 2 };
        let cells = Cells { origin: [0.0; 2], nx: 3, ny: 1, cells: vec![Some((vec![true, false], 1.5, 9.5)), None, Some((vec![true, false], 0.0, 4.0))] };
        let v = encode(&scene, &cells);
        check(&v, 2).unwrap();
        assert_eq!(u32at(&v, 8), 1, "one distinct row");
        assert!(check(&v, 3).is_err());
        assert!(check(&v[..v.len() - 1], 2).is_err());
    }
}
