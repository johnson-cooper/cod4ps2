// SPDX-License-Identifier: GPL-3.0-only
//! Offline playable-area visibility cull for the render mesh.
//!
//! 1. Reachable floor: a flood fill over a lattice of player-hull positions, seeded from the spawn points, using `sim::cm` hull
//!    traces (steps up to `STEP`, drops up to `MAX_DROP`, walkable slopes only). Whatever the fill never reaches is out of play.
//! 2. Eyes: a sparse subset of the reachable positions, at several eye heights (prone .. jumping).
//! 3. A triangle is kept when some eye can see one of its sample points: the eye is on the front side, within `max_dist`, and
//!    `sight_trace` (solid brushes) finds the line clear. The map's cluster PVS prunes which eyes are tried per triangle.
//!    Triangles with a sample point close to a reachable position are kept regardless.
//!
//! The result is conservative in the directions that matter (more eyes and heights keep more) but it is a sampling method:
//! `verify` re-tests the culled triangles from random reachable positions and reports any that turn out visible.

use assets::zone::clipmap::Clipmap;
use assets::zone::gfxworld::GfxWorld;
use sim::cm::{ClipModel, CollisionWorld};
use sim::contents::{MASK_PLAYERSOLID, SOLID};
use std::collections::{HashMap, VecDeque};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Arc;
use std::time::Instant;

use crate::render::{raw_vert, VERT_STRIDE};

const HULL_MINS: [f32; 3] = [-15.0, -15.0, 0.0];
const HULL_MAXS: [f32; 3] = [15.0, 15.0, 70.0];
const STEP: f32 = 32.0;
const MAX_DROP: f32 = 300.0;
const MAX_NODES: usize = 600_000;

#[derive(Clone)]
pub struct Params {
    pub grid: f32,
    pub stride: usize,
    pub heights: Vec<f32>,
    pub max_dist: f32,
    pub near_keep: f32,
    /// Distances (units) the sight-ray end point is moved toward the eye along the face normal. Render surfaces often sit a little
    /// inside the collision brushes (decals under a floor, trims inside a container box), so a single tiny nudge hides them.
    pub nudges: Vec<f32>,
    pub use_pvs: bool,
    /// Keep every triangle that faces some eye within range (no occlusion rays): a conservative mode for A/B checks.
    pub facing_only: bool,
    pub threads: usize,
}

impl Default for Params {
    fn default() -> Self {
        Params {
            grid: 16.0,
            stride: 1,
            heights: vec![14.0, 30.0, 45.0, 60.0, 80.0, 100.0],
            max_dist: 6200.0,   // the viewer's draw distance (150 m) in inches, with a little slack
            near_keep: 96.0,
            // The collision hulls of some props (crates) are up to ~50 units larger than their render surfaces, so the far offsets matter.
            nudges: vec![0.25, 3.0, 8.0, 16.0, 32.0, 64.0],
            // The map's cluster PVS is not used by default: it has two clusters and wrongly hid whole building faces (--pvs re-enables it).
            use_pvs: false,
            facing_only: false,
            threads: std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4),
        }
    }
}

/// Baked occlusion for vertex tints: sun shadow and sky occlusion from rays against the solid collision brushes.
/// `factor` is the ratio of the occluded light to the viewer's unoccluded static light, in [FLOOR, 1], so multiplying a vertex tint by it
/// darkens shadowed and enclosed places (container interiors, wall bases, under overhangs) and leaves open lit surfaces as they were.
pub struct LightBaker { world: CollisionWorld }

/// The viewer's static light (src/renderer/vu1_world.c): fixed sun and an ambient floor. Keep in sync.
pub const SUN: [f32; 3] = [0.30, 0.20, 0.93];
const AMBIENT: f32 = 0.38;
const AO_RAYS: usize = 16;
const AO_LEN: f32 = 180.0;
const SUN_LEN: f32 = 2500.0;
const AO_FLOOR: f32 = 0.55;
const FACTOR_FLOOR: f32 = 0.60;

impl LightBaker {
    pub fn new(cm: &Arc<Clipmap>) -> Self { LightBaker { world: CollisionWorld::new(cm.clone()) } }

    fn clear(&self, a: [f32; 3], b: [f32; 3]) -> bool {
        self.world.sight_trace(0, a, b, [0.0; 3], [0.0; 3], &ClipModel::World, SOLID) == 0
    }

    pub fn factor(&self, pos: [f32; 3], normal: [f32; 3]) -> f32 {
        let nl = len(normal);
        if nl < 1e-6 { return 1.0; }
        let n = [normal[0] / nl, normal[1] / nl, normal[2] / nl];
        // Render surfaces often sit inside the collision brushes: start the rays a little off the surface, on the first clear offset.
        let start = [0.5f32, 3.0, 8.0].iter().map(|d| [pos[0] + n[0] * d, pos[1] + n[1] * d, pos[2] + n[2] * d])
            .find(|s| self.clear(*s, [s[0] + n[0] * 0.05, s[1] + n[1] * 0.05, s[2] + n[2] * 0.05]));
        let Some(s) = start else { return 1.0 };
        let ndl = dot(n, SUN).max(0.0);
        let sun_vis = if ndl > 0.0 && self.clear(s, [s[0] + SUN[0] * SUN_LEN, s[1] + SUN[1] * SUN_LEN, s[2] + SUN[2] * SUN_LEN]) { 1.0 } else { 0.0 };
        // Hemisphere around n (cosine-weighted spiral), tangent frame from the least-aligned axis.
        let a = if n[0].abs() < 0.9 { [1.0, 0.0, 0.0] } else { [0.0, 1.0, 0.0] };
        let t = { let c = cross(n, a); let l = len(c); [c[0] / l, c[1] / l, c[2] / l] };
        let b = cross(n, t);
        let mut open = 0usize;
        for i in 0..AO_RAYS {
            let z = ((i as f32 + 0.5) / AO_RAYS as f32).sqrt();
            let r = (1.0 - z * z).max(0.0).sqrt();
            let phi = i as f32 * 2.399_963;
            let (cx, cy) = (r * phi.cos(), r * phi.sin());
            let d = [t[0] * cx + b[0] * cy + n[0] * z, t[1] * cx + b[1] * cy + n[1] * z, t[2] * cx + b[2] * cy + n[2] * z];
            if self.clear(s, [s[0] + d[0] * AO_LEN, s[1] + d[1] * AO_LEN, s[2] + d[2] * AO_LEN]) { open += 1; }
        }
        let ao = AO_FLOOR + (1.0 - AO_FLOOR) * open as f32 / AO_RAYS as f32;
        let baked = AMBIENT * ao + (1.0 - AMBIENT) * ndl * sun_vis;
        let unoccluded = AMBIENT + (1.0 - AMBIENT) * ndl;
        (baked / unoccluded).clamp(FACTOR_FLOOR, 1.0)
    }
}

#[derive(Debug, Default)]
pub struct Report {
    pub nodes: usize,
    pub eyes: usize,
    pub eye_clusters: usize,
    pub tris: usize,
    pub kept: usize,
    pub kept_near: usize,
    pub culled_hidden: usize,
    pub culled_backfacing: usize,
    pub rays: usize,
    pub secs_fill: f32,
    pub secs_vis: f32,
    pub bounds_min: [f32; 3],
    pub bounds_max: [f32; 3],
}

type Key = (i32, i32, i32);

fn floor_at(w: &CollisionWorld, x: f32, y: f32, z0: f32, down: f32) -> Option<f32> {
    let t = w.box_trace([x, y, z0], [x, y, z0 - down], HULL_MINS, HULL_MAXS, &ClipModel::World, MASK_PLAYERSOLID);
    if t.start_solid || t.all_solid || t.fraction >= 1.0 || !t.walkable { return None; }
    Some(z0 - t.fraction * down)
}

/// Flood fill of reachable standing positions (hull origin = feet). Returns (ix, iy, z) nodes.
pub fn reachable(w: &CollisionWorld, spawns: &[[f32; 3]], grid: f32) -> Vec<(i32, i32, f32)> {
    let lat = |v: f32| (v / grid).round() as i32;
    let zkey = |z: f32| (z / 12.0).round() as i32;
    let mut seen: HashMap<Key, ()> = HashMap::new();
    let mut q: VecDeque<(i32, i32, f32)> = VecDeque::new();
    let mut out: Vec<(i32, i32, f32)> = Vec::new();
    for s in spawns {
        let (ix, iy) = (lat(s[0]), lat(s[1]));
        let (x, y) = (ix as f32 * grid, iy as f32 * grid);
        let z = floor_at(w, x, y, s[2] + 24.0, 96.0).or_else(|| floor_at(w, s[0], s[1], s[2] + 24.0, 96.0));
        if z.is_none() { eprintln!("vis: spawn at ({:.0}, {:.0}, {:.0}) found no floor", s[0], s[1], s[2]); }
        if let Some(z) = z {
            if seen.insert((ix, iy, zkey(z)), ()).is_none() { q.push_back((ix, iy, z)); out.push((ix, iy, z)); }
        }
    }
    while let Some((ix, iy, z)) = q.pop_front() {
        if out.len() >= MAX_NODES { break; }
        let (x, y) = (ix as f32 * grid, iy as f32 * grid);
        for (dx, dy) in [(1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (1, -1), (-1, 1), (-1, -1)] {
            let (nx, ny) = (ix + dx, iy + dy);
            let (px, py) = (nx as f32 * grid, ny as f32 * grid);
            // Lateral move at step height, then settle onto the floor below.
            let t = w.box_trace([x, y, z + STEP], [px, py, z + STEP], HULL_MINS, HULL_MAXS, &ClipModel::World, MASK_PLAYERSOLID);
            if t.fraction < 1.0 || t.start_solid { continue; }
            let Some(nz) = floor_at(w, px, py, z + STEP, STEP + MAX_DROP) else { continue };
            if seen.insert((nx, ny, zkey(nz)), ()).is_none() { q.push_back((nx, ny, nz)); out.push((nx, ny, nz)); }
        }
    }
    out
}

struct Tri {
    pts: Vec<[f32; 3]>,
    n: [f32; 3],
    c: [f32; 3],
    mn: [f32; 3],
    mx: [f32; 3],
}

fn sub(a: [f32; 3], b: [f32; 3]) -> [f32; 3] { [a[0] - b[0], a[1] - b[1], a[2] - b[2]] }
fn dot(a: [f32; 3], b: [f32; 3]) -> f32 { a[0] * b[0] + a[1] * b[1] + a[2] * b[2] }
fn cross(a: [f32; 3], b: [f32; 3]) -> [f32; 3] { [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]] }
fn len(a: [f32; 3]) -> f32 { dot(a, a).sqrt() }

/// Sample points of a triangle: vertices, centroid and a barycentric lattice about 64 units apart.
fn make_tri(p: [[f32; 3]; 3], vn: [f32; 3]) -> Tri {
    let (e1, e2) = (sub(p[1], p[0]), sub(p[2], p[0]));
    let g = cross(e1, e2);
    let gl = len(g);
    let mut n = if gl > 1e-9 { [g[0] / gl, g[1] / gl, g[2] / gl] } else { [0.0, 0.0, 1.0] };
    // The converter winds triangles so the geometric normal agrees with the vertex normals; use the vertex normal's side to be safe.
    if len(vn) > 1e-6 && dot(n, vn) < 0.0 { n = [-n[0], -n[1], -n[2]]; }
    let longest = len(e1).max(len(e2)).max(len(sub(p[2], p[1])));
    let k = ((longest / 64.0).ceil() as usize).clamp(1, 6);
    let mut pts = Vec::new();
    for i in 0..=k {
        for j in 0..=(k - i) {
            let (u, v) = (i as f32 / k as f32, j as f32 / k as f32);
            let w0 = 1.0 - u - v;
            pts.push([0, 1, 2].map(|a| w0 * p[0][a] + u * p[1][a] + v * p[2][a]));
        }
    }
    let c = [0, 1, 2].map(|a| (p[0][a] + p[1][a] + p[2][a]) / 3.0);
    pts.push(c);
    let mut mn = p[0];
    let mut mx = p[0];
    for v in p { for a in 0..3 { mn[a] = mn[a].min(v[a]); mx[a] = mx[a].max(v[a]); } }
    Tri { pts, n, c, mn, mx }
}

struct EyeGroup {
    _cluster: i16,
    eyes: Vec<[f32; 3]>,
}

/// Player-bounds cull (the default): keeps every triangle that touches the box around the area players can stand in
/// (flood-filled floor from the spawns, `margin` units added on every side, full height) and drops everything outside it.
/// No visibility or facing decisions are made, so nothing inside the playable area can go missing. Returns the keep mask
/// (global triangle number = surface.base_index / 3 + k) and the box (min, max).
pub fn bounds_keep(w: &GfxWorld, cm: &Arc<Clipmap>, spawns: &[[f32; 3]], grid: f32, margin: f32) -> (Vec<bool>, [f32; 2], [f32; 2], usize) {
    let world = CollisionWorld::new(cm.clone());
    let nodes = reachable(&world, spawns, grid);
    let (mut lo, mut hi) = ([f32::MAX; 2], [f32::MIN; 2]);
    for n in &nodes { for (a, v) in [n.0, n.1].into_iter().enumerate() { let p = v as f32 * grid; lo[a] = lo[a].min(p); hi[a] = hi[a].max(p); } }
    for s in spawns { for a in 0..2 { lo[a] = lo[a].min(s[a]); hi[a] = hi[a].max(s[a]); } }
    let (lo, hi) = ([lo[0] - margin, lo[1] - margin], [hi[0] + margin, hi[1] + margin]);
    let nv = w.vertex_count as usize;
    let mut keep = vec![false; w.indices.len() / 3];
    for s in &w.dpvs.surfaces {
        let idx = &w.indices[s.base_index as usize..s.base_index as usize + 3 * s.tri_count as usize];
        for (k, t) in idx.chunks_exact(3).enumerate() {
            let slot = s.base_index as usize / 3 + k;
            let g: Vec<usize> = t.iter().map(|&i| s.first_vertex as usize + i as usize).collect();
            if g.iter().any(|&i| i >= nv) { keep[slot] = true; continue; }
            let (mut mn, mut mx) = ([f32::MAX; 2], [f32::MIN; 2]);
            for &i in &g { let v = raw_vert(&w.vertices[i * VERT_STRIDE..(i + 1) * VERT_STRIDE]); for a in 0..2 { mn[a] = mn[a].min(v.pos[a]); mx[a] = mx[a].max(v.pos[a]); } }
            keep[slot] = mx[0] >= lo[0] && mn[0] <= hi[0] && mx[1] >= lo[1] && mn[1] <= hi[1];
        }
    }
    (keep, lo, hi, nodes.len())
}

/// Visibility of every triangle in `w.indices` (global triangle number = surface.base_index / 3 + k). true = keep.
pub fn compute(w: &GfxWorld, cm: &Arc<Clipmap>, spawns: &[[f32; 3]], prm: &Params) -> (Vec<bool>, Report) {
    let world = CollisionWorld::new(cm.clone());
    let nv = w.vertex_count as usize;
    // Indexed by global triangle number = surface.base_index / 3 + k (surfaces are not stored in index order necessarily).
    let mut tris: Vec<Option<Tri>> = (0..w.indices.len() / 3).map(|_| None).collect();
    for s in &w.dpvs.surfaces {
        let idx = &w.indices[s.base_index as usize..s.base_index as usize + 3 * s.tri_count as usize];
        for (k, t) in idx.chunks_exact(3).enumerate() {
            let slot = s.base_index as usize / 3 + k;
            let g: Vec<usize> = t.iter().map(|&i| s.first_vertex as usize + i as usize).collect();
            if g.iter().any(|&i| i >= nv) { continue; }
            let vs: Vec<_> = g.iter().map(|&i| raw_vert(&w.vertices[i * VERT_STRIDE..(i + 1) * VERT_STRIDE])).collect();
            let vn = [0, 1, 2].map(|a| vs[0].normal[a] + vs[1].normal[a] + vs[2].normal[a]);
            tris[slot] = Some(make_tri([vs[0].pos, vs[1].pos, vs[2].pos], vn));
        }
    }
    compute_tris(&world, spawns, tris, prm)
}

fn compute_tris(world: &CollisionWorld, spawns: &[[f32; 3]], tris: Vec<Option<Tri>>, prm: &Params) -> (Vec<bool>, Report) {
    let mut rep = Report::default();
    let t0 = Instant::now();
    let nodes = reachable(world, spawns, prm.grid);
    rep.nodes = nodes.len();
    rep.secs_fill = t0.elapsed().as_secs_f32();
    rep.bounds_min = [f32::MAX; 3];
    rep.bounds_max = [f32::MIN; 3];
    for &(ix, iy, z) in &nodes {
        let p = [ix as f32 * prm.grid, iy as f32 * prm.grid, z];
        for a in 0..3 { rep.bounds_min[a] = rep.bounds_min[a].min(p[a]); rep.bounds_max[a] = rep.bounds_max[a].max(p[a]); }
    }

    // Eyes grouped by PVS cluster.
    let mut groups: HashMap<i16, Vec<[f32; 3]>> = HashMap::new();
    let mut n_eyes = 0usize;
    let stride = prm.stride.max(1) as i32;
    for &(ix, iy, z) in &nodes {
        if ix.rem_euclid(stride) != 0 || iy.rem_euclid(stride) != 0 { continue; }
        for h in &prm.heights {
            let e = [ix as f32 * prm.grid, iy as f32 * prm.grid, z + h];
            let cl = world.leaf_cluster(world.point_leafnum(e));
            groups.entry(if prm.use_pvs { cl } else { 0 }).or_default().push(e);
            n_eyes += 1;
        }
    }
    let groups: Vec<EyeGroup> = groups.into_iter().map(|(cluster, eyes)| EyeGroup { _cluster: cluster, eyes }).collect();
    rep.eyes = n_eyes;
    rep.eye_clusters = groups.len();

    // Near-keep lookup: reachable positions bucketed by 128-unit cells.
    let mut near: HashMap<(i32, i32), Vec<[f32; 3]>> = HashMap::new();
    for &(ix, iy, z) in &nodes {
        let p = [ix as f32 * prm.grid, iy as f32 * prm.grid, z];
        near.entry(((p[0] / 128.0).floor() as i32, (p[1] / 128.0).floor() as i32)).or_default().push(p);
    }

    rep.tris = tris.len();

    let t1 = Instant::now();
    let next = AtomicUsize::new(0);
    let rays = AtomicUsize::new(0);
    let keep_near = AtomicUsize::new(0);
    let backfacing = AtomicUsize::new(0);
    let mut keep = vec![false; tris.len()];
    {
        let results: Vec<std::sync::Mutex<Vec<(usize, bool)>>> = (0..prm.threads).map(|_| std::sync::Mutex::new(Vec::new())).collect();
        std::thread::scope(|sc| {
            for tid in 0..prm.threads {
                let (world, groups, near, tris, next, rays, keep_near, backfacing, results) =
                    (&world, &groups, &near, &tris, &next, &rays, &keep_near, &backfacing, &results);
                sc.spawn(move || {
                    let mut local: Vec<(usize, bool)> = Vec::new();
                    let mut hit_cache: i32 = 0;
                    let mut my_rays = 0usize;
                    loop {
                        let start = next.fetch_add(128, Ordering::Relaxed);
                        if start >= tris.len() { break; }
                        for ti in start..(start + 128).min(tris.len()) {
                            let Some(tri) = &tris[ti] else { local.push((ti, true)); continue };   // unreadable: keep
                            // Near a reachable position: keep.
                            let mut near_hit = false;
                            'near: for p in &tri.pts {
                                let (cx, cy) = ((p[0] / 128.0).floor() as i32, (p[1] / 128.0).floor() as i32);
                                for dx in -1..=1 { for dy in -1..=1 {
                                    if let Some(v) = near.get(&(cx + dx, cy + dy)) {
                                        for n in v {
                                            let d = sub(*p, *n);
                                            if dot(d, d) <= prm.near_keep * prm.near_keep { near_hit = true; break 'near; }
                                        }
                                    }
                                } }
                            }
                            if near_hit { keep_near.fetch_add(1, Ordering::Relaxed); local.push((ti, true)); continue; }
                            let clusters = if prm.use_pvs { world.box_clusters([tri.mn[0] - 2.0, tri.mn[1] - 2.0, tri.mn[2] - 2.0], [tri.mx[0] + 2.0, tri.mx[1] + 2.0, tri.mx[2] + 2.0]) } else { None };
                            let mut visible = false;
                            let mut any_front = false;
                            'groups: for g in groups.iter() {
                                if let Some(cl) = &clusters {
                                    let ok = match world.pvs_at(g.eyes[0]) { Some(pv) => cl.iter().any(|&c| pv.sees(c)), None => true };
                                    if !ok { continue; }
                                }
                                for e in &g.eyes {
                                    let d = sub(*e, tri.c);
                                    if dot(d, tri.n) <= 0.0 { continue; }
                                    any_front = true;
                                    if dot(d, d) > prm.max_dist * prm.max_dist { continue; }
                                    if prm.facing_only { visible = true; break 'groups; }
                                    for p in &tri.pts {
                                        for &nd in &prm.nudges {
                                            let tgt = [p[0] + tri.n[0] * nd, p[1] + tri.n[1] * nd, p[2] + tri.n[2] * nd];
                                            my_rays += 1;
                                            let r = world.sight_trace(hit_cache, *e, tgt, [0.0; 3], [0.0; 3], &ClipModel::World, SOLID);
                                            if r == 0 { visible = true; break 'groups; }
                                            hit_cache = r;
                                        }
                                    }
                                }
                            }
                            if !visible && !any_front { backfacing.fetch_add(1, Ordering::Relaxed); }
                            local.push((ti, visible));
                        }
                    }
                    rays.fetch_add(my_rays, Ordering::Relaxed);
                    *results[tid].lock().unwrap() = local;
                });
            }
        });
        for r in results { for (i, k) in r.into_inner().unwrap() { keep[i] = k; } }
    }
    rep.secs_vis = t1.elapsed().as_secs_f32();
    rep.rays = rays.load(Ordering::Relaxed);
    rep.kept_near = keep_near.load(Ordering::Relaxed);
    rep.kept = keep.iter().filter(|&&k| k).count();
    rep.culled_backfacing = backfacing.load(Ordering::Relaxed);
    rep.culled_hidden = rep.tris - rep.kept - rep.culled_backfacing;
    (keep, rep)
}

/// Debug (`render --visibility --probe-eye x,y,z`): lists, per material, how many triangles are visible from one exact eye position
/// (sight rays against the solid brushes) and how many of those the visibility mask culled. Diagnosing this found that collision
/// brushes of some props are ~50 units larger than their render surfaces, which is why the ray cull is no longer the default.
pub fn probe_eye(w: &GfxWorld, cm: &Arc<Clipmap>, keep: &[bool], prm: &Params, eye: [f32; 3]) {
    let world = CollisionWorld::new(cm.clone());
    let nv = w.vertex_count as usize;
    let mut by_mat: std::collections::BTreeMap<String, (usize, usize)> = Default::default();
    for s in &w.dpvs.surfaces {
        let name = s.material.as_ref().and_then(|m| m.name.as_deref()).unwrap_or("?").to_string();
        let idx = &w.indices[s.base_index as usize..s.base_index as usize + 3 * s.tri_count as usize];
        for (k, t) in idx.chunks_exact(3).enumerate() {
            let culled = !keep.get(s.base_index as usize / 3 + k).copied().unwrap_or(true);
            let g: Vec<usize> = t.iter().map(|&i| s.first_vertex as usize + i as usize).collect();
            if g.iter().any(|&i| i >= nv) { continue; }
            let vs: Vec<_> = g.iter().map(|&i| raw_vert(&w.vertices[i * VERT_STRIDE..(i + 1) * VERT_STRIDE])).collect();
            let vn = [0, 1, 2].map(|a| vs[0].normal[a] + vs[1].normal[a] + vs[2].normal[a]);
            let tri = make_tri([vs[0].pos, vs[1].pos, vs[2].pos], vn);
            let d = sub(eye, tri.c);
            if dot(d, tri.n) <= 0.0 || dot(d, d) > prm.max_dist * prm.max_dist { continue; }
            let seen = tri.pts.iter().any(|p| prm.nudges.iter().any(|&nd| {
                let tgt = [p[0] + tri.n[0] * nd, p[1] + tri.n[1] * nd, p[2] + tri.n[2] * nd];
                world.sight_trace(0, eye, tgt, [0.0; 3], [0.0; 3], &ClipModel::World, SOLID) == 0
            }));
            if seen { let e = by_mat.entry(name.clone()).or_default(); e.0 += 1; if culled { e.1 += 1; } }
        }
    }
    for (m, (v, c)) in &by_mat { println!("  {m}: {v} visible from the eye, {c} of them culled"); }
}

/// Independent check: from random reachable positions (not on the eye lattice) and random eye heights, tests every culled
/// triangle's centroid. Returns (culled triangles tested, how many of them were visible from some probe, probes used).
pub fn verify(w: &GfxWorld, cm: &Arc<Clipmap>, spawns: &[[f32; 3]], keep: &[bool], prm: &Params, probes: usize) -> (usize, usize, usize) {
    let world = CollisionWorld::new(cm.clone());
    let nodes = reachable(&world, spawns, prm.grid);
    let mut s = 0x9E37_79B9_7F4A_7C15u64;
    let mut rnd = move || { s ^= s << 13; s ^= s >> 7; s ^= s << 17; (s >> 11) as f32 / (1u64 << 53) as f32 };
    let mut eyes: Vec<[f32; 3]> = Vec::new();
    while eyes.len() < probes && !nodes.is_empty() {
        let n = nodes[(rnd() * nodes.len() as f32) as usize % nodes.len()];
        let p = [n.0 as f32 * prm.grid + (rnd() - 0.5) * prm.grid, n.1 as f32 * prm.grid + (rnd() - 0.5) * prm.grid, n.2 + 8.0 + rnd() * 100.0];
        if world.point_contents(p, &ClipModel::World) & SOLID == 0 { eyes.push(p); }
    }
    let nv = w.vertex_count as usize;
    let mut tested = 0;
    let mut visible = 0;
    for s in &w.dpvs.surfaces {
        let idx = &w.indices[s.base_index as usize..s.base_index as usize + 3 * s.tri_count as usize];
        for (k, t) in idx.chunks_exact(3).enumerate() {
            let i = s.base_index as usize / 3 + k;
            if keep.get(i).copied().unwrap_or(true) { continue; }
            let g: Vec<usize> = t.iter().map(|&i| s.first_vertex as usize + i as usize).collect();
            if g.iter().any(|&i| i >= nv) { continue; }
            let vs: Vec<_> = g.iter().map(|&i| raw_vert(&w.vertices[i * VERT_STRIDE..(i + 1) * VERT_STRIDE])).collect();
            let vn = [0, 1, 2].map(|a| vs[0].normal[a] + vs[1].normal[a] + vs[2].normal[a]);
            let tri = make_tri([vs[0].pos, vs[1].pos, vs[2].pos], vn);
            tested += 1;
            let mut hit = 0;
            'e: for e in &eyes {
                let d = sub(*e, tri.c);
                if dot(d, tri.n) <= 0.0 || dot(d, d) > prm.max_dist * prm.max_dist { continue; }
                for p in &tri.pts {
                    for &nd in &prm.nudges {
                        let tgt = [p[0] + tri.n[0] * nd, p[1] + tri.n[1] * nd, p[2] + tri.n[2] * nd];
                        if world.sight_trace(hit, *e, tgt, [0.0; 3], [0.0; 3], &ClipModel::World, SOLID) == 0 {
                            visible += 1;
                            if visible <= 40 { println!("vis leak: {} centre ({:.0},{:.0},{:.0}) normal ({:.2},{:.2},{:.2}) from eye ({:.0},{:.0},{:.0})", s.material.as_ref().and_then(|m| m.name.as_deref()).unwrap_or("?"), tri.c[0], tri.c[1], tri.c[2], tri.n[0], tri.n[1], tri.n[2], e[0], e[1], e[2]); }
                            break 'e;
                        }
                        hit = 0;
                    }
                }
            }
        }
    }
    (tested, visible, eyes.len())
}

#[cfg(test)]
mod tests {
    use super::*;
    use sim::cm::test_support::{BrushSpec, MapSpec};

    /// A 800 x 800 floor (top at z = 0) walled in by a 16-unit ring, plus a full-height divider at x = 100.
    fn room() -> CollisionWorld {
        let b = |mn: [f32; 3], mx: [f32; 3]| BrushSpec::aabb(mn, mx, SOLID);
        MapSpec {
            world: vec![
                b([-408.0, -408.0, -16.0], [408.0, 408.0, 0.0]),     // floor
                b([-408.0, -408.0, 0.0], [-392.0, 408.0, 200.0]),    // outer walls
                b([392.0, -408.0, 0.0], [408.0, 408.0, 200.0]),
                b([-408.0, -408.0, 0.0], [408.0, -392.0, 200.0]),
                b([-408.0, 392.0, 0.0], [408.0, 408.0, 200.0]),
                b([92.0, -408.0, 0.0], [108.0, 408.0, 200.0]),       // divider: the right half is unreachable from the left
            ],
            ..Default::default()
        }
        .world()
    }

    #[test]
    fn flood_fill_stops_at_walls() {
        let w = room();
        let nodes = reachable(&w, &[[-200.0, 0.0, 0.0]], 16.0);
        assert!(nodes.len() > 300, "only {} nodes", nodes.len());
        let maxx = nodes.iter().map(|n| n.0 as f32 * 16.0).fold(f32::MIN, f32::max);
        let minx = nodes.iter().map(|n| n.0 as f32 * 16.0).fold(f32::MAX, f32::min);
        assert!(maxx < 92.0 - 15.0 + 1.0, "reached past the divider: x = {maxx}");
        assert!(minx > -392.0, "reached into the wall: x = {minx}");
        let zmax = nodes.iter().map(|n| n.2.abs()).fold(0.0f32, f32::max);
        assert!(zmax < 1.0, "nodes must sit on the floor (max |z| = {zmax})");
    }

    fn tri(a: [f32; 3], b: [f32; 3], c: [f32; 3]) -> Option<Tri> {
        let n = cross(sub(b, a), sub(c, a));
        Some(make_tri([a, b, c], n))
    }

    #[test]
    fn visibility_keeps_visible_and_drops_hidden_or_backfacing() {
        let w = room();
        let tris = vec![
            // 0: a wall patch facing the player (normal -x, on the divider's left face): visible
            tri([92.0, -50.0, 20.0], [92.0, 0.0, 120.0], [92.0, 50.0, 20.0]),
            // 1: the same patch wound the other way (normal +x): its front faces away from every reachable eye
            tri([92.0, -50.0, 20.0], [92.0, 50.0, 20.0], [92.0, 0.0, 120.0]),
            // 2: a patch on the far side of the divider (right room), facing -x... hidden behind the wall, unreachable area
            tri([300.0, -50.0, 20.0], [300.0, 0.0, 120.0], [300.0, 50.0, 20.0]),
            // 3: a patch on the right room's floor
            tri([250.0, -50.0, 0.0], [250.0, 50.0, 0.0], [350.0, 0.0, 0.0]),
        ];
        let prm = Params { near_keep: 0.0, threads: 2, ..Params::default() };
        let (keep, rep) = compute_tris(&w, &[[-200.0, 0.0, 0.0]], tris, &prm);
        assert!(rep.nodes > 300 && rep.eyes > 1000);
        assert!(keep[0], "the visible wall patch must be kept");
        assert!(!keep[1], "the back-facing patch must be dropped");
        assert!(!keep[2], "geometry behind the divider must be dropped");
        assert!(!keep[3], "the unreachable room's floor must be dropped");
    }
}
