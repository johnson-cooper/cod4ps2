// SPDX-License-Identifier: GPL-3.0-only
//! cod4ps2-convert: reads a CoD4 1.7 install, writes PS2 packs. Never writes into the install.

mod clp;
mod decimate;
mod golden;
mod hud;
mod install;
mod pak;
mod players;
mod simplify;
mod occlude;
mod props;
mod pvs;
mod render;
mod rms_survey;
mod setup;
mod sounds;
mod viewmodel;
mod vis;

use assets::zone::{Asset, Consumer, Zone};
use std::fs::File;
use std::path::PathBuf;

fn usage() -> ! {
    eprintln!("usage:\n  cod4ps2-convert                (no arguments: convert everything, asking if needed)\n  cod4ps2-convert all [--install DIR] [--out DIR] [--maps a,b]\n  cod4ps2-convert collision [--install DIR] [--map NAME] [--out FILE]\n  cod4ps2-convert validate FILE\n  cod4ps2-convert inspect FILE
  cod4ps2-convert weapons [--install DIR] [--map NAME] [--out FILE]
  cod4ps2-convert netfreq [--install DIR] [--out FILE]
  cod4ps2-convert netfields [--install DIR] [--out FILE]
  cod4ps2-convert players [--install DIR] [--map NAME] [--out FILE]\n  cod4ps2-convert viewmodels [--install DIR] [--map NAME] [--out DIR] [--only a,b]\n  cod4ps2-convert sounds [--install DIR] [--map NAME] [--out DIR]\n  cod4ps2-convert golden [--install DIR] [--map NAME] [--out FILE]\n  cod4ps2-convert render [--install DIR] [--map NAME] [--out FILE] [--no-cull] [--grid N] [--stride N] [--verify N]");
    std::process::exit(2)
}

fn arg(args: &[String], flag: &str) -> Option<String> {
    args.iter().position(|a| a == flag).and_then(|i| args.get(i + 1).cloned())
}

fn collision(args: &[String]) -> Result<(), String> {
    let map = arg(args, "--map").unwrap_or_else(|| "mp_shipment".into());
    let root = install::locate(arg(args, "--install").as_deref())?;
    let desc = install::check(&root, &map)?;
    println!("install: {} [{desc}]", root.display());
    let out: PathBuf = arg(args, "--out").map(Into::into).unwrap_or_else(|| format!("build/data/maps/{map}.pak").into());

    let path = root.join("zone/english").join(format!("{map}.ff"));
    let f = File::open(&path).map_err(|e| format!("{}: {e}", path.display()))?;
    let zone = Zone::open(std::io::BufReader::new(f)).map_err(|e| format!("{}: {e}", path.display()))?;
    let mut clipmap = None;
    // Server consumer: keeps simulation assets (clipmap, map ents), drops renderer payload.
    zone.decode(&Consumer::Server, |a| if let Asset::Clipmap(c) = a { clipmap = Some(c); })
        .map_err(|e| format!("decode {map}: {e}"))?;
    let cm = clipmap.ok_or("zone has no clipmap asset")?;

    let mut pack = pak::PakWriter::new();
    let counts = clp::build(&cm, &mut pack);
    let bytes = pack.finish();
    if let Some(dir) = out.parent() { std::fs::create_dir_all(dir).map_err(|e| e.to_string())?; }
    std::fs::write(&out, &bytes).map_err(|e| format!("{}: {e}", out.display()))?;
    println!("wrote {} ({} bytes)", out.display(), bytes.len());
    for (name, n) in &counts.0 { println!("  {name:<20} {n}"); }
    // Validate what we just wrote, exactly as a consumer would.
    validate_file(&out)
}

/// Writes the weapon index -> (clip type, ammo type) table the server numbers weapons with, so the PS2 client can find the
/// held weapon's clip and stock in the snapshot's inventory words. The zones are the ones a dedicated server holds.
/// What a weapon's blast looks like on the PS2, from its stock name (see the WTB5 layout below).
fn explosive_kind(name: &str) -> u8 {
    if name.starts_with("frag_grenade") { 1 }
    else if name.starts_with("smoke_grenade") { 2 }
    else if name.starts_with("flash_grenade") { 3 }
    else if name.starts_with("concussion_grenade") { 4 }
    else if name.starts_with("c4") { 6 }
    else if name.starts_with("claymore") { 7 }
    else if name.starts_with("gl_") || name.starts_with("rpg") || name.starts_with("at4") { 5 }
    else { 0 }
}

/// Writes netfreq.tbl: the 256 byte frequencies CoD4's network compression is built from, read out of the install's own
/// iw3mp.exe. They are found by what they add up to, not by a fixed offset. Derived from the user's install: it stays local.
fn netfreq_cmd(args: &[String]) -> Result<(), String> {
    const SUM: i64 = 2_154_226;
    let root = install::locate(arg(args, "--install").as_deref())?;
    let out: PathBuf = arg(args, "--out").map(Into::into).unwrap_or_else(|| "build/data/netfreq.tbl".into());
    let exe = root.join("iw3mp.exe");
    let data = std::fs::read(&exe).map_err(|e| format!("{}: {e}", exe.display()))?;
    let words: Vec<i64> = data.chunks_exact(4).map(|c| i64::from(i32::from_le_bytes([c[0], c[1], c[2], c[3]]))).collect();
    let found: Vec<usize> = words
        .windows(256)
        .enumerate()
        .filter(|(_, w)| w[0] > 0 && w.iter().all(|&v| v > 0 && v < 0x100_0000) && w.iter().sum::<i64>() == SUM)
        .map(|(i, _)| i * 4)
        .collect();
    let [at] = found[..] else {
        return Err(format!("{}: expected one byte frequency table, found {}", exe.display(), found.len()));
    };
    if let Some(dir) = out.parent() { std::fs::create_dir_all(dir).map_err(|e| e.to_string())?; }
    std::fs::write(&out, &data[at..at + 1024]).map_err(|e| format!("{}: {e}", out.display()))?;
    println!("wrote {} (1024 bytes)", out.display());
    Ok(())
}

/// One `netField_t` of the game executable: name, byte offset in its structure, width code, change hint.
struct NetField { name: String, offset: u32, bits: i32, hint: u32 }

/// The longest run of net field entries in a PE image (the game keeps all its tables back to back).
fn net_field_run(data: &[u8]) -> Option<Vec<NetField>> {
    let u16at = |o: usize| data.get(o..o + 2).map(|b| u16::from_le_bytes([b[0], b[1]]) as usize);
    let u32at = |o: usize| data.get(o..o + 4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]));
    let pe = u32at(0x3c)? as usize;
    let (nsec, optional) = (u16at(pe + 6)?, u16at(pe + 20)?);
    let base = u32at(pe + 24 + 28)?;
    let mut sections = Vec::new();
    for i in 0..nsec {
        let at = pe + 24 + optional + 40 * i;
        sections.push((base.checked_add(u32at(at + 12)?)?, u32at(at + 16)?, u32at(at + 20)? as usize));
    }
    let string = |ptr: u32| -> Option<String> {
        let (va, _, raw) = *sections.iter().find(|&&(va, size, _)| ptr >= va && ptr - va < size)?;
        let s = data.get(raw + (ptr - va) as usize..)?;
        let s = &s[..s.iter().take(80).position(|&c| c == 0)?];
        let plain = s.first().is_some_and(u8::is_ascii_alphabetic) && s.iter().all(|c| c.is_ascii_graphic());
        plain.then(|| String::from_utf8_lossy(s).into_owned())
    };
    let entry = |at: usize| -> Option<NetField> {
        let (ptr, offset, bits, hint) = (u32at(at)?, u32at(at + 4)?, u32at(at + 8)? as i32, u32at(at + 12)?);
        if offset >= 0x4000 || offset % 4 != 0 || !(-128..=32).contains(&bits) || hint >= 8 { return None; }
        Some(NetField { name: string(ptr)?, offset, bits, hint })
    };
    let (mut at, mut best) = (0usize, Vec::new());
    while at + 16 <= data.len() {
        let mut run = Vec::new();
        while let Some(e) = entry(at + 16 * run.len()) { run.push(e); }
        if run.is_empty() { at += 4; continue; }
        at += 16 * run.len();
        if run.len() > best.len() { best = run; }
    }
    Some(best)
}

/// Writes netfields.tbl: the field tables CoD4's snapshots are coded with, read out of the install's own iw3mp.exe,
/// and the word positions of the fields the PS2 client uses (src/network/x4fields.h names them in the same order).
/// Derived from the user's install: it stays local.
fn netfields_cmd(args: &[String]) -> Result<(), String> {
    // (first entry, entries) in the run: the 13 entity tables, client, player state, objective, hud element.
    const TABLES: [(usize, usize); 17] = [
        (0, 59), (118, 59), (177, 59), (413, 59), (708, 59), (472, 59), (531, 59), (590, 59), (649, 59),
        (295, 58), (353, 60), (236, 59), (59, 59), (836, 24), (860, 141), (1001, 6), (1007, 40),
    ];
    // (table, field) in the order of src/network/x4fields.h
    const NAMES: &[(usize, &str)] = &[
        (14, "commandTime"), (14, "pm_type"), (14, "pm_flags"), (14, "weapFlags"), (14, "otherFlags"), (14, "origin[0]"),
        (14, "velocity[0]"), (14, "speed"), (14, "delta_angles[0]"), (14, "groundEntityNum"), (14, "jumpTime"), (14, "eFlags"),
        (14, "clientNum"), (14, "offHandIndex"), (14, "weapon"), (14, "weaponstate"), (14, "fWeaponPosFrac"),
        (14, "viewangles[0]"), (14, "viewHeightCurrent"), (14, "damageEvent"), (14, "damageYaw"), (14, "damagePitch"),
        (14, "damageCount"), (14, "weapons[0]"), (14, "sprintState.sprintButtonUpRequired"), (14, "sprintState.sprintDelay"),
        (14, "sprintState.lastSprintStart"), (14, "sprintState.lastSprintEnd"), (14, "sprintState.sprintStartMaxLength"),
        (14, "moveSpeedScaleMultiplier"), (14, "perks"), (14, "actionSlotType[0]"), (14, "actionSlotParam[0]"), (14, "leanf"),
        (0, "eType"), (0, "lerp.eFlags"), (0, "lerp.pos.trBase[0]"), (0, "lerp.pos.trDelta[0]"), (0, "lerp.apos.trBase[1]"),
        (0, "index"), (0, "clientNum"), (0, "weapon"), (0, "time2"), (0, "eventSequence"), (0, "eventParm"),
        (0, "otherEntityNum"), (0, "attackerEntityNum"), (0, "events[0]"),
        (13, "team"), (13, "name[0]"),
        (16, "type"), (16, "x"), (16, "y"), (16, "z"), (16, "fontScale"), (16, "alignOrg"), (16, "alignScreen"),
        (16, "color.rgba"), (16, "label"), (16, "text"), (16, "value"), (16, "time"), (16, "materialIndex"),
        (16, "fadeStartTime"), (16, "fadeTime"),
        (14, "bobCycle"), (14, "holdBreathScale"),   // added with the sway and bob (0.0.9): last, so an older file still loads
    ];
    let root = install::locate(arg(args, "--install").as_deref())?;
    let out: PathBuf = arg(args, "--out").map(Into::into).unwrap_or_else(|| "build/data/netfields.tbl".into());
    let exe = root.join("iw3mp.exe");
    let data = std::fs::read(&exe).map_err(|e| format!("{}: {e}", exe.display()))?;
    let run = net_field_run(&data).unwrap_or_default();
    if run.len() != 1047 || run[0].name != "eType" || run[860].name != "commandTime" {
        return Err(format!("{}: the network field tables are not where expected ({} entries)", exe.display(), run.len()));
    }
    let mut file = b"NF4T".to_vec();
    file.extend_from_slice(&1u16.to_le_bytes());
    file.extend_from_slice(&(TABLES.len() as u16).to_le_bytes());
    for (first, count) in TABLES {
        file.extend_from_slice(&(count as u16).to_le_bytes());
        for f in &run[first..first + count] {
            file.extend_from_slice(&((f.offset / 4) as u16).to_le_bytes());
            file.push(f.bits as i8 as u8);
            file.push(f.hint as u8);
        }
    }
    file.extend_from_slice(&(NAMES.len() as u16).to_le_bytes());
    for &(table, name) in NAMES {
        let (first, count) = TABLES[table];
        let f = run[first..first + count].iter().find(|f| f.name == name).ok_or_else(|| format!("field {name} not found"))?;
        file.extend_from_slice(&((f.offset / 4) as u16).to_le_bytes());
    }
    if let Some(dir) = out.parent() { std::fs::create_dir_all(dir).map_err(|e| e.to_string())?; }
    std::fs::write(&out, &file).map_err(|e| format!("{}: {e}", out.display()))?;
    println!("wrote {} ({} bytes)", out.display(), file.len());
    Ok(())
}

/// Writes classes.tbl for the PS2's Create a Class menu from mp/statsTable.csv, one item a line:
/// `W id P|S reference attachments` (primary or sidearm; a bit per attachment value 1..5: ACOG, red dot, silencer,
/// grip, grenade launcher), `G id reference` (special grenade) and `K id slot reference` (perk of slot 1..3).
/// Derived from the user's install: it stays local.
fn classes_cmd(args: &[String]) -> Result<(), String> {
    let root = install::locate(arg(args, "--install").as_deref())?;
    let out: PathBuf = arg(args, "--out").map(Into::into).unwrap_or_else(|| "build/data/classes.tbl".into());
    let mut rows: Vec<Vec<String>> = Vec::new();
    for zone in ["code_post_gfx_mp", "common_mp"] {
        let path = root.join("zone/english").join(format!("{zone}.ff"));
        let f = File::open(&path).map_err(|e| format!("{}: {e}", path.display()))?;
        let z = Zone::open(std::io::BufReader::new(f)).map_err(|e| e.to_string())?;
        z.decode(&Consumer::Server, |a| if let Asset::StringTable(t) = a {
            if rows.is_empty() && t.name.as_deref().is_some_and(|n| n.eq_ignore_ascii_case("mp/statstable.csv")) {
                let c = t.column_count as usize;
                rows = (0..t.row_count as usize).map(|r| (0..c).map(|k| t.values[r * c + k].as_deref().unwrap_or("").to_string()).collect()).collect();
            }
        }).map_err(|e| format!("decode {zone}: {e}"))?;
    }
    let mut text = String::new();
    let mut n = 0u32;
    for r in &rows {
        if r.len() < 9 { continue; }
        let (Ok(id), group, name) = (r[0].trim().parse::<u32>(), r[2].as_str(), r[4].as_str()) else { continue };
        if name.is_empty() { continue; }
        let line = match group {
            "weapon_pistol" | "weapon_smg" | "weapon_assault" | "weapon_sniper" | "weapon_shotgun" | "weapon_lmg" => {
                let mask = r[8].split_whitespace().fold(0u32, |m, a| m | match a { "acog" => 2, "reflex" => 4, "silencer" => 8, "grip" => 16, "gl" => 32, _ => 0 });
                format!("W {id} {} {name} {mask}", if group == "weapon_pistol" { "S" } else { "P" })
            }
            "weapon_grenade" if name != "frag_grenade" => format!("G {id} {name}"),
            _ => match r[8].trim() {
                "perk1" => format!("K {id} 1 {name}"),
                "perk2" => format!("K {id} 2 {name}"),
                "perk3" => format!("K {id} 3 {name}"),
                _ => continue,
            },
        };
        text.push_str(&line);
        text.push('\n');
        n += 1;
    }
    if n == 0 { return Err("mp/statsTable.csv was not found".into()); }
    if let Some(dir) = out.parent() { std::fs::create_dir_all(dir).map_err(|e| e.to_string())?; }
    std::fs::write(&out, &text).map_err(|e| format!("{}: {e}", out.display()))?;
    println!("wrote {} ({n} items, {} bytes)", out.display(), text.len());
    Ok(())
}

fn weapons_cmd(args: &[String]) -> Result<(), String> {
    use assets::zone::weapon::WeaponDef;
    use std::sync::Arc;
    let map = arg(args, "--map").unwrap_or_else(|| "mp_shipment".into());
    let root = install::locate(arg(args, "--install").as_deref())?;
    install::check(&root, &map)?;
    let out: PathBuf = arg(args, "--out").map(Into::into).unwrap_or_else(|| "build/data/weapons.tbl".into());
    let mut defs: Vec<Arc<WeaponDef>> = Vec::new();
    for zone in ["code_post_gfx_mp", "localized_code_post_gfx_mp", "common_mp", "localized_common_mp", map.as_str()] {
        let path = root.join("zone/english").join(format!("{zone}.ff"));
        let f = File::open(&path).map_err(|e| format!("{}: {e}", path.display()))?;
        let zone_ff = Zone::open(std::io::BufReader::new(f)).map_err(|e| format!("{}: {e}", path.display()))?;
        zone_ff.decode(&Consumer::Server, |a| if let Asset::Weapon(w) = a { defs.push(w); }).map_err(|e| format!("decode {zone}: {e}"))?;
    }
    let table = sim::weapon::WeaponTable::new(&defs).map_err(|e| format!("weapon table: {e:?}"))?;
    // WTB5: magic, u16 count, then per weapon (index 1..=count): u8 clip type, u8 ammo type, u8 1 when it is a primary (a
    // weapon the player can switch to), u8 move speed scale and u8 aiming move speed scale, both in hundredths (0 = none),
    // u8 aiming field of view in degrees (0 = no zoom), u8 zoom-in and u8 zoom-out fractions in hundredths,
    // u16 milliseconds to raise to the sights and u16 to lower, u8 kind of explosive (1 frag, 2 smoke, 3 flash,
    // 4 concussion, 5 rocket or launched grenade, 6 C4, 7 claymore; 0 anything else), u8 alternate-mode weapon index.
    let mut bytes = b"WTB5".to_vec();
    bytes.extend_from_slice(&(table.len() as u16).to_le_bytes());
    for i in 1..=table.len() as u16 {
        let w = table.info(i);
        bytes.push(w.clip_index as u8);
        bytes.push(w.ammo_index as u8);
        bytes.push(matches!(w.inventory_type, sim::weapon::InventoryType::Primary) as u8);
        for scale in [w.move_speed_scale, w.ads_move_speed_scale] {
            bytes.push((scale * 100.0).round().clamp(0.0, 255.0) as u8);
        }
        let def = defs.iter().find(|d| d.internal_name.as_deref().is_some_and(|n| n.eq_ignore_ascii_case(&w.name)));
        let (fov, zin, zout, tin, tout) = def.map_or((0.0, 0.0, 0.0, 0, 0), |d| (d.ads_zoom_fov, d.ads_zoom_in_frac, d.ads_zoom_out_frac, d.ads_trans_in_time, d.ads_trans_out_time));
        bytes.push(fov.round().clamp(0.0, 90.0) as u8);
        bytes.push((zin * 100.0).round().clamp(0.0, 100.0) as u8);
        bytes.push((zout * 100.0).round().clamp(0.0, 100.0) as u8);
        bytes.extend_from_slice(&(tin.clamp(0, 5000) as u16).to_le_bytes());
        bytes.extend_from_slice(&(tout.clamp(0, 5000) as u16).to_le_bytes());
        bytes.push(explosive_kind(&w.name));
        bytes.push(u8::try_from(w.alt_weapon).unwrap_or(0));
        if matches!(&*w.name, "m4_mp" | "m4_acog_mp" | "m4_reflex_mp" | "m40a3_mp" | "m40a3_acog_mp" | "barrett_mp" | "beretta_mp") {
            println!("{}: aim fov {fov}, zoom in/out {zin}/{zout}, raise/lower {tin}/{tout} ms", w.name);
        }
    }
    // wfeel.tbl (WFL1): how each weapon sways and bobs, in the weapons.tbl order: magic, u16 count, then per weapon
    // u8 flags (1 = looks through a scope overlay, 2 = can aim down the sights) and eight f32: aiming idle amount,
    // hip idle amount, aiming idle speed, hip idle speed, crouch and prone idle factors, aiming bob factor and
    // aiming view bob multiplier (the weapon file's fAdsIdleAmount ... fAdsViewBobMult).
    let mut feel = b"WFL1".to_vec();
    feel.extend_from_slice(&(table.len() as u16).to_le_bytes());
    for i in 1..=table.len() as u16 {
        let w = table.info(i);
        let def = defs.iter().find(|d| d.internal_name.as_deref().is_some_and(|n| n.eq_ignore_ascii_case(&w.name)));
        match def {
            Some(d) => {
                feel.push((d.overlay_reticle != 0) as u8 | (((d.aim_down_sight != 0) as u8) << 1));
                for v in [d.ads_idle_amount, d.hip_idle_amount, d.ads_idle_speed, d.hip_idle_speed, d.idle_crouch_factor, d.idle_prone_factor, d.ads_bob_factor, d.ads_view_bob_mult] {
                    feel.extend_from_slice(&v.to_le_bytes());
                }
            }
            None => feel.extend_from_slice(&[0u8; 33]),
        }
    }
    std::fs::write(out.with_file_name("wfeel.tbl"), &feel).map_err(|e| e.to_string())?;
    // wkick.tbl (WKK1): the recoil of each weapon, in the weapons.tbl order: magic, u16 count, then 28 f32 per weapon:
    // aiming gun kick (pitch min, max, yaw min, max, accel, speed max, speed decay, static decay), aiming view kick
    // (pitch min, max, yaw min, max, centre speed), the same two for the hip, then the gun's largest pitch and yaw.
    let mut kick = b"WKK1".to_vec();
    kick.extend_from_slice(&(table.len() as u16).to_le_bytes());
    for i in 1..=table.len() as u16 {
        let w = table.info(i);
        let def = defs.iter().find(|d| d.internal_name.as_deref().is_some_and(|n| n.eq_ignore_ascii_case(&w.name)));
        match def {
            Some(d) => {
                for v in [
                    d.ads_gun_kick_pitch_min, d.ads_gun_kick_pitch_max, d.ads_gun_kick_yaw_min, d.ads_gun_kick_yaw_max,
                    d.ads_gun_kick_accel, d.ads_gun_kick_speed_max, d.ads_gun_kick_speed_decay, d.ads_gun_kick_static_decay,
                    d.ads_view_kick_pitch_min, d.ads_view_kick_pitch_max, d.ads_view_kick_yaw_min, d.ads_view_kick_yaw_max, d.ads_view_kick_center_speed,
                    d.hip_gun_kick_pitch_min, d.hip_gun_kick_pitch_max, d.hip_gun_kick_yaw_min, d.hip_gun_kick_yaw_max,
                    d.hip_gun_kick_accel, d.hip_gun_kick_speed_max, d.hip_gun_kick_speed_decay, d.hip_gun_kick_static_decay,
                    d.hip_view_kick_pitch_min, d.hip_view_kick_pitch_max, d.hip_view_kick_yaw_min, d.hip_view_kick_yaw_max, d.hip_view_kick_center_speed,
                    d.gun_max_pitch, d.gun_max_yaw,
                ] {
                    kick.extend_from_slice(&v.to_le_bytes());
                }
            }
            None => kick.extend_from_slice(&[0u8; 112]),
        }
    }
    std::fs::write(out.with_file_name("wkick.tbl"), &kick).map_err(|e| e.to_string())?;
    if let Some(dir) = out.parent() { std::fs::create_dir_all(dir).map_err(|e| e.to_string())?; }
    std::fs::write(&out, &bytes).map_err(|e| format!("{}: {e}", out.display()))?;
    // the same numbering as names, one a line from index 1: a CoD4x server numbers its weapons by its own list
    let names: String = (1..=table.len() as u16).map(|i| format!("{}\n", table.info(i).name)).collect();
    std::fs::write(out.with_extension("nam"), names).map_err(|e| e.to_string())?;
    println!("wrote {} ({} weapons, {} ammo types, {} clip types)", out.display(), table.len(), table.ammo_types(), table.clip_types());
    Ok(())
}

/// Writes `w<index>.vmd` (see viewmodel.rs) for every primary weapon, numbered as in weapons.tbl.
fn viewmodels_cmd(args: &[String]) -> Result<(), String> {
    let map = arg(args, "--map").unwrap_or_else(|| "mp_shipment".into());
    let root = install::locate(arg(args, "--install").as_deref())?;
    install::check(&root, &map)?;
    let out: PathBuf = arg(args, "--out").map(Into::into).unwrap_or_else(|| "build/data/viewmodels".into());
    let only: Option<Vec<String>> = arg(args, "--only").map(|v| v.split(',').map(str::to_string).collect());
    let zones = ["code_post_gfx_mp", "localized_code_post_gfx_mp", "common_mp", "localized_common_mp", map.as_str()];
    let lib = viewmodel::Library::load(&root, &zones)?;
    let table = sim::weapon::WeaponTable::new(&lib.weapons).map_err(|e| format!("weapon table: {e:?}"))?;
    let vfs = assets::vfs::Vfs::open_stock(&root, 0).map_err(|e| format!("vfs: {e}"))?;
    std::fs::create_dir_all(&out).map_err(|e| e.to_string())?;
    let (mut done, mut failed, mut biggest) = (0u32, 0u32, 0usize);
    let (mut finishes, mut finish_bytes, mut finish_biggest) = (0u32, 0usize, 0usize);
    for i in 1..=table.len() as u16 {
        let info = table.info(i);
        let name: &str = &info.name;
        if matches!(info.inventory_type, sim::weapon::InventoryType::Offhand) { continue; }
        if only.as_ref().is_some_and(|o| !o.iter().any(|n| n == name)) { continue; }
        let Some(def) = lib.weapons.iter().find(|w| w.internal_name.as_deref().is_some_and(|n| n.eq_ignore_ascii_case(name))) else { continue };
        match viewmodel::export(&lib, &vfs, def, 0) {
            Ok(e) => {
                for camo in 1..=6usize {
                    if def.gun_models.get(camo).and_then(Option::as_ref).is_none() { continue; }
                    match viewmodel::export(&lib, &vfs, def, camo) {
                        Ok(c) if c.bytes != e.bytes => {
                            let p = viewmodel::patch(&e.bytes, &c.bytes);
                            std::fs::write(out.join(format!("w{i}_c{camo}.vmc")), &p).map_err(|e| e.to_string())?;
                            finishes += 1;
                            finish_bytes += p.len();
                            finish_biggest = finish_biggest.max(p.len());
                            biggest = biggest.max(c.bytes.len());
                        }
                        Ok(_) => {}
                        Err(e) => println!("w{i} {name} camouflage {camo}: skipped ({e})"),
                    }
                }
                std::fs::write(out.join(format!("w{i}.vmd")), &e.bytes).map_err(|e| e.to_string())?;
                if only.is_some() || i == 14 || i == 64 {
                    println!("w{i} {name}: {} verts, {} of {} tris, {} materials, {} bytes, hip bounds {:?}", e.verts, e.tris, e.tris_in, e.materials, e.bytes.len(), e.hip_bounds);
                }
                biggest = biggest.max(e.bytes.len());
                done += 1;
            }
            Err(e) => { println!("w{i} {name}: skipped ({e})"); failed += 1; }
        }
    }
    println!("{done} view models written to {} ({failed} skipped, largest {biggest} bytes)", out.display());
    println!("{finishes} camouflage patches, {finish_bytes} bytes in all, largest {finish_biggest}");
    Ok(())
}

/// Writes each primary weapon's fire and reload clips (see sounds.rs), numbered as in weapons.tbl.
/// Third-person player bodies for one map, one PLM1 file.
fn players_cmd(args: &[String]) -> Result<(), String> {
    let map = arg(args, "--map").unwrap_or_else(|| "mp_shipment".into());
    let root = install::locate(arg(args, "--install").as_deref())?;
    install::check(&root, &map)?;
    let out: PathBuf = arg(args, "--out").map(Into::into).unwrap_or_else(|| format!("build/data/players/{map}.plm").into());
    let zones = ["common_mp", map.as_str()];
    let lib = players::Library::load(&root, &zones)?;
    let vfs = assets::vfs::Vfs::open_stock(&root, 0).map_err(|e| format!("vfs: {e}"))?;
    let done = players::export(&lib, &vfs)?;
    if let Some(dir) = out.parent() { std::fs::create_dir_all(dir).map_err(|e| e.to_string())?; }
    std::fs::write(&out, &done.bytes).map_err(|e| format!("{}: {e}", out.display()))?;
    for line in &done.summary { println!("  {line}"); }
    println!("wrote {} ({} bytes)", out.display(), done.bytes.len());
    Ok(())
}

fn sounds_cmd(args: &[String]) -> Result<(), String> {
    let map = arg(args, "--map").unwrap_or_else(|| "mp_shipment".into());
    let root = install::locate(arg(args, "--install").as_deref())?;
    install::check(&root, &map)?;
    let out: PathBuf = arg(args, "--out").map(Into::into).unwrap_or_else(|| "build/data/sounds".into());
    let zones = ["code_post_gfx_mp", "localized_code_post_gfx_mp", "common_mp", "localized_common_mp", map.as_str()];
    let lib = viewmodel::Library::load(&root, &zones)?;
    let table = sim::weapon::WeaponTable::new(&lib.weapons).map_err(|e| format!("weapon table: {e:?}"))?;
    let vfs = assets::vfs::Vfs::open_stock(&root, 0).map_err(|e| format!("vfs: {e}"))?;
    std::fs::create_dir_all(&out).map_err(|e| e.to_string())?;
    let (mut fire, mut reload, mut silent, mut biggest) = (0u32, 0u32, 0u32, 0usize);
    for i in 1..=table.len() as u16 {
        let info = table.info(i);
        if matches!(info.inventory_type, sim::weapon::InventoryType::Offhand) { continue; }
        let name: &str = &info.name;
        let Some(w) = lib.weapons.iter().find(|w| w.internal_name.as_deref().is_some_and(|n| n.eq_ignore_ascii_case(name))) else { continue };
        let get = |alias: &Option<std::sync::Arc<str>>| alias.as_deref().and_then(|a| lib.aliases.pcm(&vfs, a));
        let shot = get(&w.sounds.fire_sound_player).or_else(|| get(&w.sounds.fire_sound));
        let reload_clip = get(&w.sounds.reload_sound_player).or_else(|| get(&w.sounds.reload_sound)).or_else(|| {
            let mut mixed = sounds::Pcm::new();
            let seconds = w.reload_time.max(0) as f32 / 1000.0;
            for (alias, at) in lib.reload_notes(w) {
                if let Some(p) = lib.aliases.pcm(&vfs, &alias) {
                    sounds::mix(&mut mixed, &p, (at.clamp(0.0, 1.0) * seconds * sounds::RATE as f32) as usize);
                }
            }
            (!mixed.is_empty()).then_some(mixed)
        });
        if shot.is_none() { silent += 1; }
        for (kind, bytes) in [("fire", shot.map(|p| sounds::fire_file(&p))), ("reload", reload_clip.map(|p| sounds::reload_file(&p)))] {
            let Some(bytes) = bytes else { continue };
            std::fs::write(out.join(format!("w{i}_{kind}.adp")), &bytes).map_err(|e| e.to_string())?;
            if kind == "fire" { fire += 1 } else { reload += 1 }
            biggest = biggest.max(bytes.len());
            if i == 14 || i == 64 { println!("w{i} {name} {kind}: {} bytes", bytes.len()); }
        }
    }
    // the two blasts every map needs, heard wherever they go off
    for (file, weapon) in [("explode", "frag_grenade_mp"), ("flashbang", "flash_grenade_mp")] {
        let named = lib.weapons.iter().find(|w| w.internal_name.as_deref().is_some_and(|n| n.eq_ignore_ascii_case(weapon))).and_then(|w| w.proj_explosion_sound.clone());
        // grenades without their own alias take the surface's blast sound
        let alias = named.filter(|a| lib.aliases.pcm(&vfs, a).is_some()).or_else(|| ["grenade_explode_default", "grenade_explode_concrete", "grenade_explode_dirt"].iter().find(|a| lib.aliases.pcm(&vfs, a).is_some()).map(|a| std::sync::Arc::from(*a)));
        match alias.as_deref().and_then(|a| lib.aliases.pcm(&vfs, a)) {
            Some(p) => {
                let bytes = sounds::fire_file(&p);
                std::fs::write(out.join(format!("{file}.adp")), &bytes).map_err(|e| e.to_string())?;
                println!("{file}: {} bytes", bytes.len());
            }
            None => println!("{file}: no readable sound ({alias:?})"),
        }
    }
    println!("{fire} fire and {reload} reload clips written to {} ({silent} weapons without a readable fire sound, largest {biggest} bytes)", out.display());
    Ok(())
}

/// Writes ui.hud: the HUD and menu art, fonts and rank tables from the install (hud.rs). It stays local.
fn hud_cmd(args: &[String]) -> Result<(), String> {
    let root = install::locate(arg(args, "--install").as_deref())?;
    let out: PathBuf = arg(args, "--out").map(Into::into).unwrap_or_else(|| "build/data/ui.hud".into());
    let done = hud::export(&root)?;
    if let Some(dir) = out.parent() { std::fs::create_dir_all(dir).map_err(|e| e.to_string())?; }
    std::fs::write(&out, &done.bytes).map_err(|e| format!("{}: {e}", out.display()))?;
    for line in &done.summary { println!("  {line}"); }
    println!("wrote {} ({} bytes)", out.display(), done.bytes.len());
    Ok(())
}

fn golden_cmd(args: &[String]) -> Result<(), String> {
    let map = arg(args, "--map").unwrap_or_else(|| "mp_shipment".into());
    let root = install::locate(arg(args, "--install").as_deref())?;
    install::check(&root, &map)?;
    let out: PathBuf = arg(args, "--out").map(Into::into).unwrap_or_else(|| format!("build/data/maps/{map}.points").into());
    let path = root.join("zone/english").join(format!("{map}.ff"));
    let f = File::open(&path).map_err(|e| format!("{}: {e}", path.display()))?;
    let zone = Zone::open(std::io::BufReader::new(f)).map_err(|e| e.to_string())?;
    let mut clipmap = None;
    zone.decode(&Consumer::Server, |a| if let Asset::Clipmap(c) = a { clipmap = Some(c); }).map_err(|e| e.to_string())?;
    let cm = clipmap.ok_or("zone has no clipmap asset")?;
    let (bytes, solid) = golden::generate(&cm, 20000);
    if let Some(dir) = out.parent() { std::fs::create_dir_all(dir).map_err(|e| e.to_string())?; }
    std::fs::write(&out, &bytes).map_err(|e| e.to_string())?;
    println!("wrote {} ({} bytes, {} points, {} with nonzero contents)", out.display(), bytes.len(), (bytes.len() - 8) / 16, solid);
    let (tb, hits) = golden::generate_traces(&cm, 6000);
    let tout = out.with_extension("traces");
    std::fs::write(&tout, &tb).map_err(|e| e.to_string())?;
    println!("wrote {} ({} bytes, {} traces, {} hit something)", tout.display(), tb.len(), (tb.len() - 8) / 76, hits);
    Ok(())
}

fn load_world(args: &[String]) -> Result<std::sync::Arc<assets::zone::gfxworld::GfxWorld>, String> {
    let map = arg(args, "--map").unwrap_or_else(|| "mp_shipment".into());
    let root = install::locate(arg(args, "--install").as_deref())?;
    install::check(&root, &map)?;
    let path = root.join("zone/english").join(format!("{map}.ff"));
    let f = File::open(&path).map_err(|e| format!("{}: {e}", path.display()))?;
    let zone = Zone::open(std::io::BufReader::new(f)).map_err(|e| e.to_string())?;
    let mut world = None;
    zone.decode(&Consumer::Client, |a| if let Asset::GfxWorld(w) = a { world = Some(w); }).map_err(|e| e.to_string())?;
    world.ok_or_else(|| "zone has no gfxworld asset".to_string())
}

fn load_clipmap(args: &[String]) -> Result<std::sync::Arc<assets::zone::clipmap::Clipmap>, String> {
    let map = arg(args, "--map").unwrap_or_else(|| "mp_shipment".into());
    let root = install::locate(arg(args, "--install").as_deref())?;
    let path = root.join("zone/english").join(format!("{map}.ff"));
    let f = File::open(&path).map_err(|e| format!("{}: {e}", path.display()))?;
    let zone = Zone::open(std::io::BufReader::new(f)).map_err(|e| e.to_string())?;
    let mut clipmap = None;
    zone.decode(&Consumer::Server, |a| if let Asset::Clipmap(c) = a { clipmap = Some(c); }).map_err(|e| e.to_string())?;
    clipmap.ok_or_else(|| "zone has no clipmap asset".to_string())
}

/// Prints how many world triangles the player-bounds cull keeps for several margins (read-only).
fn bounds_survey_cmd(args: &[String]) -> Result<(), String> {
    let map = arg(args, "--map").unwrap_or_else(|| "mp_shipment".into());
    let w = load_world(args)?;
    let cm = load_clipmap(args)?;
    let spawns: Vec<[f32; 3]> = cm.map_ents.as_ref().map(|me| clp::parse_spawns(&me.entity_string)).unwrap_or_default().iter().map(|s| s.origin).collect();
    let grid = vis::Params::default().grid;
    print!("{map}:");
    let mut base = 0usize;
    for margin in [0.0f32, 64.0, 128.0, 256.0, 512.0, 1024.0] {
        let (mask, _, _, _) = vis::bounds_keep(&w, &cm, &spawns, grid, margin);
        let kept = mask.iter().filter(|&&k| k).count();
        if margin == 0.0 { base = kept; }
        print!("  m{margin:.0}: {kept}");
    }
    println!("  (of {}; margin 0 = {base})", w.indices.len() / 3);
    Ok(())
}

fn render_cmd(args: &[String]) -> Result<(), String> {
    let map = arg(args, "--map").unwrap_or_else(|| "mp_shipment".into());
    let root = install::locate(arg(args, "--install").as_deref())?;
    let w = load_world(args)?;
    let vfs = assets::vfs::Vfs::open_stock(&root, 0).map_err(|e| format!("vfs: {e}"))?;
    let out: PathBuf = arg(args, "--out").map(Into::into).unwrap_or_else(|| format!("build/data/maps/{map}.rnd").into());
    let mut pack = pak::PakWriter::new();
    // Offline visibility cull: keep only triangles some playable-area eye can see (vis.rs). --no-cull writes the full mesh.
    let mut keep: Option<Vec<bool>> = None;
    let mut cm_for_light = None;
    if !args.iter().any(|a| a == "--no-cull") {
        let cm = load_clipmap(args)?;
        cm_for_light = Some(cm.clone());
        let spawns: Vec<[f32; 3]> = cm.map_ents.as_ref().map(|me| clp::parse_spawns(&me.entity_string)).unwrap_or_default().iter().map(|s| s.origin).collect();
        { let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]); for s in &spawns { for k in 0..3 { lo[k] = lo[k].min(s[k]); hi[k] = hi[k].max(s[k]); } } println!("vis: {} spawns, x {:.0}..{:.0} y {:.0}..{:.0} z {:.0}..{:.0}", spawns.len(), lo[0], hi[0], lo[1], hi[1], lo[2], hi[2]); }
        let mut prm = vis::Params::default();
        if let Some(g) = arg(args, "--grid").and_then(|v| v.parse().ok()) { prm.grid = g; }
        if args.iter().any(|a| a == "--facing-only") { prm.facing_only = true; }
        if args.iter().any(|a| a == "--pvs") { prm.use_pvs = true; }
        if let Some(g) = arg(args, "--stride").and_then(|v| v.parse().ok()) { prm.stride = g; }
        if !args.iter().any(|a| a == "--visibility") {
            // Default: the player-bounds box (everything inside where players can be is kept, everything outside is dropped).
            let margin = arg(args, "--bounds-margin").and_then(|v| v.parse().ok()).unwrap_or(256.0);
            let (mask, lo, hi, nodes) = vis::bounds_keep(&w, &cm, &spawns, prm.grid, margin);
            let kept = mask.iter().filter(|&&k| k).count();
            println!("bounds cull: {nodes} reachable positions, box x {:.0}..{:.0} y {:.0}..{:.0} (margin {margin}): kept {kept} of {} triangles", lo[0], hi[0], lo[1], hi[1], mask.len());
            keep = Some(mask);
        } else {
        let (mask, rep) = vis::compute(&w, &cm, &spawns, &prm);
        println!("vis: {} reachable positions ({:.0}..{:.0}, {:.0}..{:.0}, z {:.0}..{:.0}) filled in {:.1} s; {} eyes in {} clusters", rep.nodes,
            rep.bounds_min[0], rep.bounds_max[0], rep.bounds_min[1], rep.bounds_max[1], rep.bounds_min[2], rep.bounds_max[2], rep.secs_fill, rep.eyes, rep.eye_clusters);
        println!("vis: {} triangles: kept {} ({} near a reachable position), culled {} hidden + {} never front-facing; {} rays in {:.1} s", rep.tris, rep.kept,
            rep.kept_near, rep.culled_hidden, rep.culled_backfacing, rep.rays, rep.secs_vis);
        if let Some(e) = arg(args, "--probe-eye") {
            let v: Vec<f32> = e.split(',').filter_map(|x| x.trim().parse().ok()).collect();
            if v.len() == 3 { vis::probe_eye(&w, &cm, &mask, &prm, [v[0], v[1], v[2]]); }
        }
        if let Some(n) = arg(args, "--verify").and_then(|v| v.parse::<usize>().ok()) {
            let (tested, visible, eyes) = vis::verify(&w, &cm, &spawns, &mask, &prm, n);
            println!("vis verify: {tested} culled triangles re-tested from {eyes} random probes: {visible} visible from some probe");
        }
        keep = Some(mask);
        }
    }
    // Baked sun shadow / sky occlusion into the vertex tints (needs the collision brushes; --no-bake skips it).
    let baker = if args.iter().any(|a| a == "--no-bake") { None } else {
        let cm = match cm_for_light { Some(c) => c, None => load_clipmap(args)? };
        Some(vis::LightBaker::new(&cm))
    };
    // Props are limited to where players can be: the spawns' box and a wide margin (their far backdrop is not drawn).
    let props = if args.iter().any(|a| a == "--no-props") {
        props::Props::default()
    } else {
        let cm = load_clipmap(args)?;
        let spawns: Vec<[f32; 3]> = cm.map_ents.as_ref().map(|me| clp::parse_spawns(&me.entity_string)).unwrap_or_default().iter().map(|s| s.origin).collect();
        let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
        for s in &spawns {
            for k in 0..3 {
                lo[k] = lo[k].min(s[k]);
                hi[k] = hi[k].max(s[k]);
            }
        }
        let inside = |p: [f32; 3]| spawns.is_empty() || (0..2).all(|k| p[k] >= lo[k] - 1500.0 && p[k] <= hi[k] + 1500.0);
        let p = props::gather(&root, &map, &w, &inside)?;
        println!("{}", p.summary);
        p
    };
    let t_bake = std::time::Instant::now();
    let light_fn = baker.as_ref().map(|b| move |p: [f32; 3], n: [f32; 3]| b.factor(p, n));
    // Precalculated occlusion needs to know where players can stand (--no-occlusion writes none; it takes the longest).
    let floors = if args.iter().any(|a| a == "--no-occlusion") { Vec::new() } else { playable_floors(args)? };
    let st = render::build(&w, Some(&vfs), &mut pack, keep.as_deref(), light_fn.as_ref().map(|f| f as &dyn Fn([f32; 3], [f32; 3]) -> f32), args.iter().any(|a| a == "--lightmap"), &props, render::min_tri_area_for(&map), &floors, !args.iter().any(|a| a == "--no-smooth-light"), arg(args, "--tri-budget").and_then(|v| v.parse().ok()).unwrap_or_else(|| render::tri_budget_for(&map)));
    println!("build incl. light bake: {:.1} s", t_bake.elapsed().as_secs_f32());
    let bytes = pack.finish();
    if let Some(dir) = out.parent() { std::fs::create_dir_all(dir).map_err(|e| e.to_string())?; }
    std::fs::write(&out, &bytes).map_err(|e| format!("{}: {e}", out.display()))?;
    println!("wrote {} ({} bytes)", out.display(), bytes.len());
    println!("{st:#?}");
    let p = pak::PakReader::open(&bytes)?;
    let r = render::validate(&p)?;
    println!("validate: OK ({} batches, {} verts, {} tris, {} materials, {} textured)", r.batches, r.verts, r.tris, r.materials, r.textured);
    Ok(())
}

/// `pvs --map X --rnd FILE`: how much precalculated occlusion would hide on a converted map (nothing is written).
fn pvs_cmd(args: &[String]) -> Result<(), String> {
    let path = arg(args, "--rnd").ok_or("pvs needs --rnd <file.rnd>")?;
    let bytes = std::fs::read(&path).map_err(|e| format!("{path}: {e}"))?;
    let scene = pvs::Scene::from_pack(&pak::PakReader::open(&bytes)?)?;
    let floors = playable_floors(args)?;
    let t = std::time::Instant::now();
    let cells = pvs::compute(&scene, &floors);
    let secs = t.elapsed().as_secs_f32();
    let m = pvs::measure(&scene, &cells, &floors, 300);
    println!("pvs {}: {} cells in {secs:.0} s, about {} KiB; hidden in view: {:.0}% of world triangles ({:.0}% in the heaviest views), {:.0}% of batches, {:.0}% of props",
        path, m.cells, m.bytes / 1024, m.tris_hidden * 100.0, m.heavy_tris_hidden * 100.0, m.batches_hidden * 100.0, m.props_hidden * 100.0);
    println!("pvs check: {} of {} unsampled positions would miss something, {:.2} items a position on average", m.probes_wrong, m.probes, m.missed_per_probe);
    Ok(())
}

/// Where players can stand: the flood fill from the spawns.
fn playable_floors(args: &[String]) -> Result<Vec<[f32; 3]>, String> {
    let cm = load_clipmap(args)?;
    let spawns: Vec<[f32; 3]> = cm.map_ents.as_ref().map(|me| clp::parse_spawns(&me.entity_string)).unwrap_or_default().iter().map(|s| s.origin).collect();
    let world = sim::cm::CollisionWorld::new(cm.clone());
    let grid = 16.0;
    Ok(vis::reachable(&world, &spawns, grid).iter().map(|n| [n.0 as f32 * grid, n.1 as f32 * grid, n.2]).collect())
}

fn validate_file(path: &std::path::Path) -> Result<(), String> {
    let bytes = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let p = pak::PakReader::open(&bytes)?;
    let rep = clp::validate(&p)?;
    println!("validate {}: OK ({} entries, {} unresolved plane refs, {} spawns)", path.display(), p.entries.len(), rep.unresolved_planes, rep.spawns);
    Ok(())
}

fn inspect(path: &str) -> Result<(), String> {
    let bytes = std::fs::read(path).map_err(|e| format!("{path}: {e}"))?;
    let p = pak::PakReader::open(&bytes)?;
    for e in &p.entries { println!("{:<22} kind {:#05x} offset {:>8} size {:>8} crc {:08x}", e.name, e.kind, e.offset, e.stored_size, e.crc); }
    println!("{} bytes total", bytes.len());
    Ok(())
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let res = match args.first().map(String::as_str) {
        None => setup::run(&[], true),
        Some("all") => setup::run(&args[1..], false),
        Some("collision") => collision(&args[1..]),
        Some("bounds-survey") => bounds_survey_cmd(&args[1..]),
        Some("rms-survey") => args.get(1).map(|p| std::fs::read(p).map_err(|e| e.to_string()).and_then(|b| rms_survey::run(&b)).map(|t| print!("{t}"))).unwrap_or_else(|| usage()),
        Some("validate") => args.get(1).map(|p| validate_file(std::path::Path::new(p))).unwrap_or_else(|| usage()),
        Some("survey") => load_world(&args[1..]).map(|w| print!("{}", render::survey(&w))),
        Some("render") => render_cmd(&args[1..]),
        Some("pvs") => pvs_cmd(&args[1..]),
        Some("probe-lm") => load_world(&args[1..]).map(|w| print!("{}", render::probe_lightmaps(&w))),
        Some("sky") => sky_cmd(&args[1..]),
        Some("golden") => golden_cmd(&args[1..]),
        Some("classes") => classes_cmd(&args[1..]),
        Some("weapons") => weapons_cmd(&args[1..]),
        Some("netfreq") => netfreq_cmd(&args[1..]),
        Some("netfields") => netfields_cmd(&args[1..]),
        Some("viewmodels") => viewmodels_cmd(&args[1..]),
        Some("players") => players_cmd(&args[1..]),
        Some("sounds") => sounds_cmd(&args[1..]),
        Some("hud") => hud_cmd(&args[1..]),
        Some("inspect") => args.get(1).map(|p| inspect(p)).unwrap_or_else(|| usage()),
        _ => usage(),
    };
    if let Err(e) = res {
        eprintln!("error: {e}");
        std::process::exit(1);
    }
}

/// Prints the average colour of each face of the map's sky cube map (top and horizon rows), used to pick the viewer's background.
fn sky_cmd(args: &[String]) -> Result<(), String> {
    let w = load_world(args)?;
    let root = install::locate(arg(args, "--install").as_deref())?;
    let vfs = assets::vfs::Vfs::open_stock(&root, 0).map_err(|e| format!("vfs: {e}"))?;
    for sf in &w.dpvs.surfaces {
        let Some(m) = sf.material.as_ref() else { continue };
        if !m.name.as_deref().unwrap_or("").contains("/sky") { continue; }
        for t in m.textures.iter() {
            if let assets::zone::gfx::TextureSource::Image(Some(i)) = &t.source {
                let name = i.name.as_deref().unwrap_or("?");
                let img = assets::iwi::load(&vfs, name).map_err(|e| format!("{name}: {e:?}"))?;
                println!("sky image {name}: {}x{}, {} faces, {} mips", img.header.width, img.header.height, img.header.face_count(), img.mip_count());
                let mip = img.mip_count().saturating_sub(3);
                for f in 0..img.header.face_count() {
                    let l = img.level(mip, f);
                    let px = l.to_rgba8(img.texels);
                    let (w_, h_) = (l.width as usize, l.height as usize);
                    let avg = |r0: usize, r1: usize| { let mut s = [0u64; 3]; let mut n = 0u64; for y in r0..r1.max(r0 + 1) { for x in 0..w_ { let o = (y * w_ + x) * 4; for c in 0..3 { s[c] += px[o + c] as u64; } n += 1; } } [s[0] / n, s[1] / n, s[2] / n] };
                    println!("  face {f} ({}x{}): top {:?} middle {:?} bottom {:?}", w_, h_, avg(0, h_ / 8), avg(h_ * 3 / 8, h_ * 5 / 8), avg(h_ * 7 / 8, h_));
                }
            }
        }
        break;
    }
    Ok(())
}
