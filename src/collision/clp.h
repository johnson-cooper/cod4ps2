/* CoD4PS2 - exact world collision data ("CLP" sections of a C4PK map pack) and the queries built on it.
 * Format: docs/ASSET_FORMAT.md. clp_load() validates every index and float the queries will use, so the queries
 * themselves need no per-access checks beyond the ones noted. Portable C (also built natively for tests).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef COD4PS2_CLP_H
#define COD4PS2_CLP_H

#include <stdint.h>

#include "filesystem/pak.h"

#define CLP_NONE 0xFFFFFFFFu

typedef struct { float n[3]; float dist; uint8_t kind, sign_bits; uint16_t pad; } ClpPlane;
typedef struct { uint32_t name_off; int32_t surface_flags, content_flags; } ClpMaterial;
typedef struct { uint32_t plane, material; int16_t adj_off; uint8_t edge_count, pad; } ClpBrushSide;
typedef struct { uint32_t plane; int16_t children[2]; } ClpNode;
typedef struct {
    uint16_t first_aabb, aabb_count;
    int32_t brush_contents, terrain_contents;
    float mins[3], maxs[3];
    int32_t leaf_brush_node;
    int16_t cluster, pad;
} ClpLeaf;
typedef union { uint32_t u; float f; } ClpWord;
typedef struct {
    int8_t axis; uint8_t kind;   /* kind 0: k-d split (a=dist, b=range, c[] child offsets); kind 1: leaf (a=first index into lb_list) */
    int16_t count;               /* leaf: brush count; split: <0 means a child is stored inline at the next index */
    int32_t contents;
    ClpWord a, b;
    uint16_t c[2];
} ClpLbNode;
typedef struct { float dist_eq[3], z_base, z_slope, start, length; } ClpBorder;
typedef struct { uint8_t tri_count, border_count; uint16_t pad; int32_t first_tri; uint32_t borders; } ClpPartition;
typedef struct { float origin[3], half[3]; uint16_t material, child_count; int32_t index; } ClpAabbTree;
typedef struct { float mins[3], maxs[3], radius; ClpLeaf leaf; } ClpCModel;
typedef struct {
    float mins[3]; int32_t contents; float maxs[3];
    uint32_t num_sides, sides;
    int16_t axial_material[6];
    uint32_t base_adjacent;
    int16_t first_adj[6];
    uint8_t edge_count[6]; uint16_t pad;
} ClpBrush;
typedef struct { float origin[3], axis[9], abs_min[3], abs_max[3]; uint32_t name_off; } ClpStaticModel;
typedef struct { uint32_t class_off; float origin[3], angles[3]; } ClpSpawn;

typedef struct {
    const ClpPlane *planes;            uint32_t n_planes;
    const ClpMaterial *materials;      uint32_t n_materials;
    const ClpBrushSide *brush_sides;   uint32_t n_brush_sides;
    const uint8_t *brush_edges;        uint32_t n_brush_edges;
    const ClpNode *nodes;              uint32_t n_nodes;
    const ClpLeaf *leafs;              uint32_t n_leafs;
    const ClpLbNode *lb_nodes;         uint32_t n_lb_nodes;
    const uint16_t *lb_list;           uint32_t n_lb_list;
    const uint32_t *leaf_surfaces;     uint32_t n_leaf_surfaces;
    const float *verts;                uint32_t n_verts;      /* xyz triples */
    const uint16_t *tri_indices;       uint32_t n_tri_indices;
    const uint8_t *tri_walkable;       uint32_t n_tri_walkable;
    const ClpBorder *borders;          uint32_t n_borders;
    const ClpPartition *partitions;    uint32_t n_partitions;
    const ClpAabbTree *aabb_trees;     uint32_t n_aabb_trees;
    const ClpCModel *cmodels;          uint32_t n_cmodels;
    const ClpBrush *brushes;           uint32_t n_brushes;
    const uint8_t *visibility;         uint32_t n_visibility;
    const ClpStaticModel *static_models; uint32_t n_static_models;
    const ClpSpawn *spawns;            uint32_t n_spawns;
    const char *strings;               uint32_t strings_size;
    int32_t num_clusters, cluster_bytes;
    uint32_t unresolved_planes;        /* plane references the converter could not resolve (they never constrain) */
} Clp;

/* 1 on success; 0 with *err set to a static message. Pointers in *c point into the pack's buffer. */
int clp_load(Clp *c, const Pak *p, const char **err);

/* CM_PointLeafnum. Requires n_nodes > 0 (returns 0 otherwise). */
uint32_t clp_point_leaf(const Clp *c, const float p[3]);
/* CM_PointContents against the static world: union of contents of brushes containing p. */
int32_t clp_point_contents(const Clp *c, const float p[3]);

/* Swept hull trace against the static world brushes (clp_trace.c; follows sim::cm box_trace). Terrain collision triangles
 * are not part of it yet. mins/maxs are relative to start/end. */
typedef struct {
    float fraction, normal[3];
    int32_t surface_flags, contents;
    uint32_t material;                       /* index into materials, 0xFFFFFFFF when none */
    uint8_t all_solid, start_solid, walkable;
} ClpTrace;
/* Work done by the line traces since the program started (tree nodes, brush-list nodes, brushes, terrain trees): read by the timing panel. */
extern uint32_t clp_stat[4];
void clp_trace_init(ClpTrace *t);
void clp_box_trace(const Clp *c, ClpTrace *trace, const float start[3], const float end[3], const float mins[3], const float maxs[3], int32_t mask);

#define CLP_MASK_PLAYERSOLID 0x02810011   /* sim::contents MASK_PLAYERSOLID: SOLID | GLASS | PLAYERCLIP | VEHICLE | PLAYER */

/* Golden-vector check ("GPT1" file written by `cod4ps2-convert golden`, answers from cod4-decomp sim::cm). */
typedef struct {
    uint32_t points, mismatches, nonzero;
    uint32_t first_bad;          /* index of the first mismatch (valid if mismatches > 0) */
    float first_bad_p[3];
    int32_t first_bad_want, first_bad_got;
} ClpGolden;
int clp_golden_check(const Clp *c, const void *data, uint32_t size, ClpGolden *out, const char **err);

#endif
