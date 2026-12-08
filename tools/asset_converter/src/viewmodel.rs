// SPDX-License-Identifier: GPL-3.0-only
//! First-person weapon export: the hands and gun, posed by the weapon's idle animation at the hip and aiming down
//! sights, written as one small "VMD4" file per weapon. The output is derived from the user's install: it stays local.
//!
//! VMD4 (little-endian):
//!   header  : "VMD4", u16 verts, u16 tris, u16 materials, u16 reload frames, u32 file size,
//!             u16 reload ms, u16 empty-reload ms, u32 frames offset,
//!             i16 muzzle[3] at the hip, i16 muzzle[3] aiming (as vertex positions; 0 if unknown),
//!             u32 sprint offset (0: the weapon has no sprint animation)                              (40 B)
//!   material: u16 tex_w, u16 tex_h, u16 first_tri, u16 tri_count, u32 texture offset, u32 blend   (16 B each;
//!             low byte of blend: 0 opaque, 1 alpha, 2 additive; translucent materials come last. Bit 8 of the first
//!             material: aiming shows a full-screen scope instead of the model)
//!   vertex  : i16 hip[3], i16 ads[3] (view space x forward, y left, z up, 1/256 inch), f32 u, v,
//!             u8 light, u8 sprint group, u8 0 x2                                                   (24 B each)
//!   index   : u16 x 3 per triangle
//!   frames  : reload frames x verts x i16[3], evenly spaced through the reload animation
//!   sprint  : u8 groups, u8 in, u8 loop, u8 out samples, u16 in ms, u16 loop ms, u16 out ms, u16 0, then per sample and
//!             group a rigid motion from the hip pose: i16[9] rotation by rows (1/16384), i16[3] shift (1/256 inch).
//!             The in and out samples include both ends; the loop samples run once round.
//!   textures: 1024 B palette (CSM1 order) + 8-bit pixels, each at a 64 B aligned offset

use crate::render::{PALETTE_BYTES, encode_texture, load_image, Blend};
use assets::zone::weapon::WeaponDef;
use assets::zone::xanim::XAnimParts;
use assets::zone::xmodel::{Surface, XModel};
use assets::zone::{Asset, Consumer, Zone};
use sim::skel::{AnimLayer, BoneMat, Controllers, Pose, Rig, RigModel};
use std::collections::HashMap;
use std::path::Path;
use std::sync::Arc;

const IDLE: usize = 1;
const RELOAD: usize = 9;
const RELOAD_FRAMES: usize = 10;
const ADS_UP: usize = 31;
const SPRINT_ANIMS: [usize; 3] = [22, 23, 24]; // in, loop, out
const SPRINT_SAMPLES: [usize; 3] = [4, 10, 4];
/// Rigid parts the hands and gun are divided into for the sprint.
const SPRINT_GROUPS: usize = 10;
const POS_SCALE: f32 = 256.0;
pub(crate) const VERTEX: usize = 32;
const RECORD: usize = 24;

pub(crate) type Names = Vec<Arc<str>>;

#[derive(Default)]
pub struct Library {
    pub weapons: Vec<Arc<WeaponDef>>,
    models: HashMap<String, (Arc<XModel>, Names)>,
    anims: HashMap<String, (Arc<XAnimParts>, Names)>,
    pub aliases: crate::sounds::Aliases,
    /// per weapon name: notetrack name -> sound alias
    note_sounds: HashMap<String, HashMap<String, Arc<str>>>,
    /// per view animation name: (notetrack name, time 0..1)
    notes: HashMap<String, Vec<(Arc<str>, f32)>>,
    /// hide tags per weapon name, resolved in the zone that defined it
    hide: HashMap<String, Names>,
}

pub(crate) fn resolve(strings: &[Option<Arc<str>>], i: u16) -> Arc<str> {
    strings.get(usize::from(i)).cloned().flatten().unwrap_or_else(|| Arc::from(""))
}

fn has_geometry(m: &XModel) -> bool {
    m.surfs.iter().any(|s| !s.verts.is_empty())
}

impl Library {
    pub fn load(root: &Path, zones: &[&str]) -> Result<Self, String> {
        let mut lib = Self::default();
        for zone in zones {
            let path = root.join("zone/english").join(format!("{zone}.ff"));
            let f = std::fs::File::open(&path).map_err(|e| format!("{}: {e}", path.display()))?;
            let z = Zone::open(std::io::BufReader::new(f)).map_err(|e| format!("{zone}: {e}"))?;
            let strings = z.script_strings().to_vec();
            let bones = |m: &XModel| -> Names { m.bone_names.iter().map(|&b| resolve(&strings, b)).collect() };
            z.decode(&Consumer::Client, |a| match a {
                Asset::XModel(m) => {
                    if let Some(n) = m.name.as_deref() && has_geometry(&m) {
                        let b = bones(&m);
                        lib.models.insert(n.to_string(), (m.clone(), b));
                    }
                }
                Asset::XAnimParts(x) => {
                    if let Some(n) = x.name.as_deref() && n.to_ascii_lowercase().starts_with("viewmodel") {
                        let names = x.names.iter().map(|&p| resolve(&strings, p)).collect();
                        lib.anims.insert(n.to_ascii_lowercase(), (x.clone(), names));
                        let notes = x.notify.iter().map(|e| (resolve(&strings, e.name), e.time)).collect();
                        lib.notes.insert(n.to_ascii_lowercase(), notes);
                    }
                }
                Asset::Weapon(w) => {
                    for m in w.gun_models.iter().chain(std::iter::once(&w.hand_model)).flatten() {
                        if let Some(n) = m.name.as_deref() && has_geometry(m) {
                            lib.models.entry(n.to_string()).or_insert_with(|| (m.clone(), bones(m)));
                        }
                    }
                    if let Some(n) = w.internal_name.as_deref() {
                        let tags = w.hide_tags.iter().take_while(|&&t| t != 0).map(|&t| resolve(&strings, t)).collect();
                        lib.hide.insert(n.to_string(), tags);
                        let map = w
                            .notetrack_sound_map_keys
                            .iter()
                            .zip(&w.notetrack_sound_map_values)
                            .take_while(|(k, _)| **k != 0)
                            .filter(|(_, v)| **v != 0)
                            .map(|(&k, &v)| (resolve(&strings, k).to_ascii_lowercase(), resolve(&strings, v)))
                            .collect();
                        lib.note_sounds.insert(n.to_string(), map);
                    }
                    lib.weapons.push(w);
                }
                Asset::Sound(list) => {
                    if let Some(n) = list.name.as_deref() {
                        lib.aliases.0.insert(n.to_ascii_lowercase(), list.clone());
                    }
                }
                _ => {}
            })
            .map_err(|e| format!("decode {zone}: {e}"))?;
        }
        Ok(lib)
    }

    /// (alias, time 0..1) for every notetrack of the reload animation that the weapon maps to a sound.
    pub fn reload_notes(&self, w: &WeaponDef) -> Vec<(Arc<str>, f32)> {
        let Some(anim) = w.anims.get(RELOAD).and_then(|n| n.as_deref()) else { return Vec::new() };
        let Some(notes) = self.notes.get(&anim.trim_start_matches(',').to_ascii_lowercase()) else { return Vec::new() };
        let map = w.internal_name.as_deref().and_then(|n| self.note_sounds.get(n));
        notes
            .iter()
            .filter_map(|(name, at)| map?.get(&name.to_ascii_lowercase()).map(|alias| (alias.clone(), *at)))
            .collect()
    }

    fn model(&self, m: Option<&Arc<XModel>>) -> Option<&(Arc<XModel>, Names)> {
        let name = m?.name.as_deref()?;
        self.models.get(name.trim_start_matches(','))
    }

    fn anim(&self, w: &WeaponDef, slot: usize) -> Option<&(Arc<XAnimParts>, Names)> {
        let n = w.anims.get(slot)?.as_deref()?;
        self.anims.get(&n.trim_start_matches(',').to_ascii_lowercase())
    }

    /// The hands the weapon names, else the first view-hands model by name.
    fn hands(&self, w: &WeaponDef) -> Option<&(Arc<XModel>, Names)> {
        self.model(w.hand_model.as_ref()).or_else(|| {
            let mut names: Vec<&String> = self.models.keys().filter(|n| n.contains("viewhands")).collect();
            names.sort();
            self.models.get(*names.first()?)
        })
    }
}

type Quat = [f32; 4];

fn rotate(q: Quat, v: [f32; 3]) -> [f32; 3] {
    let n = (q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]).sqrt().max(1e-9);
    let (x, y, z, w) = (q[0] / n, q[1] / n, q[2] / n, q[3] / n);
    let t = [2.0 * (y * v[2] - z * v[1]), 2.0 * (z * v[0] - x * v[2]), 2.0 * (x * v[1] - y * v[0])];
    [v[0] + w * t[0] + y * t[2] - z * t[1], v[1] + w * t[1] + z * t[0] - x * t[2], v[2] + w * t[2] + x * t[1] - y * t[0]]
}

/// Moves a bind-pose point (or, with `point` false, a direction) with bone `i`: pose * inverse(bind).
fn skin(model: &XModel, bones: &[BoneMat], i: usize, p: [f32; 3], point: bool) -> [f32; 3] {
    let (Some(base), Some(pose)) = (model.base_mat.get(i), bones.get(i)) else { return p };
    let mut v = p;
    if point { for k in 0..3 { v[k] -= base.trans[k]; } }
    let v = rotate([-base.quat[0], -base.quat[1], -base.quat[2], base.quat[3]], v);
    let mut v = rotate(pose.quat, v);
    if point { for k in 0..3 { v[k] += pose.trans[k]; } }
    v
}

fn f32_at(b: &[u8], o: usize) -> f32 {
    f32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}

pub(crate) fn half(h: u16) -> f32 {
    let sign = if h & 0x8000 != 0 { -1.0 } else { 1.0 };
    let e = i32::from((h >> 10) & 31);
    let m = f32::from(h & 0x3ff);
    match e {
        0 => sign * m * 2f32.powi(-24),
        31 => 0.0,
        _ => sign * (1.0 + m / 1024.0) * 2f32.powi(e - 15),
    }
}

/// Skinned positions and normals of one surface (vertex layout: position, sign, colour, packed uv, normal, tangent).
pub(crate) fn skin_surface(model: &XModel, s: &Surface, bones: &[BoneMat]) -> Vec<([f32; 3], [f32; 3])> {
    let n = s.verts.len() / VERTEX;
    let read = |v: usize| {
        let b = &s.verts[v * VERTEX..(v + 1) * VERTEX];
        let p = [f32_at(b, 0), f32_at(b, 4), f32_at(b, 8)];
        let k = (f32::from(b[27]) + 192.0) / 32385.0;
        let nm = [(f32::from(b[24]) - 127.0) * k, (f32::from(b[25]) - 127.0) * k, (f32::from(b[26]) - 127.0) * k];
        (p, nm)
    };
    let mut out: Vec<([f32; 3], [f32; 3])> = (0..n).map(read).collect();
    let mut v = 0usize;
    if s.deformed {
        let mut at = 0usize;
        for (extra, &count) in s.blend_counts.iter().enumerate() {
            for _ in 0..count.max(0) {
                let stride = 1 + 2 * extra;
                let (Some(b), true) = (s.blends.get(at..at + stride), v < n) else { return out };
                let (p, nm) = read(v);
                let first = usize::from(b[0]) / 64;
                let mut pos = [0.0f32; 3];
                let mut left = 1.0f32;
                for k in 0..extra {
                    let w = f32::from(b[2 + 2 * k]) / 65536.0;
                    let q = skin(model, bones, usize::from(b[1 + 2 * k]) / 64, p, true);
                    for c in 0..3 { pos[c] += q[c] * w; }
                    left -= w;
                }
                let q = skin(model, bones, first, p, true);
                for c in 0..3 { pos[c] += q[c] * left; }
                out[v] = (pos, skin(model, bones, first, nm, false));
                at += stride;
                v += 1;
            }
        }
    } else {
        for l in s.vert_list.iter() {
            let bone = usize::from(l.bone_offset) / 64;
            for _ in 0..l.vert_count {
                if v >= n { return out; }
                let (p, nm) = read(v);
                out[v] = (skin(model, bones, bone, p, true), skin(model, bones, bone, nm, false));
                v += 1;
            }
        }
    }
    out
}

/// The pose as seen from `eye`, the hands' `tag_camera`: the original moves the view with that bone, so what shows on
/// screen is the hands and gun relative to it.
fn from_camera(bones: &[BoneMat], eye: Option<usize>) -> Vec<BoneMat> {
    let Some(&camera) = eye.and_then(|i| bones.get(i)) else { return bones.to_vec() };
    let len = camera.quat.iter().map(|c| c * c).sum::<f32>().sqrt().max(1e-9);
    let [ax, ay, az, aw] = [-camera.quat[0], -camera.quat[1], -camera.quat[2], camera.quat[3]].map(|c| c / len);
    bones
        .iter()
        .map(|b| {
            let mut out = *b;
            let [x, y, z, w] = b.quat;
            out.quat = [
                aw * x + ax * w + ay * z - az * y,
                aw * y - ax * z + ay * w + az * x,
                aw * z + ax * y - ay * x + az * w,
                aw * w - ax * x - ay * y - az * z,
            ];
            out.trans = rotate([ax, ay, az, aw], [0, 1, 2].map(|k| b.trans[k] - camera.trans[k]));
            out
        })
        .collect()
}

/// A rigid motion from the hip pose: p -> r p + t.
#[derive(Clone, Copy)]
struct Motion {
    r: [[f32; 3]; 3],
    t: [f32; 3],
}

impl Motion {
    fn between(from: &BoneMat, to: &BoneMat) -> Self {
        let back = [-from.quat[0], -from.quat[1], -from.quat[2], from.quat[3]];
        let turn = |v: [f32; 3]| rotate(to.quat, rotate(back, v));
        let axes = [turn([1.0, 0.0, 0.0]), turn([0.0, 1.0, 0.0]), turn([0.0, 0.0, 1.0])];
        let r = [0, 1, 2].map(|row| [axes[0][row], axes[1][row], axes[2][row]]);
        let moved = turn(from.trans);
        Motion { r, t: [0, 1, 2].map(|k| to.trans[k] - moved[k]) }
    }

    fn apply(&self, p: [f32; 3]) -> [f32; 3] {
        [0, 1, 2].map(|k| self.r[k][0] * p[0] + self.r[k][1] * p[1] + self.r[k][2] * p[2] + self.t[k])
    }
}

/// Divides the vertices into `SPRINT_GROUPS` rigid parts. The candidates are the motions of the bones; each part takes
/// the one that, with those already taken, brings the most vertices closest to where the animation puts them.
/// Returns the group of every vertex, the bones the groups follow and the mean and largest error in inches.
fn sprint_groups(hip: &[[f32; 3]], truth: &[Vec<[f32; 3]>], motions: &[Vec<Motion>]) -> (Vec<u8>, Vec<usize>, f32, f32) {
    let bones = motions.first().map_or(0, Vec::len);
    let error: Vec<Vec<f32>> = (0..bones)
        .map(|b| {
            hip.iter()
                .enumerate()
                .map(|(v, &p)| {
                    let sum: f32 = motions.iter().zip(truth).map(|(m, t)| {
                        let q = m[b].apply(p);
                        (0..3).map(|k| (q[k] - t[v][k]) * (q[k] - t[v][k])).sum::<f32>().sqrt()
                    }).sum();
                    sum / motions.len() as f32
                })
                .collect()
        })
        .collect();
    let mut best = vec![1e9f32; hip.len()];
    let mut of = vec![0u8; hip.len()];
    let mut taken: Vec<usize> = Vec::new();
    for g in 0..SPRINT_GROUPS.min(bones) {
        let total = |b: usize| -> f32 { error[b].iter().zip(&best).map(|(e, old)| e.min(*old)).sum() };
        let Some(b) = (0..bones).map(|b| (b, total(b))).min_by(|a, c| a.1.total_cmp(&c.1)).map(|a| a.0) else { break };
        taken.push(b);
        for v in 0..hip.len() {
            if error[b][v] < best[v] {
                best[v] = error[b][v];
                of[v] = g as u8;
            }
        }
    }
    let mean = best.iter().sum::<f32>() / best.len().max(1) as f32;
    let worst = best.iter().fold(0.0f32, |a, &b| a.max(b));
    (of, taken, mean, worst)
}

/// Could this triangle be drawn in this pose? The client draws from a fixed eye at the origin, so a triangle that is
/// off screen or seen from behind at the hip and when aiming is never visible and is not exported. Margins cover the
/// recoil shift and the blend between the two poses.
fn can_show(p: [[f32; 3]; 3]) -> bool {
    const NEAR: f32 = 2.0;
    let th = (32.5f32).to_radians().tan();
    let c = p.map(|v| [-v[1], v[2], v[0]]); // camera: x right, y up, z forward
    let front = c.iter().filter(|v| v[2] >= NEAR).count();
    if front == 0 {
        return c.iter().any(|v| v[2] >= NEAR - 1.8); // the recoil pushes the mesh back, never forward
    }
    if front == 3 {
        let outside = |axis: usize, half: f32, sign: f32| c.iter().all(|v| sign * v[axis] > v[2] * half * 1.15);
        if outside(0, th, 1.0) || outside(0, th, -1.0) || outside(1, th * 0.75, 1.0) || outside(1, th * 0.75, -1.0) {
            return false;
        }
    }
    let (u, v) = ([c[1][0] - c[0][0], c[1][1] - c[0][1], c[1][2] - c[0][2]], [c[2][0] - c[0][0], c[2][1] - c[0][1], c[2][2] - c[0][2]]);
    let n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
    let dot = |a: [f32; 3], b: [f32; 3]| a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    let len = (dot(n, n) * dot(c[0], c[0])).sqrt();
    len > 0.0 && dot(n, c[0]) < 0.15 * len
}

/// Position `k` (0 hip, 1 aiming) of an exported vertex record.
fn record_pos(verts: &[u8], v: u16, k: usize) -> [f32; 3] {
    let at = usize::from(v) * RECORD + 6 * k;
    [0, 1, 2].map(|c| f32::from(i16::from_le_bytes([verts[at + 2 * c], verts[at + 2 * c + 1]])) / POS_SCALE)
}

/// Drops never-visible triangles, then the vertices nothing uses. Returns the new vertex records. Visibility is judged
/// from the hip, the aim and the first `seen` of the frames.
fn trim(verts: &[u8], frames: &mut [Vec<[f32; 3]>], parts: &mut Vec<Part>, seen: usize) -> Vec<u8> {
    let mut map = vec![u16::MAX; verts.len() / RECORD];
    let mut out = Vec::new();
    for p in parts.iter_mut() {
        p.tris.retain(|t| (0..2).any(|k| can_show(t.map(|v| record_pos(verts, v, k)))) || frames.iter().take(seen).any(|f| can_show(t.map(|v| f[usize::from(v)]))));
        for t in &mut p.tris {
            for i in t.iter_mut() {
                let old = usize::from(*i);
                if map[old] == u16::MAX {
                    map[old] = (out.len() / RECORD) as u16;
                    out.extend_from_slice(&verts[old * RECORD..(old + 1) * RECORD]);
                }
                *i = map[old];
            }
        }
    }
    parts.retain(|p| !p.tris.is_empty());
    for f in frames.iter_mut() {
        let mut kept = vec![[0.0f32; 3]; out.len() / RECORD];
        for (old, &new) in map.iter().enumerate() {
            if new != u16::MAX {
                kept[usize::from(new)] = f[old];
            }
        }
        *f = kept;
    }
    out
}

struct Part {
    image: Option<String>,
    /// A camouflage pattern painted over the image, and how often it repeats across it.
    detail: Option<(String, [f32; 2])>,
    /// The materials the weapon's camouflages give these surfaces: kept apart so that every finish has the same layout.
    finishes: [Option<String>; 2],
    /// 0 opaque, 1 alpha blended (lens glass, reticles), 2 additive (sight glow).
    blend: u32,
    /// The red dot: its image is recoloured.
    glow: bool,
    sort_key: u8,
    tris: Vec<[u16; 3]>,
}

pub struct Exported {
    pub bytes: Vec<u8>,
    pub tris_in: usize,
    pub verts: usize,
    pub tris: usize,
    pub materials: usize,
    pub hip_bounds: [[f32; 3]; 2],
}

/// What turns `base` into `other`: "VMC1", the new length, a count, then runs of {offset, length, bytes padded to 4}.
/// A camouflage changes little but the textures, so the PS2 keeps one mesh per weapon and a small patch per finish.
pub fn patch(base: &[u8], other: &[u8]) -> Vec<u8> {
    let differs = |i: usize| base.get(i) != Some(&other[i]);
    let mut runs: Vec<(usize, usize)> = Vec::new();
    for i in (0..other.len()).filter(|&i| differs(i)) {
        match runs.last_mut() {
            Some(r) if i - r.1 < 16 => r.1 = i + 1,
            _ => runs.push((i, i + 1)),
        }
    }
    let mut out = b"VMC1".to_vec();
    out.extend_from_slice(&(other.len() as u32).to_le_bytes());
    out.extend_from_slice(&(runs.len() as u32).to_le_bytes());
    for (from, to) in runs {
        out.extend_from_slice(&(from as u32).to_le_bytes());
        out.extend_from_slice(&((to - from) as u32).to_le_bytes());
        out.extend_from_slice(&other[from..to]);
        while out.len() % 4 != 0 { out.push(0); }
    }
    out
}

/// The camouflage as the original's pixel shader mixes it: the gun's colour plus the pattern, less middle grey.
fn paint(d: &mut crate::render::Decoded, camo: &crate::render::Decoded, scale: [f32; 2]) {
    for y in 0..d.h {
        let v = ((y as f32 + 0.5) / d.h as f32 * scale[1]).fract();
        let cy = ((v * camo.h as f32) as usize).min(camo.h - 1);
        for x in 0..d.w {
            let u = ((x as f32 + 0.5) / d.w as f32 * scale[0]).fract();
            let cx = ((u * camo.w as f32) as usize).min(camo.w - 1);
            let (at, from) = ((y * d.w + x) * 4, (cy * camo.w + cx) * 4);
            for k in 0..3 {
                d.rgba[at + k] = (i32::from(d.rgba[at + k]) + i32::from(camo.rgba[from + k]) - 128).clamp(0, 255) as u8;
            }
        }
    }
}

/// Material name ending of the red dot inside the reflex sight.
const REFLEX_DOT: &str = "weapon_reflex_red_dot";

/// Colours a grey glow red, keeping its brightness in the red channel.
fn redden(rgba: &mut [u8]) {
    for p in rgba.chunks_exact_mut(4) {
        let l = u16::from(p[0].max(p[1]).max(p[2]));
        p[0] = l as u8;
        p[1] = (l / 10) as u8;
        p[2] = (l / 14) as u8;
    }
}

/// What the PS2 reserves for one weapon (src/renderer/viewmodel.c: VM_FILE_MAX, VM_MAX_VERTS).
const MAX_BYTES: usize = 568 * 1024;
const MAX_VERTS: usize = 5600;

/// `camo`: which of the weapon's view models: 0 plain, 1..6 the camouflage numbers of mp/attachmenttable.csv.
/// The largest weapons leave out the faces that only a sprint turns into view, to stay within the PS2's room.
pub fn export(lib: &Library, vfs: &assets::vfs::Vfs, w: &WeaponDef, camo: usize) -> Result<Exported, String> {
    let all = build(lib, vfs, w, camo, true)?;
    if all.bytes.len() <= MAX_BYTES && all.verts <= MAX_VERTS {
        return Ok(all);
    }
    build(lib, vfs, w, camo, false)
}

fn build(lib: &Library, vfs: &assets::vfs::Vfs, w: &WeaponDef, camo: usize, sprint_faces: bool) -> Result<Exported, String> {
    let (gun, gun_bones) = lib.model(w.gun_models.get(camo).and_then(Option::as_ref)).ok_or("no view model")?;
    let (hands, hand_bones) = lib.hands(w).ok_or("no hands model")?;
    let hn: Vec<&str> = hand_bones.iter().map(|s| &**s).collect();
    let gn: Vec<&str> = gun_bones.iter().map(|s| &**s).collect();
    let rig = Rig::new(&[
        RigModel { model: hands.clone(), bone_names: &hn, attach: None },
        RigModel { model: gun.clone(), bone_names: &gn, attach: Some("tag_weapon") },
    ])?;
    let (idle, idle_names) = lib.anim(w, IDLE).ok_or_else(|| format!("no idle animation {:?}; {} view anims loaded", w.anims.get(IDLE), lib.anims.len()))?;
    let idle_bind = rig.bind(idle_names);
    let ads = lib.anim(w, ADS_UP);
    let ads_bind = ads.map(|(_, n)| rig.bind(n));
    let pose_at = |aim: bool| {
        let mut layers = vec![AnimLayer { anim: idle, bind: &idle_bind, time: 0.0, weight: 1.0 }];
        if aim && let (Some((a, _)), Some(b)) = (ads, ads_bind.as_ref()) {
            layers.push(AnimLayer { anim: a, bind: b, time: 1.0, weight: 1.0 });
        }
        let mut pose = Pose::default();
        rig.pose(&layers, &Controllers::NONE, &mut pose);
        pose.bones().to_vec()
    };
    let (hip, aim) = (pose_at(false), pose_at(true));
    // Reload: the original animation sampled at even steps (none when the weapon has no such animation).
    let reload: Vec<Vec<BoneMat>> = lib.anim(w, RELOAD).map_or_else(Vec::new, |(a, names)| {
        let bind = rig.bind(names);
        (0..RELOAD_FRAMES)
            .map(|k| {
                let mut pose = Pose::default();
                let time = k as f32 / (RELOAD_FRAMES - 1) as f32;
                rig.pose(&[AnimLayer { anim: a, bind: &bind, time, weight: 1.0 }], &Controllers::NONE, &mut pose);
                pose.bones().to_vec()
            })
            .collect()
    });
    // Sprint: into it, once round the loop, and out of it. Only if the weapon has all three animations.
    let mut sprint: Vec<Vec<BoneMat>> = Vec::new();
    let mut loop_ms = 0.0f32;
    if SPRINT_ANIMS.iter().all(|&s| lib.anim(w, s).is_some()) {
        for (part, (&slot, &n)) in SPRINT_ANIMS.iter().zip(&SPRINT_SAMPLES).enumerate() {
            let (a, names) = lib.anim(w, slot).ok_or("sprint animation")?;
            let bind = rig.bind(names);
            if part == 1 && a.frame_rate > 0.0 {
                loop_ms = f32::from(a.num_frames) / a.frame_rate * 1000.0;
            }
            for k in 0..n {
                let time = k as f32 / if part == 1 { n } else { n - 1 } as f32;
                let mut pose = Pose::default();
                rig.pose(&[AnimLayer { anim: a, bind: &bind, time, weight: 1.0 }], &Controllers::NONE, &mut pose);
                sprint.push(from_camera(pose.bones(), rig.bone_index("tag_camera")));
            }
        }
    }
    // The sprint's vertex positions go behind the reload's while trimming, so that what only a sprint shows is kept.
    let mut frames: Vec<Vec<[f32; 3]>> = vec![Vec::new(); reload.len() + sprint.len()];

    let hidden: Vec<usize> = w
        .internal_name
        .as_deref()
        .and_then(|n| lib.hide.get(n))
        .map(|tags| tags.iter().filter_map(|t| gun_bones.iter().position(|b| b.eq_ignore_ascii_case(t))).collect())
        .unwrap_or_default();

    let mut verts: Vec<u8> = Vec::new();
    let mut count = 0usize;
    let mut parts: Vec<Part> = Vec::new();
    let mut bounds = [[f32::MAX; 3], [f32::MIN; 3]];
    // Surfaces share a part only if they also would with a camouflage (the first and the gold one stand for all).
    let painted = [1usize, 6].map(|c| lib.model(w.gun_models.get(c).and_then(Option::as_ref)));
    let nh = usize::from(hands.num_bones);
    for (model, first_bone, is_gun) in [(hands, 0usize, false), (gun, nh, true)] {
        let lod = &model.lod_info[0];
        let first = usize::from(lod.surf_index);
        for si in first..first + usize::from(lod.surf_count) {
            let Some(s) = model.surfs.get(si) else { continue };
            if is_gun && hidden.iter().any(|&b| s.part_bits[b >> 5] as u32 & (0x8000_0000 >> (b & 31)) != 0) {
                continue;
            }
            let material = model.materials.get(si).and_then(|m| m.as_ref());
            let image = material.and_then(|m| {
                let t = m.textures.iter().find(|t| t.semantic == 2).or_else(|| m.textures.first())?;
                match &t.source {
                    assets::zone::gfx::TextureSource::Image(Some(i)) => i.name.as_deref().map(str::to_string),
                    _ => None,
                }
            });
            let state = material.and_then(|m| [7usize, 4].iter().find_map(|&t| m.state_bits.get(m.state_bits_entry[t] as usize)));
            let blend = match state.map(|b| crate::render::classify_state(b[0])) {
                Some(Blend::Alpha) | Some(Blend::Mul) => 1u32,
                Some(Blend::Add) => 2,
                _ => 0,
            };
            let sort_key = material.map_or(0, |m| m.sort_key);
            let end = first_bone + usize::from(model.num_bones);
            let a = skin_surface(model, s, hip.get(first_bone..end).ok_or("pose too short")?);
            let b = skin_surface(model, s, aim.get(first_bone..end).ok_or("pose too short")?);
            for (pose, out) in reload.iter().chain(&sprint).zip(frames.iter_mut()) {
                let posed = skin_surface(model, s, pose.get(first_bone..end).ok_or("pose too short")?);
                out.extend(posed.iter().map(|v| v.0));
            }
            if count + a.len() > usize::from(u16::MAX) {
                return Err("too many vertices".into());
            }
            for (v, ((p, n), (q, _))) in a.iter().zip(&b).enumerate() {
                for k in 0..3 { bounds[0][k] = bounds[0][k].min(p[k]); bounds[1][k] = bounds[1][k].max(p[k]); }
                for c in p.iter().chain(q) {
                    verts.extend_from_slice(&((c * POS_SCALE).clamp(-32767.0, 32767.0) as i16).to_le_bytes());
                }
                let uv = &s.verts[v * VERTEX + 20..v * VERTEX + 24];
                let (tv, tu) = (half(u16::from_le_bytes([uv[0], uv[1]])), half(u16::from_le_bytes([uv[2], uv[3]])));
                verts.extend_from_slice(&tu.to_le_bytes());
                verts.extend_from_slice(&tv.to_le_bytes());
                // Fixed key light from above and behind the shoulder (view space), plus ambient; 128 = unlit texture.
                let len = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt().max(1e-6);
                let d = ((-0.5 * n[0] + 0.3 * n[1] + 0.81 * n[2]) / len).max(0.0);
                verts.extend_from_slice(&[(70.0 + 90.0 * d) as u8, 0, 0, 0]);
            }
            // CoD4 paints a camouflage with a second colour texture ("detailMap", name d?p) repeated detailScale times.
            // The reflex sight's dot is a glow on black that the original's shader colours and lets the scene through.
            // Its second texture is that shader's noise, not a camouflage: add the glow to the scene instead.
            let glow = material.and_then(|m| m.name.as_deref()).is_some_and(|n| n.ends_with(REFLEX_DOT));
            let blend = if glow { 2 } else { blend };
            let detail = material.filter(|_| !glow).and_then(|m| {
                let t = m.textures.iter().find(|t| t.semantic == 2 && t.name_start == b'd')?;
                let assets::zone::gfx::TextureSource::Image(Some(i)) = &t.source else { return None };
                let scale = m.constants.iter().find(|c| c.name.starts_with(b"detailScale")).map_or([1.0, 1.0], |c| [c.literal[0], c.literal[1]]);
                Some((i.name.as_deref()?.to_string(), scale))
            });
            let finishes = [0, 1].map(|k| {
                let (m, _) = painted[k].as_ref().filter(|_| is_gun)?;
                m.materials.get(si)?.as_ref()?.name.as_deref().map(str::to_string)
            });
            let part = match parts.iter_mut().position(|p| p.image == image && p.detail == detail && p.finishes == finishes && p.blend == blend && p.glow == glow) {
                Some(i) => &mut parts[i],
                None => {
                    parts.push(Part { image, detail, finishes, blend, glow, sort_key, tris: Vec::new() });
                    parts.last_mut().unwrap()
                }
            };
            for t in s.tri_indices.chunks_exact(3) {
                part.tris.push([(count + usize::from(t[0])) as u16, (count + usize::from(t[1])) as u16, (count + usize::from(t[2])) as u16]);
            }
            count += a.len();
        }
    }
    // The client draws in file order: translucent parts last, lens glass before the reticle on it.
    parts.sort_by_key(|p| (p.blend != 0, if p.blend != 0 { p.sort_key } else { 0 }));
    let tris_in: usize = parts.iter().map(|p| p.tris.len()).sum();
    let frames_len = frames.len();
    let verts = trim(&verts, &mut frames, &mut parts, if sprint_faces { frames_len } else { reload.len() });
    let count = verts.len() / RECORD;
    let tris: usize = parts.iter().map(|p| p.tris.len()).sum();
    if tris == 0 || tris > usize::from(u16::MAX) {
        return Err(format!("{tris} triangles"));
    }

    let truth = frames.split_off(reload.len());
    let mut verts = verts;
    let mut sprint_block: Vec<u8> = Vec::new();
    if !sprint.is_empty() {
        let motions: Vec<Vec<Motion>> = sprint.iter().map(|s| hip.iter().zip(s).map(|(a, b)| Motion::between(a, b)).collect()).collect();
        let at_hip: Vec<[f32; 3]> = (0..count).map(|v| record_pos(&verts, v as u16, 0)).collect();
        let (of, bones, mean, worst) = sprint_groups(&at_hip, &truth, &motions);
        if std::env::var_os("VM_SPRINT_LOG").is_some() {
            println!("  sprint {:?}: loop {loop_ms:.0} ms, error mean {mean:.2} in, worst {worst:.2} in", w.internal_name);
        }
        for (v, g) in of.iter().enumerate() {
            verts[v * RECORD + 21] = *g;
        }
        sprint_block.extend_from_slice(&[bones.len() as u8, SPRINT_SAMPLES[0] as u8, SPRINT_SAMPLES[1] as u8, SPRINT_SAMPLES[2] as u8]);
        for ms in [w.sprint_in_time as f32, loop_ms, w.sprint_out_time as f32, 0.0] {
            sprint_block.extend_from_slice(&(ms.clamp(0.0, 65535.0) as u16).to_le_bytes());
        }
        for sample in &motions {
            for &b in &bones {
                let m = &sample[b];
                for c in m.r.iter().flatten() {
                    sprint_block.extend_from_slice(&((c * 16384.0).clamp(-32767.0, 32767.0) as i16).to_le_bytes());
                }
                for c in m.t {
                    sprint_block.extend_from_slice(&((c * POS_SCALE).clamp(-32767.0, 32767.0) as i16).to_le_bytes());
                }
            }
        }
    }

    let head = 40 + 16 * parts.len();
    let muzzle = rig.bone_index("tag_flash").map(|i| [hip[i].trans, aim[i].trans]).unwrap_or_default();
    let mut body = Vec::new();
    body.extend_from_slice(&verts);
    for t in parts.iter().flat_map(|p| &p.tris) {
        for i in t { body.extend_from_slice(&i.to_le_bytes()); }
    }
    while (head + body.len()) % 4 != 0 { body.push(0); }
    let frames_off = head + body.len();
    for c in frames.iter().flatten().flatten() {
        body.extend_from_slice(&((c * POS_SCALE).clamp(-32767.0, 32767.0) as i16).to_le_bytes());
    }
    let sprint_off = if sprint_block.is_empty() { 0 } else { head + body.len() };
    body.extend_from_slice(&sprint_block);
    let mut table = Vec::new();
    let mut first = 0usize;
    for p in &parts {
        while (head + body.len()) % 64 != 0 { body.push(0); }
        let mut tex = p.image.as_deref().and_then(|n| load_image(vfs, n.trim_start_matches(',')));
        if let (Some(d), Some((name, scale))) = (tex.as_mut(), p.detail.as_ref()) {
            let camo = load_image(vfs, name.trim_start_matches(',')).ok_or_else(|| format!("no camouflage image {name}"))?;
            paint(d, &camo, *scale);
        }
        if let Some(d) = tex.as_mut().filter(|_| p.glow) {
            redden(&mut d.rgba);
        }
        let (tw, th, off) = match tex {
            Some(d) => {
                let off = head + body.len();
                let (blob, _, _) = encode_texture(&d, if p.blend == 0 { Blend::Opaque } else { Blend::Alpha });
                body.extend_from_slice(&blob[..PALETTE_BYTES + d.w * d.h]);
                (d.w, d.h, off)
            }
            None => (0, 0, 0),
        };
        for v in [tw as u16, th as u16, first as u16, p.tris.len() as u16] { table.extend_from_slice(&v.to_le_bytes()); }
        table.extend_from_slice(&(off as u32).to_le_bytes());
        // Bit 8 of the first material: the weapon aims through a full-screen scope (the original's overlay material).
        let scope = if first == 0 && w.overlay_material.is_some() { 0x100u32 } else { 0 };
        table.extend_from_slice(&(p.blend | scope).to_le_bytes());
        first += p.tris.len();
    }
    let mut bytes = b"VMD4".to_vec();
    for v in [count as u16, tris as u16, parts.len() as u16, frames.len() as u16] { bytes.extend_from_slice(&v.to_le_bytes()); }
    bytes.extend_from_slice(&((head + body.len()) as u32).to_le_bytes());
    for ms in [w.reload_time, w.reload_empty_time] { bytes.extend_from_slice(&(ms.clamp(0, 65535) as u16).to_le_bytes()); }
    bytes.extend_from_slice(&(frames_off as u32).to_le_bytes());
    for c in muzzle.iter().flatten() {
        bytes.extend_from_slice(&((c * POS_SCALE).clamp(-32767.0, 32767.0) as i16).to_le_bytes());
    }
    bytes.extend_from_slice(&(sprint_off as u32).to_le_bytes());
    bytes.extend_from_slice(&table);
    bytes.extend_from_slice(&body);
    Ok(Exported { bytes, tris_in, verts: count, tris, materials: parts.len(), hip_bounds: bounds })
}
