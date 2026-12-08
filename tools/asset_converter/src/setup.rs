// SPDX-License-Identifier: GPL-3.0-only
//! `cod4ps2-convert all` (and a start with no arguments): everything the PS2 program reads, converted from the user's
//! own install into one `cod4ps2` folder. Each step is the ordinary subcommand, so the output is the same either way.

use std::io::{BufRead, Write};
use std::path::{Path, PathBuf};

use crate::install;

/// The stock multiplayer maps of version 1.7. One that the install does not have is skipped.
const MAPS: [&str; 20] = [
    "mp_backlot", "mp_bloc", "mp_bog", "mp_broadcast", "mp_carentan", "mp_cargoship", "mp_citystreets", "mp_convoy",
    "mp_countdown", "mp_crash", "mp_creek", "mp_crossfire", "mp_farm", "mp_killhouse", "mp_overgrown", "mp_pipeline",
    "mp_shipment", "mp_showdown", "mp_strike", "mp_vacant",
];

type Step = fn(&[String]) -> Result<(), String>;

fn ask(question: &str) -> Option<String> {
    print!("{question}");
    std::io::stdout().flush().ok()?;
    let mut line = String::new();
    std::io::stdin().lock().read_line(&mut line).ok()?;
    let line = line.trim().trim_matches('"').trim();
    (!line.is_empty()).then(|| line.to_string())
}

fn find_install(given: Option<String>, interactive: bool) -> Result<PathBuf, String> {
    match install::locate(given.as_deref()) {
        Ok(root) => Ok(root),
        Err(e) if interactive => {
            println!("{e}\n");
            let typed = ask("Type or paste the Call of Duty 4 folder (the one holding iw3mp.exe), then press Enter:\n> ").ok_or("no folder given")?;
            install::locate(Some(&typed))
        }
        Err(e) => Err(e),
    }
}

/// Runs one step. A failure, a panic included, is reported and does not stop the others.
fn step(name: &str, f: Step, args: &[(&str, &Path)], root: &Path, failed: &mut Vec<String>) {
    println!("\n== {name}");
    let mut list = vec!["--install".to_string(), root.display().to_string()];
    for (flag, value) in args {
        list.push((*flag).to_string());
        list.push(value.display().to_string());
    }
    match std::panic::catch_unwind(|| f(&list)) {
        Ok(Ok(())) => {}
        Ok(Err(e)) => {
            println!("FAILED: {e}");
            failed.push(format!("{name}: {e}"));
        }
        Err(_) => failed.push(format!("{name}: the converter stopped unexpectedly (see the message above)")),
    }
}

fn convert(args: &[String], interactive: bool) -> Result<(), String> {
    let root = find_install(crate::arg(args, "--install"), interactive)?;
    let out: PathBuf = match crate::arg(args, "--out") {
        Some(dir) => dir.into(),
        None => {
            let exe = std::env::current_exe().map_err(|e| e.to_string())?;
            exe.parent().ok_or("cannot tell where this program is")?.join("cod4ps2")
        }
    };
    if out.starts_with(&root) {
        return Err("the output folder must not be inside the game folder".into());
    }
    let only = crate::arg(args, "--maps");
    let wanted: Vec<&str> = match &only {
        Some(list) => list.split(',').map(str::trim).filter(|m| !m.is_empty()).collect(),
        None => MAPS.to_vec(),
    };
    for dir in ["maps", "pl", "vm", "snd"] {
        std::fs::create_dir_all(out.join(dir)).map_err(|e| format!("{}: {e}", out.display()))?;
    }
    println!("Game folder:   {}", root.display());
    println!("Output folder: {}", out.display());

    let mut failed = Vec::new();
    let f = &mut failed;
    step("weapon table", crate::weapons_cmd, &[("--out", &out.join("weapons.tbl"))], &root, f);
    step("class items", crate::classes_cmd, &[("--out", &out.join("classes.tbl"))], &root, f);
    step("network compression table", crate::netfreq_cmd, &[("--out", &out.join("netfreq.tbl"))], &root, f);
    step("network field tables", crate::netfields_cmd, &[("--out", &out.join("netfields.tbl"))], &root, f);
    step("HUD and menu art", crate::hud_cmd, &[("--out", &out.join("ui.hud"))], &root, f);
    step("first-person weapons", crate::viewmodels_cmd, &[("--out", &out.join("vm"))], &root, f);
    step("weapon sounds", crate::sounds_cmd, &[("--out", &out.join("snd"))], &root, f);

    let mut maps = 0;
    for (i, map) in wanted.iter().enumerate() {
        if !root.join("zone/english").join(format!("{map}.ff")).is_file() {
            println!("\n== {map}: not in this install, skipped");
            continue;
        }
        let before = f.len();
        let name = Path::new(map);
        let label = format!("map {} of {}: {map}", i + 1, wanted.len());
        let pak = out.join("maps").join(format!("{map}.pak"));
        let rnd = out.join("maps").join(format!("{map}.rnd"));
        let plm = out.join("pl").join(format!("{map}.plm"));
        step(&format!("{label}, collision"), crate::collision, &[("--map", name), ("--out", &pak)], &root, f);
        step(&format!("{label}, world"), crate::render_cmd, &[("--map", name), ("--out", &rnd)], &root, f);
        step(&format!("{label}, players"), crate::players_cmd, &[("--map", name), ("--out", &plm)], &root, f);
        if f.len() == before {
            maps += 1;
        }
    }

    println!("\n{maps} maps converted into {}", out.display());
    if maps == 0 {
        failed.push("no map was converted".into());
    }
    if failed.is_empty() {
        println!("Done. Copy cod4ps2.elf and the cod4ps2 folder, side by side, to your USB drive or memory card.");
        println!("These files come from your copy of the game: keep them to yourself.");
        Ok(())
    } else {
        Err(format!("{} step(s) failed:\n  {}", failed.len(), failed.join("\n  ")))
    }
}

/// `interactive` is the double-clicked case: ask for what is missing and keep the window open at the end.
pub fn run(args: &[String], interactive: bool) -> Result<(), String> {
    println!("CoD4PS2 asset converter. Reads your Call of Duty 4 (1.7) install; never changes it.\n");
    let result = convert(args, interactive);
    if interactive {
        if let Err(e) = &result {
            println!("\nerror: {e}");
        }
        ask("\nPress Enter to close.");
    }
    result
}
