/* SPDX-License-Identifier: GPL-3.0-only */
#include "renderer/rms.h"

#include <math.h>
#include <string.h>

#define FAIL(msg) do { *err = (msg); return 0; } while (0)

static uint32_t rd32(const uint8_t *b, size_t o) { uint32_t v; memcpy(&v, b + o, 4); return v; }

static uint16_t rd16(const uint8_t *b, size_t o) { uint16_t v; memcpy(&v, b + o, 2); return v; }

static int pow2(unsigned v) { return v != 0 && (v & (v - 1)) == 0; }

unsigned rms_tex_mip_count(unsigned w, unsigned h)
{
    unsigned n = 0;
    while (n < RMS_MIP_MAX_LEVELS && (w >> (n + 1)) >= RMS_MIP_MIN && (h >> (n + 1)) >= RMS_MIP_MIN) n++;
    return n;
}

uint32_t rms_tex_mip_offset(unsigned w, unsigned h, unsigned k)
{
    uint32_t off = RMS_PALETTE_BYTES;
    for (unsigned i = 0; i < k; i++) off = (off + (w >> i) * (h >> i) + 63u) & ~63u;
    return off;
}

int rms_load(Rms *r, const Pak *pak, const char **err)
{
    uint32_t sz;
    const uint8_t *info = (const uint8_t *)pak_find(pak, "rms/info", &sz);
    if (!info || sz != 48) FAIL("rms/info missing or wrong size");
    if (rd32(info, 0) != RMS_VERSION) FAIL("unsupported rms version");
    memset(r, 0, sizeof *r);
    r->n_batches = rd32(info, 4); r->n_verts = rd32(info, 8); r->n_indices = rd32(info, 12); r->n_materials = rd32(info, 16);
    r->texdata_size = rd32(info, 20);
    for (int k = 0; k < 3; k++) { memcpy(&r->mins[k], info + 24 + 4 * k, 4); memcpy(&r->maxs[k], info + 36 + 4 * k, 4); }

    const struct { const char *name; uint32_t stride, count; const void **out; } sec[] = {
        { "rms/materials", sizeof(RmsMaterial), r->n_materials, (const void **)&r->materials },
        { "rms/batches", sizeof(RmsBatch), r->n_batches, (const void **)&r->batches },
        { "rms/verts", sizeof(RmsVert), r->n_verts, (const void **)&r->verts },
        { "rms/indices", 2, r->n_indices, (const void **)&r->indices },
        { "rms/texdata", 1, r->texdata_size, (const void **)&r->texdata },
    };
    for (unsigned i = 0; i < sizeof sec / sizeof sec[0]; i++) {
        uint32_t s2;
        const void *p = pak_find(pak, sec[i].name, &s2);
        if (!p) FAIL("rms section missing");
        /* 64-bit product: counts come from the file. */
        if ((uint64_t)sec[i].stride * sec[i].count != s2) FAIL("rms section size does not match its count");
        if (((uintptr_t)p & 3u) != 0) FAIL("rms section misaligned");
        *sec[i].out = p;
    }
    r->strings = (const char *)pak_find(pak, "rms/strings", &r->strings_size);
    if (!r->strings || r->strings_size == 0) FAIL("rms/strings missing");
    if (r->n_indices % 3 != 0) FAIL("index count not a multiple of 3");

    for (uint32_t i = 0; i < r->n_materials; i++) {
        const RmsMaterial *m = &r->materials[i];
        uint32_t off = m->name_off;
        if (off == 0 || off >= r->strings_size || !memchr(r->strings + off, 0, r->strings_size - off)) FAIL("material name offset invalid");
        if (((m->flags & RMS_MF_TEXTURED) != 0) != (m->tex_w != 0) || (m->tex_w == 0) != (m->tex_h == 0)) FAIL("material texture flag and size disagree");
        if (m->tex_w) {
            if (!pow2(m->tex_w) || !pow2(m->tex_h) || m->tex_w > 256 || m->tex_h > 256) FAIL("material texture size invalid");
            if (m->tex_off % 64u != 0 || (uint64_t)m->tex_off + rms_tex_mip_offset(m->tex_w, m->tex_h, rms_tex_mip_count(m->tex_w, m->tex_h)) + (uint64_t)(m->tex_w >> rms_tex_mip_count(m->tex_w, m->tex_h)) * (m->tex_h >> rms_tex_mip_count(m->tex_w, m->tex_h)) > r->texdata_size) FAIL("material texture out of range");
        }
    }
    uint32_t fv = 0, fi = 0;
    for (uint32_t i = 0; i < r->n_batches; i++) {
        const RmsBatch *b = &r->batches[i];
        if (b->first_vert != fv || b->first_index != fi) FAIL("batch ranges not contiguous");
        if (b->material >= r->n_materials) FAIL("batch material out of range");
        if (b->n_indices == 0 || b->n_indices % 3 != 0 || b->n_verts == 0) FAIL("batch empty or not triangles");
        if ((uint64_t)fv + b->n_verts > r->n_verts || (uint64_t)fi + b->n_indices > r->n_indices) FAIL("batch past end of arrays");
        for (int k = 0; k < 3; k++) {
            if (!isfinite(b->mins[k]) || !isfinite(b->maxs[k]) || b->mins[k] > b->maxs[k]) FAIL("batch bounds invalid");
        }
        for (int k = 0; k < 2; k++) {
            if (!isfinite(b->uv_scale[k]) || !(b->uv_scale[k] > 0.0f)) FAIL("batch uv scale invalid");
        }
        const uint16_t *ix = r->indices + b->first_index;
        for (uint32_t j = 0; j < b->n_indices; j++) {
            if (ix[j] >= b->n_verts) FAIL("batch index out of range");
        }
        fv += b->n_verts; fi += b->n_indices;
    }
    if (fv != r->n_verts || fi != r->n_indices) FAIL("batches do not cover the arrays");

    r->n_world_batches = r->n_batches;
    {   /* props are optional (older packs have none) */
        uint32_t ps = 0, is = 0;
        const void *pp = pak_find(pak, "rms/props", &ps), *ip = pak_find(pak, "rms/inst", &is);
        if (pp || ip) {
            if (!pp || !ip || !ps || ps % sizeof(RmsProp) || is % sizeof(RmsInst) || ((uintptr_t)pp & 3u) || ((uintptr_t)ip & 3u)) FAIL("rms prop sections invalid");
            r->props = (const RmsProp *)pp;
            r->inst = (const RmsInst *)ip;
            r->n_props = ps / (uint32_t)sizeof(RmsProp);
            r->n_inst = is / (uint32_t)sizeof(RmsInst);
            uint64_t next = r->props[0].first_batch;
            if (next > r->n_batches) FAIL("prop batches out of range");
            r->n_world_batches = (uint32_t)next;
            for (uint32_t i = 0; i < r->n_props; i++) {
                const RmsProp *p = &r->props[i];
                if (p->first_batch != next || !isfinite(p->radius) || !isfinite(p->centre[0]) || !isfinite(p->centre[1]) || !isfinite(p->centre[2])) FAIL("prop model invalid");
                next += p->n_batches;
            }
            if (next != r->n_batches) FAIL("prop batches do not end the batch list");
            for (uint32_t i = 0; i < r->n_inst; i++)
                if (r->inst[i].model >= r->n_props) FAIL("instance model out of range");
        }
    }
    {   /* occlusion is optional too */
        uint32_t vs = 0;
        const uint8_t *v = (const uint8_t *)pak_find(pak, "rms/vis", &vs);
        if (v) {
            if (vs < 28u || rd32(v, 0) != RMS_VIS_VERSION) FAIL("rms/vis header invalid");
            const uint32_t items = rd32(v, 4), n_rows = rd32(v, 8);
            memcpy(r->vis_origin, v + 12, 8);
            memcpy(&r->vis_cell, v + 20, 4);
            r->vis_nx = rd16(v, 24);
            r->vis_ny = rd16(v, 26);
            if (items != r->n_world_batches + r->n_inst) FAIL("rms/vis made for another mesh");
            if (!isfinite(r->vis_origin[0]) || !isfinite(r->vis_origin[1]) || !isfinite(r->vis_cell) || !(r->vis_cell > 0.0f) || n_rows >= RMS_VIS_NO_ROW) FAIL("rms/vis grid invalid");
            const uint64_t n_cells = (uint64_t)r->vis_nx * r->vis_ny, records = (n_cells * 6u + 3u) / 4u * 4u;
            r->vis_row_bytes = (uint32_t)(((uint64_t)items + 7u) / 8u);
            if (28u + records + (uint64_t)n_rows * r->vis_row_bytes != vs) FAIL("rms/vis size invalid");
            r->vis_cells = v + 28;
            r->vis_rows = v + 28 + records;
            r->vis_n_rows = n_rows;
            for (uint64_t i = 0; i < n_cells; i++) {
                const uint16_t row = rd16(r->vis_cells, (size_t)i * 6u);
                if (row != RMS_VIS_NO_ROW && row >= n_rows) FAIL("rms/vis row out of range");
            }
        }
    }
    return 1;
}

const uint8_t *rms_vis_row(const Rms *r, float x, float y, float z)
{
    if (!r->vis_cells) return 0;
    const float fx = (x - r->vis_origin[0]) / r->vis_cell, fy = (y - r->vis_origin[1]) / r->vis_cell;
    if (!(fx >= 0.0f && fy >= 0.0f && fx < (float)r->vis_nx && fy < (float)r->vis_ny)) return 0;
    const uint8_t *c = r->vis_cells + ((size_t)(uint32_t)fy * r->vis_nx + (uint32_t)fx) * 6u;
    const uint16_t row = rd16(c, 0);
    if (row == RMS_VIS_NO_ROW) return 0;
    if (z < (float)(int16_t)rd16(c, 2) - RMS_VIS_Z_SLACK || z > (float)(int16_t)rd16(c, 4) + RMS_VIS_Z_SLACK) return 0;
    return r->vis_rows + (size_t)row * r->vis_row_bytes;
}

const char *rms_material_name(const Rms *r, uint32_t material)
{
    return material < r->n_materials ? r->strings + r->materials[material].name_off : "?";
}

const uint8_t *rms_tex_palette(const Rms *r, uint32_t material)
{
    if (material >= r->n_materials || !r->materials[material].tex_w) return 0;
    return r->texdata + r->materials[material].tex_off;
}

const uint8_t *rms_tex_pixels(const Rms *r, uint32_t material)
{
    const uint8_t *p = rms_tex_palette(r, material);
    return p ? p + RMS_PALETTE_BYTES : 0;
}

const uint8_t *rms_tex_mip(const Rms *r, uint32_t material, unsigned k)
{
    if (material >= r->n_materials || !r->materials[material].tex_w) return 0;
    const RmsMaterial *m = &r->materials[material];
    if (k > rms_tex_mip_count(m->tex_w, m->tex_h)) return 0;
    return r->texdata + m->tex_off + rms_tex_mip_offset(m->tex_w, m->tex_h, k);
}
