# Vendored from cod4-decomp

- Upstream: https://github.com/jeiang/cod4-decomp
- Revision: c468876d0a4698ab0921450dbdf9412a666b6b9c
- License: GPL-3.0-only (see LICENSE)
- Included: `crates/assets`, `crates/logging` and `crates/sim` (src + Cargo.toml only), **unmodified**. `assets` is the original-install reader (VFS, IWD, fastfile v5, IWI, typed assets); `logging` is its dependency; `sim` (collision traces, movement, weapons) is the behavioural oracle used to generate golden test data.
- Why vendored: the converter must build without touching `references/` and with a lockfile of our own.
