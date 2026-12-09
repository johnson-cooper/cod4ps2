// SPDX-License-Identifier: GPL-3.0-only
//! `rms-survey`: reads a finished map pack and reports where its triangles are, and how many of the world's could be
//! merged without a visible change. Prints numbers only; the pack is not touched.

use crate::pak::PakReader;
use crate::render::{BATCH_STRIDE, INST_STRIDE, MAT_STRIDE, MF_ATEST, MF_BLEND, MF_DECAL, OUT_VERT_STRIDE, PROP_STRIDE};
use crate::simplify::{Mesh, Options, simplify_with};
use std::collections::HashSet;

fn u32_at(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}
fn u16_at(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn f32_at(b: &[u8], o: usize) -> f32 {
    f32::from_bits(u32_at(b, o))
}

fn barycentric(p: [f32; 3], a: [f32; 3], b: [f32; 3], c: [f32; 3]) -> Option<[f32; 3]> {
    let sub = |x: [f32; 3], y: [f32; 3]| [x[0] - y[0], x[1] - y[1], x[2] - y[2]];
    let dot = |x: [f32; 3], y: [f32; 3]| x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
    let (v0, v1, v2) = (sub(b, a), sub(c, a), sub(p, a));
    let (d00, d01, d11, d20, d21) = (dot(v0, v0), dot(v0, v1), dot(v1, v1), dot(v2, v0), dot(v2, v1));
    let den = d00 * d11 - d01 * d01;
    if den.abs() < 1e-9 {
        return None;
    }
    let v = (d11 * d20 - d01 * d21) / den;
    let w = (d00 * d21 - d01 * d20) / den;
    Some([1.0 - v - w, v, w])
}

pub fn run(bytes: &[u8]) -> Result<String, String> {
    let p = PakReader::open(bytes)?;
    let get = |n: &str| p.get(n).ok_or_else(|| format!("missing section {n}"));
    let (info, mats, bats, verts, idx) = (get("rms/info")?, get("rms/materials")?, get("rms/batches")?, get("rms/verts")?, get("rms/indices")?);
    let nb = u32_at(info, 4) as usize;
    let (props, inst) = (p.get("rms/props"), p.get("rms/inst"));
    let n_world = props.filter(|p| !p.is_empty()).map_or(nb, |p| u32_at(p, 0) as usize);
    let mat_flags = |m: usize| u32_at(mats, m * MAT_STRIDE + 4);
    let mat_tw = |m: usize| u16_at(mats, m * MAT_STRIDE + 16) as usize;
    let batch_tris = |i: usize| u32_at(bats, i * BATCH_STRIDE + 44) as usize / 3;

    let mut out = String::new();
    let world: usize = (0..n_world).map(batch_tris).sum();
    let prop_models: usize = (n_world..nb).map(batch_tris).sum();
    // Instances per model, then the triangles all placed props add up to (everything placed, not what a view shows).
    let mut placed = 0usize;
    let mut n_inst = 0usize;
    if let (Some(pr), Some(inst)) = (props, inst) {
        let n_models = pr.len() / PROP_STRIDE;
        let mut count = vec![0usize; n_models];
        for i in 0..inst.len() / INST_STRIDE {
            count[u16_at(inst, i * INST_STRIDE + 30) as usize] += 1;
        }
        n_inst = inst.len() / INST_STRIDE;
        for (m, &c) in count.iter().enumerate() {
            let first = u32_at(pr, m * PROP_STRIDE) as usize;
            let n = u16_at(pr, m * PROP_STRIDE + 4) as usize;
            placed += c * (first..first + n).map(batch_tris).sum::<usize>();
        }
    }
    out += &format!("batches {nb} ({n_world} world), world triangles {world}, prop model triangles {prop_models}, {n_inst} prop instances = {placed} triangles if all were drawn\n");

    // Classes of world triangle by material.
    let (mut opaque, mut atest, mut blend, mut decal) = (0usize, 0usize, 0usize, 0usize);
    for i in 0..n_world {
        let (f, t) = (mat_flags(u16_at(bats, i * BATCH_STRIDE + 42) as usize), batch_tris(i));
        if f & MF_DECAL != 0 {
            decal += t;
        } else if f & MF_BLEND != 0 {
            blend += t;
        } else if f & MF_ATEST != 0 {
            atest += t;
        } else {
            opaque += t;
        }
    }
    out += &format!("world triangles by material: opaque {opaque}, cut-out {atest}, blended {blend}, decal {decal}\n");

    // Merge potential: world batches, collapse while nothing visible changes.
    let limits = [0.01f64, 0.1, 1.0];
    let mut left = vec![0usize; limits.len()];
    let mut doubled = 0usize;
    let mut stuck = 0usize;
    let (mut wv, mut sv, mut bv, mut wt) = (0usize, 0usize, 0usize, 0usize);
    let mut flat_free = 0usize;
    for bi in 0..n_world {
        let o = bi * BATCH_STRIDE;
        let (fv, fi) = (u32_at(bats, o + 32) as usize, u32_at(bats, o + 36) as usize);
        let (nv, m, ni) = (u16_at(bats, o + 40) as usize, u16_at(bats, o + 42) as usize, u32_at(bats, o + 44) as usize);
        let (lo, hi) = ([0, 1, 2].map(|k| f32_at(bats, o + 4 * k)), [0, 1, 2].map(|k| f32_at(bats, o + 12 + 4 * k)));
        let uvs = [f32_at(bats, o + 24), f32_at(bats, o + 28)];
        let tw = mat_tw(m) as f32;
        let col_tol: f32 = std::env::var("SURVEY_COL").ok().and_then(|v| v.parse().ok()).unwrap_or(2.0);
        let keep_border = std::env::var("SURVEY_BORDER").map_or(true, |v| v != "0");
        // Weld vertices that share a position (the pack stores every texture or colour seam as separate vertices) and
        // mark a welded vertex a seam when its copies disagree: those stay.
        let mut weld: std::collections::HashMap<[u16; 3], usize> = std::collections::HashMap::new();
        let mut pos: Vec<[f32; 3]> = Vec::new();
        let mut uv: Vec<[f32; 2]> = Vec::new();
        let mut col: Vec<[f32; 4]> = Vec::new();
        let mut seam: Vec<bool> = Vec::new();
        let mut id_of = Vec::with_capacity(nv);
        for v in 0..nv {
            let b = (fv + v) * OUT_VERT_STRIDE;
            let q = [0, 1, 2].map(|k| u16_at(verts, b + 2 * k));
            let p = [0, 1, 2].map(|k| lo[k] + f32::from(q[k]) / 65535.0 * (hi[k] - lo[k]));
            let t = [0, 1].map(|k| f32::from(i16::from_le_bytes([verts[b + 6 + 2 * k], verts[b + 7 + 2 * k]])) * uvs[k]);
            let c = [0, 1, 2, 3].map(|k| f32::from(verts[b + 10 + k]));
            let id = *weld.entry(q).or_insert_with(|| {
                pos.push(p);
                uv.push(t);
                col.push(c);
                seam.push(false);
                pos.len() - 1
            });
            if (0..2).any(|k| (t[k] - uv[id][k]).abs() * tw > 0.25) || (0..4).any(|k| (c[k] - col[id][k]).abs() > col_tol) {
                seam[id] = true;
            }
            id_of.push(id);
        }
        let tris: Vec<[usize; 3]> = (0..ni / 3)
            .map(|t| [0, 1, 2].map(|k| id_of[u16_at(idx, 2 * (fi + 3 * t + k)) as usize]))
            .filter(|t| t[0] != t[1] && t[1] != t[2] && t[0] != t[2])
            .collect();
        let key = |t: &[usize; 3]| {
            let mut s = *t;
            s.sort_unstable();
            s
        };
        let mut seen: HashSet<[usize; 3]> = HashSet::new();
        let before = tris.len();
        let tris: Vec<[usize; 3]> = tris.into_iter().filter(|t| seen.insert(key(t))).collect();
        let pairs = before - tris.len();
        doubled += pairs * 2;
        {
            let mut ec: std::collections::HashMap<(usize, usize), u32> = std::collections::HashMap::new();
            for t in &tris {
                for k in 0..3 {
                    let (a, b) = (t[k], t[(k + 1) % 3]);
                    *ec.entry((a.min(b), a.max(b))).or_default() += 1;
                }
            }
            let mut border = vec![false; pos.len()];
            for (&(a, b), &c) in &ec {
                if c == 1 {
                    border[a] = true;
                    border[b] = true;
                }
            }
            wv += pos.len();
            wt += tris.len();
            sv += seam.iter().filter(|&&x| x).count();
            bv += border.iter().zip(&seam).filter(|(b, s)| **b || **s).count();
            flat_free += border.iter().zip(&seam).filter(|(b, s)| !**b && !**s).count();
        }
        let scale = (ni / 3) as f64 / tris.len().max(1) as f64; // the facing-both-ways copies merge like the originals
        let mesh = Mesh { frames: vec![pos.clone()], uv: uv.clone(), group: vec![0; tris.len()], tris };
        let ok = |a: usize, b: usize, x: usize, y: usize| {
            if seam[a] || seam[b] {
                return false;
            }
            let Some(l) = barycentric(pos[a], pos[b], pos[x], pos[y]) else { return false };
            let mix = |f: &dyn Fn(usize) -> f32| l[0] * f(b) + l[1] * f(x) + l[2] * f(y);
            if tw > 0.0 {
                for k in 0..2 {
                    if (mix(&|v| uv[v][k]) - uv[a][k]).abs() * tw > 0.25 {
                        return false;
                    }
                }
            }
            (0..4).all(|k| (mix(&|v| col[v][k]) - col[a][k]).abs() <= col_tol)
        };
        for (i, &limit) in limits.iter().enumerate() {
            if mesh.tris.len() < 4 {
                left[i] += ni / 3;
                continue;
            }
            let opt = Options { max_cost: limit, penalty: 0.0, pin_extremes: false, keep_border, tri_ok: &ok };
            let (s, _) = simplify_with(&mesh, 0, &opt);
            left[i] += (s.tris.len() as f64 * scale).round() as usize;
        }
        if pairs > 0 {
            stuck += mesh.tris.len();
        }
    }
    out += &format!("world triangles stored facing both ways: about {doubled}; in batches that hold them: {stuck}\n");
    out += &format!("welded vertices {wv} in {wt} triangles; seam vertices {sv}; on a border or a seam {bv}; free to remove {flat_free}
");
    for (limit, l) in limits.iter().zip(&left) {
        out += &format!("merge with squared position error under {limit}: {world} -> {l} triangles ({:.1}% fewer)\n", 100.0 * (world - l) as f64 / world as f64);
    }
    Ok(out)
}
