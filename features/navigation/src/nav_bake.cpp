#include "navigation/nav_bake.h"
#include "nav_format.h"

#include "DetourAlloc.h"
#include "DetourNavMesh.h"
#include "DetourNavMeshBuilder.h"
#include "DetourNavMeshQuery.h"
#include "Recast.h"

#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *buf, uint32_t cap, const char *fmt, ...) {
    if (buf == NULL || cap == 0u) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    (void)vsnprintf(buf, cap, fmt, args);
    va_end(args);
}

static bool point_in_convex_xz(const float verts[8][2], uint32_t n, float x, float z) {
    bool pos = false, neg = false;
    for (uint32_t i = 0u; i < n; ++i) {
        const uint32_t j = (i + 1u) % n;
        const float ex = verts[j][0] - verts[i][0];
        const float ez = verts[j][1] - verts[i][1];
        const float cross = ex * (z - verts[i][1]) - ez * (x - verts[i][0]);
        if (cross > 1e-5F) { pos = true; }
        else if (cross < -1e-5F) { neg = true; }
        if (pos && neg) { return false; }
    }
    return true;
}

static bool segs_intersect_xz(float ax, float az, float bx, float bz,
                              float cx, float cz, float dx, float dz) {
    const float r_x = bx - ax, r_z = bz - az;
    const float s_x = dx - cx, s_z = dz - cz;
    const float denom = r_x * s_z - r_z * s_x;
    if (fabsf(denom) < 1e-7F) { return false; }
    const float qpx = cx - ax, qpz = cz - az;
    const float t = (qpx * s_z - qpz * s_x) / denom;
    const float u = (qpx * r_z - qpz * r_x) / denom;
    return t > 1e-5F && t < 1.0F - 1e-5F && u > 1e-5F && u < 1.0F - 1e-5F;
}

static bool gates_overlap(const nav_bake_gate_t *a, const nav_bake_gate_t *b) {
    if (a->max_y <= b->min_y || b->max_y <= a->min_y) {
        return false;
    }
    for (uint32_t i = 0u; i < a->vert_count; ++i) {
        if (point_in_convex_xz(b->verts_xz, b->vert_count, a->verts_xz[i][0], a->verts_xz[i][1])) {
            return true;
        }
    }
    for (uint32_t i = 0u; i < b->vert_count; ++i) {
        if (point_in_convex_xz(a->verts_xz, a->vert_count, b->verts_xz[i][0], b->verts_xz[i][1])) {
            return true;
        }
    }
    for (uint32_t i = 0u; i < a->vert_count; ++i) {
        const uint32_t i2 = (i + 1u) % a->vert_count;
        for (uint32_t j = 0u; j < b->vert_count; ++j) {
            const uint32_t j2 = (j + 1u) % b->vert_count;
            if (segs_intersect_xz(a->verts_xz[i][0], a->verts_xz[i][1],
                                  a->verts_xz[i2][0], a->verts_xz[i2][1],
                                  b->verts_xz[j][0], b->verts_xz[j][1],
                                  b->verts_xz[j2][0], b->verts_xz[j2][1])) {
                return true;
            }
        }
    }
    return false;
}

typedef struct {
    unsigned char *data;
    int size;
    dtTileRef tmp_ref;
} baked_tile_t;

static void free_tiles(baked_tile_t *tiles, uint32_t count) {
    if (tiles == NULL) {
        return;
    }
    for (uint32_t i = 0u; i < count; ++i) {
        if (tiles[i].data != NULL) {
            dtFree(tiles[i].data);
        }
    }
    free(tiles);
}

static bool build_single_tile(rcContext *ctx,
                              const nav_bake_config_t *cfg,
                              const float *verts, int nverts,
                              const int *tris, int ntris,
                              const nav_bake_gate_t *gates, uint32_t gate_count,
                              int tx, int ty,
                              const float bmin[3], const float bmax[3],
                              int tile_cells, int walkable_radius, int border_size,
                              unsigned char **out_data, int *out_size,
                              char *err_buf, uint32_t err_cap) {
    *out_data = NULL;
    *out_size = 0;

    rcConfig rc;
    memset(&rc, 0, sizeof(rc));
    rc.cs = cfg->cell_size;
    rc.ch = cfg->cell_height;
    rc.walkableSlopeAngle = cfg->agent_max_slope_deg;
    rc.walkableHeight = (int)ceilf(cfg->agent_height / cfg->cell_height - 1e-5F);
    rc.walkableClimb = (int)floorf(cfg->agent_max_climb / cfg->cell_height + 1e-5F);
    rc.walkableRadius = walkable_radius;
    rc.maxEdgeLen = (int)roundf(cfg->max_edge_len / cfg->cell_size);
    rc.maxSimplificationError = cfg->max_simplification_error;
    rc.minRegionArea = (int)cfg->min_region_area;
    rc.mergeRegionArea = (int)cfg->merge_region_area;
    rc.maxVertsPerPoly = DT_VERTS_PER_POLYGON;
    rc.tileSize = tile_cells;
    rc.borderSize = border_size;
    rc.width = rc.tileSize + rc.borderSize * 2;
    rc.height = rc.tileSize + rc.borderSize * 2;
    rc.detailSampleDist = cfg->detail_sample_dist < 0.9F ? 0.0F : cfg->detail_sample_dist;
    rc.detailSampleMaxError = cfg->detail_sample_max_error;

    rcVcopy(rc.bmin, bmin);
    rcVcopy(rc.bmax, bmax);
    rc.bmin[0] -= (float)rc.borderSize * rc.cs;
    rc.bmin[2] -= (float)rc.borderSize * rc.cs;
    rc.bmax[0] += (float)rc.borderSize * rc.cs;
    rc.bmax[2] += (float)rc.borderSize * rc.cs;

    rcHeightfield *solid = rcAllocHeightfield();
    if (solid == NULL || !rcCreateHeightfield(ctx, *solid, rc.width, rc.height, rc.bmin, rc.bmax, rc.cs, rc.ch)) {
        rcFreeHeightField(solid);
        set_err(err_buf, err_cap, "rcCreateHeightfield failed for tile (%d,%d)", tx, ty);
        return false;
    }

    unsigned char *tri_areas = (unsigned char *)calloc((size_t)ntris, 1u);
    if (tri_areas == NULL) {
        rcFreeHeightField(solid);
        set_err(err_buf, err_cap, "out of memory allocating tri_areas");
        return false;
    }

    rcMarkWalkableTriangles(ctx, rc.walkableSlopeAngle, verts, nverts, tris, ntris, tri_areas);
    const bool raster_ok = rcRasterizeTriangles(ctx, verts, nverts, tris, tri_areas, ntris, *solid, rc.walkableClimb);
    free(tri_areas);
    if (!raster_ok) {
        rcFreeHeightField(solid);
        set_err(err_buf, err_cap, "rcRasterizeTriangles failed for tile (%d,%d)", tx, ty);
        return false;
    }

    rcFilterLowHangingWalkableObstacles(ctx, rc.walkableClimb, *solid);
    rcFilterLedgeSpans(ctx, rc.walkableHeight, rc.walkableClimb, *solid);
    rcFilterWalkableLowHeightSpans(ctx, rc.walkableHeight, *solid);

    rcCompactHeightfield *chf = rcAllocCompactHeightfield();
    if (chf == NULL || !rcBuildCompactHeightfield(ctx, rc.walkableHeight, rc.walkableClimb, *solid, *chf)) {
        rcFreeHeightField(solid);
        rcFreeCompactHeightfield(chf);
        set_err(err_buf, err_cap, "rcBuildCompactHeightfield failed for tile (%d,%d)", tx, ty);
        return false;
    }
    rcFreeHeightField(solid);

    if (!rcErodeWalkableArea(ctx, rc.walkableRadius, *chf)) {
        rcFreeCompactHeightfield(chf);
        set_err(err_buf, err_cap, "rcErodeWalkableArea failed for tile (%d,%d)", tx, ty);
        return false;
    }

    /* Tag each gate with a unique area ID (1..NAV_MAX_GATES) before region partitioning
       so Recast splits contours cleanly at gate boundaries. */
    for (uint32_t g = 0u; g < gate_count; ++g) {
        float poly_verts[8 * 3];
        for (uint32_t v = 0u; v < gates[g].vert_count; ++v) {
            poly_verts[v * 3 + 0] = gates[g].verts_xz[v][0];
            poly_verts[v * 3 + 1] = gates[g].min_y;
            poly_verts[v * 3 + 2] = gates[g].verts_xz[v][1];
        }
        const unsigned char area_id = (unsigned char)(1u + gates[g].gate_id);
        rcMarkConvexPolyArea(ctx, poly_verts, (int)gates[g].vert_count,
                             gates[g].min_y, gates[g].max_y, area_id, *chf);
    }

    if (!rcBuildDistanceField(ctx, *chf) ||
        !rcBuildRegions(ctx, *chf, rc.borderSize, rc.minRegionArea, rc.mergeRegionArea)) {
        rcFreeCompactHeightfield(chf);
        set_err(err_buf, err_cap, "rcBuildRegions failed for tile (%d,%d)", tx, ty);
        return false;
    }

    rcContourSet *cset = rcAllocContourSet();
    if (cset == NULL || !rcBuildContours(ctx, *chf, rc.maxSimplificationError, rc.maxEdgeLen, *cset)) {
        rcFreeCompactHeightfield(chf);
        rcFreeContourSet(cset);
        set_err(err_buf, err_cap, "rcBuildContours failed for tile (%d,%d)", tx, ty);
        return false;
    }

    if (cset->nconts == 0) {
        rcFreeCompactHeightfield(chf);
        rcFreeContourSet(cset);
        return true; /* empty tile */
    }

    rcPolyMesh *pmesh = rcAllocPolyMesh();
    if (pmesh == NULL || !rcBuildPolyMesh(ctx, *cset, rc.maxVertsPerPoly, *pmesh)) {
        rcFreeCompactHeightfield(chf);
        rcFreeContourSet(cset);
        rcFreePolyMesh(pmesh);
        set_err(err_buf, err_cap, "rcBuildPolyMesh failed for tile (%d,%d)", tx, ty);
        return false;
    }

    if (pmesh->npolys == 0) {
        rcFreeCompactHeightfield(chf);
        rcFreeContourSet(cset);
        rcFreePolyMesh(pmesh);
        return true;
    }

    rcPolyMeshDetail *dmesh = rcAllocPolyMeshDetail();
    if (dmesh == NULL ||
        !rcBuildPolyMeshDetail(ctx, *pmesh, *chf, rc.detailSampleDist, rc.detailSampleMaxError, *dmesh)) {
        rcFreeCompactHeightfield(chf);
        rcFreeContourSet(cset);
        rcFreePolyMesh(pmesh);
        rcFreePolyMeshDetail(dmesh);
        set_err(err_buf, err_cap, "rcBuildPolyMeshDetail failed for tile (%d,%d)", tx, ty);
        return false;
    }

    rcFreeCompactHeightfield(chf);
    rcFreeContourSet(cset);

    for (int p = 0; p < pmesh->npolys; ++p) {
        const unsigned char area = pmesh->areas[p];
        if (area == RC_WALKABLE_AREA) {
            pmesh->flags[p] = NAV_FLAG_GROUND;
        } else if (area >= 1u && area <= (unsigned char)NAV_MAX_GATES) {
            const uint32_t gate_id = (uint32_t)(area - 1u);
            pmesh->flags[p] = (unsigned short)(NAV_FLAG_GROUND | NAV_GATE_BIT(gate_id));
        } else {
            pmesh->flags[p] = 0u;
        }
    }

    dtNavMeshCreateParams params;
    memset(&params, 0, sizeof(params));
    params.verts = pmesh->verts;
    params.vertCount = pmesh->nverts;
    params.polys = pmesh->polys;
    params.polyAreas = pmesh->areas;
    params.polyFlags = pmesh->flags;
    params.polyCount = pmesh->npolys;
    params.nvp = pmesh->nvp;
    params.detailMeshes = dmesh->meshes;
    params.detailVerts = dmesh->verts;
    params.detailVertsCount = dmesh->nverts;
    params.detailTris = dmesh->tris;
    params.detailTriCount = dmesh->ntris;
    params.walkableHeight = cfg->agent_height;
    params.walkableRadius = cfg->agent_radius;
    params.walkableClimb = cfg->agent_max_climb;
    params.tileX = tx;
    params.tileY = ty;
    params.tileLayer = 0;
    rcVcopy(params.bmin, pmesh->bmin);
    rcVcopy(params.bmax, pmesh->bmax);
    params.cs = rc.cs;
    params.ch = rc.ch;
    params.buildBvTree = true;

    const bool created = dtCreateNavMeshData(&params, out_data, out_size);
    rcFreePolyMesh(pmesh);
    rcFreePolyMeshDetail(dmesh);
    if (!created) {
        set_err(err_buf, err_cap, "dtCreateNavMeshData failed for tile (%d,%d)", tx, ty);
        return false;
    }
    return true;
}

static bool prune_and_validate_tiles(baked_tile_t *tiles, uint32_t tile_count,
                                     const dtNavMeshParams *mesh_params,
                                     const nav_bake_config_t *cfg,
                                     const nav_bake_input_t *in,
                                     char *err_buf, uint32_t err_cap) {
    dtNavMesh *mesh = dtAllocNavMesh();
    dtNavMeshQuery *query = dtAllocNavMeshQuery();
    if (mesh == NULL || query == NULL ||
        dtStatusFailed(mesh->init(mesh_params)) ||
        dtStatusFailed(query->init(mesh, 2048))) {
        dtFreeNavMeshQuery(query);
        dtFreeNavMesh(mesh);
        set_err(err_buf, err_cap, "failed to initialize validation mesh");
        return false;
    }

    uint32_t total_polys = 0u;
    for (uint32_t i = 0u; i < tile_count; ++i) {
        unsigned char *copy = (unsigned char *)dtAlloc((size_t)tiles[i].size, DT_ALLOC_PERM);
        if (copy == NULL) {
            dtFreeNavMeshQuery(query);
            dtFreeNavMesh(mesh);
            set_err(err_buf, err_cap, "out of memory copying validation tile");
            return false;
        }
        memcpy(copy, tiles[i].data, (size_t)tiles[i].size);
        dtTileRef ref = 0;
        if (dtStatusFailed(mesh->addTile(copy, tiles[i].size, DT_TILE_FREE_DATA, 0, &ref))) {
            dtFree(copy);
            dtFreeNavMeshQuery(query);
            dtFreeNavMesh(mesh);
            set_err(err_buf, err_cap, "validation addTile failed for tile %u", i);
            return false;
        }
        tiles[i].tmp_ref = ref;
        const dtMeshTile *t = mesh->getTileByRef(ref);
        total_polys += (uint32_t)t->header->polyCount;
    }

    uint32_t *tile_offsets = (uint32_t *)calloc(tile_count + 1u, sizeof(uint32_t));
    uint8_t *visited = (uint8_t *)calloc(total_polys > 0u ? total_polys : 1u, 1u);
    dtPolyRef *queue = (dtPolyRef *)calloc(total_polys > 0u ? total_polys : 1u, sizeof(dtPolyRef));
    if (tile_offsets == NULL || visited == NULL || queue == NULL) {
        free(tile_offsets);
        free(visited);
        free(queue);
        dtFreeNavMeshQuery(query);
        dtFreeNavMesh(mesh);
        set_err(err_buf, err_cap, "out of memory for island pruning");
        return false;
    }

    for (uint32_t i = 0u; i < tile_count; ++i) {
        const dtMeshTile *t = mesh->getTileByRef(tiles[i].tmp_ref);
        tile_offsets[i + 1u] = tile_offsets[i] + (uint32_t)t->header->polyCount;
    }

    auto find_flat_index = [&](dtPolyRef ref, uint32_t *out_ti, uint32_t *out_pi) -> bool {
        const dtMeshTile *t = NULL;
        const dtPoly *p = NULL;
        if (dtStatusFailed(mesh->getTileAndPolyByRef(ref, &t, &p))) {
            return false;
        }
        const dtTileRef tref = mesh->getTileRef(t);
        for (uint32_t i = 0u; i < tile_count; ++i) {
            if (tiles[i].tmp_ref == tref) {
                *out_ti = i;
                *out_pi = (uint32_t)(p - t->polys);
                return true;
            }
        }
        return false;
    };

    dtQueryFilter open_filter;
    open_filter.setIncludeFlags(NAV_FLAG_GROUND);
    open_filter.setExcludeFlags(0u);

    uint32_t qhead = 0u, qtail = 0u;
    if (in->seed_count > 0u) {
        const float ext[3] = {
            fmaxf(0.5F, cfg->agent_radius * 2.0F),
            fmaxf(0.5F, cfg->agent_height),
            fmaxf(0.5F, cfg->agent_radius * 2.0F)
        };
        for (uint32_t s = 0u; s < in->seed_count; ++s) {
            const float pt[3] = {in->seeds[s].x, in->seeds[s].y, in->seeds[s].z};
            dtPolyRef sref = 0;
            float npt[3] = {0.0F, 0.0F, 0.0F};
            const dtStatus st = query->findNearestPoly(pt, ext, &open_filter, &sref, npt);
            if (dtStatusFailed(st) || sref == 0 ||
                fabsf(npt[0] - pt[0]) > ext[0] + 1e-4F ||
                fabsf(npt[1] - pt[1]) > ext[1] + 1e-4F ||
                fabsf(npt[2] - pt[2]) > ext[2] + 1e-4F) {
                free(tile_offsets);
                free(visited);
                free(queue);
                dtFreeNavMeshQuery(query);
                dtFreeNavMesh(mesh);
                set_err(err_buf, err_cap, "seed %u (%.2f, %.2f, %.2f) is outside walkable navmesh",
                        s, pt[0], pt[1], pt[2]);
                return false;
            }
            uint32_t ti = 0u, pi = 0u;
            if (find_flat_index(sref, &ti, &pi)) {
                const uint32_t idx = tile_offsets[ti] + pi;
                if (!visited[idx]) {
                    visited[idx] = 1u;
                    queue[qtail++] = sref;
                }
            }
        }

        while (qhead < qtail) {
            const dtPolyRef cur = queue[qhead++];
            const dtMeshTile *t = NULL;
            const dtPoly *p = NULL;
            if (dtStatusFailed(mesh->getTileAndPolyByRef(cur, &t, &p))) {
                continue;
            }
            for (unsigned int k = p->firstLink; k != DT_NULL_LINK; k = t->links[k].next) {
                const dtPolyRef nref = t->links[k].ref;
                if (nref == 0) { continue; }
                const dtMeshTile *nt = NULL;
                const dtPoly *np = NULL;
                if (dtStatusFailed(mesh->getTileAndPolyByRef(nref, &nt, &np))) { continue; }
                if ((np->flags & NAV_FLAG_GROUND) == 0u) { continue; }
                uint32_t ti = 0u, pi = 0u;
                if (find_flat_index(nref, &ti, &pi)) {
                    const uint32_t idx = tile_offsets[ti] + pi;
                    if (!visited[idx]) {
                        visited[idx] = 1u;
                        queue[qtail++] = nref;
                    }
                }
            }
        }

        /* Permanently clear flags on unreachable islands inside the serialized tile bytes. */
        for (uint32_t ti = 0u; ti < tile_count; ++ti) {
            dtMeshHeader h;
            memcpy(&h, tiles[ti].data, sizeof(h));
            const uint32_t poly_off =
                nav_align4_u32((uint32_t)sizeof(dtMeshHeader)) +
                nav_align4_u32((uint32_t)(sizeof(float) * 3u * (size_t)h.vertCount));
            for (int pi = 0; pi < h.polyCount; ++pi) {
                if (!visited[tile_offsets[ti] + (uint32_t)pi]) {
                    dtPoly poly;
                    const uint32_t off = poly_off + (uint32_t)pi * (uint32_t)sizeof(dtPoly);
                    memcpy(&poly, tiles[ti].data + off, sizeof(poly));
                    poly.flags = 0u;
                    memcpy(tiles[ti].data + off, &poly, sizeof(poly));
                }
            }
        }
    }

    /* Confirm every declared gate still owns at least one reachable polygon after erosion and pruning. */
    uint32_t gate_counts[NAV_MAX_GATES] = {0u};
    for (uint32_t ti = 0u; ti < tile_count; ++ti) {
        dtMeshHeader h;
        memcpy(&h, tiles[ti].data, sizeof(h));
        const uint32_t poly_off =
            nav_align4_u32((uint32_t)sizeof(dtMeshHeader)) +
            nav_align4_u32((uint32_t)(sizeof(float) * 3u * (size_t)h.vertCount));
        for (int pi = 0; pi < h.polyCount; ++pi) {
            dtPoly poly;
            memcpy(&poly, tiles[ti].data + poly_off + (uint32_t)pi * (uint32_t)sizeof(dtPoly), sizeof(poly));
            if ((poly.flags & NAV_FLAG_GROUND) == 0u) { continue; }
            for (uint32_t g = 0u; g < in->gate_count; ++g) {
                if ((poly.flags & NAV_GATE_BIT(in->gates[g].gate_id)) != 0u) {
                    ++gate_counts[in->gates[g].gate_id];
                }
            }
        }
    }

    bool ok = true;
    for (uint32_t g = 0u; g < in->gate_count; ++g) {
        const uint32_t gid = in->gates[g].gate_id;
        if (gate_counts[gid] == 0u) {
            set_err(err_buf, err_cap, "gate %u produced 0 reachable polygons (check opening width vs agent_radius)", gid);
            ok = false;
            break;
        }
    }

    free(tile_offsets);
    free(visited);
    free(queue);
    dtFreeNavMeshQuery(query);
    dtFreeNavMesh(mesh);
    return ok;
}

extern "C" {

nav_bake_config_t nav_bake_config_default(void) {
    nav_bake_config_t c;
    c.agent_radius = 0.32F;
    c.agent_height = 1.80F;
    c.agent_max_climb = 0.35F;
    c.agent_max_slope_deg = 45.0F;
    c.cell_size = 0.08F;
    c.cell_height = 0.04F;
    c.tile_size = 16.0F;
    c.max_edge_len = 6.0F;
    c.max_simplification_error = 0.8F;
    c.detail_sample_dist = 2.0F;
    c.detail_sample_max_error = 0.25F;
    c.min_region_area = 8u;
    c.merge_region_area = 20u;
    return c;
}

void nav_bake_free(void *ptr) {
    free(ptr);
}

nav_status_t nav_bake(const nav_bake_config_t *cfg, const nav_bake_input_t *in,
                      uint8_t **out_blob, uint32_t *out_size,
                      char *err_buf, uint32_t err_cap) {
    if (out_blob != NULL) { *out_blob = NULL; }
    if (out_size != NULL) { *out_size = 0u; }
    if (err_buf != NULL && err_cap > 0u) { err_buf[0] = '\0'; }

    if (cfg == NULL || in == NULL || out_blob == NULL || out_size == NULL ||
        in->verts == NULL || in->tris == NULL || in->vert_count < 3u || in->tri_count == 0u) {
        set_err(err_buf, err_cap, "invalid bake arguments");
        return NAV_INVALID_INPUT;
    }
    if (in->vert_count > (uint32_t)(INT_MAX / 3) || in->tri_count > (uint32_t)(INT_MAX / 3)) {
        set_err(err_buf, err_cap, "geometry exceeds Recast int index limits");
        return NAV_INVALID_INPUT;
    }
    if (cfg->agent_radius <= 0.0F || cfg->agent_height <= 0.0F ||
        cfg->cell_size <= 0.0F || cfg->cell_height <= 0.0F ||
        cfg->tile_size <= 0.0F || cfg->agent_max_slope_deg <= 0.0F || cfg->agent_max_slope_deg >= 90.0F) {
        set_err(err_buf, err_cap, "invalid bake config parameters");
        return NAV_INVALID_INPUT;
    }
    if (in->gate_count > NAV_MAX_GATES || (in->gate_count > 0u && in->gates == NULL) ||
        (in->seed_count > 0u && in->seeds == NULL)) {
        set_err(err_buf, err_cap, "invalid gate or seed inputs (max gates = %d)", NAV_MAX_GATES);
        return NAV_INVALID_INPUT;
    }

    uint16_t seen_gates = 0u;
    for (uint32_t g = 0u; g < in->gate_count; ++g) {
        const nav_bake_gate_t *gate = &in->gates[g];
        if (gate->gate_id >= NAV_MAX_GATES || gate->vert_count < 3u || gate->vert_count > 8u ||
            !isfinite(gate->min_y) || !isfinite(gate->max_y) || gate->max_y <= gate->min_y) {
            set_err(err_buf, err_cap, "invalid gate %u definition", g);
            return NAV_INVALID_INPUT;
        }
        const uint16_t bit = (uint16_t)(1u << gate->gate_id);
        if ((seen_gates & bit) != 0u) {
            set_err(err_buf, err_cap, "duplicate gate_id %u", gate->gate_id);
            return NAV_INVALID_INPUT;
        }
        seen_gates |= bit;
        for (uint32_t v = 0u; v < gate->vert_count; ++v) {
            if (!isfinite(gate->verts_xz[v][0]) || !isfinite(gate->verts_xz[v][1])) {
                set_err(err_buf, err_cap, "non-finite vertex in gate %u", gate->gate_id);
                return NAV_INVALID_INPUT;
            }
        }
        for (uint32_t prev = 0u; prev < g; ++prev) {
            if (gates_overlap(gate, &in->gates[prev])) {
                set_err(err_buf, err_cap, "gates %u and %u overlap ambiguously",
                        in->gates[prev].gate_id, gate->gate_id);
                return NAV_INVALID_INPUT;
            }
        }
    }

    for (uint32_t s = 0u; s < in->seed_count; ++s) {
        if (!nav_finite3(in->seeds[s].x, in->seeds[s].y, in->seeds[s].z)) {
            set_err(err_buf, err_cap, "non-finite seed %u", s);
            return NAV_INVALID_INPUT;
        }
    }

    float bmin[3] = {in->verts[0], in->verts[1], in->verts[2]};
    float bmax[3] = {in->verts[0], in->verts[1], in->verts[2]};
    for (uint32_t i = 0u; i < in->vert_count; ++i) {
        const float x = in->verts[i * 3u + 0u];
        const float y = in->verts[i * 3u + 1u];
        const float z = in->verts[i * 3u + 2u];
        if (!nav_finite3(x, y, z)) {
            set_err(err_buf, err_cap, "non-finite vertex %u", i);
            return NAV_INVALID_INPUT;
        }
        if (x < bmin[0]) { bmin[0] = x; }
        if (y < bmin[1]) { bmin[1] = y; }
        if (z < bmin[2]) { bmin[2] = z; }
        if (x > bmax[0]) { bmax[0] = x; }
        if (y > bmax[1]) { bmax[1] = y; }
        if (z > bmax[2]) { bmax[2] = z; }
    }

    int *tris_i = (int *)malloc((size_t)in->tri_count * 3u * sizeof(int));
    if (tris_i == NULL) {
        set_err(err_buf, err_cap, "out of memory converting triangle indices");
        return NAV_OUT_OF_MEMORY;
    }
    for (uint32_t i = 0u; i < in->tri_count * 3u; ++i) {
        if (in->tris[i] >= in->vert_count) {
            free(tris_i);
            set_err(err_buf, err_cap, "triangle index %u out of range", in->tris[i]);
            return NAV_INVALID_INPUT;
        }
        tris_i[i] = (int)in->tris[i];
    }

    const int walkable_radius = (int)ceilf(cfg->agent_radius / cfg->cell_size - 1e-5F);
    const int border_size = walkable_radius + 3;
    int tile_cells = (int)roundf(cfg->tile_size / cfg->cell_size);
    if (tile_cells < 16) { tile_cells = 16; }
    const float tile_world = (float)tile_cells * cfg->cell_size;

    const int gw = (int)ceilf((bmax[0] - bmin[0]) / cfg->cell_size);
    const int gh = (int)ceilf((bmax[2] - bmin[2]) / cfg->cell_size);
    const int tw = (gw + tile_cells - 1) / tile_cells;
    const int th = (gh + tile_cells - 1) / tile_cells;
    const int grid_tiles = (tw > 0 ? tw : 1) * (th > 0 ? th : 1);

    baked_tile_t *tiles = (baked_tile_t *)calloc((size_t)grid_tiles, sizeof(baked_tile_t));
    if (tiles == NULL) {
        free(tris_i);
        set_err(err_buf, err_cap, "out of memory allocating tile array");
        return NAV_OUT_OF_MEMORY;
    }

    rcContext ctx(false);
    uint32_t built_count = 0u;
    uint32_t max_polys_in_tile = 0u;

    for (int ty = 0; ty < (th > 0 ? th : 1); ++ty) {
        for (int tx = 0; tx < (tw > 0 ? tw : 1); ++tx) {
            float tbmin[3] = {
                bmin[0] + (float)tx * tile_world,
                bmin[1] - cfg->cell_height,
                bmin[2] + (float)ty * tile_world
            };
            float tbmax[3] = {
                bmin[0] + (float)(tx + 1) * tile_world,
                bmax[1] + cfg->agent_height + cfg->cell_height,
                bmin[2] + (float)(ty + 1) * tile_world
            };
            unsigned char *tdata = NULL;
            int tsize = 0;
            if (!build_single_tile(&ctx, cfg, in->verts, (int)in->vert_count,
                                   tris_i, (int)in->tri_count,
                                   in->gates, in->gate_count,
                                   tx, ty, tbmin, tbmax,
                                   tile_cells, walkable_radius, border_size,
                                   &tdata, &tsize, err_buf, err_cap)) {
                free(tris_i);
                free_tiles(tiles, built_count);
                return NAV_INVALID_INPUT;
            }
            if (tdata != NULL && tsize > 0) {
                dtMeshHeader thdr;
                memcpy(&thdr, tdata, sizeof(thdr));
                if ((uint32_t)thdr.polyCount > max_polys_in_tile) {
                    max_polys_in_tile = (uint32_t)thdr.polyCount;
                }
                tiles[built_count].data = tdata;
                tiles[built_count].size = tsize;
                ++built_count;
            }
        }
    }
    free(tris_i);

    if (built_count == 0u || max_polys_in_tile == 0u) {
        free_tiles(tiles, built_count);
        set_err(err_buf, err_cap, "bake produced 0 walkable polygons");
        return NAV_NOT_FOUND;
    }

    /* Detour rounds maxTiles and maxPolys to powers of two internally; keep bit budget valid. */
    uint32_t max_tiles = 1u;
    while (max_tiles < built_count) { max_tiles <<= 1; }
    uint32_t max_polys = 1u;
    while (max_polys < max_polys_in_tile) { max_polys <<= 1; }

    dtNavMeshParams mesh_params;
    memset(&mesh_params, 0, sizeof(mesh_params));
    mesh_params.orig[0] = bmin[0];
    mesh_params.orig[1] = bmin[1];
    mesh_params.orig[2] = bmin[2];
    mesh_params.tileWidth = tile_world;
    mesh_params.tileHeight = tile_world;
    mesh_params.maxTiles = (int)max_tiles;
    mesh_params.maxPolys = (int)max_polys;

    if (!prune_and_validate_tiles(tiles, built_count, &mesh_params, cfg, in, err_buf, err_cap)) {
        free_tiles(tiles, built_count);
        return NAV_INVALID_INPUT;
    }

    const uint32_t header_size = nav_align4_u32((uint32_t)sizeof(nav_blob_header_t));
    const uint32_t dir_size = built_count * (uint32_t)sizeof(nav_tile_entry_t);
    const uint32_t data_offset = nav_align4_u32(header_size + dir_size);
    uint32_t data_size = 0u;
    for (uint32_t i = 0u; i < built_count; ++i) {
        const uint32_t padded = nav_align4_u32((uint32_t)tiles[i].size);
        if (!nav_checked_add_u32(data_size, padded, &data_size)) {
            free_tiles(tiles, built_count);
            set_err(err_buf, err_cap, "baked nav blob overflow");
            return NAV_OUT_OF_MEMORY;
        }
    }

    uint32_t total_size = 0u;
    if (!nav_checked_add_u32(data_offset, data_size, &total_size)) {
        free_tiles(tiles, built_count);
        set_err(err_buf, err_cap, "baked nav blob overflow");
        return NAV_OUT_OF_MEMORY;
    }

    uint8_t *blob = (uint8_t *)calloc(1u, total_size);
    if (blob == NULL) {
        free_tiles(tiles, built_count);
        set_err(err_buf, err_cap, "out of memory allocating nav blob");
        return NAV_OUT_OF_MEMORY;
    }

    uint32_t cursor = data_offset;
    for (uint32_t i = 0u; i < built_count; ++i) {
        nav_tile_entry_t entry;
        entry.offset = cursor;
        entry.size = (uint32_t)tiles[i].size;
        memcpy(blob + header_size + i * (uint32_t)sizeof(nav_tile_entry_t), &entry, sizeof(entry));
        memcpy(blob + cursor, tiles[i].data, (size_t)tiles[i].size);
        cursor += nav_align4_u32((uint32_t)tiles[i].size);
    }
    free_tiles(tiles, built_count);

    nav_blob_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = NAV_BLOB_MAGIC;
    hdr.format_version = NAV_BLOB_VERSION;
    hdr.poly_ref_bits = (uint16_t)(sizeof(dtPolyRef) * 8u);
    hdr.detour_version = (uint32_t)DT_NAVMESH_VERSION;
    hdr.endian_tag = NAV_BLOB_ENDIAN_TAG;
    hdr.total_size = total_size;
    hdr.source_hash = in->source_hash;
    hdr.agent_radius = cfg->agent_radius;
    hdr.agent_height = cfg->agent_height;
    hdr.agent_max_climb = cfg->agent_max_climb;
    hdr.agent_max_slope_deg = cfg->agent_max_slope_deg;
    hdr.cell_size = cfg->cell_size;
    hdr.cell_height = cfg->cell_height;
    hdr.orig[0] = mesh_params.orig[0];
    hdr.orig[1] = mesh_params.orig[1];
    hdr.orig[2] = mesh_params.orig[2];
    hdr.tile_width = mesh_params.tileWidth;
    hdr.tile_height = mesh_params.tileHeight;
    hdr.max_tiles = max_tiles;
    hdr.max_polys = max_polys;
    hdr.tile_dir_offset = header_size;
    hdr.tile_count = built_count;
    hdr.tile_data_offset = data_offset;
    hdr.tile_data_size = data_size;
    hdr.payload_crc32 = nav_crc32(blob + sizeof(nav_blob_header_t), total_size - (uint32_t)sizeof(nav_blob_header_t));
    memcpy(blob, &hdr, sizeof(hdr));

    *out_blob = blob;
    *out_size = total_size;
    return NAV_OK;
}

} /* extern "C" */
