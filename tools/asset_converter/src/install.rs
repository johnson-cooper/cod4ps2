// SPDX-License-Identifier: GPL-3.0-only
//! Locating and sanity-checking the user's CoD4 install. Read-only: nothing here writes to the install.

use std::path::{Path, PathBuf};

pub fn locate(arg: Option<&str>) -> Result<PathBuf, String> {
    let mut tried: Vec<String> = Vec::new();
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Some(a) = arg { cands.push(a.into()); }
    if let Some(e) = std::env::var_os("COD4_PATH") { cands.push(e.into()); }
    for base in ["C:\\Program Files (x86)\\Steam", "C:\\Program Files\\Steam", "D:\\SteamLibrary", "E:\\SteamLibrary", "D:\\Steam"] {
        cands.push(Path::new(base).join("steamapps/common/Call of Duty 4"));
    }
    for c in cands {
        if c.join("main").is_dir() && c.join("zone").is_dir() { return Ok(c); }
        tried.push(c.display().to_string());
    }
    Err(format!("no CoD4 install found (needs main/ and zone/). Pass --install <dir> or set COD4_PATH. Tried:\n  {}", tried.join("\n  ")))
}

/// Checks the files the converter needs for `map` and returns a one-line description for the log.
pub fn check(root: &Path, map: &str) -> Result<String, String> {
    let mut missing = Vec::new();
    for rel in ["main/iw_00.iwd".to_string(), "zone/english/common_mp.ff".to_string(), format!("zone/english/{map}.ff")] {
        if !root.join(&rel).is_file() { missing.push(rel); }
    }
    if !missing.is_empty() {
        return Err(format!("{} is missing required file(s): {}", root.display(), missing.join(", ")));
    }
    let exe = root.join("iw3mp.exe");
    let desc = match assets::crc::file_crc32(&exe) {
        Ok((size, crc)) => format!("iw3mp.exe {size} bytes crc32 {crc:08x} (not matched against a known-1.7 table yet)"),
        Err(_) => "iw3mp.exe not found (version unchecked)".to_string(),
    };
    Ok(desc)
}
