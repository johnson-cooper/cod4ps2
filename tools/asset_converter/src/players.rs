// SPDX-License-Identifier: GPL-3.0-only
//! Third-person player export: one body (with head and a rifle) per team, posed from the original `pb_` animations and
//! written as one "PLM1" file per map. The output is derived from the user's install: it stays local.
//!
//! PLM2 (little-endian):
//!   header  : "PLM2", u16 models (6: allies, axis; the same two coarser; the same two at a middle detail), u16 frames,
//!             u32 file size, u32 0                                                                   (16 B)
//!   model   : u16 verts, u16 tris, u16 materials, u16 0, u32 materials, u32 vertices, u32 indices,
//!             u32 frames (file offsets)                                                              (24 B each)
//!   material: u16 tex_w, u16 tex_h, u16 first_tri, u16 tri_count, u32 texture offset                   (12 B)
//!   vertex  : f32 u, f32 v, u8 light, u8 0 x3                                                          (12 B)
//!   frames  : frames x verts x u32, model space (x forward, y left, z up) packed as described at `pack`,
//!             then one packed muzzle point per frame
//!   textures: 1024 B palette (CSM1 order) + 8-bit pixels, each at a 64 B aligned offset
//!
//! Frames: 0 standing, 1..=8 run, 9 crouched, 10..=15 crouch run, 16 prone, 17..=19 falling dead.

use crate::simplify::{Mesh, simplify};
use crate::render::{Blend, PALETTE_BYTES, encode_texture, load_image};
use crate::viewmodel::{Names, VERTEX, half, resolve, skin_surface};
use assets::zone::xanim::XAnimParts;
use assets::zone::xmodel::XModel;
use assets::zone::{Asset, Consumer, Zone};
use sim::skel::{AnimLayer, Controllers, Pose, Rig, RigModel};
use std::collections::HashMap;
use std::path::Path;
use std::sync::Arc;

/// (animation, number of evenly spaced samples, first sample time)
const CLIPS: [(&str, usize, f32); 8] = [
    ("pb_stand_alert", 1, 0.0),
    ("pb_combatrun_forward_loop", 8, 0.0),
    ("pb_crouch_alert", 1, 0.0),
    ("pb_crouch_run_forward", 6, 0.0),
    ("pb_prone_aim", 1, 0.0),
    ("pb_stand_death_headchest_topple", 1, 0.35),
    ("pb_stand_death_headchest_topple", 1, 0.65),
    ("pb_stand_death_headchest_topple", 1, 1.0),
];
pub const FRAMES: usize = 20;
/// A position is packed into 32 bits: x and y 11 bits (1/16 inch, -64..64), z 10 bits (1/8 inch, -16..112).
fn pack(p: [f32; 3]) -> u32 {
    let q = |v: f32, offset: f32, step: f32, max: u32| (((v + offset) * step).round().max(0.0) as u32).min(max);
    q(p[0], 64.0, 16.0, 2047) | q(p[1], 64.0, 16.0, 2047) << 11 | q(p[2], 16.0, 8.0, 1023) << 22
}
/// Triangle budgets for body, head and rifle (the most detailed level of each that fits is taken): near, then far.
const BUDGETS: [[usize; 3]; 2] = [[1750, 350, 500], [750, 200, 100]];
/// The middle level is the near body, simplified to about this many triangles in total (the game has no level between).
const MID_TRIS: usize = 900;

#[derive(Default)]
pub struct Library {
    models: HashMap<String, (Arc<XModel>, Names, bool)>,
    anims: HashMap<String, (Arc<XAnimParts>, Names)>,
}

impl Library {
    /// The last zone is the map's: models it defines mark the factions that play there.
    pub fn load(root: &Path, zones: &[&str]) -> Result<Self, String> {
        let mut lib = Self::default();
        for (zi, zone) in zones.iter().enumerate() {
            let path = root.join("zone/english").join(format!("{zone}.ff"));
            let f = std::fs::File::open(&path).map_err(|e| format!("{}: {e}", path.display()))?;
            let z = Zone::open(std::io::BufReader::new(f)).map_err(|e| format!("{zone}: {e}"))?;
            let strings = z.script_strings().to_vec();
            let of_map = zi + 1 == zones.len();
            z.decode(&Consumer::Client, |a| match a {
                Asset::XModel(m) => {
                    if let Some(n) = m.name.as_deref()
                        && (n.starts_with("body_mp_") || n.starts_with("head_mp_") || n.starts_with("weapon_"))
                        && m.surfs.iter().any(|s| !s.verts.is_empty())
                    {
                        let names = m.bone_names.iter().map(|&b| resolve(&strings, b)).collect();
                        let was = lib.models.get(n).is_some_and(|e| e.2);
                        lib.models.insert(n.to_string(), (m.clone(), names, of_map || was));
                    }
                }
                Asset::XAnimParts(x) => {
                    if let Some(n) = x.name.as_deref().map(str::to_ascii_lowercase)
                        && CLIPS.iter().any(|c| c.0 == n)
                    {
                        let names = x.names.iter().map(|&p| resolve(&strings, p)).collect();
                        lib.anims.insert(n, (x.clone(), names));
                    }
                }
                _ => {}
            })
            .map_err(|e| format!("decode {zone}: {e}"))?;
        }
        Ok(lib)
    }

    /// First model by name with the prefix and one of the faction words, preferring the map's own and `like`.
    fn pick(&self, prefix: &str, words: &[&str], like: &str) -> Option<&str> {
        let mut names: Vec<(&String, bool)> = self
            .models
            .iter()
            .filter(|(n, _)| n.starts_with(prefix) && words.iter().any(|w| n[prefix.len()..].contains(w)))
            .map(|(n, m)| (n, m.2))
            .collect();
        names.sort_by_key(|(n, of_map)| (!of_map, !n.contains(like), (*n).clone()));
        names.first().map(|(n, _)| n.as_str())
    }

    fn get(&self, name: &str) -> Result<&(Arc<XModel>, Names, bool), String> {
        self.models.get(name).ok_or_else(|| format!("model {name} not loaded"))
    }
}

fn lod_tris(m: &XModel, lod: usize) -> usize {
    let l = &m.lod_info[lod];
    (usize::from(l.surf_index)..usize::from(l.surf_index) + usize::from(l.surf_count))
        .filter_map(|i| m.surfs.get(i))
        .map(|s| s.tri_indices.len() / 3)
        .sum()
}

/// The most detailed level within the budget, else the coarsest.
fn choose_lod(m: &XModel, budget: usize) -> usize {
    let n = usize::from(m.num_lods).clamp(1, 4);
    (0..n).find(|&l| lod_tris(m, l) <= budget).unwrap_or(n - 1)
}

#[derive(Clone)]
struct Part {
    image: Option<String>,
    tris: Vec<[u16; 3]>,
}

#[derive(Clone)]
struct Body {
    verts: Vec<u8>,
    frames: Vec<Vec<[f32; 3]>>,
    parts: Vec<Part>,
    names: String,
    muzzle: Vec<[f32; 3]>,
}

fn build(lib: &Library, words: &[&str], gun: &str, budget: [usize; 3]) -> Result<Body, String> {
    let body = lib.pick("body_mp_", words, "assault").ok_or_else(|| format!("no body for {words:?}"))?;
    let faction: Vec<&str> = words.iter().copied().filter(|w| body.contains(w)).collect();
    // Some factions (the urban SAS) have no separate head model: the body carries it.
    let head = lib.pick("head_mp_", &faction, "");
    let (bm, bn, _) = lib.get(body)?;
    let hm = head.map(|h| lib.get(h)).transpose()?;
    let bs: Vec<&str> = bn.iter().map(|s| &**s).collect();
    let hs: Vec<&str> = hm.map(|h| h.1.iter().map(|s| &**s).collect()).unwrap_or_default();
    let gm = lib.models.get(gun);
    let gs: Vec<&str> = gm.map(|g| g.1.iter().map(|s| &**s).collect()).unwrap_or_default();
    let mut rig_models = vec![RigModel { model: bm.clone(), bone_names: &bs, attach: None }];
    let mut pieces = vec![(bm, 0usize, budget[0])];
    let mut bones = usize::from(bm.num_bones);
    if let Some((m, _, _)) = hm {
        rig_models.push(RigModel { model: m.clone(), bone_names: &hs, attach: None });
        pieces.push((m, bones, budget[1]));
        bones += usize::from(m.num_bones);
    }
    if let Some((m, _, _)) = gm {
        rig_models.push(RigModel { model: m.clone(), bone_names: &gs, attach: Some("tag_weapon_right") });
        pieces.push((m, bones, budget[2]));
    }
    let rig = Rig::new(&rig_models)?;

    let mut poses = Vec::with_capacity(FRAMES);
    for (name, count, from) in CLIPS {
        let (anim, names) = lib.anims.get(name).ok_or_else(|| format!("animation {name} not loaded"))?;
        let bind = rig.bind(names);
        for k in 0..count {
            let mut pose = Pose::default();
            let time = from + k as f32 / count as f32;
            rig.pose(&[AnimLayer { anim, bind: &bind, time, weight: 1.0 }], &Controllers::NONE, &mut pose);
            poses.push(pose.bones().to_vec());
        }
    }

    let flash = rig.bone_index("tag_flash");
    let mut out = Body {
        muzzle: poses.iter().map(|p| flash.map_or([0.0; 3], |i| p[i].trans)).collect(),
        verts: Vec::new(),
        frames: vec![Vec::new(); FRAMES],
        parts: Vec::new(),
        names: format!("{body} + {} + {}", head.unwrap_or("no head model"), if gm.is_some() { gun } else { "no gun" }),
    };
    let mut count = 0usize;
    for (model, first_bone, budget) in pieces {
        let lod = &model.lod_info[choose_lod(model, budget)];
        let first = usize::from(lod.surf_index);
        for si in first..first + usize::from(lod.surf_count) {
            let Some(s) = model.surfs.get(si) else { continue };
            let image = model.materials.get(si).and_then(|m| m.as_ref()).and_then(|m| {
                let t = m.textures.iter().find(|t| t.semantic == 2).or_else(|| m.textures.first())?;
                match &t.source {
                    assets::zone::gfx::TextureSource::Image(Some(i)) => i.name.as_deref().map(str::to_string),
                    _ => None,
                }
            });
            let end = first_bone + usize::from(model.num_bones);
            let mut normals = Vec::new();
            for (f, (pose, frame)) in poses.iter().zip(out.frames.iter_mut()).enumerate() {
                let posed = skin_surface(model, s, pose.get(first_bone..end).ok_or("pose too short")?);
                if f == 0 {
                    normals = posed.iter().map(|v| v.1).collect();
                }
                frame.extend(posed.iter().map(|v| v.0));
            }
            if count + normals.len() > usize::from(u16::MAX) {
                return Err("too many vertices".into());
            }
            for (v, n) in normals.iter().enumerate() {
                let uv = &s.verts[v * VERTEX + 20..v * VERTEX + 24];
                let (tv, tu) = (half(u16::from_le_bytes([uv[0], uv[1]])), half(u16::from_le_bytes([uv[2], uv[3]])));
                out.verts.extend_from_slice(&tu.to_le_bytes());
                out.verts.extend_from_slice(&tv.to_le_bytes());
                // Fixed light mostly from above, in model space; 128 = unlit texture.
                let len = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt().max(1e-6);
                let d = ((0.3 * n[0] + 0.2 * n[1] + 0.93 * n[2]) / len).max(0.0);
                out.verts.extend_from_slice(&[(80.0 + 80.0 * d) as u8, 0, 0, 0]);
            }
            let part = match out.parts.iter_mut().position(|p| p.image == image) {
                Some(i) => &mut out.parts[i],
                None => {
                    out.parts.push(Part { image, tris: Vec::new() });
                    out.parts.last_mut().unwrap()
                }
            };
            for t in s.tri_indices.chunks_exact(3) {
                part.tris.push([0, 1, 2].map(|i| (count + usize::from(t[i])) as u16));
            }
            count += normals.len();
        }
    }
    Ok(out)
}

/// The body with fewer triangles: the same vertices and poses, a subset of them, and the same textures.
fn simplified(b: &Body, target: usize) -> Body {
    let nv = b.verts.len() / 12;
    let f32_at = |v: usize, o: usize| f32::from_le_bytes(b.verts[v * 12 + o..v * 12 + o + 4].try_into().unwrap());
    let mut mesh = Mesh { frames: b.frames.clone(), uv: (0..nv).map(|v| [f32_at(v, 0), f32_at(v, 4)]).collect(), tris: Vec::new(), group: Vec::new() };
    for (g, p) in b.parts.iter().enumerate() {
        for t in &p.tris {
            mesh.tris.push(t.map(usize::from));
            mesh.group.push(g);
        }
    }
    let (out, keep) = simplify(&mesh, target);
    let mut parts: Vec<Part> = b.parts.iter().map(|p| Part { image: p.image.clone(), tris: Vec::new() }).collect();
    for (t, g) in out.tris.iter().zip(&out.group) {
        parts[*g].tris.push(t.map(|i| i as u16));
    }
    let mut verts = Vec::with_capacity(keep.len() * 12);
    for &v in &keep {
        verts.extend_from_slice(&b.verts[v * 12..v * 12 + 12]);
    }
    Body { verts, frames: out.frames, parts, names: format!("{} (simplified)", b.names), muzzle: b.muzzle.clone() }
}

pub struct Exported {
    pub bytes: Vec<u8>,
    pub summary: Vec<String>,
}

pub fn export(lib: &Library, vfs: &assets::vfs::Vfs) -> Result<Exported, String> {
    let mut bodies = Vec::new();
    for budget in BUDGETS {
        bodies.push(build(lib, &["usmc", "sas"], "weapon_m16_mp", budget)?);
        bodies.push(build(lib, &["arab", "russian", "opforce"], "weapon_ak47", budget)?);
    }
    for i in 0..2 {
        let mid = simplified(&bodies[i], MID_TRIS);
        bodies.push(mid);
    }
    let head = 16 + 24 * bodies.len();
    let mut data: Vec<u8> = Vec::new();
    let mut table = Vec::new();
    let mut summary = Vec::new();
    let mut textures: HashMap<String, (usize, usize, usize)> = HashMap::new();
    let pad = |data: &mut Vec<u8>, to: usize| {
        while (head + data.len()) % to != 0 {
            data.push(0);
        }
    };
    for b in &bodies {
        let count = b.verts.len() / 12;
        let tris: usize = b.parts.iter().map(|p| p.tris.len()).sum();
        if tris == 0 || tris > usize::from(u16::MAX) {
            return Err(format!("{tris} triangles"));
        }
        let mut materials = Vec::new();
        let images: Vec<&str> = b.parts.iter().map(|p| p.image.as_deref().unwrap_or("(none)")).collect();
        summary.push(format!("images: {images:?}"));
        let mut first = 0usize;
        for p in &b.parts {
            let key = p.image.clone().unwrap_or_default();
            let (tw, th, off) = match textures.get(&key) {
                Some(&t) => t,
                None => {
                    let t = match p.image.as_deref().and_then(|n| load_image(vfs, n.trim_start_matches(','))) {
                        Some(d) => {
                            let d = d.fit(64);
                            pad(&mut data, 64);
                            let off = head + data.len();
                            let (blob, _, _) = encode_texture(&d, Blend::Opaque);
                            data.extend_from_slice(&blob[..PALETTE_BYTES + d.w * d.h]);
                            (d.w, d.h, off)
                        }
                        None => (0, 0, 0),
                    };
                    textures.insert(key, t);
                    t
                }
            };
            for v in [tw as u16, th as u16, first as u16, p.tris.len() as u16] {
                materials.extend_from_slice(&v.to_le_bytes());
            }
            materials.extend_from_slice(&(off as u32).to_le_bytes());
            first += p.tris.len();
        }
        pad(&mut data, 4);
        let materials_off = head + data.len();
        data.extend_from_slice(&materials);
        let verts_off = head + data.len();
        data.extend_from_slice(&b.verts);
        let idx_off = head + data.len();
        for i in b.parts.iter().flat_map(|p| &p.tris).flatten() {
            data.extend_from_slice(&i.to_le_bytes());
        }
        pad(&mut data, 4);
        let frames_off = head + data.len();
        let mut bounds = [[f32::MAX; 3], [f32::MIN; 3]];
        for p in b.frames.iter().flatten() {
            for k in 0..3 {
                bounds[0][k] = bounds[0][k].min(p[k]);
                bounds[1][k] = bounds[1][k].max(p[k]);
            }
            data.extend_from_slice(&pack(*p).to_le_bytes());
        }
        for p in &b.muzzle {
            data.extend_from_slice(&pack(*p).to_le_bytes());
        }
        for v in [count as u16, tris as u16, b.parts.len() as u16, 0] {
            table.extend_from_slice(&v.to_le_bytes());
        }
        for v in [materials_off, verts_off, idx_off, frames_off] {
            table.extend_from_slice(&(v as u32).to_le_bytes());
        }
        let r = |p: [f32; 3]| p.map(|v| v.round() as i32);
        summary.push(format!("{}: {count} verts, {tris} tris, {} materials, bounds {:?}..{:?}", b.names, b.parts.len(), r(bounds[0]), r(bounds[1])));
    }
    let mut bytes = b"PLM2".to_vec();
    bytes.extend_from_slice(&(bodies.len() as u16).to_le_bytes());
    bytes.extend_from_slice(&(FRAMES as u16).to_le_bytes());
    bytes.extend_from_slice(&((head + data.len()) as u32).to_le_bytes());
    bytes.extend_from_slice(&0u32.to_le_bytes());
    bytes.extend_from_slice(&table);
    bytes.extend_from_slice(&data);
    Ok(Exported { bytes, summary })
}

#[cfg(test)]
mod tests {
    use super::pack;

    #[test]
    fn packed_position_is_within_a_step() {
        for p in [[0.0, 0.0, 0.0], [-55.9, 36.2, 64.9], [47.03, -35.5, -5.0]] {
            let v = pack(p);
            let back = [(v & 2047) as f32 / 16.0 - 64.0, (v >> 11 & 2047) as f32 / 16.0 - 64.0, (v >> 22) as f32 / 8.0 - 16.0];
            for k in 0..3 {
                assert!((back[k] - p[k]).abs() <= if k == 2 { 0.0626 } else { 0.0313 }, "{p:?} {back:?}");
            }
        }
    }
}
