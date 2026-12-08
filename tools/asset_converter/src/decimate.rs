// SPDX-License-Identifier: GPL-3.0-only
//! Triangle reduction for prop meshes: repeated half-edge collapses (a vertex moves onto a neighbour), cheapest first by
//! the quadric error of the planes around it, with extra planes along open edges so that outlines hold. Positions are
//! welded across surfaces, so surfaces do not come apart.

use crate::props::Surf;
use std::cmp::Reverse;
use std::collections::{BinaryHeap, HashMap, HashSet};

type V3 = [f32; 3];
/// Symmetric 4x4 matrix of a plane-distance quadric: aa ab ac ad bb bc bd cc cd dd.
type Quadric = [f64; 10];

fn sub(a: V3, b: V3) -> V3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
fn cross(a: V3, b: V3) -> V3 {
    [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}
fn dot(a: V3, b: V3) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

fn add_plane(q: &mut Quadric, n: V3, p: V3, weight: f64) {
    let [a, b, c] = n.map(f64::from);
    let d = -f64::from(dot(n, p));
    for (k, v) in [a * a, a * b, a * c, a * d, b * b, b * c, b * d, c * c, c * d, d * d].into_iter().enumerate() {
        q[k] += v * weight;
    }
}

fn error(q: &Quadric, p: V3) -> f64 {
    let [x, y, z] = p.map(f64::from);
    q[0] * x * x + 2.0 * q[1] * x * y + 2.0 * q[2] * x * z + 2.0 * q[3] * x + q[4] * y * y + 2.0 * q[5] * y * z + 2.0 * q[6] * y + q[7] * z * z + 2.0 * q[8] * z + q[9]
}

#[derive(Clone, Copy)]
struct Tri {
    surf: usize,
    /// welded position of each corner
    p: [usize; 3],
    /// vertex of the surface holding each corner's texture coordinate and normal
    v: [u16; 3],
    alive: bool,
}

/// Reduces the surfaces together to about `target` triangles.
pub fn reduce(surfs: &mut [Surf], target: usize) {
    let total: usize = surfs.iter().map(|s| s.tris.len()).sum();
    if total <= target {
        return;
    }
    let mut pos: Vec<V3> = Vec::new();
    let mut weld: HashMap<[u32; 3], usize> = HashMap::new();
    let mut tris: Vec<Tri> = Vec::new();
    for (si, s) in surfs.iter().enumerate() {
        for t in &s.tris {
            let p = t.map(|i| {
                let at = s.verts[usize::from(i)].0;
                *weld.entry(at.map(f32::to_bits)).or_insert_with(|| {
                    pos.push(at);
                    pos.len() - 1
                })
            });
            if p[0] != p[1] && p[1] != p[2] && p[0] != p[2] {
                tris.push(Tri { surf: si, p, v: *t, alive: true });
            }
        }
    }
    let mut around: Vec<Vec<usize>> = vec![Vec::new(); pos.len()];
    let mut quad: Vec<Quadric> = vec![[0.0; 10]; pos.len()];
    let mut edges: HashMap<(usize, usize), u32> = HashMap::new();
    for (ti, t) in tris.iter().enumerate() {
        let n = cross(sub(pos[t.p[1]], pos[t.p[0]]), sub(pos[t.p[2]], pos[t.p[0]]));
        let len = dot(n, n).sqrt();
        for k in 0..3 {
            around[t.p[k]].push(ti);
            let (a, b) = (t.p[k], t.p[(k + 1) % 3]);
            *edges.entry((a.min(b), a.max(b))).or_insert(0) += 1;
            if len > 1e-9 {
                add_plane(&mut quad[t.p[k]], n.map(|c| c / len), pos[t.p[0]], f64::from(len) * 0.5);
            }
        }
    }
    // A plane through every open edge, square to its triangle: moving off the outline is expensive.
    for t in &tris {
        let n = cross(sub(pos[t.p[1]], pos[t.p[0]]), sub(pos[t.p[2]], pos[t.p[0]]));
        for k in 0..3 {
            let (a, b) = (t.p[k], t.p[(k + 1) % 3]);
            if edges[&(a.min(b), a.max(b))] != 1 {
                continue;
            }
            let e = sub(pos[b], pos[a]);
            let m = cross(e, n);
            let len = dot(m, m).sqrt();
            if len > 1e-9 {
                let w = f64::from(dot(e, e)) * 4.0;
                add_plane(&mut quad[a], m.map(|c| c / len), pos[a], w);
                add_plane(&mut quad[b], m.map(|c| c / len), pos[a], w);
            }
        }
    }

    let mut version = vec![0u32; pos.len()];
    let mut gone = vec![false; pos.len()];
    // (cost, from, to, versions at the time of pushing)
    let mut heap: BinaryHeap<Reverse<(u64, usize, usize, u32, u32)>> = BinaryHeap::new();
    let cost = |quad: &[Quadric], pos: &[V3], a: usize, b: usize| -> u64 {
        let mut q = quad[a];
        for k in 0..10 {
            q[k] += quad[b][k];
        }
        // a non-negative f64's bits sort like its value; the edge length breaks ties on flat areas
        let e = sub(pos[a], pos[b]);
        (error(&q, pos[b]).max(0.0) + f64::from(dot(e, e)) * 1e-3).to_bits()
    };
    let mut pairs: Vec<(usize, usize)> = edges.keys().copied().collect();
    pairs.sort_unstable();
    for (a, b) in pairs {
        heap.push(Reverse((cost(&quad, &pos, a, b), a, b, 0, 0)));
        heap.push(Reverse((cost(&quad, &pos, b, a), b, a, 0, 0)));
    }
    let mut alive = tris.len();
    while alive > target {
        let Some(Reverse((_, from, to, vf, vt))) = heap.pop() else { break };
        if gone[from] || gone[to] || version[from] != vf || version[to] != vt {
            continue;
        }
        // Refuse a collapse that would turn a remaining triangle over.
        let flips = around[from].iter().any(|&ti| {
            let t = &tris[ti];
            if !t.alive || t.p.contains(&to) {
                return false;
            }
            let old = t.p.map(|i| pos[i]);
            let new = t.p.map(|i| pos[if i == from { to } else { i }]);
            let n0 = cross(sub(old[1], old[0]), sub(old[2], old[0]));
            let n1 = cross(sub(new[1], new[0]), sub(new[2], new[0]));
            dot(n0, n1) <= 0.0
        });
        if flips {
            continue;
        }
        let moved = std::mem::take(&mut around[from]);
        for ti in moved {
            if !tris[ti].alive {
                continue;
            }
            if tris[ti].p.contains(&to) {
                tris[ti].alive = false;
                alive -= 1;
                continue;
            }
            let k = tris[ti].p.iter().position(|&i| i == from).unwrap_or(0);
            let surf = tris[ti].surf;
            // The attributes at the new position: the same surface's vertex there whose texture coordinate is closest,
            // else a copy of this corner moved across.
            let mine = surfs[surf].verts[usize::from(tris[ti].v[k])];
            let best = around[to]
                .iter()
                .filter(|&&o| tris[o].alive && tris[o].surf == surf)
                .filter_map(|&o| tris[o].p.iter().position(|&i| i == to).map(|j| tris[o].v[j]))
                .min_by(|&a, &b| {
                    let d = |i: u16| {
                        let uv = surfs[surf].verts[usize::from(i)].1;
                        (uv[0] - mine.1[0]).powi(2) + (uv[1] - mine.1[1]).powi(2)
                    };
                    d(a).total_cmp(&d(b))
                });
            let v = best.unwrap_or_else(|| {
                if surfs[surf].verts.len() >= usize::from(u16::MAX) {
                    return tris[ti].v[k];
                }
                surfs[surf].verts.push((pos[to], mine.1, mine.2));
                (surfs[surf].verts.len() - 1) as u16
            });
            tris[ti].p[k] = to;
            tris[ti].v[k] = v;
            around[to].push(ti);
        }
        gone[from] = true;
        let q = quad[from];
        for k in 0..10 {
            quad[to][k] += q[k];
        }
        version[to] += 1;
        let mut near: Vec<usize> = around[to].iter().filter(|&&t| tris[t].alive).flat_map(|&t| tris[t].p).filter(|&i| i != to).collect::<HashSet<_>>().into_iter().collect();
        near.sort_unstable();
        for n in near {
            heap.push(Reverse((cost(&quad, &pos, to, n), to, n, version[to], version[n])));
            heap.push(Reverse((cost(&quad, &pos, n, to), n, to, version[n], version[to])));
        }
    }
    for (si, s) in surfs.iter_mut().enumerate() {
        s.tris = tris.iter().filter(|t| t.alive && t.surf == si).map(|t| t.v).collect();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A flat 8 x 8 grid of squares.
    fn grid() -> Surf {
        let mut verts = Vec::new();
        for y in 0..9 {
            for x in 0..9 {
                verts.push(([x as f32, y as f32, 0.0], [x as f32 / 8.0, y as f32 / 8.0], [0.0, 0.0, 1.0]));
            }
        }
        let mut tris = Vec::new();
        for y in 0..8u16 {
            for x in 0..8u16 {
                let a = y * 9 + x;
                tris.push([a, a + 1, a + 10]);
                tris.push([a, a + 10, a + 9]);
            }
        }
        Surf { material: String::new(), sort_key: 0, state: None, image: None, verts, tris }
    }

    #[test]
    fn a_flat_grid_keeps_its_outline_and_facing() {
        let mut s = [grid()];
        reduce(&mut s, 8);
        let s = &s[0];
        assert!(!s.tris.is_empty() && s.tris.len() <= 8, "{}", s.tris.len());
        let mut area = 0.0;
        for t in &s.tris {
            let p = t.map(|i| s.verts[usize::from(i)].0);
            let n = cross(sub(p[1], p[0]), sub(p[2], p[0]));
            assert!(n[2] > 0.0);
            area += n[2] * 0.5;
        }
        assert!((area - 64.0).abs() < 1e-3, "{area}");
    }

    #[test]
    fn a_mesh_within_the_target_is_left_alone() {
        let mut s = [grid()];
        reduce(&mut s, 1000);
        assert_eq!(s[0].tris.len(), 128);
    }
}
