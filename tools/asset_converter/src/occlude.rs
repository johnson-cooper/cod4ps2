// SPDX-License-Identifier: GPL-3.0-only
//! Surfaces that can never be seen because a solid surface facing the same way lies just in front of all of them, too
//! close for a player's eye to get between (a wall's inner lining behind its outer skin, and decals on that lining).
//! The PS2's 16-bit depth buffer cannot keep such pairs apart at a distance, so the hidden one shows through in stripes.

use std::collections::HashMap;

/// Widest gap (world units) a viewer could never look into; the player's hull is 15 units from the eye to its side.
const MAX_GAP: f32 = 8.0;
/// Nearer than this the two are taken to lie on one plane (a decal on its wall): neither hides the other.
const MIN_GAP: f32 = 0.5;
const CELL: f32 = 128.0;

pub type Tri = [[f32; 3]; 3];

fn sub(a: [f32; 3], b: [f32; 3]) -> [f32; 3] {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
fn dot(a: [f32; 3], b: [f32; 3]) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

/// Unit normal of a triangle, or `None` for a sliver without one.
fn normal(t: &Tri) -> Option<[f32; 3]> {
    let (u, v) = (sub(t[1], t[0]), sub(t[2], t[0]));
    let n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
    let l = dot(n, n).sqrt();
    (l > 1e-6).then(|| n.map(|c| c / l))
}

fn plane_axes(n: [f32; 3]) -> (usize, usize) {
    let a = n.map(f32::abs);
    if a[0] >= a[1] && a[0] >= a[2] {
        (1, 2)
    } else if a[1] >= a[2] {
        (0, 2)
    } else {
        (0, 1)
    }
}

fn key_normal(n: [f32; 3]) -> [i8; 3] {
    n.map(|c| (c * 16.0).round() as i8)
}

fn unkey(k: [i8; 3]) -> [f32; 3] {
    let v = k.map(f32::from);
    let l = dot(v, v).sqrt().max(1e-6);
    v.map(|c| c / l)
}

struct Occluder {
    tri: Tri,
    /// Outward (towards the viewer).
    n: [f32; 3],
}

#[derive(Default)]
pub struct Occluders {
    all: Vec<Occluder>,
    grid: HashMap<([i8; 3], i32, i32, i32), Vec<u32>>,
}

impl Occluders {
    /// `outward` is the side the triangle is seen from; only its sign relative to the geometry is used.
    pub fn add(&mut self, tri: Tri, outward: [f32; 3]) {
        let Some(mut n) = normal(&tri) else { return };
        if dot(n, outward) < 0.0 {
            n = n.map(|c| -c);
        }
        let k = key_normal(n);
        let d = dot(unkey(k), tri[0]);
        let (a, b) = plane_axes(unkey(k));
        let range = |ax: usize| {
            let lo = tri.iter().map(|p| p[ax]).fold(f32::MAX, f32::min);
            let hi = tri.iter().map(|p| p[ax]).fold(f32::MIN, f32::max);
            ((lo / CELL).floor() as i32, (hi / CELL).floor() as i32)
        };
        let ((a0, a1), (b0, b1)) = (range(a), range(b));
        if (a1 - a0 + 1) * (b1 - b0 + 1) > 4096 {
            return;
        }
        let id = self.all.len() as u32;
        self.all.push(Occluder { tri, n });
        for i in a0..=a1 {
            for j in b0..=b1 {
                self.grid.entry((k, (d / MAX_GAP).floor() as i32, i, j)).or_default().push(id);
            }
        }
    }

    fn covers_point(&self, p: [f32; 3], n: [f32; 3]) -> bool {
        let k = key_normal(n);
        let kn = unkey(k);
        let d = dot(kn, p);
        let (a, b) = plane_axes(kn);
        let (i, j) = ((p[a] / CELL).floor() as i32, (p[b] / CELL).floor() as i32);
        // One bucket of slack either side: the bucket was computed from the occluder's own first corner.
        for dc in (d / MAX_GAP).floor() as i32 - 1..=((d + MAX_GAP) / MAX_GAP).floor() as i32 + 1 {
            let Some(list) = self.grid.get(&(k, dc, i, j)) else { continue };
            for &id in list {
                let o = &self.all[id as usize];
                if dot(o.n, n) < 0.999 {
                    continue;
                }
                let gap = dot(sub(o.tri[0], p), o.n);
                if !(MIN_GAP..=MAX_GAP).contains(&gap) {
                    continue;
                }
                let q = [p[0] + o.n[0] * gap, p[1] + o.n[1] * gap, p[2] + o.n[2] * gap];
                let (x, y) = plane_axes(o.n);
                let side = |s: [f32; 3], e: [f32; 3]| {
                    let len = ((e[x] - s[x]).powi(2) + (e[y] - s[y]).powi(2)).sqrt().max(1e-6);
                    ((e[x] - s[x]) * (q[y] - s[y]) - (e[y] - s[y]) * (q[x] - s[x])) / len
                };
                let s = [side(o.tri[0], o.tri[1]), side(o.tri[1], o.tri[2]), side(o.tri[2], o.tri[0])];
                // Within a twentieth of a unit of an edge counts, so that samples on a shared edge are not lost.
                if s.iter().all(|&v| v >= -0.05) || s.iter().all(|&v| v <= 0.05) {
                    return true;
                }
            }
        }
        false
    }

    /// Whether every sample of the triangle (about one per 16 units) has a solid surface just in front of it.
    pub fn hides(&self, tri: &Tri, outward: [f32; 3]) -> bool {
        let Some(mut n) = normal(tri) else { return false };
        if dot(n, outward) < 0.0 {
            n = n.map(|c| -c);
        }
        let longest = (0..3).map(|i| dot(sub(tri[(i + 1) % 3], tri[i]), sub(tri[(i + 1) % 3], tri[i])).sqrt()).fold(0.0, f32::max);
        let m = ((longest / 16.0).ceil() as usize).clamp(3, 48);
        let centre = [0, 1, 2].map(|k| (tri[0][k] + tri[1][k] + tri[2][k]) / 3.0);
        for i in 0..=m {
            for j in 0..=m - i {
                let (u, v) = (i as f32 / m as f32, j as f32 / m as f32);
                let p = [0, 1, 2].map(|k| {
                    let s = tri[0][k] * (1.0 - u - v) + tri[1][k] * u + tri[2][k] * v;
                    s + (centre[k] - s) * 0.01
                });
                if !self.covers_point(p, n) {
                    return false;
                }
            }
        }
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A square of side `s` in the plane y = `y`, as two triangles.
    fn square(y: f32, x0: f32, s: f32) -> [Tri; 2] {
        let p = |x: f32, z: f32| [x, y, z];
        [[p(x0, 0.0), p(x0 + s, 0.0), p(x0 + s, s)], [p(x0, 0.0), p(x0 + s, s), p(x0, s)]]
    }

    fn wall(y: f32, x0: f32, s: f32) -> Occluders {
        let mut o = Occluders::default();
        for t in square(y, x0, s) {
            o.add(t, [0.0, 1.0, 0.0]);
        }
        o
    }

    const FRONT: [f32; 3] = [0.0, 1.0, 0.0];

    #[test]
    fn a_lining_just_behind_a_wall_is_hidden() {
        let o = wall(97.0, 0.0, 400.0);
        assert!(square(92.0, 40.0, 300.0).iter().all(|t| o.hides(t, FRONT)));
    }

    #[test]
    fn what_can_be_seen_is_kept() {
        let o = wall(97.0, 0.0, 400.0);
        let kept = |t: [Tri; 2], n| t.iter().any(|t| !o.hides(t, n));
        assert!(kept(square(97.0, 40.0, 100.0), FRONT), "same plane: a decal's wall");
        assert!(kept(square(98.0, 40.0, 100.0), FRONT), "in front");
        assert!(kept(square(60.0, 40.0, 100.0), FRONT), "a gap a player fits");
        assert!(kept(square(92.0, 350.0, 100.0), FRONT), "sticks out past the edge");
        assert!(kept(square(92.0, 40.0, 100.0), [0.0, -1.0, 0.0]), "faces the other way");
    }
}
