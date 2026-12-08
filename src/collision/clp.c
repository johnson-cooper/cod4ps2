/* SPDX-License-Identifier: GPL-3.0-only
 *
 * Point queries follow the behaviour of cod4-decomp (GPL-3.0-only, c468876) crates/sim/src/cm/{query,map}.rs:
 * point_leafnum, point_contents, point_contents_lb. Written from reading that code; same arithmetic order. */
#include "collision/clp.h"
#include <stdio.h>

#include <math.h>
#include <string.h>

#define NEVER 1.0e30f

_Static_assert(sizeof(ClpPlane) == 20, "plane");
_Static_assert(sizeof(ClpMaterial) == 12, "material");
_Static_assert(sizeof(ClpBrushSide) == 12, "brush side");
_Static_assert(sizeof(ClpNode) == 8, "node");
_Static_assert(sizeof(ClpLeaf) == 44, "leaf");
_Static_assert(sizeof(ClpLbNode) == 20, "lb node");
_Static_assert(sizeof(ClpBorder) == 28, "border");
_Static_assert(sizeof(ClpPartition) == 12, "partition");
_Static_assert(sizeof(ClpAabbTree) == 32, "aabb tree");
_Static_assert(sizeof(ClpCModel) == 72, "cmodel");
_Static_assert(sizeof(ClpBrush) == 72, "brush");
_Static_assert(sizeof(ClpStaticModel) == 76, "static model");
_Static_assert(sizeof(ClpSpawn) == 28, "spawn");

static uint32_t rd32(const uint8_t *b, size_t off)
{
    return (uint32_t)b[off] | ((uint32_t)b[off + 1] << 8) | ((uint32_t)b[off + 2] << 16) | ((uint32_t)b[off + 3] << 24);
}

static int finite3(const float *f, int n)
{
    for (int i = 0; i < n; i++)
        if (!isfinite(f[i]))
            return 0;
    return 1;
}

#define FAIL(msg) do { *err = (msg); return 0; } while (0)

/* Locates a section, checks size % stride == 0 and the count recorded in clp/info. */
static int section(const Pak *p, const uint8_t *info, int idx, const char *name, uint32_t stride, const void **ptr,
                   uint32_t *count, const char **err)
{
    uint32_t size = 0;
    const void *d = pak_find(p, name, &size);
    if (!d) { *err = "missing CLP section"; return 0; }
    if (size % stride) { *err = "CLP section size not a multiple of its stride"; return 0; }
    if (rd32(info, 8 + (size_t)idx * 4) != size / stride) { *err = "CLP section count disagrees with clp/info"; return 0; }
    if (((uintptr_t)d & 3u) && stride >= 4) { *err = "CLP section misaligned"; return 0; }
    *ptr = d;
    *count = size / stride;
    return 1;
}

int clp_load(Clp *c, const Pak *p, const char **err)
{
    const char *dummy;
    if (!err)
        err = &dummy;
    memset(c, 0, sizeof *c);

    uint32_t isz = 0;
    const uint8_t *info = (const uint8_t *)pak_find(p, "clp/info", &isz);
    enum { NSEC = 20 };
    if (!info || isz != 8u + NSEC * 4u + 8u || rd32(info, 0) != 1u || rd32(info, 4) != NSEC) FAIL("bad clp/info");
    c->num_clusters = (int32_t)rd32(info, 8 + NSEC * 4);
    c->cluster_bytes = (int32_t)rd32(info, 8 + NSEC * 4 + 4);

    /* Order must match SECTIONS in tools/asset_converter/src/clp.rs. */
#define SEC(i, name, stride, field, cnt) \
    if (!section(p, info, i, name, stride, (const void **)&c->field, &c->cnt, err)) return 0
    SEC(0, "clp/planes", 20, planes, n_planes);
    SEC(1, "clp/materials", 12, materials, n_materials);
    SEC(2, "clp/brush_sides", 12, brush_sides, n_brush_sides);
    SEC(3, "clp/brush_edges", 1, brush_edges, n_brush_edges);
    SEC(4, "clp/nodes", 8, nodes, n_nodes);
    SEC(5, "clp/leafs", 44, leafs, n_leafs);
    SEC(6, "clp/lb_nodes", 20, lb_nodes, n_lb_nodes);
    SEC(7, "clp/lb_list", 2, lb_list, n_lb_list);
    SEC(8, "clp/leaf_surfaces", 4, leaf_surfaces, n_leaf_surfaces);
    SEC(9, "clp/verts", 12, verts, n_verts);
    SEC(10, "clp/tri_indices", 2, tri_indices, n_tri_indices);
    SEC(11, "clp/tri_walkable", 1, tri_walkable, n_tri_walkable);
    SEC(12, "clp/borders", 28, borders, n_borders);
    SEC(13, "clp/partitions", 12, partitions, n_partitions);
    SEC(14, "clp/aabb_trees", 32, aabb_trees, n_aabb_trees);
    SEC(15, "clp/cmodels", 72, cmodels, n_cmodels);
    SEC(16, "clp/brushes", 72, brushes, n_brushes);
    SEC(17, "clp/visibility", 1, visibility, n_visibility);
    SEC(18, "clp/static_models", 76, static_models, n_static_models);
    SEC(19, "clp/spawns", 28, spawns, n_spawns);
#undef SEC
    c->strings = (const char *)pak_find(p, "clp/strings", &c->strings_size);
    if (!c->strings) FAIL("missing clp/strings");

    /* ---- structural validation: every index the queries dereference, every float they compute with ---- */
    for (uint32_t i = 0; i < c->n_planes; i++)
        if (!finite3(c->planes[i].n, 3) || !isfinite(c->planes[i].dist)) FAIL("non-finite plane");
    for (uint32_t i = 0; i < c->n_verts * 3u; i++)
        if (!isfinite(c->verts[i])) FAIL("non-finite vertex");
    for (uint32_t i = 0; i < c->n_materials; i++) {
        uint32_t o = c->materials[i].name_off;
        if (o >= c->strings_size || !memchr(c->strings + o, 0, c->strings_size - o)) FAIL("material name out of range");
    }
    for (uint32_t i = 0; i < c->n_brush_sides; i++) {
        const ClpBrushSide *s = &c->brush_sides[i];
        if (s->plane == CLP_NONE) c->unresolved_planes++;
        else if (s->plane >= c->n_planes) FAIL("brush side plane out of range");
        if (s->material >= c->n_materials) FAIL("brush side material out of range");
    }
    for (uint32_t i = 0; i < c->n_nodes; i++) {
        const ClpNode *n = &c->nodes[i];
        if (n->plane == CLP_NONE) c->unresolved_planes++;
        else if (n->plane >= c->n_planes) FAIL("node plane out of range");
        for (int k = 0; k < 2; k++) {
            int32_t ch = n->children[k];
            if (ch >= 0 ? (uint32_t)ch >= c->n_nodes : (uint32_t)(-1 - ch) >= c->n_leafs) FAIL("node child out of range");
        }
    }
    for (uint32_t i = 0; i < c->n_leafs; i++) {
        const ClpLeaf *l = &c->leafs[i];
        if ((uint32_t)l->first_aabb + l->aabb_count > c->n_aabb_trees) FAIL("leaf aabb range out of bounds");
        if (l->leaf_brush_node > 0 && (uint32_t)l->leaf_brush_node >= c->n_lb_nodes) FAIL("leaf_brush_node out of range");
        if (!finite3(l->mins, 3) || !finite3(l->maxs, 3)) FAIL("non-finite leaf bounds");
    }
    for (uint32_t i = 0; i < c->n_cmodels; i++) {
        const ClpLeaf *l = &c->cmodels[i].leaf;
        if ((uint32_t)l->first_aabb + l->aabb_count > c->n_aabb_trees) FAIL("cmodel leaf aabb range out of bounds");
        if (l->leaf_brush_node > 0 && (uint32_t)l->leaf_brush_node >= c->n_lb_nodes) FAIL("cmodel leaf_brush_node out of range");
        if (!finite3(c->cmodels[i].mins, 3) || !finite3(c->cmodels[i].maxs, 3) || !finite3(l->mins, 3) || !finite3(l->maxs, 3))
            FAIL("non-finite cmodel bounds");
    }
    for (uint32_t i = 0; i < c->n_lb_nodes; i++) {
        const ClpLbNode *n = &c->lb_nodes[i];
        if (n->kind == 0 && i == 0) {
            /* Index 0 is the null node: leaf_brush_node <= 0 means "no brushes", so queries never enter it and every
             * offset that leads somewhere is >= 1 (checked below). In the real data it is all zeros. */
        } else if (n->kind == 0) {
            /* A split must advance (offset >= 1) and land inside the array, otherwise a query could loop forever. */
            for (int k = 0; k < 2; k++)
                if (n->c[k] == 0 || (uint64_t)i + n->c[k] >= c->n_lb_nodes) FAIL("lb node child offset invalid");
            if (n->count < 0 && i + 1u >= c->n_lb_nodes) FAIL("lb node inline child out of range");
            if (!isfinite(n->a.f) || !isfinite(n->b.f)) FAIL("non-finite lb node split");
        } else if (n->kind == 1) {
            if (n->count < 0 || (uint64_t)n->a.u + (uint32_t)n->count > c->n_lb_list) FAIL("lb leaf list out of range");
            /* brush index == n_brushes is the inline "box brush" slot, tolerated only in leaves with no contents */
            for (uint32_t k = 0; k < (uint32_t)n->count; k++) {
                uint32_t br = c->lb_list[n->a.u + k];
                if (br > c->n_brushes || (br == c->n_brushes && n->contents != 0)) FAIL("lb list brush out of range");
            }
        } else FAIL("lb node bad kind");
        if (n->axis < 0 || n->axis > 2) {
            if (n->kind == 0) FAIL("lb node axis out of range");
        }
    }
    for (uint32_t i = 0; i < c->n_tri_indices; i++)
        if (c->tri_indices[i] >= c->n_verts) FAIL("triangle index out of range");
    if (c->n_tri_indices % 3u) FAIL("tri_indices not a multiple of 3");
    uint32_t ntri = c->n_tri_indices / 3u;
    if (c->n_tri_walkable != ((3u * ntri + 31u) / 32u) * 4u) FAIL("tri_walkable length mismatch");
    for (uint32_t i = 0; i < c->n_partitions; i++) {
        const ClpPartition *pt = &c->partitions[i];
        if (pt->first_tri < 0 || (uint64_t)pt->first_tri + pt->tri_count > ntri) FAIL("partition triangles out of range");
        if (pt->border_count && (pt->borders == CLP_NONE || (uint64_t)pt->borders + pt->border_count > c->n_borders))
            FAIL("partition borders out of range");
    }
    for (uint32_t i = 0; i < c->n_aabb_trees; i++) {
        const ClpAabbTree *t = &c->aabb_trees[i];
        if (c->n_materials && t->material >= c->n_materials) FAIL("aabb tree material out of range");
        if (t->index < 0) FAIL("aabb tree negative index");
        if (t->child_count) { if ((uint64_t)t->index + t->child_count > c->n_aabb_trees) FAIL("aabb tree children out of range"); }
        else if ((uint32_t)t->index >= c->n_partitions) FAIL("aabb tree partition out of range");
    }
    for (uint32_t i = 0; i < c->n_brushes; i++) {
        const ClpBrush *b = &c->brushes[i];
        if (b->num_sides && (b->sides == CLP_NONE || (uint64_t)b->sides + b->num_sides > c->n_brush_sides)) FAIL("brush sides out of range");
        if (b->base_adjacent != CLP_NONE && b->base_adjacent > c->n_brush_edges) FAIL("brush adjacency out of range");
        if (!finite3(b->mins, 3) || !finite3(b->maxs, 3)) FAIL("non-finite brush bounds");
    }
    for (uint32_t i = 0; i < c->n_static_models; i++) {
        uint32_t o = c->static_models[i].name_off;
        if (o >= c->strings_size || !memchr(c->strings + o, 0, c->strings_size - o)) FAIL("static model name out of range");
    }
    for (uint32_t i = 0; i < c->n_spawns; i++) {
        uint32_t o = c->spawns[i].class_off;
        if (o >= c->strings_size || !memchr(c->strings + o, 0, c->strings_size - o)) FAIL("spawn class out of range");
    }
    return 1;
}

/* ------------------------------------------------------------------------------------------------ queries */

static float plane_dist(const Clp *c, const ClpNode *n, const float p[3])
{
    if (n->plane == CLP_NONE)   /* unresolved: z-axis plane at "infinity", never splits (cod4-decomp NEVER) */
        return p[2] - NEVER;
    const ClpPlane *pl = &c->planes[n->plane];
    uint8_t kind = pl->kind > 3 ? 3 : pl->kind;
    if (kind >= 3)
        return pl->n[0] * p[0] + pl->n[1] * p[1] + pl->n[2] * p[2] - pl->dist;
    return p[kind] - pl->dist;
}

uint32_t clp_point_leaf(const Clp *c, const float p[3])
{
    if (c->n_nodes == 0)
        return 0;
    int32_t num = 0;
    while (num >= 0) {
        const ClpNode *n = &c->nodes[num];
        num = n->children[plane_dist(c, n, p) < 0.0f];
    }
    return (uint32_t)(-1 - num);
}

static int32_t lb_contents(const Clp *c, const float p[3], uint32_t node)
{
    int32_t contents = 0;
    for (;;) {
        const ClpLbNode *n = &c->lb_nodes[node];
        if (n->kind == 1 && n->count > 0) {
            for (uint32_t k = 0; k < (uint32_t)n->count; k++) {
                uint32_t bi = c->lb_list[n->a.u + k];
                if (bi >= c->n_brushes)
                    continue;   /* box-brush slot (contents 0 leaves only; guaranteed by clp_load) */
                const ClpBrush *b = &c->brushes[bi];
                int out = 0;
                for (int i = 0; i < 3; i++)
                    if (b->mins[i] > p[i] || b->maxs[i] < p[i]) { out = 1; break; }
                if (out)
                    continue;
                uint32_t first = b->sides == CLP_NONE ? 0 : b->sides;
                int inside = 1;
                for (uint32_t i = 0; i < b->num_sides; i++) {
                    const ClpBrushSide *s = &c->brush_sides[first + i];
                    float dist, dot;
                    if (s->plane == CLP_NONE) { dist = NEVER; dot = 0.0f; }
                    else {
                        const ClpPlane *pl = &c->planes[s->plane];
                        dist = pl->dist;
                        dot = pl->n[0] * p[0] + pl->n[1] * p[1] + pl->n[2] * p[2];
                    }
                    if (!(dist >= dot)) { inside = 0; break; }
                }
                if (inside)
                    contents |= b->contents;
            }
            return contents;
        }
        if (n->kind != 0)
            return contents;   /* a leaf with no brushes ends the walk (clp_load guarantees splits advance, so no loop) */
        if (n->count < 0)
            contents |= lb_contents(c, p, node + 1);
        int axis = n->axis < 0 ? 0 : (n->axis > 2 ? 2 : n->axis);
        node += n->c[n->a.f >= p[axis]];
    }
}

int32_t clp_point_contents(const Clp *c, const float p[3])
{
    if (c->n_nodes == 0)
        return 0;
    const ClpLeaf *leaf = &c->leafs[clp_point_leaf(c, p)];
    if (leaf->leaf_brush_node <= 0)
        return 0;
    for (int i = 0; i < 3; i++)
        if (leaf->mins[i] >= p[i] || leaf->maxs[i] <= p[i])
            return 0;
    return lb_contents(c, p, (uint32_t)leaf->leaf_brush_node);
}

int clp_golden_check(const Clp *c, const void *data, uint32_t size, ClpGolden *out, const char **err)
{
    const char *dummy;
    if (!err)
        err = &dummy;
    memset(out, 0, sizeof *out);
    const uint8_t *b = (const uint8_t *)data;
    if (size < 8 || memcmp(b, "GPT1", 4) != 0) FAIL("bad golden file");
    uint32_t n = rd32(b, 4);
    if (size != 8u + (uint64_t)n * 16u && (uint64_t)size != 8u + (uint64_t)n * 16u) FAIL("golden size mismatch");
    out->points = n;
    for (uint32_t i = 0; i < n; i++) {
        float p[3];
        for (int k = 0; k < 3; k++) {
            uint32_t w = rd32(b, 8 + (size_t)i * 16 + (size_t)k * 4);
            memcpy(&p[k], &w, 4);
        }
        int32_t want = (int32_t)rd32(b, 8 + (size_t)i * 16 + 12);
        int32_t got = clp_point_contents(c, p);
        if (want != 0) out->nonzero++;
        if (got != want) {
            if (out->mismatches == 0) {
                out->first_bad = i;
                memcpy(out->first_bad_p, p, sizeof p);
                out->first_bad_want = want;
                out->first_bad_got = got;
            }
#ifdef COD4PS2_GOLDEN_VERBOSE
            if (out->mismatches < 12) printf("golden bad #%u (%.4f %.4f %.4f) want %d got %d\n", (unsigned)i, (double)p[0], (double)p[1], (double)p[2], (int)want, (int)got);
#endif
            out->mismatches++;
        }
    }
    return 1;
}
