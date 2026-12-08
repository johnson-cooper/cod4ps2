/* CoD4PS2 - render-mesh sections ("RMS", version 2) of a C4PK pack. Format: docs/ASSET_FORMAT.md; writer + reference validator:
 * tools/asset_converter/src/render.rs. rms_load() applies every structural check the Rust validator does and keeps pointers into
 * the pack buffer (no copy). Portable C: also compiled natively for the desktop tests.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_RMS_H
#define COD4PS2_RMS_H

#include <stdint.h>

#include "filesystem/pak.h"

#define RMS_VERSION 6u   /* 3 = version 2 + guaranteed front-face winding; 4 = + material sort key in flag bits 8..15; 5 = + additive flag, state-bit blend/alpha-test classes */
#define RMS_MF_SORT_SHIFT 8u
#define RMS_MF_DECAL 1u
#define RMS_MF_BLEND 2u
#define RMS_MF_ATEST 4u      /* cut-out (alpha-tested) colour map */
#define RMS_MF_TEXTURED 8u   /* has a PSMT8 texture in rms/texdata */
#define RMS_MF_ADD (1u << 16)   /* additive blend (Cs + Cd); multiply materials are exported as alpha blends */
#define RMS_PALETTE_BYTES 1024u

typedef struct {
    uint8_t avg[4];            /* mean colour of the colour map (fallback when the texture is not resident) */
    uint32_t flags;
    uint32_t name_off;
    uint16_t orig_w, orig_h;   /* size in the original game */
    uint16_t tex_w, tex_h;     /* exported PSMT8 size (0 if none) */
    uint32_t tex_off;          /* into rms/texdata: 1024 B palette (GS CT32, CSM1 order, alpha 0..0x80) then tex_w*tex_h indices */
} RmsMaterial;
typedef struct {
    float mins[3], maxs[3];
    float uv_scale[2];         /* texture coordinate = int16 * scale (repeat units) */
    uint32_t first_vert, first_index;
    uint16_t n_verts, material;
    uint32_t n_indices;
} RmsBatch;
/* A prop model (barrel, wreck, crate ...): batches [first_batch, first_batch + n_batches) in model space, and its bounding sphere. */
typedef struct { uint32_t first_batch; uint16_t n_batches, flags; float centre[3], radius; } RmsProp;
/* One placement: the world images of the model's x, y, z axes (rotation times scale) in 1/8192. */
typedef struct { float origin[3]; int16_t axis[3][3]; uint16_t model; } RmsInst;
#define RMS_INST_AXIS_ONE 8192.0f
_Static_assert(sizeof(RmsProp) == 24, "RmsProp layout");
_Static_assert(sizeof(RmsInst) == 32, "RmsInst layout");
typedef struct { uint16_t p[3]; int16_t uv[2]; uint8_t c[4]; } RmsVert;   /* p: 0..65535 across the batch bounds; c: RGBA vertex tint */

_Static_assert(sizeof(RmsMaterial) == 24, "RmsMaterial layout");
_Static_assert(sizeof(RmsBatch) == 48, "RmsBatch layout");
_Static_assert(sizeof(RmsVert) == 14, "RmsVert layout");

typedef struct {
    uint32_t n_batches, n_verts, n_indices, n_materials, texdata_size;
    float mins[3], maxs[3];
    const RmsMaterial *materials;
    const RmsBatch *batches;
    const RmsVert *verts;
    const uint16_t *indices;   /* batch-local */
    const uint8_t *texdata;
    const char *strings;
    uint32_t strings_size;
    uint32_t n_world_batches;  /* batches before the prop models' (all of them if the pack has no props) */
    uint32_t n_props, n_inst;
    const RmsProp *props;
    const RmsInst *inst;
    /* Precalculated occlusion (rms/vis, optional). Items are the world batches, then the placements. */
    const uint8_t *vis_cells, *vis_rows;
    float vis_origin[2], vis_cell;
    uint32_t vis_nx, vis_ny, vis_row_bytes, vis_n_rows;
} Rms;
#define RMS_VIS_VERSION 1u
#define RMS_VIS_NO_ROW 0xFFFFu
#define RMS_VIS_Z_SLACK 8.0f      /* world units an eye may be outside a cell's sampled heights */

/* What can be seen from this eye position (world units): one bit per item, or NULL when everything has to be drawn
 * (no occlusion data, outside the cells, or higher or lower than any eye that was sampled there). */
const uint8_t *rms_vis_row(const Rms *r, float x, float y, float z);
static inline int rms_vis_bit(const uint8_t *row, uint32_t item) { return (row[item >> 3] >> (item & 7u)) & 1; }
/* Returns 1 on success; on failure 0 and *err = static message. */
int rms_load(Rms *r, const Pak *pak, const char **err);
const char *rms_material_name(const Rms *r, uint32_t material);
/* Texture of a textured material: palette (256 x u32 RGBA) and indices. */
const uint8_t *rms_tex_palette(const Rms *r, uint32_t material);
const uint8_t *rms_tex_pixels(const Rms *r, uint32_t material);
/* Mip chain below the base level: halve while both sides stay >= 16, at most 6 levels (derived from the size, not stored; the
 * converter uses the same rule). Level k (0 = base) is rms_tex_mip(r, m, k); every level starts 64-aligned after the base. */
#define RMS_MIP_MIN 16u
#define RMS_MIP_MAX_LEVELS 6u
unsigned rms_tex_mip_count(unsigned w, unsigned h);
uint32_t rms_tex_mip_offset(unsigned w, unsigned h, unsigned k);   /* bytes after the start of the material blob */
const uint8_t *rms_tex_mip(const Rms *r, uint32_t material, unsigned k);

#endif
