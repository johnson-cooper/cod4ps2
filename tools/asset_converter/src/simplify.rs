// SPDX-License-Identifier: GPL-3.0-only
//! Edge-collapse mesh simplification for the animated player bodies.
//!
//! One mesh, many poses: every pose (frame) of the body shares one triangle list, so a collapse has to be one the
//! whole animation survives. The cost of merging vertex `a` into vertex `b` is the quadric error of `b`'s position
//! summed over all frames, and `b` keeps its own texture coordinates. Vertices are only ever removed, never moved, so
//! the surviving vertices keep their exact positions in every frame.
//!
//! Safeguards, each of which has cost a visible artefact elsewhere: no collapse that makes a triangle face the other
//! way (checked in every frame) or turns its texture mapping inside out; no collapse that would make the mesh
//! non-manifold (link condition); open edges (texture seams, material borders) only collapse along themselves, and
//! with a penalty, so the silhouette and the seams stay where they are.

use std::cmp::Ordering;
use std::collections::{BinaryHeap, HashMap, HashSet};

/// A mesh with `frames[f][v]` positions and per-vertex texture coordinates. Triangles carry a group (material).
pub struct Mesh {
    pub frames: Vec<Vec<[f32; 3]>>,
    pub uv: Vec<[f32; 2]>,
    pub tris: Vec<[usize; 3]>,
    pub group: Vec<usize>,
}

/// Extra controls: where to stop, how much the border and texture-slide terms weigh, and a veto per changed triangle.
pub struct Options<'a> {
    /// Stop when the cheapest collapse costs more than this (average squared distance over the poses, area weighted).
    pub max_cost: f64,
    /// Weight of the border and texture-slide penalties (1 for the players; 0 when `tri_ok` judges attributes).
    pub penalty: f64,
    /// Keep the vertices that reach furthest in each pose (the players); a world batch has no such need.
    pub pin_extremes: bool,
    /// Never remove a vertex on an open edge, so outlines (openings, texture and material borders) cannot move.
    pub keep_border: bool,
    /// Called for each triangle that changes when `a` is merged into `b`: (a, b, x, y) is triangle (a, x, y) becoming (b, x, y).
    pub tri_ok: &'a dyn Fn(usize, usize, usize, usize) -> bool,
}

impl Options<'_> {
    pub fn players() -> Options<'static> {
        Options { max_cost: f64::INFINITY, penalty: 1.0, pin_extremes: true, keep_border: false, tri_ok: &|_, _, _, _| true }
    }
}

/// Symmetric 4x4 quadric of squared plane distances: xx xy xz xw yy yz yw zz zw ww.
type Quadric = [f64; 10];

fn plane_quadric(p: [[f32; 3]; 3]) -> Quadric {
    let d = |a: usize, b: usize| [0, 1, 2].map(|k| f64::from(p[a][k]) - f64::from(p[b][k]));
    let (u, v) = (d(1, 0), d(2, 0));
    let n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
    let area2 = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt();
    if area2 < 1e-12 {
        return [0.0; 10];
    }
    let n = n.map(|c| c / area2);
    let dist = -(n[0] * f64::from(p[0][0]) + n[1] * f64::from(p[0][1]) + n[2] * f64::from(p[0][2]));
    let w = area2 * 0.5; // area weighted, so a sliver cannot decide
    let (a, b, c) = (n[0], n[1], n[2]);
    [a * a, a * b, a * c, a * dist, b * b, b * c, b * dist, c * c, c * dist, dist * dist].map(|x| x * w)
}

fn add(q: &mut Quadric, o: &Quadric) {
    for i in 0..10 {
        q[i] += o[i];
    }
}

fn eval(q: &Quadric, p: [f32; 3]) -> f64 {
    let (x, y, z) = (f64::from(p[0]), f64::from(p[1]), f64::from(p[2]));
    x * x * q[0] + 2.0 * x * y * q[1] + 2.0 * x * z * q[2] + 2.0 * x * q[3] + y * y * q[4] + 2.0 * y * z * q[5] + 2.0 * y * q[6] + z * z * q[7] + 2.0 * z * q[8] + q[9]
}

#[derive(PartialEq)]
struct Cand {
    cost: f64,
    a: usize,
    b: usize,
    ver: (u32, u32),
}
impl Eq for Cand {}
impl PartialOrd for Cand {
    fn partial_cmp(&self, o: &Self) -> Option<Ordering> {
        Some(self.cmp(o))
    }
}
impl Ord for Cand {
    fn cmp(&self, o: &Self) -> Ordering {
        o.cost.partial_cmp(&self.cost).unwrap_or(Ordering::Equal).then(o.a.cmp(&self.a)).then(o.b.cmp(&self.b)) // min-heap
    }
}

struct State<'a> {
    m: &'a Mesh,
    q: Vec<Vec<Quadric>>, // [vertex][frame]
    alive_tri: Vec<bool>,
    tris: Vec<[usize; 3]>,
    of: Vec<HashSet<usize>>, // triangles of each vertex
    ver: Vec<u32>,
    dead: Vec<bool>,
    pinned: Vec<bool>,
    opt: &'a Options<'a>,
}

fn normal(p: [[f32; 3]; 3]) -> [f32; 3] {
    let u = [0, 1, 2].map(|k| p[1][k] - p[0][k]);
    let v = [0, 1, 2].map(|k| p[2][k] - p[0][k]);
    [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]]
}

fn dot(a: [f32; 3], b: [f32; 3]) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

impl State<'_> {
    fn neighbours(&self, v: usize) -> HashSet<usize> {
        let mut s = HashSet::new();
        for &t in &self.of[v] {
            for &w in &self.tris[t] {
                if w != v {
                    s.insert(w);
                }
            }
        }
        s
    }

    /// Triangles that contain both ends of the edge.
    fn shared(&self, a: usize, b: usize) -> Vec<usize> {
        self.of[a].iter().copied().filter(|t| self.of[b].contains(t)).collect()
    }

    fn open_edge(&self, a: usize, b: usize) -> bool {
        self.shared(a, b).len() == 1
    }

    fn on_border(&self, v: usize) -> bool {
        self.neighbours(v).iter().any(|&w| self.open_edge(v, w))
    }

    /// Whether merging `a` into `b` is allowed, and what it costs.
    fn cost(&self, a: usize, b: usize) -> Option<f64> {
        if self.pinned[a] {
            return None;
        }
        let sh = self.shared(a, b);
        if sh.is_empty() || sh.len() > 2 {
            return None;
        }
        let border_edge = sh.len() == 1;
        if self.opt.keep_border && (border_edge || self.on_border(a)) {
            return None;
        }
        if !border_edge && self.on_border(a) {
            return None; // a border vertex only moves along the border
        }
        // Link condition: the only neighbours a and b have in common are the far corners of the shared triangles.
        let (na, nb) = (self.neighbours(a), self.neighbours(b));
        let far: HashSet<usize> = sh.iter().flat_map(|&t| self.tris[t]).filter(|&w| w != a && w != b).collect();
        if na.intersection(&nb).any(|w| !far.contains(w)) {
            return None;
        }
        // A closed fan needs more than three triangles left around the vertex that stays.
        if !border_edge && self.of[b].len() + self.of[a].len() - 2 * sh.len() < 3 {
            return None;
        }
        // No flipped or collapsed triangle in any frame, and the texture mapping keeps its orientation.
        for &t in &self.of[a] {
            if sh.contains(&t) {
                continue;
            }
            let old = self.tris[t];
            let new = old.map(|w| if w == a { b } else { w });
            let [x, y] = {
                let o: Vec<usize> = old.iter().copied().filter(|&w| w != a).collect();
                [o[0], o[1]]
            };
            if !(self.opt.tri_ok)(a, b, x, y) {
                return None;
            }
            let (uo, un) = (self.uv_area(old), self.uv_area(new));
            if un.abs() < 1e-9 || uo * un < 0.0 {
                return None;
            }
            for f in &self.m.frames {
                let po = old.map(|w| f[w]);
                let pn = new.map(|w| f[w]);
                let (no, nn) = (normal(po), normal(pn));
                let lo = dot(no, no).sqrt();
                let ln = dot(nn, nn).sqrt();
                if ln < 1e-6 * lo.max(1e-6) || dot(no, nn) < 0.2 * lo * ln {
                    return None;
                }
            }
        }
        let mut cost = 0.0;
        for (f, frame) in self.m.frames.iter().enumerate() {
            let mut qq = self.q[a][f];
            add(&mut qq, &self.q[b][f]);
            cost += eval(&qq, frame[b]);
        }
        let len2: f64 = (self.m.frames[0][a].iter().zip(&self.m.frames[0][b])).map(|(x, y)| f64::from(x - y).powi(2)).sum();
        if border_edge {
            cost += 4.0 * len2 * self.opt.penalty; // seams and material borders are the last to go
        }
        // Texture: the removed vertex's texels slide towards b's; discourage large slides over small edges.
        let duv = (self.m.uv[a][0] - self.m.uv[b][0]).abs() + (self.m.uv[a][1] - self.m.uv[b][1]).abs();
        cost += f64::from(duv) * len2.sqrt() * 0.5 * self.opt.penalty;
        Some(cost / (self.m.frames.len() as f64))
    }

    fn uv_area(&self, t: [usize; 3]) -> f32 {
        let (p, q, r) = (self.m.uv[t[0]], self.m.uv[t[1]], self.m.uv[t[2]]);
        (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0])
    }
}

/// Collapses edges, cheapest first, until at most `target` triangles remain (or none can be collapsed).
/// Returns the new mesh with the unused vertices removed, and the old index of every vertex kept.
pub fn simplify(m: &Mesh, target: usize) -> (Mesh, Vec<usize>) {
    simplify_with(m, target, &Options::players())
}

pub fn simplify_with<'a>(m: &'a Mesh, target: usize, opt: &'a Options<'a>) -> (Mesh, Vec<usize>) {
    let nv = m.uv.len();
    let nf = m.frames.len();
    let mut st = State {
        m,
        q: vec![vec![[0.0; 10]; nf]; nv],
        alive_tri: vec![true; m.tris.len()],
        tris: m.tris.clone(),
        of: vec![HashSet::new(); nv],
        ver: vec![0; nv],
        dead: vec![false; nv],
        pinned: vec![false; nv],
        opt,
    };
    // The vertices that reach furthest along each axis in each pose (head top, rifle tip, boots) stay, so the body
    // does not shrink.
    for frame in m.frames.iter().filter(|_| opt.pin_extremes) {
        for k in 0..3 {
            let lo = (0..nv).min_by(|&x, &y| frame[x][k].total_cmp(&frame[y][k]));
            let hi = (0..nv).max_by(|&x, &y| frame[x][k].total_cmp(&frame[y][k]));
            for v in [lo, hi].into_iter().flatten() {
                st.pinned[v] = true;
            }
        }
    }
    for (t, tri) in m.tris.iter().enumerate() {
        for &v in tri {
            st.of[v].insert(t);
        }
        for (f, frame) in m.frames.iter().enumerate() {
            let q = plane_quadric(tri.map(|w| frame[w]));
            for &v in tri {
                add(&mut st.q[v][f], &q);
            }
        }
    }
    let mut heap = BinaryHeap::new();
    let push = |st: &State, heap: &mut BinaryHeap<Cand>, a: usize, b: usize| {
        if let Some(cost) = st.cost(a, b) {
            heap.push(Cand { cost, a, b, ver: (st.ver[a], st.ver[b]) });
        }
    };
    for v in 0..nv {
        for w in st.neighbours(v) {
            push(&st, &mut heap, v, w);
        }
    }
    let mut live = m.tris.len();
    while live > target {
        let Some(c) = heap.pop() else { break };
        if c.cost > opt.max_cost {
            break;
        }
        if st.dead[c.a] || st.dead[c.b] || st.ver[c.a] != c.ver.0 || st.ver[c.b] != c.ver.1 {
            continue;
        }
        let Some(fresh) = st.cost(c.a, c.b) else { continue };
        if (fresh - c.cost).abs() > 1e-9 * (1.0 + c.cost.abs()) {
            heap.push(Cand { cost: fresh, ..c }); // the neighbourhood changed under it
            continue;
        }
        let (a, b) = (c.a, c.b);
        for t in st.shared(a, b) {
            st.alive_tri[t] = false;
            live -= 1;
            for w in st.tris[t] {
                st.of[w].remove(&t);
            }
        }
        let moved: Vec<usize> = st.of[a].iter().copied().collect();
        for t in moved {
            for w in &mut st.tris[t] {
                if *w == a {
                    *w = b;
                }
            }
            st.of[b].insert(t);
        }
        st.of[a].clear();
        st.dead[a] = true;
        let qa = st.q[a].clone();
        for (f, q) in qa.iter().enumerate() {
            add(&mut st.q[b][f], q);
        }
        st.ver[b] += 1;
        let around = st.neighbours(b);
        for &n in &around {
            st.ver[n] += 1;
        }
        for &n in &around {
            push(&st, &mut heap, n, b);
            push(&st, &mut heap, b, n);
            for w in st.neighbours(n) {
                push(&st, &mut heap, n, w);
            }
        }
    }

    // Compact.
    let mut keep = Vec::new();
    let mut map = vec![usize::MAX; nv];
    for t in 0..st.tris.len() {
        if !st.alive_tri[t] {
            continue;
        }
        for &w in &st.tris[t] {
            if map[w] == usize::MAX {
                map[w] = keep.len();
                keep.push(w);
            }
        }
    }
    let mut order: Vec<usize> = (0..keep.len()).collect();
    order.sort_by_key(|&i| keep[i]); // keep the original vertex order
    let mut rank = vec![0; keep.len()];
    for (r, &i) in order.iter().enumerate() {
        rank[i] = r;
    }
    let keep_sorted: Vec<usize> = order.iter().map(|&i| keep[i]).collect();
    let mut out = Mesh {
        frames: m.frames.iter().map(|f| keep_sorted.iter().map(|&v| f[v]).collect()).collect(),
        uv: keep_sorted.iter().map(|&v| m.uv[v]).collect(),
        tris: Vec::new(),
        group: Vec::new(),
    };
    for t in 0..st.tris.len() {
        if st.alive_tri[t] {
            out.tris.push(st.tris[t].map(|w| rank[map[w]]));
            out.group.push(m.group[t]);
        }
    }
    (out, keep_sorted)
}

/// Number of vertices shared by no triangle, and of triangles with a repeated vertex or a doubled edge: a sanity check.
pub fn defects(m: &Mesh) -> usize {
    let mut bad = 0;
    let mut edges: HashMap<(usize, usize), usize> = HashMap::new();
    for t in &m.tris {
        if t[0] == t[1] || t[1] == t[2] || t[0] == t[2] {
            bad += 1;
        }
        for k in 0..3 {
            *edges.entry((t[k], t[(k + 1) % 3])).or_default() += 1;
        }
    }
    bad + edges.values().filter(|&&c| c > 1).count()
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A bumpy n x n grid, in three poses that bend it differently.
    fn grid(n: usize) -> Mesh {
        let mut m = Mesh { frames: vec![Vec::new(); 3], uv: Vec::new(), tris: Vec::new(), group: Vec::new() };
        for y in 0..=n {
            for x in 0..=n {
                let (fx, fy) = (x as f32, y as f32);
                for (f, frame) in m.frames.iter_mut().enumerate() {
                    let bend = f as f32 * 0.3;
                    frame.push([fx, fy, ((fx * 0.5).sin() * (fy * 0.4).cos() + bend * fx * 0.1) * 2.0]);
                }
                m.uv.push([fx / n as f32, fy / n as f32]);
            }
        }
        let at = |x: usize, y: usize| y * (n + 1) + x;
        for y in 0..n {
            for x in 0..n {
                m.tris.push([at(x, y), at(x + 1, y), at(x + 1, y + 1)]);
                m.tris.push([at(x, y), at(x + 1, y + 1), at(x, y + 1)]);
                m.group.extend([0, 0]);
            }
        }
        m
    }

    #[test]
    fn reaches_the_target_without_damage() {
        let m = grid(16);
        let (s, keep) = simplify(&m, 200);
        assert!(s.tris.len() <= 200 && s.tris.len() > 150, "{}", s.tris.len());
        assert_eq!(defects(&s), 0);
        assert_eq!(s.frames.len(), 3);
        assert_eq!(s.frames[1].len(), keep.len());
        // Survivors keep their exact positions in every pose.
        for (i, &old) in keep.iter().enumerate() {
            for f in 0..3 {
                assert_eq!(s.frames[f][i], m.frames[f][old]);
            }
        }
        // Every triangle still faces the way it did (the grid faces +z in the first pose).
        for t in &s.tris {
            assert!(normal(t.map(|w| s.frames[0][w]))[2] > 0.0);
        }
        // The vertices that reach furthest in a pose stay.
        for k in 0..3 {
            let hi = (0..m.uv.len()).max_by(|&x, &y| m.frames[0][x][k].total_cmp(&m.frames[0][y][k])).unwrap();
            assert!(keep.contains(&hi), "extreme {k}");
        }
    }

    #[test]
    fn leaves_a_small_mesh_alone_when_it_is_under_target() {
        let m = grid(2);
        let (s, _) = simplify(&m, 100);
        assert_eq!(s.tris.len(), m.tris.len());
    }
}
