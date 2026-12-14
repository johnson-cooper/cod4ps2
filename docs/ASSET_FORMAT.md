# Asset format

The current map readers validate C4PK v1, CLP info v1, RMS v6 and optional visibility v1. See the Rust converter and the C readers in `src/filesystem/pak.c`, `src/collision/clp.c` and `src/renderer/rms.c`. The [2026-12-13 sort and DMA experiments](HARDWARE_BENCHMARKS.md) change only transient runtime data. Existing 0.0.13 packs work without reconversion. Earlier measurements below describe their dated exporter versions.

## C4PK container (v1)

All integers little-endian, no pointers, offsets file-relative.

```
header (32 B): "C4PK", version=1, entry_count, table_off(=32), strings_off, strings_size, file_size, meta_crc
entry  (32 B): kind, flags(=0; bit0 reserved for compression), name_off, offset, stored_size, raw_size, align(=64), crc32
strings:       NUL-terminated names;  data: each entry at an `align`-aligned offset
```
`meta_crc` = CRC-32 over header[0..28] + entry table + strings; each entry has its own CRC-32 (zip polynomial) over its data.
The reader rejects: bad magic/version, size mismatch, > 4096 entries, layout inconsistencies, misaligned/out-of-bounds/overlapping
or duplicate entries, nonzero flags, and any checksum mismatch. Output is byte-deterministic (verified: two exports give identical MD5).
A unit test flips every meaningful byte of a sample pack and requires rejection.

## CLP collision sections (map pack)

Exact world collision of the map, mirroring `assets::zone::clipmap::Clipmap` (what cod4-decomp's `sim::cm` traces against). Nothing is
simplified. Entries (record stride): planes 20, materials 12 (name offset into `clp/strings`, surface flags, content flags), brush_sides 12,
brush_edges 1, nodes 8 (child >= 0 node, < 0 leaf `-1-c`), leafs 44, lb_nodes 20, lb_list 2, leaf_surfaces 4, verts 12, tri_indices 2,
tri_walkable 1 (3 bits per triangle, whole 32-bit words), borders 28, partitions 12, aabb_trees 32, cmodels 72, brushes 72, visibility 1,
static_models 76 (written empty since 2026-12-07: nothing on the PS2 read them and they took up to 600 KB; the props that are drawn live in the render pack), spawns 28 (class offset, origin, angles), `clp/info`
(version, section count, per-section record counts, cluster count/bytes), `clp/strings`.

Normalisations (both follow cod4-decomp's `CollisionWorld::new`): leaf-brush lists are flattened into one `lb_list` (`lb_nodes` kind 1 =
leaf with `first` + `count`; kind 0 = k-d split with dist/range/child offsets); an unresolved plane reference is `0xFFFFFFFF`.

Validator (`cod4ps2-convert validate`) checks: stride divisibility, info/count agreement, every index in range (planes, materials, node
children, leaf aabb ranges, lb_node offsets/lists, tri indices, partitions, borders, aabb trees, brush sides/adjacency), finite floats, string
offsets. Finding: in mp_shipment one empty (contents 0) leaf lists brush index == brush count (the map's inline "box brush" slot);
the validator allows that only for contents-0 leaves, and the PS2 loader must guard `index < brush_count` anyway.

**Not exported yet (known gaps):** collision geometry of static models (XModel collision brushes/geom: props, containers' details), dynamic
entities (`dyn_entities`), brush-model entity bindings, `leaf_surfaces` (empty in mp_shipment), the raw entity string other than spawn-class
entities (server owns gameplay entities). Player hulls ignore static models in the original too (`sim/props.rs`), so this gap only affects bullet and sight traces (weapons milestone), not walking.

## mp_shipment export (measured 2026-12-06, install crc32 befdb432 iw3mp.exe 3 297 280 B)

| | |
|---|---|
| Pack size | 564 288 B (551 KiB) |
| planes / brushes / brush_sides | 1 762 / 2 674 / 2 689 |
| nodes / leafs / lb_nodes / lb_list | 123 / 156 / 2 561 / 3 464 |
| collision tris / verts / partitions / aabb trees | 1 611 / 1 719 / 395 / 607 |
| materials / static model placements / spawn entities | 230 / 1 343 / 129 |
| Biggest sections | brush_edges 63 KiB, lb_nodes 50 KiB, planes 34 KiB, brush_sides 31 KiB |

Fits the 8 MiB map arena with large margin. (Static-model names and spawn class strings add to `clp/strings`.)

## Render mesh ("RMS" sections, version 5, `<map>.rnd`)

A second C4PK pack, written by `cod4ps2-convert render`, validated by `render::validate` (Rust) and `rms_load` (C, `src/renderer/rms.c`) with the same rules.
Version 3 = version 2 (geometry + UVs + per-material PSMT8 colour textures) plus a guaranteed front-face winding: every triangle's geometric normal agrees with its vertex normals, so a viewer can back-face cull. The converter decodes the packed vertex normal (3 biased bytes and a scale byte: component = (byte - 127) * (scale - 192) / 32767) and flips any disagreeing triangle; in mp_shipment 0 of 53 997 needed flipping and 0 were ambiguous. Version 4 = version 3 + a material sort key in material flag bits 8..15 (the original draw-order key; decals and blends are layered by it). Version 5 = version 4 + blend/alpha-test classes read from the material's state bits (loadBits[0] of the lit, else unlit, technique: source factor in the low nibble, destination in the next, alpha-test mode in bits 12..13): flag 1<<16 = additive (Cs + Cd); multiply materials are exported as alpha blends of a black texture with alpha = 1 - luminance (the GS cannot multiply per channel); the cut-out flag follows the alpha-test mode (GE_128) when the state bits are known and falls back to the alpha-histogram heuristic only when they are not. For blended non-additive decals the vertex alpha (0..255, stored in `rms/verts` rgba) weights the blend. `rms/info` carries the version (5). Not included: lightmaps, normals, specular/normal maps.

**Offline player-bounds cull** (`tools/asset_converter/src/vis.rs`, default in `render`): the floor reachable from the spawns is flood-filled (hull 30 x 30 x 70, step 32, drops up to 300); the axis-aligned box around it plus a 256-unit margin (`--bounds-margin`) is the map area. Every triangle touching that box is kept, everything outside is dropped; no facing or occlusion decisions are made, so nothing inside the playable area can go missing. mp_shipment: box x -992..960, y -864..1008; 54 185 -> 16 786 triangles (16 752 after degenerate/tiny removal). Scenery outside the box (distant buildings) is intentionally not rendered. An experimental ray-based visibility cull remains behind `--visibility` (see KNOWN_ISSUES for why it is not the default).

**Baked occlusion** (`vis::LightBaker`, on by default, `--no-bake` to skip): per vertex, a sun-shadow ray (fixed sun, same direction as the viewer's static light) and 16 hemisphere rays of 180 units against the solid collision brushes give a factor in 0.6..1 (ratio of occluded to unoccluded static light) that is multiplied into the vertex tint, darkening container interiors, wall bases and places under overhangs. Vertex-density limited: large quads with few vertices get little detail. Rays start 0.5/3/8 units off the surface (first clear point), because render surfaces sit inside collision brushes.

| Entry | Kind | Record | Content |
|---|---|---:|---|
| `rms/info` | 0x200 | 48 B | u32 version (2), n_batches, n_verts, n_indices, n_materials, texdata_size; f32 mins[3], maxs[3] of the exported mesh |
| `rms/materials` | 0x201 | 24 B | u8 avg_rgba[4]; u32 flags; u32 name_off; u16 orig_w, orig_h; u16 tex_w, tex_h (0 = none); u32 tex_off |
| `rms/batches` | 0x201 | 48 B | f32 mins[3], maxs[3]; f32 uv_scale[2]; u32 first_vert, first_index; u16 n_verts, material; u32 n_indices |
| `rms/verts` | 0x201 | 14 B | u16 x,y,z (0..65535 across the batch bounds); i16 u,v (x uv_scale = repeat units); u8 rgba vertex tint |
| `rms/indices` | 0x201 | 2 B | u16, local to the batch, triangle list |
| `rms/texdata` | 0x201 | - | per textured material at `tex_off` (64-byte aligned): 1024 B palette, then tex_w x tex_h u8 indices |
| `rms/strings` | 0x202 | - | NUL-terminated material names (offset 0 is an empty string) |

Material flags (bits 0..7; bits 8..15 = sort key; bit 16 = additive): 1 decal (sort key 9-12), 2 blend (sort key > 12, or state bits say alpha/additive/multiply), 4 cut-out (state-bit alpha-test mode GE_128; heuristic fallback: >= 3 % of texels below alpha 32 and >= 30 % above 224), 8 textured, 1<<16 additive.
Materials are ordered most-used first (triangle count, then name), so a loader that runs out of VRAM drops the least visible textures.

Palette: 256 x RGBA8 in GS CT32 byte order, alpha already on the GS scale (0x80 = opaque), entries stored in **CSM1 order** (entries 8..15 and 16..23 of each 32 swapped) so the block can be uploaded as a 16x16 CT32 image and used with TEX0.CSM = 0.
Quantisation: deterministic median cut on RGBA to <= 256 colours, no dithering. Texture size: the largest mip of the original IWI with both edges <= 128 (originals are 64..512).
Colour source: the first semantic-2 (colour map) texture of the material; second colour maps (detail) and the normal, specular and lightmap inputs are ignored.

Rules the validators enforce: batches contiguous in the vertex and index arrays; every index < the batch's n_verts; finite bounds; positive finite uv_scale; texture flag and size agree, sizes are powers of two <= 256, `tex_off` 64-aligned and inside `texdata`; sizes of all arrays equal stride x count.
Position quantisation error in mp_shipment: at most 0.078 units. UV quantisation error: at most 0.95 texel of a 128-texel texture (large tiled UV ranges; batches with small ranges are far better).

Batching: material x spatial cell x sequence number. The cell is 384 world units for solid surfaces (`SOLID_CELL`) and 128 for cut-outs, blended surfaces and decals (`LAYER_CELL`); a batch takes no further surface past 10 000 vertices. Batches are what the PS2 pays for, and it still culls inside one, cluster by cluster. Layers stay small because the PS2 sets their draw distance from their triangle count in view. Until 2026-12-13 every surface used 128; packs made that way still load (the format is unchanged) but run slower, so convert the maps again. `COD4PS2_CELL` and `COD4PS2_LAYER_CELL` override the sizes for experiments. PCSX2 only, not hardware: against 128 everywhere, CPU work fell by 0.6 to 3.4 ms in ten of twelve views of eight maps; one Countdown view rose by 0.5 ms (more EE clipping), and a Backlot view rose by 0.9 ms because the surface limit no longer drops 19 554 of its triangles.

Filtering (all counted by the converter): sky surfaces dropped (10 triangles), zero-area triangles (area < 0.25 units^2) dropped, exact duplicate triangles dropped, vertices welded when position, UV and tint are identical. **Not done: mesh decimation.**

mp_shipment (2026-12-06): 2 573 312 B total; 2 541 surfaces -> 1 195 batches; 54 185 triangles in, 53 997 out (178 tiny, 10 sky); 78 859 vertices (UV seams split the 44 k positions);
96 materials, all 96 colour images decoded and quantised (texdata 1 057 KiB); 5 095 triangles in decal materials and 439 in 5 cut-out materials, which the PS2 viewer does not draw.
World vertex layout used (44 B, from the `assets` crate's gfxworld reader): xyz f32, binormal sign f32, rgba u8, uv f32 x2, lightmap uv f32 x2, packed normal, packed tangent. Surface indices are relative to `first_vertex`
(checked on all 2 541 surfaces); the surface `vertex_count` is a shared vertex-run size, not a per-surface count.

Lightmap findings: the map has one lightmap pair. Primary: 1024x1024, D3D format 50 (L8, near-binary, behaves like a sun-visibility mask: 255 on sunlit ground, 0 in shade). Secondary: 512x1024, D3D format 21 (A8R8G8B8, BGRA bytes), which is two stacked 512x512 images with the same chart layout as the primary at half size. Empirically the upper half is the lit colour (about 130..160 on sunlit surfaces, 20..30 inside containers, 60..100 in open shade, warm-ish tint) and the lower half a darker low-contrast image; the meaning of the lower half and of the alpha bytes is not verified. Vertex `lm_uv` are atlas coordinates (U,V over the whole atlas; each triangle has a tiny chart, about one luxel per 16..64 world units), the same coordinates address both images. Surfaces use lightmap index 0 (2 539) or 31 (2, "none"). `cod4ps2-convert probe-lm` dumps the atlases to `build/shots` and prints sample values.

Experimental `render --lightmap`: samples the upper half (3x3 luxel average, unfilled texels skipped) at each vertex's `lm_uv`, maps it onto a 0.55..1 factor and multiplies it into the vertex tint instead of the occlusion bake. **Not the default**: in PCSX2 same-pose captures the result was only marginally different from the occlusion bake and showed triangle-shaped shadow smears on large ground quads (a lightmap detail finer than the vertex spacing cannot be represented per vertex); a full-range mapping (floor 0.32) made the scene muddy and dark because the runtime static light already shades by normal. Proper use would need texture-space lighting (not available: no second texture stage) or subdivision of large triangles.

## RMS v6 mip chain
Version 6 appends a mip chain to every material's texture blob: palette (1024 B) | base indices | for k = 1..n: padding to 64 B, then (w>>k)*(h>>k) indices (same palette, nearest-colour mapping of a 2x2 box-filtered RGBA level). n = rms_tex_mip_count(w,h): halve while both sides >= 16, at most 6 (TEX_MAX is 128 so n <= 3 in practice); not stored. Both sides share the rule (render.rs `mip_count`/`mip_offset`, rms.c `rms_tex_mip_count`/`rms_tex_mip_offset`).

## Props (`rms/props`, `rms/inst`; optional)

Barrels, wrecks, crates, trees and the like. One mesh per model, stored as ordinary batches (model space) **after** all world batches; the world is batches `[0, props[0].first_batch)`.

| Entry | Record | Content |
|---|---:|---|
| `rms/props` | 24 B | u32 first_batch, u16 n_batches, u16 flags (0), f32 centre[3], f32 radius (model space) |
| `rms/inst` | 32 B | f32 origin[3]; i16 axis[3][3] = world images of the model's x, y, z axes (rotation x scale) in 1/8192; u16 model |

Sources (`tools/asset_converter/src/props.rs`): the GfxWorld static models and `script_model` entities named `destructible` or `animated_model` (drawn undamaged and still), only where the model has collision (`contents != 0`, `coll_lod >= 0`). Left out: models without collision (grass, bushes, facades), the loose clutter of the clipmap's dynamic entities, radius under 18 units, and placements more than 1500 units outside the spawns' box. Meshes share a budget of 22 000 triangles per map (11 000 on `mp_convoy`; `COD4PS2_PROP_TRIS` overrides), by size and use, vehicles at least 600 each; they start from an authored level of detail and are reduced further with quadric half-edge collapses (`decimate.rs`). Textures that only props use are at most 64 x 64. Prop vertices have a flat tint (no baked light). `render --no-props` leaves them out.

## Smooth vertex light (2026-12-08)

`render` multiplies a directional term into each vertex tint (`render::smooth_light`; `--no-smooth-light` skips it): `0.84 + 0.28 * (n . L)` with L = (0.45, 0.30, 0.84) and n the vertex normal turned to the front of its triangle. The GS blends it across the triangle (Gouraud), so curved surfaces shade smoothly. World vertices that differ only in normal are no longer welded, so packs grow a little. Prop light is in model space and does not follow a placement's turn. The PS2 program needs no change.

## Precalculated occlusion (`rms/vis`; optional)

What cannot be seen from a part of the map is not drawn from there. `render` works it out (`tools/asset_converter/src/pvs.rs`; `--no-occlusion` leaves it out) from the geometry it has just written, not from the collision brushes. The playable floor is divided into cells of 256 x 256 units. From eye positions about every 80 units (up to 40 outside the cell), at heights of 12, 40, 62 and 100 units, the opaque world triangles are drawn into six 320 x 320 depth buffers, and every world batch and prop placement (as the box round its bounding sphere) that passes the depth test is kept. Cut-outs, blended and additive surfaces and props hide nothing. Each cell then also takes in what its four neighbours see.

| Part | Content |
|---|---|
| header, 28 B | u32 version (1), n_items, n_rows; f32 origin_x, origin_y, cell size; u16 nx, ny |
| nx x ny records, 6 B, padded to 4 | u16 row (0xFFFF = no data), i16 lowest and highest eye sampled |
| n_rows rows | (n_items + 7) / 8 bytes, one bit per item: world batches, then placements; equal rows are stored once |

The section comes before `rms/texdata`. It does not change the RMS version: packs without it are drawn as before, and older programs ignore it. The PS2 draws everything when the eye is outside the grid, in a cell without data, or more than 8 units above or below the heights sampled there.

## First-person weapon (`w<index>.vmd`)

Written by `cod4ps2-convert viewmodels` (format "VMD4": two poses, reload frames, sprint motion as rigid parts, textures, hip and aim muzzle points); the layout is documented at the top of `tools/asset_converter/src/viewmodel.rs` and checked on load by `src/renderer/viewmodel.c`. Derived from the install: never commit or share these files.

Camouflages are `w<index>_c<1..6>.vmc` next to it (desert, woodland, digital, red tiger, blue tiger, gold): "VMC1", u32 length of the finished file, u32 run count, then runs of u32 offset, u32 length and bytes padded to 4, applied over the plain `.vmd`. The finishes differ from it only in textures (9 to 23 KB each). Desert to blue tiger are baked as the install's camo pixel shader mixes them: gun colour + pattern (repeated `detailScale` times) - 0.5.

## Weapon sounds (`w<index>_fire.adp`, `w<index>_reload.adp`)

Written by `cod4ps2-convert sounds`: the 16-byte header ps2sdk `audsrv` expects ("APCM", version 1, mono, no loop, pitch for 22,050 Hz, sample count) followed by 16-byte SPU ADPCM blocks, the last flagged as the end. Derived from the install: never commit or share these files.

## Player bodies (`<map>.plm`)

Written by `cod4ps2-convert players --map NAME` (format "PLM2": six bodies, allies and axis in three levels of detail (the middle one is the near body simplified by the converter, appended last; a four-body file from an older converter still loads and has no middle level), 20 poses each with a muzzle point per pose, shared textures). The layout is documented at the top of `tools/asset_converter/src/players.rs` and checked on load by `src/renderer/players.c`. Derived from the install: never commit or share these files.

## Render export rules (2026-12-07)

- Not exported: materials that are only light or shadow helpers (`hdrportal*`, `gfx_floodlight*`, `gfx_spotlight*`, godray, shadow caster, `caulk_shadow`) and shattered-glass states.
- Two-sided materials (state word 0 cull bits = none) get a reversed copy of each triangle; duplicate removal keeps orientation.
- Opaque world triangles fully covered by a same-facing opaque surface within 8 units are dropped (`occlude.rs`).
- A leading ',' is removed from image names; the water placeholder `case64blue` is replaced by a flat colour.
- `.vmd` material field 6: low byte 0 opaque, 1 alpha, 2 additive (translucent materials are listed last); bit 8 on the first material marks a scoped weapon. Re-run `cod4ps2-convert viewmodels` and `render` after updating.

## weapons.tbl (WTB5)

`"WTB5"`, u16 count, then 14 bytes per weapon in server index order (1..count): u8 clip type, u8 ammo type, u8 primary, u8 move scale and u8 aiming move scale (hundredths), u8 aiming field of view (degrees), u8 zoom-in and u8 zoom-out fraction (hundredths), u16 raise ms, u16 lower ms, u8 explosive kind (1 frag, 2 smoke, 3 flash, 4 concussion, 5 rocket/launched, 6 C4, 7 claymore), u8 alternate-mode weapon index. `snd/explode.adp` and `snd/flashbang.adp` are the two blast clips.

## wfeel.tbl (WFL1)

`"WFL1"`, u16 count, then 33 bytes per weapon in the `weapons.tbl` order: u8 flags (1 looks through a scope overlay, 2 can aim down the sights) and eight little-endian f32: aiming idle amount, hip idle amount, aiming idle speed, hip idle speed, crouch idle factor, prone idle factor, aiming bob factor, aiming view bob multiplier. Written by `cod4ps2-convert weapons` next to `weapons.tbl`. Without it the view does not sway or bob. Install-derived: do not commit or share it.

## wkick.tbl (WKK1)

`"WKK1"`, u16 count, then 28 little-endian f32 per weapon in the `weapons.tbl` order: gun kick for the sights (pitch min, max, yaw min, max, accel, speed max, speed decay, static decay), view kick for the sights (pitch min, max, yaw min, max, centre speed), the same two for the hip, then the gun's largest pitch and yaw. Written by `cod4ps2-convert weapons`. Without it the old generic kick is used. Install-derived: do not commit or share it.

## classes.tbl

Text, made by `cod4ps2-convert classes` from the install's stats table: `W <stat id> P|S <reference> <attachment mask>` for primaries and sidearms, `G <id> <reference>` for special grenades, `K <id> <perk slot> <reference>` for perks. It is install-derived: do not commit or share it.

## netfreq.tbl

1024 bytes: 256 little-endian 32-bit byte frequencies, made by `cod4ps2-convert netfreq` from the install's `iw3mp.exe`. The CoD4x message compression is built from them. It is install-derived: do not commit or share it.

## netfields.tbl

`"NF4T"`, u16 version 1, u16 17 tables; each table is u16 count then 4 bytes per field (u16 word position, i8 width code, u8 hint). Tables 0..12 are the entity types, then client, player state, objective and HUD element. Then u16 count and the u16 word positions of the fields the client reads by name (the last, added 2026-12-07, is `events[0]`; an older file is refused). Made by `cod4ps2-convert netfields` from the install's `iw3mp.exe`; install-derived: do not commit or share it.

## weapons.nam

Text, one weapon name per line in the order of `weapons.tbl` (number 1 first). Written by `cod4ps2-convert weapons`; used to translate a CoD4x server's weapon numbers. Install-derived: do not commit or share it.

## ui.hud

"HUD1": HUD and menu icons, two text fonts, weapon pictures, and the rank, item and unlock tables, made by `cod4ps2-convert hud` from the install. The layout is written out at the top of `tools/asset_converter/src/hud.rs`; `src/ui/art.c` reads it and `src/ui/progress.c` reads its tables (among them `M` camouflage names and `C` per-weapon camouflage unlocks). Install-derived: do not commit or share it.
