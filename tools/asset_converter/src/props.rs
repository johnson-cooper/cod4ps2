// SPDX-License-Identifier: GPL-3.0-only
//! A map's props (barrels, wrecked cars, crates, trees ...): one mesh per model and a list of placements, so that a
//! model placed a hundred times is stored once. Only models with collision are taken (what bullets can hit), from two
//! sources: the world's static models, and the destructible or animated ones among the map's script models (drawn in
//! their undamaged state). Grass, bushes, backdrop facades and the loose client-side clutter, which nothing collides
//! with, are left out.

use crate::viewmodel::half;
use assets::zone::clipmap::Clipmap;
use assets::zone::gfxworld::GfxWorld;
use assets::zone::xmodel::XModel;
use assets::zone::{Asset, Consumer, Zone};
use std::collections::{BTreeMap, HashMap};
use std::path::Path;
use std::sync::Arc;

/// Packed model vertex: position, binormal sign, colour, packed uv, packed normal, packed tangent.
const VERTEX: usize = 32;
/// Props with a smaller bounding radius (world units) are left out: bottles, fruit, pebbles.
const MIN_RADIUS: f32 = 18.0;
/// Triangles over all stored models together (what costs PS2 memory); COD4PS2_PROP_TRIS overrides it.
const TOTAL_TRIS: usize = 22_000;
/// Convoy's world nearly fills the PS2's map memory on its own: with the full budget its VU1 streams did not fit.
const CONVOY_TRIS: usize = 11_000;
const MIN_MODEL_TRIS: usize = 40;
const MIN_VEHICLE_TRIS: usize = 600;
const MAX_MODEL_TRIS: usize = 1100;

pub struct Surf {
    pub material: String,
    pub sort_key: u8,
    pub state: Option<u32>,
    pub image: Option<String>,
    /// position, uv, normal
    pub verts: Vec<([f32; 3], [f32; 2], [f32; 3])>,
    pub tris: Vec<[u16; 3]>,
}

pub struct Model {
    pub surfs: Vec<Surf>,
    pub centre: [f32; 3],
    pub radius: f32,
}

pub struct Instance {
    pub model: usize,
    pub origin: [f32; 3],
    /// World images of the model's x, y and z unit axes (rotation times scale).
    pub axis: [[f32; 3]; 3],
}

#[derive(Default)]
pub struct Props {
    pub models: Vec<Model>,
    pub instances: Vec<Instance>,
    pub summary: String,
}

struct Placed {
    name: String,
    origin: [f32; 3],
    axis: [[f32; 3]; 3],
    scale: f32,
    /// Kept whatever its size.
    always: bool,
}

/// Forward, left and up of the angles (pitch, yaw, roll) in degrees.
fn angle_axis(a: [f32; 3]) -> [[f32; 3]; 3] {
    let (sp, cp) = a[0].to_radians().sin_cos();
    let (sy, cy) = a[1].to_radians().sin_cos();
    let (sr, cr) = a[2].to_radians().sin_cos();
    [
        [cp * cy, cp * sy, -sp],
        [sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp],
        [cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp],
    ]
}

/// `"key" "value"` pairs of each `{ ... }` block of a map's entity text.
fn entities(text: &str) -> Vec<HashMap<&str, &str>> {
    let mut out = Vec::new();
    let mut cur = HashMap::new();
    for line in text.lines() {
        let line = line.trim();
        if line == "{" {
            cur = HashMap::new();
        } else if line == "}" {
            out.push(std::mem::take(&mut cur));
        } else {
            let q: Vec<&str> = line.split('"').collect();
            if q.len() >= 4 {
                cur.insert(q[1], q[3]);
            }
        }
    }
    out
}

/// The test the original's bullet traces use to decide whether a model can be hit at all.
fn has_collision(m: &XModel) -> bool {
    m.contents != 0 && m.coll_lod >= 0
}

fn has_geometry(m: &XModel) -> bool {
    m.surfs.iter().any(|s| !s.verts.is_empty() && !s.tri_indices.is_empty())
}

fn lod_range(m: &XModel, lod: usize) -> std::ops::Range<usize> {
    let l = &m.lod_info[lod];
    usize::from(l.surf_index)..usize::from(l.surf_index) + usize::from(l.surf_count)
}

fn lod_tris(m: &XModel, lod: usize) -> usize {
    lod_range(m, lod).filter_map(|i| m.surfs.get(i)).map(|s| s.tri_indices.len() / 3).sum()
}

/// The coarsest authored level that still has `target` triangles (reducing from it keeps more of the shape the artist
/// chose than reducing the finest one), else the finest.
fn choose_lod(m: &XModel, target: usize) -> usize {
    let n = usize::from(m.num_lods).clamp(1, 4);
    (0..n).rev().find(|&l| lod_tris(m, l) >= target).unwrap_or(0)
}

/// A triangle target for every model so that together they come to about `budget`: larger and more often placed models
/// get more, none gets more than its finest level has.
fn targets(models: &[(f32, usize, usize, bool)], budget: usize) -> Vec<usize> {
    let at = |k: f32| -> Vec<usize> {
        models
            .iter()
            .map(|&(radius, uses, finest, vehicle)| {
                // Share by size: a car is looked at (and hidden behind), a pipe or a wall lamp is not.
                let share = k * radius.clamp(1.0, 200.0) * (1.0 + (uses.max(1) as f32).ln() * 0.25);
                let floor = if vehicle { MIN_VEHICLE_TRIS } else { MIN_MODEL_TRIS };
                (share as usize).max(floor).min(MAX_MODEL_TRIS).min(finest)
            })
            .collect()
    };
    let (mut lo, mut hi) = (0.0f32, 1000.0f32);
    for _ in 0..40 {
        let mid = (lo + hi) * 0.5;
        if at(mid).iter().sum::<usize>() > budget { hi = mid } else { lo = mid }
    }
    at(lo)
}

fn mesh(m: &XModel, lod: usize) -> Model {
    let mut surfs = Vec::new();
    let (mut mn, mut mx) = ([f32::MAX; 3], [f32::MIN; 3]);
    for si in lod_range(m, lod) {
        let Some(s) = m.surfs.get(si) else { continue };
        if s.verts.is_empty() || s.tri_indices.is_empty() {
            continue;
        }
        let mat = m.materials.get(si).and_then(|m| m.as_ref());
        let Some(mat) = mat else { continue };
        if mat.name.as_deref().is_some_and(crate::render::is_hidden) {
            continue;
        }
        let image = mat.textures.iter().find(|t| t.semantic == 2).or_else(|| mat.textures.first()).and_then(|t| match &t.source {
            assets::zone::gfx::TextureSource::Image(Some(i)) => i.name.as_deref().map(|n| n.trim_start_matches(',').to_string()),
            _ => None,
        });
        let state = [7usize, 4].iter().find_map(|&t| mat.state_bits.get(mat.state_bits_entry[t] as usize).map(|b| b[0]));
        let verts: Vec<_> = s
            .verts
            .chunks_exact(VERTEX)
            .map(|v| {
                let f = |o: usize| f32::from_le_bytes([v[o], v[o + 1], v[o + 2], v[o + 3]]);
                let h = |o: usize| half(u16::from_le_bytes([v[o], v[o + 1]]));
                let p = [f(0), f(4), f(8)];
                for k in 0..3 {
                    mn[k] = mn[k].min(p[k]);
                    mx[k] = mx[k].max(p[k]);
                }
                (p, [h(22), h(20)], crate::render::unpack_normal([v[24], v[25], v[26], v[27]]))
            })
            .collect();
        let n = verts.len();
        let tris = s.tri_indices.chunks_exact(3).filter(|t| t.iter().all(|&i| usize::from(i) < n)).map(|t| [t[0], t[1], t[2]]).collect();
        surfs.push(Surf {
            material: mat.name.as_deref().unwrap_or("<none>").to_string(),
            sort_key: mat.sort_key,
            state,
            image,
            verts,
            tris,
        });
    }
    let centre = [0, 1, 2].map(|k| if mn[k] <= mx[k] { (mn[k] + mx[k]) * 0.5 } else { 0.0 });
    let radius = if mn[0] <= mx[0] { (0..3).map(|k| (mx[k] - mn[k]) * (mx[k] - mn[k]) * 0.25).sum::<f32>().sqrt() } else { 0.0 };
    Model { surfs, centre, radius }
}

/// Collects the props of `map`. `inside` tells whether a position is within the part of the level that was kept.
pub fn gather(root: &Path, map: &str, world: &GfxWorld, inside: &dyn Fn([f32; 3]) -> bool) -> Result<Props, String> {
    let mut library: HashMap<String, Arc<XModel>> = HashMap::new();
    let mut clipmap: Option<Arc<Clipmap>> = None;
    for zone in ["common_mp", map] {
        let path = root.join("zone/english").join(format!("{zone}.ff"));
        let f = std::fs::File::open(&path).map_err(|e| format!("{}: {e}", path.display()))?;
        let z = Zone::open(std::io::BufReader::new(f)).map_err(|e| format!("{zone}: {e}"))?;
        z.decode(&Consumer::Client, |a| match a {
            Asset::XModel(m) => {
                if let Some(n) = m.name.as_deref()
                    && has_geometry(&m)
                {
                    library.insert(n.to_string(), m.clone());
                }
            }
            Asset::Clipmap(c) => clipmap = Some(c),
            _ => {}
        })
        .map_err(|e| format!("decode {zone}: {e}"))?;
    }
    let clipmap = clipmap.ok_or("zone has no clipmap asset")?;

    let mut placed: Vec<Placed> = Vec::new();
    let mut note = |m: Option<&Arc<XModel>>, origin, axis, scale, always| {
        let Some(m) = m else { return };
        let Some(name) = m.name.as_deref().map(|n| n.trim_start_matches(',').to_string()) else { return };
        if has_geometry(m) {
            library.entry(name.clone()).or_insert_with(|| m.clone());
        }
        placed.push(Placed { name, origin, axis, scale, always });
    };
    for s in &world.dpvs.smodel_draw_insts {
        note(s.model.as_ref(), s.origin, s.axis, s.scale, false);
    }
    let n_static = world.dpvs.smodel_draw_insts.len();
    let mut n_script = 0;
    if let Some(me) = clipmap.map_ents.as_ref() {
        let text: Vec<u8> = me.entity_string.iter().copied().collect();
        let text = String::from_utf8_lossy(&text);
        for e in entities(&text) {
            let (Some(&class), Some(&model), Some(&origin)) = (e.get("classname"), e.get("model"), e.get("origin")) else { continue };
            let target = e.get("targetname").copied().unwrap_or("");
            if class != "script_model" || !(target == "destructible" || target == "animated_model" || e.contains_key("destructible_type")) {
                continue;
            }
            let triple = |s: &str| -> [f32; 3] {
                let v: Vec<f32> = s.split_whitespace().filter_map(|x| x.parse().ok()).collect();
                [0, 1, 2].map(|k| v.get(k).copied().unwrap_or(0.0))
            };
            if !library.contains_key(model) {
                continue;
            }
            placed.push(Placed {
                name: model.to_string(),
                origin: triple(origin),
                axis: angle_axis(triple(e.get("angles").copied().unwrap_or(""))),
                scale: 1.0,
                always: true,
            });
            n_script += 1;
        }
    }

    // What is drawn: models with collision, big enough to see and inside the kept part of the level.
    let total_placed = placed.len();
    let (mut missing, mut passable) = (0, 0);
    placed.retain(|p| {
        let Some(m) = library.get(&p.name) else {
            missing += 1;
            return false;
        };
        if !has_collision(m) {
            passable += 1;
            return false;
        }
        p.always || (m.radius * p.scale >= MIN_RADIUS && inside(p.origin))
    });
    let mut uses: BTreeMap<&str, usize> = BTreeMap::new();
    for p in &placed {
        *uses.entry(p.name.as_str()).or_insert(0) += 1;
    }

    // Fit the stored triangles into the budget by reducing the meshes; every model is kept.
    let budget: usize = std::env::var("COD4PS2_PROP_TRIS").ok().and_then(|v| v.parse().ok()).unwrap_or(if map == "mp_convoy" { CONVOY_TRIS } else { TOTAL_TRIS });
    let names: Vec<&str> = uses.keys().copied().collect();
    let sizes: Vec<(f32, usize, usize, bool)> = names.iter().map(|&n| (library[n].radius, uses[n], lod_tris(&library[n], 0), n.starts_with("vehicle_"))).collect();
    let mut out = Props::default();
    let mut index: HashMap<&str, usize> = HashMap::new();
    let mut reduced = 0;
    for (&n, target) in names.iter().zip(targets(&sizes, budget)) {
        let m = &library[n];
        let mut model = mesh(m, choose_lod(m, target));
        let before: usize = model.surfs.iter().map(|s| s.tris.len()).sum();
        if before > target {
            crate::decimate::reduce(&mut model.surfs, target);
            reduced += 1;
        }
        if model.surfs.iter().all(|s| s.tris.is_empty()) {
            continue;
        }
        index.insert(n, out.models.len());
        out.models.push(model);
    }
    for p in &placed {
        let Some(&model) = index.get(p.name.as_str()) else { continue };
        let axis = p.axis.map(|a| a.map(|v| v * p.scale));
        out.instances.push(Instance { model, origin: p.origin, axis });
    }
    let stored: usize = out.models.iter().flat_map(|m| &m.surfs).map(|s| s.tris.len()).sum();
    out.summary = format!(
        "props: {total_placed} placed ({n_static} static, {n_script} script), {passable} without collision, {} kept; {} models with {stored} triangles ({reduced} reduced), {missing} placements without geometry",
        out.instances.len(),
        out.models.len()
    );
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn yaw_turns_forward_towards_left() {
        let a = angle_axis([0.0, 90.0, 0.0]);
        assert!((a[0][1] - 1.0).abs() < 1e-6 && (a[1][0] + 1.0).abs() < 1e-6 && (a[2][2] - 1.0).abs() < 1e-6);
    }

    #[test]
    fn entity_text_is_split_into_blocks() {
        let e = entities("{\n\"classname\" \"worldspawn\"\n}\n{\n\"classname\" \"script_model\"\n\"origin\" \"1 2 3\"\n}\n");
        assert_eq!(e.len(), 2);
        assert_eq!(e[1]["origin"], "1 2 3");
    }
}
