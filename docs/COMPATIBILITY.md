# Compatibility

| Item | Status |
|---|---|
| PlayStation 2 Slim | boots, connects by Ethernet, plays on a CoD4x server (maintainer's console, 2026-12-07); see HARDWARE_TESTING.md |
| Other PS2 models | untested |
| PCSX2 (MCP build, d75a0ad) | main development target |
| CoD4 1.7 install | decodes with cod4-decomp's `assets` crate (v5 fastfile); iw3mp.exe version string not checked |
| `cod4ps2-convert` | Windows 11, built with Rust 1.99.0 (MSVC) |
| cod4-decomp `cod4e-server` (`sv_pure 0`) | joinable from PCSX2 |
| CoD4x servers that require authentication (the normal case) | **not** joinable |
| CoD4x 21.3 server with `sv_noauth 1` and `sv_pure 0` | playable in a basic form; see KNOWN_ISSUES.md |
| CoD4x server with `sv_noauth 1` and `sv_pure 1` | connects and stays "loading" |
