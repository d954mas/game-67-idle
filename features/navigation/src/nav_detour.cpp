#include "navigation/nav.h"
#include "nav_format.h"

#include "DetourAlloc.h"
#include "DetourCommon.h"
#include "DetourNavMesh.h"
#include "DetourNavMeshQuery.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static_assert(sizeof(dtPolyRef) == sizeof(uint32_t), "navigation requires 32-bit dtPolyRef");

struct nav {
    uint32_t id;
    dtNavMesh *mesh;
    dtNavMeshQuery *query;
};

static uint32_t g_next_nav_id = 1u;

static dtQueryFilter make_filter(uint16_t closed_gates) {
    dtQueryFilter f;
    f.setIncludeFlags(NAV_POLY_FLAG_GROUND);
    f.setExcludeFlags((uint16_t)((closed_gates & 0x7FFFu) << 1u));
    return f;
}

static bool valid_loc(const nav_t *nav, nav_loc_t loc) {
    return nav != NULL && nav->mesh != NULL &&
           loc.nav_id == nav->id && loc.poly != 0u &&
           nav_finite3(loc.pos.x, loc.pos.y, loc.pos.z) &&
           nav->mesh->isValidPolyRef((dtPolyRef)loc.poly);
}

static bool poly_passes_filter(const nav_t *nav, uint32_t poly, const dtQueryFilter &filter) {
    const dtMeshTile *tile = NULL;
    const dtPoly *p = NULL;
    if (dtStatusFailed(nav->mesh->getTileAndPolyByRef((dtPolyRef)poly, &tile, &p))) {
        return false;
    }
    return (p->flags & filter.getIncludeFlags()) != 0u &&
           (p->flags & filter.getExcludeFlags()) == 0u;
}

static int merge_corridor_start(dtPolyRef *path, int npath, int max_path,
                                const dtPolyRef *visited, int nvisited, bool *tail_dropped) {
    *tail_dropped = false;
    int furthest_path = -1;
    int furthest_visited = -1;
    for (int i = npath - 1; i >= 0; --i) {
        bool found = false;
        for (int j = nvisited - 1; j >= 0; --j) {
            if (path[i] == visited[j]) {
                furthest_path = i;
                furthest_visited = j;
                found = true;
                break;
            }
        }
        if (found) { break; }
    }
    if (furthest_path == -1 || furthest_visited == -1) {
        return npath;
    }
    const int req = nvisited - furthest_visited;
    const int orig = dtMin(furthest_path + 1, npath);
    int tail = dtMax(0, npath - orig);
    if (req + tail > max_path) {
        tail = dtMax(0, max_path - req);
        *tail_dropped = true;
    }
    if (tail > 0) {
        memmove(path + req, path + orig, (size_t)tail * sizeof(dtPolyRef));
    }
    const int prefix = dtMin(req, max_path);
    for (int i = 0; i < prefix; ++i) {
        path[i] = visited[(nvisited - 1) - i];
    }
    return prefix + tail;
}

static nav_vec3_t clamp_to_poly_end(nav_t *nav, uint32_t poly, nav_vec3_t target) {
    const float ep[3] = {target.x, target.y, target.z};
    float boundary[3] = {ep[0], ep[1], ep[2]};
    if (dtStatusSucceed(nav->query->closestPointOnPolyBoundary((dtPolyRef)poly, ep, boundary))) {
        nav_loc_t loc = {{boundary[0], boundary[1], boundary[2]}, poly, nav->id};
        (void)nav_sample_height(nav, &loc);
        return loc.pos;
    }
    return target;
}

extern "C" {

nav_t *nav_create(const void *blob, uint32_t size, uint32_t max_nodes) {
    if (blob == NULL || size < (uint32_t)sizeof(nav_header_t)) {
        return NULL;
    }
    const uint32_t nodes = (max_nodes == 0u) ? 512u : max_nodes;
    if (nodes < 4u || nodes > 65535u) {
        return NULL;
    }

    const uint8_t *bytes = (const uint8_t *)blob;
    nav_header_t hdr;
    memcpy(&hdr, bytes, sizeof(hdr));

    if (hdr.magic != NAV_BLOB_MAGIC ||
        hdr.version != NAV_BLOB_VERSION ||
        hdr.poly_ref_bits != (uint16_t)(sizeof(dtPolyRef) * 8u) ||
        hdr.detour_version != (uint32_t)DT_NAVMESH_VERSION ||
        hdr.total_size != size ||
        !nav_finite3(hdr.orig[0], hdr.orig[1], hdr.orig[2]) ||
        !isfinite(hdr.tile_size) || hdr.tile_size <= 0.0F ||
        hdr.tile_count == 0u || hdr.tile_count > hdr.max_tiles ||
        !nav_valid_poly_budget(hdr.max_tiles, hdr.max_polys)) {
        return NULL;
    }

    const uint32_t dir_off = nav_align4_u32((uint32_t)sizeof(nav_header_t));
    if (hdr.tile_count > (size - dir_off) / (uint32_t)sizeof(nav_tile_entry_t)) {
        return NULL;
    }
    const uint32_t data_min = nav_align4_u32(dir_off + hdr.tile_count * (uint32_t)sizeof(nav_tile_entry_t));

    nav_t *nav = (nav_t *)calloc(1u, sizeof(nav_t));
    if (nav == NULL) { return NULL; }
    nav->id = g_next_nav_id++;
    if (nav->id == 0u) { nav->id = g_next_nav_id++; }
    nav->mesh = dtAllocNavMesh();
    nav->query = dtAllocNavMeshQuery();
    if (nav->mesh == NULL || nav->query == NULL) {
        nav_destroy(nav);
        return NULL;
    }

    dtNavMeshParams params;
    memset(&params, 0, sizeof(params));
    params.orig[0] = hdr.orig[0];
    params.orig[1] = hdr.orig[1];
    params.orig[2] = hdr.orig[2];
    params.tileWidth = hdr.tile_size;
    params.tileHeight = hdr.tile_size;
    params.maxTiles = (int)hdr.max_tiles;
    params.maxPolys = (int)hdr.max_polys;

    if (dtStatusFailed(nav->mesh->init(&params)) ||
        dtStatusFailed(nav->query->init(nav->mesh, (int)nodes))) {
        nav_destroy(nav);
        return NULL;
    }

    for (uint32_t i = 0u; i < hdr.tile_count; ++i) {
        nav_tile_entry_t e;
        memcpy(&e, bytes + dir_off + i * (uint32_t)sizeof(nav_tile_entry_t), sizeof(e));
        if (e.offset < data_min || e.size < (uint32_t)sizeof(dtMeshHeader) ||
            e.size > size - e.offset || e.size > (uint32_t)INT_MAX) {
            nav_destroy(nav);
            return NULL;
        }
        /* Detour mutates tile link tables in place, so each instance owns writable tile copies. */
        unsigned char *copy = (unsigned char *)dtAlloc((size_t)e.size, DT_ALLOC_PERM);
        if (copy == NULL) {
            nav_destroy(nav);
            return NULL;
        }
        memcpy(copy, bytes + e.offset, e.size);
        if (dtStatusFailed(nav->mesh->addTile(copy, (int)e.size, DT_TILE_FREE_DATA, 0, NULL))) {
            dtFree(copy);
            nav_destroy(nav);
            return NULL;
        }
    }
    return nav;
}

void nav_destroy(nav_t *nav) {
    if (nav == NULL) { return; }
    if (nav->query != NULL) { dtFreeNavMeshQuery(nav->query); }
    if (nav->mesh != NULL) { dtFreeNavMesh(nav->mesh); }
    free(nav);
}

bool nav_locate(nav_t *nav, nav_vec3_t point, nav_vec3_t half_extents,
                uint16_t closed_gates, nav_loc_t *out_loc) {
    if (out_loc != NULL) { memset(out_loc, 0, sizeof(*out_loc)); }
    if (nav == NULL || nav->query == NULL || out_loc == NULL ||
        !nav_finite3(point.x, point.y, point.z) ||
        !nav_finite3(half_extents.x, half_extents.y, half_extents.z) ||
        half_extents.x < 0.0F || half_extents.y < 0.0F || half_extents.z < 0.0F) {
        return false;
    }

    const float center[3] = {point.x, point.y, point.z};
    const float ext[3] = {half_extents.x, half_extents.y, half_extents.z};
    const dtQueryFilter filter = make_filter(closed_gates);
    dtPolyRef ref = 0;
    float pt[3] = {0.0F, 0.0F, 0.0F};
    if (dtStatusFailed(nav->query->findNearestPoly(center, ext, &filter, &ref, pt)) || ref == 0) {
        return false;
    }

    /* Detour tests polygon AABBs, so the closest point on a large polygon can still exceed half_extents. */
    const float eps = 1e-4F;
    if (fabsf(pt[0] - center[0]) > ext[0] + eps ||
        fabsf(pt[1] - center[1]) > ext[1] + eps ||
        fabsf(pt[2] - center[2]) > ext[2] + eps) {
        return false;
    }

    out_loc->pos = nav_vec3_t{pt[0], pt[1], pt[2]};
    out_loc->poly = (uint32_t)ref;
    out_loc->nav_id = nav->id;
    return true;
}

static bool ray_aabb_hit(const float orig[3], const float dir[3], const float bmin[3], const float bmax[3], float max_t) {
    float tmin = 0.0F;
    float tmax = max_t;
    for (int axis = 0; axis < 3; ++axis) {
        if (fabsf(dir[axis]) < 1e-8F) {
            if (orig[axis] < bmin[axis] || orig[axis] > bmax[axis]) { return false; }
        } else {
            const float inv = 1.0F / dir[axis];
            float t0 = (bmin[axis] - orig[axis]) * inv;
            float t1 = (bmax[axis] - orig[axis]) * inv;
            if (t0 > t1) { const float tmp = t0; t0 = t1; t1 = tmp; }
            if (t0 > tmin) { tmin = t0; }
            if (t1 < tmax) { tmax = t1; }
            if (tmin > tmax) { return false; }
        }
    }
    return true;
}

static bool ray_tri_hit(const float orig[3], const float dir[3],
                        const float v0[3], const float v1[3], const float v2[3], float *out_t) {
    const float e1[3] = {v1[0] - v0[0], v1[1] - v0[1], v1[2] - v0[2]};
    const float e2[3] = {v2[0] - v0[0], v2[1] - v0[1], v2[2] - v0[2]};
    const float p[3] = {
        dir[1] * e2[2] - dir[2] * e2[1],
        dir[2] * e2[0] - dir[0] * e2[2],
        dir[0] * e2[1] - dir[1] * e2[0]
    };
    const float det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
    if (fabsf(det) < 1e-7F) { return false; }
    /* Winding-independent top-side filter: reject rays hitting walkable surfaces from underneath. */
    const float ny = e1[2] * e2[0] - e1[0] * e2[2];
    if (ny * det <= 0.0F) { return false; }
    const float inv_det = 1.0F / det;
    const float tv[3] = {orig[0] - v0[0], orig[1] - v0[1], orig[2] - v0[2]};
    const float u = (tv[0] * p[0] + tv[1] * p[1] + tv[2] * p[2]) * inv_det;
    if (u < -1e-4F || u > 1.0001F) { return false; }
    const float q[3] = {
        tv[1] * e1[2] - tv[2] * e1[1],
        tv[2] * e1[0] - tv[0] * e1[2],
        tv[0] * e1[1] - tv[1] * e1[0]
    };
    const float v = (dir[0] * q[0] + dir[1] * q[1] + dir[2] * q[2]) * inv_det;
    if (v < -1e-4F || u + v > 1.0002F) { return false; }
    const float t = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) * inv_det;
    if (t < 0.0F) { return false; }
    *out_t = t;
    return true;
}

bool nav_sample_height(nav_t *nav, nav_loc_t *loc) {
    if (loc == NULL || !valid_loc(nav, *loc)) { return false; }
    const float pos[3] = {loc->pos.x, loc->pos.y, loc->pos.z};
    float h = loc->pos.y;
    if (dtStatusSucceed(nav->query->getPolyHeight((dtPolyRef)loc->poly, pos, &h))) {
        loc->pos.y = h;
        return true;
    }
    return false;
}

uint16_t nav_poly_gates(const nav_t *nav, nav_loc_t loc) {
    if (!valid_loc(nav, loc)) { return 0u; }
    const dtMeshTile *tile = NULL;
    const dtPoly *p = NULL;
    if (dtStatusFailed(nav->mesh->getTileAndPolyByRef((dtPolyRef)loc.poly, &tile, &p))) {
        return 0u;
    }
    return (uint16_t)(p->flags >> 1u);
}

bool nav_pick_ray(nav_t *nav, nav_vec3_t origin, nav_vec3_t dir,
                  uint16_t closed_gates, nav_loc_t *out_loc) {
    if (out_loc != NULL) { memset(out_loc, 0, sizeof(*out_loc)); }
    if (nav == NULL || nav->mesh == NULL || out_loc == NULL ||
        !nav_finite3(origin.x, origin.y, origin.z) ||
        !nav_finite3(dir.x, dir.y, dir.z)) {
        return false;
    }
    const float dlen = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
    if (dlen < 1e-6F) { return false; }
    const float orig[3] = {origin.x, origin.y, origin.z};
    const float ray_dir[3] = {dir.x / dlen, dir.y / dlen, dir.z / dlen};
    const dtQueryFilter filter = make_filter(closed_gates);

    float best_t = 1e30F;
    dtPolyRef best_ref = 0;
    const dtNavMesh *mesh = nav->mesh;
    const int max_tiles = mesh->getMaxTiles();
    for (int ti = 0; ti < max_tiles; ++ti) {
        const dtMeshTile *tile = mesh->getTile(ti);
        if (tile == NULL || tile->header == NULL) { continue; }
        if (!ray_aabb_hit(orig, ray_dir, tile->header->bmin, tile->header->bmax, best_t)) {
            continue;
        }
        const dtPolyRef base = mesh->getPolyRefBase(tile);
        for (int pi = 0; pi < tile->header->polyCount; ++pi) {
            const dtPoly *p = &tile->polys[pi];
            if ((p->flags & filter.getIncludeFlags()) == 0u ||
                (p->flags & filter.getExcludeFlags()) != 0u) {
                continue;
            }
            if (tile->detailMeshes != NULL && pi < tile->header->detailMeshCount &&
                tile->detailMeshes[pi].triCount > 0u) {
                const dtPolyDetail *pd = &tile->detailMeshes[pi];
                for (unsigned int k = 0u; k < pd->triCount; ++k) {
                    const unsigned char *tri = &tile->detailTris[(pd->triBase + k) * 4u];
                    const float *v[3];
                    for (int vi = 0; vi < 3; ++vi) {
                        if (tri[vi] < p->vertCount) {
                            v[vi] = &tile->verts[p->verts[tri[vi]] * 3];
                        } else {
                            v[vi] = &tile->detailVerts[(pd->vertBase + (unsigned int)(tri[vi] - p->vertCount)) * 3u];
                        }
                    }
                    float t = 0.0F;
                    if (ray_tri_hit(orig, ray_dir, v[0], v[1], v[2], &t) && t < best_t) {
                        best_t = t;
                        best_ref = base | (dtPolyRef)pi;
                    }
                }
            } else {
                const float *v0 = &tile->verts[p->verts[0] * 3];
                for (int k = 1; k + 1 < p->vertCount; ++k) {
                    const float *v1 = &tile->verts[p->verts[k] * 3];
                    const float *v2 = &tile->verts[p->verts[k + 1] * 3];
                    float t = 0.0F;
                    if (ray_tri_hit(orig, ray_dir, v0, v1, v2, &t) && t < best_t) {
                        best_t = t;
                        best_ref = base | (dtPolyRef)pi;
                    }
                }
            }
        }
    }
    if (best_ref == 0) { return false; }
    out_loc->pos = nav_vec3_t{
        orig[0] + ray_dir[0] * best_t,
        orig[1] + ray_dir[1] * best_t,
        orig[2] + ray_dir[2] * best_t
    };
    out_loc->poly = (uint32_t)best_ref;
    out_loc->nav_id = nav->id;
    if (!nav_sample_height(nav, out_loc)) {
        const float hit_pos[3] = {out_loc->pos.x, out_loc->pos.y, out_loc->pos.z};
        float closest[3] = {hit_pos[0], hit_pos[1], hit_pos[2]};
        if (dtStatusSucceed(nav->query->closestPointOnPoly(best_ref, hit_pos, closest, NULL))) {
            out_loc->pos = nav_vec3_t{closest[0], closest[1], closest[2]};
        }
    }
    return true;
}

bool nav_move(nav_t *nav, nav_loc_t *loc, nav_vec3_t target,
              uint16_t closed_gates, nav_path_t *opt_path) {
    if (loc == NULL || !valid_loc(nav, *loc) || !nav_finite3(target.x, target.y, target.z)) {
        return false;
    }

    const float sp[3] = {loc->pos.x, loc->pos.y, loc->pos.z};
    const float ep[3] = {target.x, target.y, target.z};
    const dtQueryFilter filter = make_filter(closed_gates);
    if (!poly_passes_filter(nav, loc->poly, filter)) {
        return false;
    }

    enum { MAX_VISITED = 64 };
    dtPolyRef visited[MAX_VISITED];
    int nvisited = 0;
    float res_pos[3] = {0.0F, 0.0F, 0.0F};
    const dtStatus st = nav->query->moveAlongSurface(
        (dtPolyRef)loc->poly, sp, ep, &filter, res_pos, visited, &nvisited, MAX_VISITED);
    if (dtStatusFailed(st)) {
        return false;
    }

    /* Never publish a mismatched (pos, poly) pair if visited truncated before the final polygon. */
    if (dtStatusDetail(st, DT_BUFFER_TOO_SMALL)) {
        nav_loc_t resync;
        if (!nav_locate(nav, nav_vec3_t{res_pos[0], res_pos[1], res_pos[2]},
                        nav_vec3_t{0.5F, 0.5F, 0.5F}, closed_gates, &resync)) {
            return false;
        }
        *loc = resync;
        if (opt_path != NULL) { opt_path->count = 0u; }
        return true;
    }

    if (nvisited > 0) {
        loc->poly = (uint32_t)visited[nvisited - 1];
    }
    loc->pos = nav_vec3_t{res_pos[0], res_pos[1], res_pos[2]};
    if (!nav_sample_height(nav, loc)) {
        float closest[3] = {res_pos[0], res_pos[1], res_pos[2]};
        if (dtStatusSucceed(nav->query->closestPointOnPoly((dtPolyRef)loc->poly, res_pos, closest, NULL))) {
            loc->pos = nav_vec3_t{closest[0], closest[1], closest[2]};
        }
    }

    if (opt_path != NULL && opt_path->count > 0u) {
        if (opt_path->nav_id != nav->id || opt_path->count > NAV_PATH_MAX ||
            opt_path->closed_gates != closed_gates) {
            opt_path->count = 0u;
            return true;
        }
        bool tail_dropped = false;
        const int merged = merge_corridor_start(
            (dtPolyRef *)opt_path->polys, (int)opt_path->count, NAV_PATH_MAX,
            visited, nvisited, &tail_dropped);
        opt_path->count = (uint16_t)merged;
        if (opt_path->count == 0u || opt_path->polys[0] != loc->poly) {
            opt_path->count = 0u;
            return true;
        }
        if (tail_dropped) {
            opt_path->target = clamp_to_poly_end(nav, opt_path->polys[opt_path->count - 1u], opt_path->target);
        }
    }
    return true;
}

nav_result_t nav_find_path(nav_t *nav, nav_loc_t from, nav_loc_t to,
                           uint16_t closed_gates, nav_path_t *out_path) {
    if (out_path != NULL) { memset(out_path, 0, sizeof(*out_path)); }
    if (out_path == NULL || !valid_loc(nav, from) || !valid_loc(nav, to)) {
        return NAV_STALE;
    }

    const dtQueryFilter filter = make_filter(closed_gates);
    /* Detour skips passFilter on startRef == endRef; check explicitly so closed gates never return OK. */
    if (!poly_passes_filter(nav, from.poly, filter)) {
        return NAV_NO_PATH;
    }
    if (from.poly == to.poly) {
        out_path->nav_id = nav->id;
        out_path->polys[0] = from.poly;
        out_path->count = 1u;
        out_path->target = to.pos;
        out_path->closed_gates = closed_gates;
        return NAV_OK;
    }

    const float sp[3] = {from.pos.x, from.pos.y, from.pos.z};
    const float ep[3] = {to.pos.x, to.pos.y, to.pos.z};
    dtPolyRef polys[NAV_PATH_MAX];
    int npolys = 0;
    const dtStatus st = nav->query->findPath(
        (dtPolyRef)from.poly, (dtPolyRef)to.poly, sp, ep, &filter, polys, &npolys, NAV_PATH_MAX);

    if (dtStatusFailed(st) || npolys <= 0) {
        return NAV_NO_PATH;
    }

    out_path->nav_id = nav->id;
    out_path->count = (uint16_t)npolys;
    out_path->closed_gates = closed_gates;
    memcpy(out_path->polys, polys, (size_t)npolys * sizeof(uint32_t));

    const bool reached_goal = (polys[npolys - 1] == (dtPolyRef)to.poly);
    const bool det_partial = dtStatusDetail(st, DT_PARTIAL_RESULT);
    const bool buf_small = dtStatusDetail(st, DT_BUFFER_TOO_SMALL);

    if (reached_goal && !det_partial) {
        out_path->target = to.pos;
        return NAV_OK;
    }

    out_path->target = clamp_to_poly_end(nav, out_path->polys[out_path->count - 1u], to.pos);
    const bool is_partial = det_partial || (!reached_goal && !buf_small);
    return is_partial ? NAV_PARTIAL : NAV_TRUNCATED;
}

nav_result_t nav_find_corners(nav_t *nav, nav_loc_t from, const nav_path_t *path,
                              nav_vec3_t *out_corners, uint32_t capacity, uint32_t *out_count) {
    if (out_count != NULL) { *out_count = 0u; }
    if (!valid_loc(nav, from) || path == NULL || out_count == NULL ||
        (capacity > 0u && out_corners == NULL) ||
        path->nav_id != nav->id || path->count == 0u || path->count > NAV_PATH_MAX) {
        return NAV_STALE;
    }
    if (path->polys[0] != from.poly) {
        return NAV_STALE;
    }

    const float sp[3] = {from.pos.x, from.pos.y, from.pos.z};
    const float ep[3] = {path->target.x, path->target.y, path->target.z};

    enum { MAX_STRAIGHT = 256 };
    const int want = (capacity + 2u < (uint32_t)MAX_STRAIGHT) ? (int)(capacity + 2u) : MAX_STRAIGHT;
    float straight[MAX_STRAIGHT * 3];
    unsigned char flags[MAX_STRAIGHT];
    int nstraight = 0;

    const dtStatus st = nav->query->findStraightPath(
        sp, ep, (const dtPolyRef *)path->polys, (int)path->count,
        straight, flags, NULL, &nstraight, want, 0);
    if (dtStatusFailed(st)) {
        return NAV_STALE;
    }
    if (dtStatusDetail(st, DT_PARTIAL_RESULT)) {
        return NAV_STALE;
    }

    bool truncated = dtStatusDetail(st, DT_BUFFER_TOO_SMALL);
    const float min_2d_sq = 0.01F * 0.01F;
    uint32_t written = 0u;
    for (int i = 0; i < nstraight; ++i) {
        if ((flags[i] & DT_STRAIGHTPATH_START) != 0u) {
            continue;
        }
        const float cx = straight[i * 3 + 0];
        const float cy = straight[i * 3 + 1];
        const float cz = straight[i * 3 + 2];
        const float dx = cx - from.pos.x;
        const float dz = cz - from.pos.z;
        /* Use 2D distance so detail-mesh vs coarse-polygon Y differences on ramps never keep a corner underfoot. */
        if (written == 0u && (dx * dx + dz * dz) < min_2d_sq && (flags[i] & DT_STRAIGHTPATH_END) == 0u) {
            continue;
        }
        if (written >= capacity) {
            truncated = true;
            break;
        }
        out_corners[written++] = nav_vec3_t{cx, cy, cz};
    }

    *out_count = written;
    return truncated ? NAV_TRUNCATED : NAV_OK;
}

bool nav_raycast(nav_t *nav, nav_loc_t from, nav_vec3_t to,
                 uint16_t closed_gates, nav_ray_hit_t *out_hit) {
    if (out_hit != NULL) { memset(out_hit, 0, sizeof(*out_hit)); }
    if (!valid_loc(nav, from) || !nav_finite3(to.x, to.y, to.z) || out_hit == NULL) {
        return false;
    }

    const float sp[3] = {from.pos.x, from.pos.y, from.pos.z};
    const float ep[3] = {to.x, to.y, to.z};
    const dtQueryFilter filter = make_filter(closed_gates);

    dtRaycastHit hit;
    memset(&hit, 0, sizeof(hit));
    dtPolyRef visited[NAV_PATH_MAX];
    hit.path = visited;
    hit.maxPath = NAV_PATH_MAX;

    const dtStatus st = nav->query->raycast((dtPolyRef)from.poly, sp, ep, &filter, 0u, &hit);
    if (dtStatusFailed(st)) {
        return false;
    }

    const bool truncated = dtStatusDetail(st, DT_PARTIAL_RESULT) || dtStatusDetail(st, DT_BUFFER_TOO_SMALL);
    out_hit->truncated = truncated;
    out_hit->hit = !truncated && (hit.t < 1.0F);
    out_hit->t = out_hit->hit ? hit.t : (truncated ? hit.t : 1.0F);
    out_hit->normal = nav_vec3_t{hit.hitNormal[0], hit.hitNormal[1], hit.hitNormal[2]};
    out_hit->last_poly = (hit.pathCount > 0) ? (uint32_t)visited[hit.pathCount - 1] : from.poly;
    return true;
}

void nav_debug_polys(const nav_t *nav, nav_debug_poly_fn cb, void *ctx) {
    if (nav == NULL || nav->mesh == NULL || cb == NULL) { return; }
    const dtNavMesh *mesh = nav->mesh;
    const int max_tiles = mesh->getMaxTiles();
    for (int ti = 0; ti < max_tiles; ++ti) {
        const dtMeshTile *tile = mesh->getTile(ti);
        if (tile == NULL || tile->header == NULL) { continue; }
        for (int pi = 0; pi < tile->header->polyCount; ++pi) {
            const dtPoly *p = &tile->polys[pi];
            if ((p->flags & NAV_POLY_FLAG_GROUND) == 0u) { continue; }
            nav_vec3_t verts[DT_VERTS_PER_POLYGON];
            for (int v = 0; v < p->vertCount; ++v) {
                const float *src = &tile->verts[p->verts[v] * 3];
                verts[v] = nav_vec3_t{src[0], src[1], src[2]};
            }
            cb(verts, (uint32_t)p->vertCount, (uint16_t)(p->flags >> 1u), ctx);
        }
    }
}

} /* extern "C" */
