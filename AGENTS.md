# AGENTS.md

CoD4PS2: native PS2 port of CoD4 MW multiplayer (1.7 behaviour). GPL-3.0-only.
- Build: PS2Build (`ps2.yaml`) -> `build/bin/cod4ps2.elf`. Run: `scripts/run_pcsx2.ps1`.
- Never commit or quote files from the user's CoD4 install; `references/` and `build/` are ignored.
- Don't modify `references/`. CoD4x sources are reference-only (no copying).
- Don't claim hardware results; PCSX2 numbers are labelled as such.
- `uint32_t` is `unsigned long` on the EE toolchain: use `u32` for SDK APIs.
- Desktop tests of portable C: `scripts/test_native.ps1` (MSVC; needs `build/data/maps/mp_shipment.{pak,points,rnd}` from `cod4ps2-convert`).
- gsKit: `GSTEXTURE.ClutStorageMode` must be 0 (CSM1), world drawing needs `GS_CMODE_REPEAT`; PCSX2 screenshots go in `build/shots`, never in `docs/`.
- Docs to keep in sync: PORTING_PLAN, MEMORY_BUDGET, SOURCE_REFERENCES, KNOWN_ISSUES.
