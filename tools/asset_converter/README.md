# cod4ps2-convert

Reads the user's CoD4 1.7 install (read-only) and writes PS2 packs. Built on cod4-decomp's `assets` crate (vendored, unmodified).

**Everything at once** (what a release user runs): start `cod4ps2-convert.exe` with no arguments, or

```powershell
cod4ps2-convert all [--install DIR] [--out DIR] [--maps mp_shipment,mp_crash]
```

It writes the `cod4ps2` folder the PS2 program reads (about 256 MB for the 20 stock maps), next to the program by default.

The single steps, for development:

```powershell
cargo build --release -p cod4ps2-convert        # from the repo root; Rust 1.99.0 via rust-toolchain.toml
cargo test  --release -p cod4ps2-convert        # install-gated tests skip without the install
.\build\rust-target\release\cod4ps2-convert.exe collision --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4" --map mp_shipment
.\build\rust-target\release\cod4ps2-convert.exe validate build\data\maps\mp_shipment.pak
.\build\rust-target\release\cod4ps2-convert.exe inspect  build\data\maps\mp_shipment.pak
.\build\rust-target\release\cod4ps2-convert.exe golden --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4" --map mp_shipment   # writes mp_shipment.points
.\build\rust-target\release\cod4ps2-convert.exe render --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4" --map mp_shipment   # writes mp_shipment.rnd (render mesh)
.\build\rust-target\release\cod4ps2-convert.exe survey --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4"   # prints world vertex/material statistics
.\build\rust-target\release\cod4ps2-convert.exe probe-lm --install "C:\Program Files (x86)\Steam\steamapps\common\Call of Duty 4"   # lightmap + techset survey (dumps lightmaps to build/shots)
.\scripts\stage_data.ps1      # copy the packs next to the ELF for PCSX2
.\scripts\test_native.ps1     # MSVC build of the C loaders, checks them against the golden points
```
Install lookup: `--install`, `COD4_PATH`, then common Steam library paths. Format: `docs/ASSET_FORMAT.md`.
`probe/shipment-stats.rs` is the Milestone 2 survey example (needs cod4-decomp's workspace; kept for reference).
