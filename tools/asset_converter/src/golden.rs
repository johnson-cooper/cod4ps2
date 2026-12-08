// SPDX-License-Identifier: GPL-3.0-only
//! Golden test vectors for the C collision code: point-contents answers from cod4-decomp's `sim::cm`
//! (the behavioural oracle) at a deterministic point set.
//!
//! File "GPT1": magic, u32 count, then `count` x { f32 x, y, z; i32 contents } little-endian.
//! Points: every spawn at several heights, every brush's centre, and a seeded pseudo-random cloud in the world bounds.

use assets::zone::clipmap::Clipmap;
use sim::cm::{ClipModel, CollisionWorld};
use std::sync::Arc;

struct Lcg(u64);
impl Lcg {
    fn next(&mut self) -> f32 {
        self.0 = self.0.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        ((self.0 >> 40) as f32) / ((1u64 << 24) as f32)
    }
}

pub fn generate(cm: &Arc<Clipmap>, random_points: usize) -> (Vec<u8>, usize) {
    let world = CollisionWorld::new(cm.clone());
    let mut pts: Vec<[f32; 3]> = Vec::new();
    if let Some(me) = &cm.map_ents {
        for s in crate::clp::parse_spawns(&me.entity_string) {
            for dz in [0.0f32, 1.0, 16.0, 40.0, 60.0, 72.0] {
                pts.push([s.origin[0], s.origin[1], s.origin[2] + dz]);
            }
        }
    }
    for b in cm.brushes.iter() {
        pts.push([(b.mins[0] + b.maxs[0]) * 0.5, (b.mins[1] + b.maxs[1]) * 0.5, (b.mins[2] + b.maxs[2]) * 0.5]);
    }
    let (mn, mx) = (cm.cmodels[0].mins, cm.cmodels[0].maxs);
    let mut r = Lcg(0x00C0_D4_u64);
    for _ in 0..random_points {
        pts.push([mn[0] + r.next() * (mx[0] - mn[0]), mn[1] + r.next() * (mx[1] - mn[1]), mn[2] + r.next() * (mx[2] - mn[2])]);
    }
    let mut out = Vec::with_capacity(8 + pts.len() * 16);
    out.extend_from_slice(b"GPT1");
    out.extend_from_slice(&(pts.len() as u32).to_le_bytes());
    let mut solid = 0;
    for p in &pts {
        let c = world.point_contents(*p, &ClipModel::World);
        if c != 0 { solid += 1; }
        for v in p { out.extend_from_slice(&v.to_le_bytes()); }
        out.extend_from_slice(&c.to_le_bytes());
    }
    (out, solid)
}

/// Golden swept-trace vectors for `clp_box_trace` (file "GTR1": magic, u32 count, then per trace 76 bytes:
/// f32 start[3], end[3], mins[3], maxs[3], i32 mask, then the oracle answer f32 fraction, f32 normal[3],
/// u32 flags (bit0 start_solid, bit1 all_solid, bit2 walkable), i32 contents). Oracle = sim::cm `box_trace` on the world model,
/// which includes terrain triangles that the C port does not trace yet; the C test reports those as separate mismatches.
pub fn generate_traces(cm: &Arc<Clipmap>, random: usize) -> (Vec<u8>, usize) {
    let world = CollisionWorld::new(cm.clone());
    const PLAYERSOLID: i32 = 0x0281_0011;
    let hulls: [([f32; 3], [f32; 3]); 3] = [([-15.0, -15.0, 0.0], [15.0, 15.0, 70.0]), ([0.0; 3], [0.0; 3]), ([-8.0, -8.0, -8.0], [8.0, 8.0, 8.0])];
    let mut cases: Vec<([f32; 3], [f32; 3], usize)> = Vec::new();
    if let Some(me) = &cm.map_ents {
        for s in crate::clp::parse_spawns(&me.entity_string) {
            let o = s.origin;
            for k in 0..8 {
                let a = k as f32 * std::f32::consts::FRAC_PI_4;
                for h in 0..3 { cases.push(([o[0], o[1], o[2] + 36.0], [o[0] + a.cos() * 150.0, o[1] + a.sin() * 150.0, o[2] + 36.0], h)); }
            }
            for h in 0..3 { cases.push(([o[0], o[1], o[2] + 40.0], [o[0], o[1], o[2] - 80.0], h)); cases.push(([o[0], o[1], o[2] + 8.0], [o[0], o[1], o[2] + 8.0], h)); }
        }
    }
    let (mn, mx) = (cm.cmodels[0].mins, cm.cmodels[0].maxs);
    let mut r = Lcg(0x7EAC_E5);
    for i in 0..random {
        let st = [mn[0] + r.next() * (mx[0] - mn[0]), mn[1] + r.next() * (mx[1] - mn[1]), mn[2] + r.next() * (mx[2] - mn[2])];
        let d = [(r.next() - 0.5) * 800.0, (r.next() - 0.5) * 800.0, (r.next() - 0.5) * 400.0];
        let e = if i % 9 == 0 { st } else { [st[0] + d[0], st[1] + d[1], st[2] + d[2]] };
        cases.push((st, e, i % 3));
    }
    let mut out = Vec::with_capacity(8 + cases.len() * 76);
    out.extend_from_slice(b"GTR1");
    out.extend_from_slice(&(cases.len() as u32).to_le_bytes());
    let mut hits = 0;
    for (st, en, h) in &cases {
        let (mins, maxs) = hulls[*h];
        let t = world.box_trace(*st, *en, mins, maxs, &ClipModel::World, PLAYERSOLID);
        if t.fraction < 1.0 || t.start_solid { hits += 1; }
        for v in st.iter().chain(en.iter()).chain(mins.iter()).chain(maxs.iter()) { out.extend_from_slice(&v.to_le_bytes()); }
        out.extend_from_slice(&PLAYERSOLID.to_le_bytes());
        out.extend_from_slice(&t.fraction.to_le_bytes());
        for v in t.normal { out.extend_from_slice(&v.to_le_bytes()); }
        let flags = (t.start_solid as u32) | ((t.all_solid as u32) << 1) | ((t.walkable as u32) << 2);
        out.extend_from_slice(&flags.to_le_bytes());
        out.extend_from_slice(&t.contents.to_le_bytes());
    }
    (out, hits)
}
