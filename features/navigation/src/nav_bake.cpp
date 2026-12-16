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

static_assert(sizeof(dtPolyRef) == sizeof(uint32_t), "navigation requires 32-bit dtPolyRef");

namespace {

template <typename T, void (*FreeFn)(T *)>
struct ScopedRc {
    T *ptr = NULL;
    ~ScopedRc() { if (ptr != NULL) { FreeFn(ptr); } }
    ScopedRc() = default;
    ScopedRc(const ScopedRc &) = delete;
    ScopedRc &operator=(const ScopedRc &) = delete;
};

struct BakeContext : rcContext {
    bool had_error = false;
    char last_error[192] = {0};
    BakeContext() : rcContext(true) {}
    void doLog(const rcLogCategory category, const char *msg, const int len) override {
        if (category == RC_LOG_ERROR) {
            had_error = true;
            const int n = len < (int)sizeof(last_error) - 1 ? len : (int)sizeof(last_error) - 1;
            if (n > 0) {
                memcpy(last_error, msg, (size_t)n);
                last_error[n] = '\0';
            }
        }
    }
};

struct BakedTile {
    unsigned char *data;
    int size;
    dtTileRef ref;
};

#if defined(__clang__) || defined(__GNUC__)
__attribute__((format(printf, 3, 4)))
#endif
void set_err(char *buf, uint32_t cap, const char *fmt, ...) {
    if (buf == NULL || cap == 0u) { return; }
    va_list args;
    va_start(args, fmt);
    (void)vsnprintf(buf, cap, fmt, args);
    va_end(args);
}

bool valid_convex_gate_xz(const float verts[8][2], uint32_t n) {
    if (n < 3u || n > 8u) { return false; }
    float area2 = 0.0F;
    bool pos = false, neg = false;
    for (uint32_t i = 0u; i < n; ++i) {
        const uint32_t j = (i + 1u) % n;
        area2 += verts[i][0] * verts[j][1] - verts[j][0] * verts[i][1];
        const float ex = verts[j][0] - verts[i][0], ez = verts[j][1] - verts[i][1];
        if (hypotf(ex, ez) < 1e-5F) { return false; }
        /* Check every other vertex against every directed edge so self-intersecting stars fail. */
        for (uint32_t k = 0u; k < n; ++k) {
            if (k == i || k == j) { continue; }
            const float cross = ex * (verts[k][1] - verts[i][1]) - ez * (verts[k][0] - verts[i][0]);
            if (cross > 1e-5F) { pos = true; }
            else if (cross < -1e-5F) { neg = true; }
            if (pos && neg) { return false; }
        }
    }
    return fabsf(area2) > 1e-4F;
}

bool has_separating_axis(const float a[8][2], uint32_t na, const float b[8][2], uint32_t nb) {
    for (uint32_t i = 0u; i < na; ++i) {
        const uint32_t j = (i + 1u) % na;
        const float nx = -(a[j][1] - a[i][1]);
        const float nz = a[j][0] - a[i][0];
        const float len = hypotf(nx, nz);
        if (len < 1e-6F) { continue; }
        const float ax = nx / len, az = nz / len;
        float min_a = a[0][0] * ax + a[0][1] * az, max_a = min_a;
        for (uint32_t k = 1u; k < na; ++k) {
            const float p = a[k][0] * ax + a[k][1] * az;
            if (p < min_a) { min_a = p; }
            if (p > max_a) { max_a = p; }
        }
        float min_b = b[0][0] * ax + b[0][1] * az, max_b = min_b;
        for (uint32_t k = 1u; k < nb; ++k) {
            const float p = b[k][0] * ax + b[k][1] * az;
            if (p < min_b) { min_b = p; }
            if (p > max_b) { max_b = p; }
        }
        /* Touching along a shared boundary edge counts as separated, not overlapping. */
        if (max_a <= min_b + 1e-4F || max_b <= min_a + 1e-4F) {
            return true;
        }
    }
    return false;
}

bool gates_strictly_overlap(const nav_bake_gate_t *a, const nav_bake_gate_t *b) {
    if (a->max_y <= b->min_y || b->max_y <= a->min_y) { return false; }
    return !has_separating_axis(a->verts_xz, a->vert_count, b->verts_xz, b->vert_count) &&
           !has_separating_axis(b->verts_xz, b->vert_count, a->verts_xz, a->vert_count);
}

bool build_tile(BakeContext &ctx,
                const nav_bake_config_t *cfg, float ch,
                const float *verts, int nverts,
                const int *tris, const unsigned char *tri_areas, int ntris,
                int *tile_tris, unsigned char *tile_areas,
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
    rc.ch = ch;
    rc.walkableSlopeAngle = cfg->agent_max_slope_deg;
    rc.walkableHeight = (int)ceilf(cfg->agent_height / ch - 1e-5F);
    rc.walkableClimb = (int)floorf(cfg->agent_max_climb / ch + 1e-5F);
    rc.walkableRadius = walkable_radius;
    rc.maxEdgeLen = (int)roundf(6.0F / cfg->cell_size);
    rc.maxSimplificationError = 0.8F;
    rc.minRegionArea = 8;
    rc.mergeRegionArea = 20;
    rc.maxVertsPerPoly = DT_VERTS_PER_POLYGON;
    rc.tileSize = tile_cells;
    rc.borderSize = border_size;
    rc.width = rc.tileSize + rc.borderSize * 2;
    rc.height = rc.tileSize + rc.borderSize * 2;
    /* RecastMeshDetail expects meters directly; scale cleanly from voxel size. */
    rc.detailSampleDist = cfg->cell_size * 6.0F;
    rc.detailSampleMaxError = ch * 4.0F;

    rcVcopy(rc.bmin, bmin);
    rcVcopy(rc.bmax, bmax);
    rc.bmin[0] -= (float)rc.borderSize * rc.cs;
    rc.bmin[2] -= (float)rc.borderSize * rc.cs;
    rc.bmax[0] += (float)rc.borderSize * rc.cs;
    rc.bmax[2] += (float)rc.borderSize * rc.cs;

    /* 2D AABB cull keeps per-tile rasterization fast on multi-tile levels. */
    int local_tris = 0;
    for (int t = 0; t < ntris; ++t) {
        const int i0 = tris[t * 3 + 0], i1 = tris[t * 3 + 1], i2 = tris[t * 3 + 2];
        const float x0 = verts[i0 * 3], x1 = verts[i1 * 3], x2 = verts[i2 * 3];
        const float z0 = verts[i0 * 3 + 2], z1 = verts[i1 * 3 + 2], z2 = verts[i2 * 3 + 2];
        const float tminx = fminf(x0, fminf(x1, x2)), tmaxx = fmaxf(x0, fmaxf(x1, x2));
        const float tminz = fminf(z0, fminf(z1, z2)), tmaxz = fmaxf(z0, fmaxf(z1, z2));
        if (tmaxx < rc.bmin[0] || tminx > rc.bmax[0] || tmaxz < rc.bmin[2] || tminz > rc.bmax[2]) {
            continue;
        }
        tile_tris[local_tris * 3 + 0] = i0;
        tile_tris[local_tris * 3 + 1] = i1;
        tile_tris[local_tris * 3 + 2] = i2;
        tile_areas[local_tris] = tri_areas[t];
        ++local_tris;
    }
    if (local_tris == 0) { return true; }

    ScopedRc<rcHeightfield, rcFreeHeightField> solid;
    solid.ptr = rcAllocHeightfield();
    if (solid.ptr == NULL ||
        !rcCreateHeightfield(&ctx, *solid.ptr, rc.width, rc.height, rc.bmin, rc.bmax, rc.cs, rc.ch)) {
        set_err(err_buf, err_cap, "rcCreateHeightfield failed for tile (%d,%d)", tx, ty);
        return false;
    }

    if (!rcRasterizeTriangles(&ctx, verts, nverts, tile_tris, tile_areas, local_tris, *solid.ptr, rc.walkableClimb)) {
        set_err(err_buf, err_cap, "rcRasterizeTriangles failed for tile (%d,%d)", tx, ty);
        return false;
    }

    rcFilterLowHangingWalkableObstacles(&ctx, rc.walkableClimb, *solid.ptr);
    rcFilterLedgeSpans(&ctx, rc.walkableHeight, rc.walkableClimb, *solid.ptr);
    rcFilterWalkableLowHeightSpans(&ctx, rc.walkableHeight, *solid.ptr);

    ScopedRc<rcCompactHeightfield, rcFreeCompactHeightfield> chf;
    chf.ptr = rcAllocCompactHeightfield();
    if (chf.ptr == NULL ||
        !rcBuildCompactHeightfield(&ctx, rc.walkableHeight, rc.walkableClimb, *solid.ptr, *chf.ptr)) {
        set_err(err_buf, err_cap, "rcBuildCompactHeightfield failed for tile (%d,%d)", tx, ty);
        return false;
    }
    rcFreeHeightField(solid.ptr);
    solid.ptr = NULL;

    if (!rcErodeWalkableArea(&ctx, rc.walkableRadius, *chf.ptr)) {
        set_err(err_buf, err_cap, "rcErodeWalkableArea failed for tile (%d,%d)", tx, ty);
        return false;
    }

    for (uint32_t g = 0u; g < gate_count; ++g) {
        if (gates[g].max_y < rc.bmin[1] || gates[g].min_y > rc.bmax[1]) { continue; }
        float poly_verts[8 * 3];
        float gminx = gates[g].verts_xz[0][0], gmaxx = gminx;
        float gminz = gates[g].verts_xz[0][1], gmaxz = gminz;
        for (uint32_t v = 0u; v < gates[g].vert_count; ++v) {
            const float vx = gates[g].verts_xz[v][0];
            const float vz = gates[g].verts_xz[v][1];
            if (vx < gminx) { gminx = vx; }
            if (vx > gmaxx) { gmaxx = vx; }
            if (vz < gminz) { gminz = vz; }
            if (vz > gmaxz) { gmaxz = vz; }
            poly_verts[v * 3 + 0] = vx;
            poly_verts[v * 3 + 1] = gates[g].min_y;
            poly_verts[v * 3 + 2] = vz;
        }
        if (gmaxx < rc.bmin[0] || gminx > rc.bmax[0] || gmaxz < rc.bmin[2] || gminz > rc.bmax[2]) {
            continue;
        }
        const float gy0 = fmaxf(gates[g].min_y, rc.bmin[1]);
        const float gy1 = fminf(gates[g].max_y, rc.bmax[1]);
        rcMarkConvexPolyArea(&ctx, poly_verts, (int)gates[g].vert_count,
                             gy0, gy1,
                             (unsigned char)(1u + gates[g].gate_id), *chf.ptr);
    }

    ctx.had_error = false;
    if (!rcBuildDistanceField(&ctx, *chf.ptr) ||
        !rcBuildRegions(&ctx, *chf.ptr, rc.borderSize, rc.minRegionArea, rc.mergeRegionArea) ||
        ctx.had_error) {
        set_err(err_buf, err_cap, "rcBuildRegions failed for tile (%d,%d): %s",
                tx, ty, ctx.last_error[0] ? ctx.last_error : "region build error");
        return false;
    }

    ScopedRc<rcContourSet, rcFreeContourSet> cset;
    cset.ptr = rcAllocContourSet();
    if (cset.ptr == NULL ||
        !rcBuildContours(&ctx, *chf.ptr, rc.maxSimplificationError, rc.maxEdgeLen, *cset.ptr)) {
        set_err(err_buf, err_cap, "rcBuildContours failed for tile (%d,%d)", tx, ty);
        return false;
    }
    if (cset.ptr->nconts == 0) { return true; }

    ScopedRc<rcPolyMesh, rcFreePolyMesh> pmesh;
    pmesh.ptr = rcAllocPolyMesh();
    if (pmesh.ptr == NULL || !rcBuildPolyMesh(&ctx, *cset.ptr, rc.maxVertsPerPoly, *pmesh.ptr)) {
        set_err(err_buf, err_cap, "rcBuildPolyMesh failed for tile (%d,%d)", tx, ty);
        return false;
    }
    if (pmesh.ptr->npolys == 0) { return true; }

    ScopedRc<rcPolyMeshDetail, rcFreePolyMeshDetail> dmesh;
    dmesh.ptr = rcAllocPolyMeshDetail();
    if (dmesh.ptr == NULL ||
        !rcBuildPolyMeshDetail(&ctx, *pmesh.ptr, *chf.ptr, rc.detailSampleDist, rc.detailSampleMaxError, *dmesh.ptr)) {
        set_err(err_buf, err_cap, "rcBuildPolyMeshDetail failed for tile (%d,%d)", tx, ty);
        return false;
    }

    for (int p = 0; p < pmesh.ptr->npolys; ++p) {
        const unsigned char area = pmesh.ptr->areas[p];
        if (area == RC_WALKABLE_AREA) {
            pmesh.ptr->flags[p] = NAV_POLY_FLAG_GROUND;
        } else if (area >= 1u && area <= (unsigned char)NAV_MAX_GATES) {
            pmesh.ptr->flags[p] = (unsigned short)(NAV_POLY_FLAG_GROUND | (1u << area));
        } else {
            pmesh.ptr->flags[p] = 0u;
        }
    }

    dtNavMeshCreateParams params;
    memset(&params, 0, sizeof(params));
    params.verts = pmesh.ptr->verts;
    params.vertCount = pmesh.ptr->nverts;
    params.polys = pmesh.ptr->polys;
    params.polyAreas = pmesh.ptr->areas;
    params.polyFlags = pmesh.ptr->flags;
    params.polyCount = pmesh.ptr->npolys;
    params.nvp = pmesh.ptr->nvp;
    params.detailMeshes = dmesh.ptr->meshes;
    params.detailVerts = dmesh.ptr->verts;
    params.detailVertsCount = dmesh.ptr->nverts;
    params.detailTris = dmesh.ptr->tris;
    params.detailTriCount = dmesh.ptr->ntris;
    params.walkableHeight = cfg->agent_height;
    params.walkableRadius = cfg->agent_radius;
    params.walkableClimb = cfg->agent_max_climb;
    params.tileX = tx;
    params.tileY = ty;
    params.tileLayer = 0;
    rcVcopy(params.bmin, pmesh.ptr->bmin);
    rcVcopy(params.bmax, pmesh.ptr->bmax);
    params.cs = rc.cs;
    params.ch = rc.ch;
    params.buildBvTree = true;

    if (!dtCreateNavMeshData(&params, out_data, out_size)) {
        set_err(err_buf, err_cap, "dtCreateNavMeshData failed for tile (%d,%d)", tx, ty);
        return false;
    }
    return true;
}

bool prune_and_validate(BakedTile *tiles, uint32_t tile_count,
                        const dtNavMeshParams *mesh_params,
                        const nav_bake_config_t *cfg,
                        const nav_bake_input_t *in,
                        char *err_buf, uint32_t err_cap) {
    if (in->seed_count == 0u && in->gate_count == 0u) {
        return true;
    }

    ScopedRc<dtNavMesh, dtFreeNavMesh> mesh;
    ScopedRc<dtNavMeshQuery, dtFreeNavMeshQuery> query;
    mesh.ptr = dtAllocNavMesh();
    query.ptr = dtAllocNavMeshQuery();
    if (mesh.ptr == NULL || query.ptr == NULL ||
        dtStatusFailed(mesh.ptr->init(mesh_params)) ||
        dtStatusFailed(query.ptr->init(mesh.ptr, 2048))) {
        set_err(err_buf, err_cap, "failed to initialize validation mesh");
        return false;
    }

    /* Attach our tile buffers directly without DT_TILE_FREE_DATA so setPolyFlags edits them in place. */
    const uint32_t max_tiles = (uint32_t)mesh_params->maxTiles;
    const uint32_t max_polys = (uint32_t)mesh_params->maxPolys;
    for (uint32_t i = 0u; i < tile_count; ++i) {
        if (dtStatusFailed(mesh.ptr->addTile(tiles[i].data, tiles[i].size, 0, 0, &tiles[i].ref))) {
            set_err(err_buf, err_cap, "validation addTile failed for tile %u", i);
            return false;
        }
    }

    if (in->seed_count > 0u) {
        const size_t flat_cap = (size_t)max_tiles * (size_t)max_polys;
        uint8_t *visited = (uint8_t *)calloc(flat_cap > 0u ? flat_cap : 1u, 1u);
        dtPolyRef *queue = (dtPolyRef *)calloc(flat_cap > 0u ? flat_cap : 1u, sizeof(dtPolyRef));
        if (visited == NULL || queue == NULL) {
            free(visited);
            free(queue);
            set_err(err_buf, err_cap, "out of memory for island pruning");
            return false;
        }

        dtQueryFilter open_filter;
        open_filter.setIncludeFlags(NAV_POLY_FLAG_GROUND);
        open_filter.setExcludeFlags(0u);

        const float ext[3] = {
            fmaxf(0.5F, cfg->agent_radius * 2.0F),
            fmaxf(0.5F, cfg->agent_max_climb * 2.0F),
            fmaxf(0.5F, cfg->agent_radius * 2.0F)
        };

        size_t qhead = 0u, qtail = 0u;
        for (uint32_t s = 0u; s < in->seed_count; ++s) {
            const float pt[3] = {in->seeds[s].x, in->seeds[s].y, in->seeds[s].z};
            dtPolyRef sref = 0;
            float npt[3] = {0.0F, 0.0F, 0.0F};
            const dtStatus st = query.ptr->findNearestPoly(pt, ext, &open_filter, &sref, npt);
            if (dtStatusFailed(st) || sref == 0 ||
                fabsf(npt[0] - pt[0]) > ext[0] + 1e-4F ||
                fabsf(npt[1] - pt[1]) > ext[1] + 1e-4F ||
                fabsf(npt[2] - pt[2]) > ext[2] + 1e-4F) {
                free(visited);
                free(queue);
                set_err(err_buf, err_cap, "seed %u (%.2f, %.2f, %.2f) is outside walkable navmesh",
                        s, (double)pt[0], (double)pt[1], (double)pt[2]);
                return false;
            }
            unsigned int salt = 0u, it = 0u, ip = 0u;
            mesh.ptr->decodePolyId(sref, salt, it, ip);
            const size_t idx = (size_t)it * (size_t)max_polys + (size_t)ip;
            if (!visited[idx]) {
                visited[idx] = 1u;
                queue[qtail++] = sref;
            }
        }

        while (qhead < qtail) {
            const dtPolyRef cur = queue[qhead++];
            const dtMeshTile *t = NULL;
            const dtPoly *p = NULL;
            if (dtStatusFailed(mesh.ptr->getTileAndPolyByRef(cur, &t, &p))) { continue; }
            for (unsigned int k = p->firstLink; k != DT_NULL_LINK; k = t->links[k].next) {
                const dtPolyRef nref = t->links[k].ref;
                if (nref == 0) { continue; }
                const dtMeshTile *nt = NULL;
                const dtPoly *np = NULL;
                if (dtStatusFailed(mesh.ptr->getTileAndPolyByRef(nref, &nt, &np))) { continue; }
                if ((np->flags & NAV_POLY_FLAG_GROUND) == 0u) { continue; }
                unsigned int salt = 0u, it = 0u, ip = 0u;
                mesh.ptr->decodePolyId(nref, salt, it, ip);
                const size_t idx = (size_t)it * (size_t)max_polys + (size_t)ip;
                if (!visited[idx]) {
                    visited[idx] = 1u;
                    queue[qtail++] = nref;
                }
            }
        }

        for (uint32_t i = 0u; i < tile_count; ++i) {
            const dtMeshTile *t = mesh.ptr->getTileByRef(tiles[i].ref);
            const dtPolyRef base = mesh.ptr->getPolyRefBase(t);
            unsigned int salt = 0u, it = 0u, ip = 0u;
            mesh.ptr->decodePolyId(base, salt, it, ip);
            for (int pi = 0; pi < t->header->polyCount; ++pi) {
                if (!visited[(size_t)it * (size_t)max_polys + (size_t)pi]) {
                    (void)mesh.ptr->setPolyFlags(base | (dtPolyRef)pi, 0u);
                }
            }
        }
        free(visited);
        free(queue);
    }

    uint32_t gate_counts[NAV_MAX_GATES] = {0u};
    for (uint32_t i = 0u; i < tile_count; ++i) {
        const dtMeshTile *t = mesh.ptr->getTileByRef(tiles[i].ref);
        for (int pi = 0; pi < t->header->polyCount; ++pi) {
            const uint16_t flags = t->polys[pi].flags;
            if ((flags & NAV_POLY_FLAG_GROUND) == 0u) { continue; }
            for (uint32_t g = 0u; g < in->gate_count; ++g) {
                const uint32_t gid = in->gates[g].gate_id;
                if ((flags & (uint16_t)(1u << (1u + gid))) != 0u) {
                    ++gate_counts[gid];
                }
            }
        }
    }

    for (uint32_t g = 0u; g < in->gate_count; ++g) {
        const uint32_t gid = in->gates[g].gate_id;
        if (gate_counts[gid] == 0u) {
            set_err(err_buf, err_cap, "gate %u produced 0 reachable polygons (check opening width vs agent_radius)", gid);
            return false;
        }
    }
    return true;
}

void free_baked_tiles(BakedTile *tiles, uint32_t count) {
    if (tiles == NULL) { return; }
    for (uint32_t i = 0u; i < count; ++i) {
        dtFree(tiles[i].data);
    }
    free(tiles);
}

} /* namespace */

extern "C" {

nav_bake_config_t nav_bake_config_default(void) {
    nav_bake_config_t c;
    c.agent_radius = 0.32F;
    c.agent_height = 1.80F;
    c.agent_max_climb = 0.35F;
    c.agent_max_slope_deg = 45.0F;
    c.cell_size = 0.08F;
    c.tile_size = 16.0F;
    return c;
}

void nav_bake_free(void *ptr) {
    free(ptr);
}

bool nav_bake(const nav_bake_config_t *cfg, const nav_bake_input_t *in,
              uint8_t **out_blob, uint32_t *out_size,
              char *err_buf, uint32_t err_cap) {
    if (out_blob != NULL) { *out_blob = NULL; }
    if (out_size != NULL) { *out_size = 0u; }
    if (err_buf != NULL && err_cap > 0u) { err_buf[0] = '\0'; }

    if (cfg == NULL || in == NULL || out_blob == NULL || out_size == NULL ||
        in->verts == NULL || in->tris == NULL || in->vert_count < 3u || in->tri_count == 0u) {
        set_err(err_buf, err_cap, "invalid bake arguments");
        return false;
    }
    if (in->vert_count > (uint32_t)(INT_MAX / 3) || in->tri_count > (uint32_t)(INT_MAX / 3)) {
        set_err(err_buf, err_cap, "geometry exceeds Recast int index limits");
        return false;
    }
    if (!isfinite(cfg->agent_radius) || cfg->agent_radius <= 0.0F ||
        !isfinite(cfg->agent_height) || cfg->agent_height <= 0.0F ||
        !isfinite(cfg->agent_max_climb) || cfg->agent_max_climb < 0.0F ||
        !isfinite(cfg->agent_max_slope_deg) || cfg->agent_max_slope_deg <= 0.0F || cfg->agent_max_slope_deg >= 90.0F ||
        !isfinite(cfg->cell_size) || cfg->cell_size <= 0.0F ||
        !isfinite(cfg->tile_size) || cfg->tile_size <= 0.0F) {
        set_err(err_buf, err_cap, "invalid bake config parameters");
        return false;
    }
    if (in->gate_count > NAV_MAX_GATES || (in->gate_count > 0u && in->gates == NULL) ||
        (in->seed_count > 0u && in->seeds == NULL)) {
        set_err(err_buf, err_cap, "invalid gate or seed inputs (max gates = %d)", NAV_MAX_GATES);
        return false;
    }

    uint16_t seen_gates = 0u;
    for (uint32_t g = 0u; g < in->gate_count; ++g) {
        const nav_bake_gate_t *gate = &in->gates[g];
        if (gate->gate_id >= NAV_MAX_GATES ||
            !isfinite(gate->min_y) || !isfinite(gate->max_y) || gate->max_y <= gate->min_y) {
            set_err(err_buf, err_cap, "invalid gate %u bounds or id", g);
            return false;
        }
        for (uint32_t v = 0u; v < gate->vert_count && v < 8u; ++v) {
            const float gx = gate->verts_xz[v][0], gz = gate->verts_xz[v][1];
            if (!isfinite(gx) || !isfinite(gz) || fabsf(gx) > 1e5F || fabsf(gz) > 1e5F) {
                set_err(err_buf, err_cap, "non-finite or out-of-range vertex in gate %u", gate->gate_id);
                return false;
            }
        }
        if (!valid_convex_gate_xz(gate->verts_xz, gate->vert_count)) {
            set_err(err_buf, err_cap, "gate %u footprint is degenerate or non-convex", gate->gate_id);
            return false;
        }
        const uint16_t bit = (uint16_t)(1u << gate->gate_id);
        if ((seen_gates & bit) != 0u) {
            set_err(err_buf, err_cap, "duplicate gate_id %u", gate->gate_id);
            return false;
        }
        seen_gates |= bit;
        for (uint32_t prev = 0u; prev < g; ++prev) {
            if (gates_strictly_overlap(gate, &in->gates[prev])) {
                set_err(err_buf, err_cap, "gates %u and %u overlap ambiguously",
                        in->gates[prev].gate_id, gate->gate_id);
                return false;
            }
        }
    }

    for (uint32_t s = 0u; s < in->seed_count; ++s) {
        if (!nav_finite3(in->seeds[s].x, in->seeds[s].y, in->seeds[s].z)) {
            set_err(err_buf, err_cap, "non-finite seed %u", s);
            return false;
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
            return false;
        }
        if (x < bmin[0]) { bmin[0] = x; }
        if (y < bmin[1]) { bmin[1] = y; }
        if (z < bmin[2]) { bmin[2] = z; }
        if (x > bmax[0]) { bmax[0] = x; }
        if (y > bmax[1]) { bmax[1] = y; }
        if (z > bmax[2]) { bmax[2] = z; }
    }

    const float ch = fmaxf(0.02F, cfg->cell_size * 0.5F);
    const double walk_h_cells = ceil((double)cfg->agent_height / (double)ch - 1e-5);
    const double walk_c_cells = floor((double)cfg->agent_max_climb / (double)ch + 1e-5);
    const double max_edge_cells = round(6.0 / (double)cfg->cell_size);
    const double y_span = ((double)bmax[1] + (double)cfg->agent_height + (double)ch) - ((double)bmin[1] - (double)ch);
    if (!isfinite(y_span) || y_span / (double)ch >= (double)RC_SPAN_MAX_HEIGHT ||
        walk_h_cells >= (double)RC_SPAN_MAX_HEIGHT || walk_c_cells >= (double)RC_SPAN_MAX_HEIGHT ||
        max_edge_cells > 65535.0) {
        set_err(err_buf, err_cap, "vertical or voxel config parameters exceed Recast integer bounds");
        return false;
    }

    /* Recast rcErodeWalkableArea casts (radius * 2) to unsigned char, so radius > 127 wraps and disables erosion. */
    const double radius_cells = ceil((double)cfg->agent_radius / (double)cfg->cell_size - 1e-5);
    const double raw_tile_cells = round((double)cfg->tile_size / (double)cfg->cell_size);
    if (radius_cells > 127.0 || raw_tile_cells > 4096.0) {
        set_err(err_buf, err_cap, "tile or radius voxel dimensions exceed safe bounds (max radius = 127 cells)");
        return false;
    }
    const int walkable_radius = (int)radius_cells;
    const int border_size = walkable_radius + 3;
    const int tile_cells = raw_tile_cells < 16.0 ? 16 : (int)raw_tile_cells;
    const float tile_world = (float)tile_cells * cfg->cell_size;

    const double gw_d = ceil((double)(bmax[0] - bmin[0]) / (double)cfg->cell_size);
    const double gh_d = ceil((double)(bmax[2] - bmin[2]) / (double)cfg->cell_size);
    const double tw_d = fmax(1.0, ceil(gw_d / (double)tile_cells));
    const double th_d = fmax(1.0, ceil(gh_d / (double)tile_cells));
    if (tw_d * th_d > 16384.0) {
        set_err(err_buf, err_cap, "grid tile count %.0f exceeds limit", tw_d * th_d);
        return false;
    }
    const int tw = (int)tw_d;
    const int th = (int)th_d;

    int *tris_i = (int *)malloc((size_t)in->tri_count * 3u * sizeof(int));
    unsigned char *tri_areas = (unsigned char *)calloc((size_t)in->tri_count, 1u);
    int *tile_tris = (int *)malloc((size_t)in->tri_count * 3u * sizeof(int));
    unsigned char *tile_areas = (unsigned char *)malloc((size_t)in->tri_count);
    BakedTile *tiles = (BakedTile *)calloc((size_t)(tw * th), sizeof(BakedTile));
    if (tris_i == NULL || tri_areas == NULL || tile_tris == NULL || tile_areas == NULL || tiles == NULL) {
        free(tris_i); free(tri_areas); free(tile_tris); free(tile_areas); free(tiles);
        set_err(err_buf, err_cap, "out of memory preparing bake buffers");
        return false;
    }

    for (uint32_t i = 0u; i < in->tri_count * 3u; ++i) {
        if (in->tris[i] >= in->vert_count) {
            free(tris_i); free(tri_areas); free(tile_tris); free(tile_areas); free(tiles);
            set_err(err_buf, err_cap, "triangle index %u out of range", in->tris[i]);
            return false;
        }
        tris_i[i] = (int)in->tris[i];
    }

    BakeContext ctx;
    rcMarkWalkableTriangles(&ctx, cfg->agent_max_slope_deg,
                            in->verts, (int)in->vert_count,
                            tris_i, (int)in->tri_count, tri_areas);

    uint32_t built_count = 0u;
    uint32_t max_polys_in_tile = 0u;
    for (int ty = 0; ty < th; ++ty) {
        for (int tx = 0; tx < tw; ++tx) {
            const float tbmin[3] = {
                bmin[0] + (float)tx * tile_world,
                bmin[1] - ch,
                bmin[2] + (float)ty * tile_world
            };
            const float tbmax[3] = {
                bmin[0] + (float)(tx + 1) * tile_world,
                bmax[1] + cfg->agent_height + ch,
                bmin[2] + (float)(ty + 1) * tile_world
            };
            unsigned char *tdata = NULL;
            int tsize = 0;
            if (!build_tile(ctx, cfg, ch, in->verts, (int)in->vert_count,
                            tris_i, tri_areas, (int)in->tri_count,
                            tile_tris, tile_areas,
                            in->gates, in->gate_count,
                            tx, ty, tbmin, tbmax,
                            tile_cells, walkable_radius, border_size,
                            &tdata, &tsize, err_buf, err_cap)) {
                free(tris_i); free(tri_areas); free(tile_tris); free(tile_areas);
                free_baked_tiles(tiles, built_count);
                return false;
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
    free(tri_areas);
    free(tile_tris);
    free(tile_areas);

    if (built_count == 0u || max_polys_in_tile == 0u) {
        free_baked_tiles(tiles, built_count);
        set_err(err_buf, err_cap, "bake produced 0 walkable polygons");
        return false;
    }

    uint32_t max_tiles = 1u;
    while (max_tiles < built_count && max_tiles < (1u << 22)) { max_tiles <<= 1u; }
    uint32_t max_polys = 1u;
    while (max_polys < max_polys_in_tile && max_polys < (1u << 22)) { max_polys <<= 1u; }
    if (!nav_valid_poly_budget(max_tiles, max_polys) || max_tiles < built_count || max_polys < max_polys_in_tile) {
        free_baked_tiles(tiles, built_count);
        set_err(err_buf, err_cap, "polyRef bit budget exceeded (tiles=%u, max_polys=%u)", max_tiles, max_polys);
        return false;
    }

    dtNavMeshParams mesh_params;
    memset(&mesh_params, 0, sizeof(mesh_params));
    mesh_params.orig[0] = bmin[0];
    mesh_params.orig[1] = bmin[1];
    mesh_params.orig[2] = bmin[2];
    mesh_params.tileWidth = tile_world;
    mesh_params.tileHeight = tile_world;
    mesh_params.maxTiles = (int)max_tiles;
    mesh_params.maxPolys = (int)max_polys;

    if (!prune_and_validate(tiles, built_count, &mesh_params, cfg, in, err_buf, err_cap)) {
        free_baked_tiles(tiles, built_count);
        return false;
    }

    const uint32_t dir_off = nav_align4_u32((uint32_t)sizeof(nav_header_t));
    const uint32_t data_off = nav_align4_u32(dir_off + built_count * (uint32_t)sizeof(nav_tile_entry_t));
    uint32_t total_size = data_off;
    for (uint32_t i = 0u; i < built_count; ++i) {
        const uint32_t padded = nav_align4_u32((uint32_t)tiles[i].size);
        if (padded > UINT32_MAX - total_size) {
            free_baked_tiles(tiles, built_count);
            set_err(err_buf, err_cap, "baked nav blob overflow");
            return false;
        }
        total_size += padded;
    }

    uint8_t *blob = (uint8_t *)calloc(1u, total_size);
    if (blob == NULL) {
        free_baked_tiles(tiles, built_count);
        set_err(err_buf, err_cap, "out of memory allocating nav blob");
        return false;
    }

    uint32_t cursor = data_off;
    for (uint32_t i = 0u; i < built_count; ++i) {
        nav_tile_entry_t e = {cursor, (uint32_t)tiles[i].size};
        memcpy(blob + dir_off + i * (uint32_t)sizeof(nav_tile_entry_t), &e, sizeof(e));
        memcpy(blob + cursor, tiles[i].data, (size_t)tiles[i].size);
        cursor += nav_align4_u32((uint32_t)tiles[i].size);
    }
    free_baked_tiles(tiles, built_count);

    nav_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = NAV_BLOB_MAGIC;
    hdr.version = NAV_BLOB_VERSION;
    hdr.poly_ref_bits = (uint16_t)(sizeof(dtPolyRef) * 8u);
    hdr.detour_version = (uint32_t)DT_NAVMESH_VERSION;
    hdr.total_size = total_size;
    hdr.orig[0] = mesh_params.orig[0];
    hdr.orig[1] = mesh_params.orig[1];
    hdr.orig[2] = mesh_params.orig[2];
    hdr.tile_size = tile_world;
    hdr.max_tiles = max_tiles;
    hdr.max_polys = max_polys;
    hdr.tile_count = built_count;
    memcpy(blob, &hdr, sizeof(hdr));

    *out_blob = blob;
    *out_size = total_size;
    return true;
}

} /* extern "C" */
