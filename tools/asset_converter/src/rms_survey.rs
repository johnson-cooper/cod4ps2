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
    let limits: Vec<f64> = std::env::var("SURVEY_LIMITS").ok().map(|v| v.split(',').filter_map(|x| x.trim().parse().ok()).collect()).filter(|v: &Vec<f64>| !v.is_empty()).unwrap_or_else(|| vec![0.01, 0.1, 1.0]);
    let uv_tol: f32 = std::env::var("SURVEY_UV").ok().and_then(|v| v.parse().ok()).unwrap_or(0.25);
    // Per world batch, for the distance report below: triangles left at each limit, box, whether it is plain opaque, bytes.
    let mut per_batch: Vec<Vec<usize>> = vec![vec![0; limits.len()]; n_world];
    let mut b_lo = vec![[0f32; 3]; n_world];
    let mut b_hi = vec![[0f32; 3]; n_world];
    let mut b_full = vec![0usize; n_world];
    let mut b_opaque = vec![false; n_world];
    let mut b_bytes = vec![0usize; n_world];
    let (mut rec_total, mut rec_distinct, mut idx_total) = (0usize, 0usize, 0usize);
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
        b_lo[bi] = lo;
        b_hi[bi] = hi;
        b_full[bi] = ni / 3;
        b_opaque[bi] = mat_flags(m) & (MF_DECAL | MF_BLEND | MF_ATEST) == 0;
        b_bytes[bi] = nv * OUT_VERT_STRIDE + ni * 2;
        {
            let mut seen_rec: HashSet<&[u8]> = HashSet::new();
            let mut referenced: HashSet<u16> = HashSet::new();
            for k in 0..ni {
                referenced.insert(u16_at(idx, 2 * (fi + k)));
            }
            for &vi in &referenced {
                seen_rec.insert(&verts[(fv + vi as usize) * OUT_VERT_STRIDE..][..OUT_VERT_STRIDE]);
            }
            rec_total += referenced.len();
            rec_distinct += seen_rec.len();
            idx_total += ni;
        }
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
            if (0..2).any(|k| (t[k] - uv[id][k]).abs() * tw > uv_tol) || (0..4).any(|k| (c[k] - col[id][k]).abs() > col_tol) {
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
                    if (mix(&|v| uv[v][k]) - uv[a][k]).abs() * tw > uv_tol {
                        return false;
                    }
                }
            }
            (0..4).all(|k| (mix(&|v| col[v][k]) - col[a][k]).abs() <= col_tol)
        };
        for (i, &limit) in limits.iter().enumerate() {
            if mesh.tris.len() < 4 {
                left[i] += ni / 3;
                per_batch[bi][i] = ni / 3;
                continue;
            }
            let opt = Options { max_cost: limit, penalty: std::env::var("SURVEY_PENALTY").ok().and_then(|v| v.parse().ok()).unwrap_or(0.0), pin_extremes: false, keep_border, tri_ok: &ok };
            let (s, _) = simplify_with(&mesh, 0, &opt);
            let n_left = ((s.tris.len() as f64 * scale).round() as usize).min(ni / 3);
            left[i] += n_left;
            per_batch[bi][i] = n_left;
        }
        if pairs > 0 {
            stuck += mesh.tris.len();
        }
    }
    out += &format!("vertex records the world batches use: {rec_total}, distinct {rec_distinct} ({} identical copies a strip cannot share); {idx_total} indices, {:.2} records per triangle\n", rec_total - rec_distinct, rec_total as f64 / (idx_total as f64 / 3.0));
    out += &format!("world triangles stored facing both ways: about {doubled}; in batches that hold them: {stuck}\n");
    out += &format!("welded vertices {wv} in {wt} triangles; seam vertices {sv}; on a border or a seam {bv}; free to remove {flat_free}
");
    for (limit, l) in limits.iter().zip(&left) {
        out += &format!("merge with squared position error under {limit}: {world} -> {l} triangles ({:.1}% fewer)\n", 100.0 * (world - l) as f64 / world as f64);
    }
    if let Some(v) = p.get("rms/vis").filter(|v| v.len() >= 28) {
        out += &distance_report(v, n_world, &limits, &per_batch, &b_lo, &b_hi, &b_full, &b_opaque, &b_bytes);
        out += &texture_report(v, n_world, mats, bats, props, inst);
    }
    Ok(out)
}

/// For every cell of the occlusion grid: how many world triangles are visible from it, and how many of those lie in batches
/// farther than D from the eye. A far level (the same batches simplified at one of the limits, used beyond D) would draw
/// `per_batch` triangles for them. The eye is the cell centre at the middle of the sampled heights; the distance is to the
/// nearest point of the batch box. Whole batches switch, as a runtime would.
#[allow(clippy::too_many_arguments)]
fn distance_report(v: &[u8], n_world: usize, limits: &[f64], per_batch: &[Vec<usize>], b_lo: &[[f32; 3]], b_hi: &[[f32; 3]], b_full: &[usize], b_opaque: &[bool], b_bytes: &[usize]) -> String {
    let (n_items, n_rows) = (u32_at(v, 4) as usize, u32_at(v, 8) as usize);
    let (ox, oy, cell, nx, ny) = (f32_at(v, 12), f32_at(v, 16), f32_at(v, 20), u16_at(v, 24) as usize, u16_at(v, 26) as usize);
    let rows_at = 28 + (nx * ny * 6).div_ceil(4) * 4;
    let row_bytes = n_items.div_ceil(8);
    if v.len() != rows_at + n_rows * row_bytes {
        return "distance report: rms/vis has an unexpected size\n".into();
    }
    let fars: Vec<f32> = std::env::var("SURVEY_FAR").ok().map(|s| s.split(',').filter_map(|x| x.trim().parse().ok()).collect()).filter(|v: &Vec<f32>| !v.is_empty()).unwrap_or_else(|| vec![800.0, 1200.0, 1600.0, 2400.0]);
    struct Cell {
        total: usize,
        beyond: Vec<usize>,           // per far distance: visible triangles in batches beyond it
        kept: Vec<Vec<[usize; 2]>>,   // [far][limit] -> [all batches, opaque only] triangles saved by the far level
    }
    let mut cells: Vec<Cell> = Vec::new();
    for c in 0..nx * ny {
        let row = u16_at(v, 28 + 6 * c);
        if row == 0xFFFF {
            continue;
        }
        let (zlo, zhi) = (i16::from_le_bytes([v[28 + 6 * c + 2], v[28 + 6 * c + 3]]), i16::from_le_bytes([v[28 + 6 * c + 4], v[28 + 6 * c + 5]]));
        let eye = [ox + ((c % nx) as f32 + 0.5) * cell, oy + ((c / nx) as f32 + 0.5) * cell, (f32::from(zlo) + f32::from(zhi)) * 0.5];
        let bits = &v[rows_at + row as usize * row_bytes..][..row_bytes];
        let mut cc = Cell { total: 0, beyond: vec![0; fars.len()], kept: vec![vec![[0, 0]; limits.len()]; fars.len()] };
        for b in 0..n_world.min(n_items) {
            if bits[b / 8] >> (b % 8) & 1 == 0 {
                continue;
            }
            cc.total += b_full[b];
            let d2: f32 = (0..3).map(|k| (b_lo[b][k] - eye[k]).max(eye[k] - b_hi[b][k]).max(0.0).powi(2)).sum();
            let d = d2.sqrt();
            for (fi, &far) in fars.iter().enumerate() {
                if d > far {
                    cc.beyond[fi] += b_full[b];
                    for li in 0..limits.len() {
                        let saved = b_full[b] - per_batch[b][li].min(b_full[b]);
                        cc.kept[fi][li][0] += saved;
                        if b_opaque[b] {
                            cc.kept[fi][li][1] += saved;
                        }
                    }
                }
            }
        }
        cells.push(cc);
    }
    let mut out = String::new();
    if cells.is_empty() {
        return "distance report: no cell has visibility data\n".into();
    }
    let n = cells.len();
    let pct = |sorted: &mut Vec<usize>, q: f64| -> usize {
        sorted.sort_unstable();
        sorted[((sorted.len() - 1) as f64 * q).round() as usize]
    };
    let mut totals: Vec<usize> = cells.iter().map(|c| c.total).collect();
    let mean_total = totals.iter().sum::<usize>() as f64 / n as f64;
    out += &format!("distance report: {n} cells with data (cell {cell} units), world triangles visible per cell: mean {mean_total:.0}, median {}, 90th percentile {}, max {}\n", pct(&mut totals, 0.5), pct(&mut totals, 0.9), pct(&mut totals, 1.0));
    for (fi, &far) in fars.iter().enumerate() {
        let mut beyond: Vec<usize> = cells.iter().map(|c| c.beyond[fi]).collect();
        let mean_b = beyond.iter().sum::<usize>() as f64 / n as f64;
        out += &format!("  beyond {far:.0} units ({:.0} m): mean {mean_b:.0} of the visible triangles ({:.1}%), 90th percentile {}\n", far * 0.0254, 100.0 * mean_b / mean_total, pct(&mut beyond, 0.9));
        for (li, &limit) in limits.iter().enumerate() {
            let (mut all, mut opq): (Vec<usize>, Vec<usize>) = (cells.iter().map(|c| c.kept[fi][li][0]).collect(), cells.iter().map(|c| c.kept[fi][li][1]).collect());
            let (ma, mo) = (all.iter().sum::<usize>() as f64 / n as f64, opq.iter().sum::<usize>() as f64 / n as f64);
            // 90th percentile of the triangles left per cell is what the slowest views would draw.
            let left90 = {
                let mut l: Vec<usize> = cells.iter().map(|c| c.total - c.kept[fi][li][0]).collect();
                pct(&mut l, 0.9)
            };
            let _ = (pct(&mut all, 0.5), pct(&mut opq, 0.5));
            out += &format!("    far level at squared error {limit}: saves {ma:.0} triangles a view on average ({:.1}% of {mean_total:.0}), opaque batches only {mo:.0} ({:.1}%); 90th percentile view {} -> {left90}\n", 100.0 * ma / mean_total, 100.0 * mo / mean_total, pct(&mut totals.clone(), 0.9));
        }
    }
    let world_bytes: usize = b_bytes.iter().sum();
    for (li, &limit) in limits.iter().enumerate() {
        let extra: f64 = (0..n_world).map(|b| b_bytes[b] as f64 * per_batch[b][li] as f64 / b_full[b].max(1) as f64).sum();
        out += &format!("far level at squared error {limit} stored beside the full one: about {:.0} KiB extra on {:.0} KiB of world geometry ({:.0}%; vertices assumed to shrink with the triangles)\n", extra / 1024.0, world_bytes as f64 / 1024.0, 100.0 * extra / world_bytes.max(1) as f64);
    }
    out
}

/// Texture working set per occlusion cell: the materials of the visible world batches and visible prop placements, with the
/// bytes a resident copy takes (PSMT8 base and up to three mip levels, plus the 1 KiB palette; page rounding ignored), against
/// the room the PS2 has for world textures (`SURVEY_POOL` KiB, default 2127: what the heavy maps use today). A cache that
/// kept only the textures a view needs would give every one of them its full resolution if this fits.
fn texture_report(v: &[u8], n_world: usize, mats: &[u8], bats: &[u8], props: Option<&[u8]>, inst: Option<&[u8]>) -> String {
    let n_mats = mats.len() / MAT_STRIDE;
    let size_of = |m: usize| -> usize {
        let (w, h) = (u16_at(mats, m * MAT_STRIDE + 16) as usize, u16_at(mats, m * MAT_STRIDE + 18) as usize);
        if w == 0 || h == 0 {
            return 0;
        }
        let mut total = w * h + 1024;
        let mut k = 0;
        while k < 3 && (w >> (k + 1)) >= 16 && (h >> (k + 1)) >= 16 {
            k += 1;
            total += (w >> k) * (h >> k);
        }
        total
    };
    let sizes: Vec<usize> = (0..n_mats).map(size_of).collect();
    let (n_items, n_rows) = (u32_at(v, 4) as usize, u32_at(v, 8) as usize);
    let (nx, ny) = (u16_at(v, 24) as usize, u16_at(v, 26) as usize);
    let rows_at = 28 + (nx * ny * 6).div_ceil(4) * 4;
    let row_bytes = n_items.div_ceil(8);
    if v.len() != rows_at + n_rows * row_bytes {
        return String::new();
    }
    let pool: usize = std::env::var("SURVEY_POOL").ok().and_then(|x| x.parse().ok()).unwrap_or(2127) * 1024;
    let batch_mat = |b: usize| u16_at(bats, b * BATCH_STRIDE + 42) as usize;
    let total_all: usize = sizes.iter().sum();
    let mut per_cell: Vec<(usize, usize)> = Vec::new();   // (bytes, materials)
    let mut cache: std::collections::HashMap<u16, (usize, usize)> = std::collections::HashMap::new();
    for c in 0..nx * ny {
        let row = u16_at(v, 28 + 6 * c);
        if row == 0xFFFF {
            continue;
        }
        if let Some(&r) = cache.get(&row) {
            per_cell.push(r);
            continue;
        }
        let bits = &v[rows_at + row as usize * row_bytes..][..row_bytes];
        let mut used = vec![false; n_mats];
        for item in 0..n_items {
            if bits[item / 8] >> (item % 8) & 1 == 0 {
                continue;
            }
            if item < n_world {
                used[batch_mat(item)] = true;
            } else if let (Some(pr), Some(inst)) = (props, inst) {
                let i = item - n_world;
                if (i + 1) * INST_STRIDE <= inst.len() {
                    let m = u16_at(inst, i * INST_STRIDE + 30) as usize;
                    if (m + 1) * PROP_STRIDE <= pr.len() {
                        let (first, n) = (u32_at(pr, m * PROP_STRIDE) as usize, u16_at(pr, m * PROP_STRIDE + 4) as usize);
                        for b in first..first + n {
                            used[batch_mat(b)] = true;
                        }
                    }
                }
            }
        }
        let r = (0..n_mats).filter(|&m| used[m]).fold((0usize, 0usize), |(by, n), m| (by + sizes[m], n + usize::from(sizes[m] > 0)));
        cache.insert(row, r);
        per_cell.push(r);
    }
    if per_cell.is_empty() {
        return String::new();
    }
    let mut by: Vec<usize> = per_cell.iter().map(|x| x.0).collect();
    by.sort_unstable();
    let q = |f: f64| by[((by.len() - 1) as f64 * f).round() as usize] / 1024;
    let fit = by.iter().filter(|&&b| b <= pool).count();
    let n_tex = sizes.iter().filter(|&&s| s > 0).count();
    let mean_mats = per_cell.iter().map(|x| x.1).sum::<usize>() as f64 / per_cell.len() as f64;
    format!(
        "texture working set: {n_tex} textures, {} KiB in all; visible from a cell (world and props, every direction): {mean_mats:.0} textures, median {} KiB, 90th percentile {} KiB, max {} KiB; {fit} of {} cells fit in {} KiB\n",
        total_all / 1024, q(0.5), q(0.9), q(1.0), by.len(), pool / 1024
    )
}
