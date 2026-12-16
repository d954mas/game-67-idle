#include "navigation/nav.h"
#include "nav_format.h"

#include "DetourAlloc.h"
#include "DetourCommon.h"
#include "DetourNavMesh.h"
#include "DetourNavMeshQuery.h"
#include "DetourPathCorridor.h"

#include <atomic>
#include <math.h>
#include <stdlib.h>
#include <string.h>

struct nav_world {
    uint32_t id;
    uint32_t source_hash;
    dtNavMesh *mesh;
    dtTileRef *tile_refs;
    uint32_t tile_count;
};

struct nav_query {
    const nav_world_t *world;
    dtNavMeshQuery *query;
};

static std::atomic<uint32_t> g_next_world_id{1u};

static uint32_t next_world_id(void) {
    uint32_t id = g_next_world_id.fetch_add(1u, std::memory_order_relaxed);
    if (id == 0u) {
        id = g_next_world_id.fetch_add(1u, std::memory_order_relaxed);
    }
    return id;
}

static void set_status(nav_status_t *out, nav_status_t val) {
    if (out != NULL) {
        *out = val;
    }
}

static bool aligned_section(uint32_t count, uint32_t elem_size, uint32_t *out_bytes) {
    uint32_t raw = 0u;
    if (!nav_checked_mul_u32(count, elem_size, &raw)) {
        return false;
    }
    if (raw > UINT32_MAX - 3u) {
        return false;
    }
    *out_bytes = nav_align4_u32(raw);
    return true;
}

/* Validates dtMeshHeader and internal array bounds before handing untrusted bytes to addTile. */
static bool validate_tile_payload(const uint8_t *data, uint32_t size, uint32_t max_polys) {
    if (data == NULL || size < (uint32_t)sizeof(dtMeshHeader)) {
        return false;
    }
    dtMeshHeader h;
    memcpy(&h, data, sizeof(h));
    if (h.magic != DT_NAVMESH_MAGIC || h.version != DT_NAVMESH_VERSION) {
        return false;
    }
    if (h.polyCount <= 0 || (uint32_t)h.polyCount > max_polys) {
        return false;
    }
    if (h.vertCount < 3 || h.vertCount >= 0xFFFF) {
        return false;
    }
    if (h.maxLinkCount <= 0) {
        return false;
    }
    if (h.detailMeshCount < 0 || h.detailMeshCount > h.polyCount ||
        h.detailVertCount < 0 || h.detailTriCount < 0 ||
        h.bvNodeCount < 0 || h.offMeshConCount < 0 ||
        h.offMeshBase < 0 || h.offMeshBase > h.polyCount) {
        return false;
    }
    if (!nav_finite3(h.bmin[0], h.bmin[1], h.bmin[2]) ||
        !nav_finite3(h.bmax[0], h.bmax[1], h.bmax[2]) ||
        !isfinite(h.bvQuantFactor) || h.bvQuantFactor < 0.0F) {
        return false;
    }

    uint32_t s_header = 0u, s_verts = 0u, s_polys = 0u, s_links = 0u;
    uint32_t s_dmeshes = 0u, s_dverts = 0u, s_dtris = 0u, s_bv = 0u, s_offmesh = 0u;
    if (!aligned_section(1u, (uint32_t)sizeof(dtMeshHeader), &s_header) ||
        !aligned_section((uint32_t)h.vertCount, (uint32_t)(sizeof(float) * 3u), &s_verts) ||
        !aligned_section((uint32_t)h.polyCount, (uint32_t)sizeof(dtPoly), &s_polys) ||
        !aligned_section((uint32_t)h.maxLinkCount, (uint32_t)sizeof(dtLink), &s_links) ||
        !aligned_section((uint32_t)h.detailMeshCount, (uint32_t)sizeof(dtPolyDetail), &s_dmeshes) ||
        !aligned_section((uint32_t)h.detailVertCount, (uint32_t)(sizeof(float) * 3u), &s_dverts) ||
        !aligned_section((uint32_t)h.detailTriCount, 4u, &s_dtris) ||
        !aligned_section((uint32_t)h.bvNodeCount, (uint32_t)sizeof(dtBVNode), &s_bv) ||
        !aligned_section((uint32_t)h.offMeshConCount, (uint32_t)sizeof(dtOffMeshConnection), &s_offmesh)) {
        return false;
    }

    uint32_t total = 0u;
    if (!nav_checked_add_u32(total, s_header, &total) ||
        !nav_checked_add_u32(total, s_verts, &total) ||
        !nav_checked_add_u32(total, s_polys, &total) ||
        !nav_checked_add_u32(total, s_links, &total) ||
        !nav_checked_add_u32(total, s_dmeshes, &total) ||
        !nav_checked_add_u32(total, s_dverts, &total) ||
        !nav_checked_add_u32(total, s_dtris, &total) ||
        !nav_checked_add_u32(total, s_bv, &total) ||
        !nav_checked_add_u32(total, s_offmesh, &total) ||
        total != size) {
        return false;
    }

    const uint32_t poly_off = s_header + s_verts;
    for (int i = 0; i < h.polyCount; ++i) {
        dtPoly p;
        memcpy(&p, data + poly_off + (uint32_t)i * (uint32_t)sizeof(dtPoly), sizeof(p));
        const int min_v = (p.getType() == DT_POLYTYPE_OFFMESH_CONNECTION) ? 2 : 3;
        if (p.vertCount < min_v || p.vertCount > DT_VERTS_PER_POLYGON) {
            return false;
        }
        for (int v = 0; v < p.vertCount; ++v) {
            if ((int)p.verts[v] >= h.vertCount) {
                return false;
            }
        }
    }

    const uint32_t dmesh_off = poly_off + s_polys + s_links;
    for (int i = 0; i < h.detailMeshCount; ++i) {
        dtPolyDetail dm;
        memcpy(&dm, data + dmesh_off + (uint32_t)i * (uint32_t)sizeof(dtPolyDetail), sizeof(dm));
        uint32_t vend = 0u, tend = 0u;
        if (!nav_checked_add_u32(dm.vertBase, (uint32_t)dm.vertCount, &vend) ||
            !nav_checked_add_u32(dm.triBase, (uint32_t)dm.triCount, &tend) ||
            vend > (uint32_t)h.detailVertCount ||
            tend > (uint32_t)h.detailTriCount) {
            return false;
        }
    }
    return true;
}

static dtQueryFilter make_dt_filter(const nav_filter_t *filter) {
    dtQueryFilter f;
    if (filter != NULL) {
        f.setIncludeFlags(filter->include_flags);
        f.setExcludeFlags(filter->exclude_flags);
    } else {
        f.setIncludeFlags(NAV_FLAG_GROUND);
        f.setExcludeFlags(0u);
    }
    return f;
}

static bool valid_loc(const nav_query_t *q, const nav_loc_t *loc) {
    if (q == NULL || q->world == NULL || loc == NULL) {
        return false;
    }
    if (loc->ref.world_id != q->world->id || loc->ref.poly == 0u) {
        return false;
    }
    if (!nav_finite3(loc->pos.x, loc->pos.y, loc->pos.z)) {
        return false;
    }
    return q->world->mesh->isValidPolyRef((dtPolyRef)loc->ref.poly);
}

extern "C" {

nav_filter_t nav_filter_for_gates(uint16_t closed_gates) {
    nav_filter_t f;
    f.include_flags = NAV_FLAG_GROUND;
    f.exclude_flags = (uint16_t)(closed_gates & ~NAV_FLAG_GROUND);
    return f;
}

nav_world_t *nav_world_create(const void *blob, uint32_t size, nav_status_t *out_status) {
    if (blob == NULL || size < (uint32_t)sizeof(nav_blob_header_t)) {
        set_status(out_status, NAV_CORRUPT_BLOB);
        return NULL;
    }

    const uint8_t *bytes = (const uint8_t *)blob;
    nav_blob_header_t hdr;
    memcpy(&hdr, bytes, sizeof(hdr));

    if (hdr.magic != NAV_BLOB_MAGIC ||
        hdr.format_version != NAV_BLOB_VERSION ||
        hdr.detour_version != (uint32_t)DT_NAVMESH_VERSION ||
        hdr.poly_ref_bits != (uint16_t)(sizeof(dtPolyRef) * 8u) ||
        hdr.endian_tag != NAV_BLOB_ENDIAN_TAG ||
        hdr.total_size != size) {
        set_status(out_status, NAV_CORRUPT_BLOB);
        return NULL;
    }

    if (!nav_finite3(hdr.orig[0], hdr.orig[1], hdr.orig[2]) ||
        !isfinite(hdr.tile_width) || hdr.tile_width <= 0.0F ||
        !isfinite(hdr.tile_height) || hdr.tile_height <= 0.0F ||
        !isfinite(hdr.agent_radius) || hdr.agent_radius <= 0.0F ||
        !isfinite(hdr.cell_size) || hdr.cell_size <= 0.0F ||
        hdr.tile_count == 0u || hdr.max_tiles == 0u ||
        hdr.tile_count > hdr.max_tiles || hdr.max_polys == 0u) {
        set_status(out_status, NAV_CORRUPT_BLOB);
        return NULL;
    }

    const uint32_t payload_len = size - (uint32_t)sizeof(nav_blob_header_t);
    const uint32_t computed_crc = nav_crc32(bytes + sizeof(nav_blob_header_t), payload_len);
    if (computed_crc != hdr.payload_crc32) {
        set_status(out_status, NAV_CORRUPT_BLOB);
        return NULL;
    }

    uint32_t dir_bytes = 0u, dir_end = 0u, data_end = 0u;
    if (!nav_checked_mul_u32(hdr.tile_count, (uint32_t)sizeof(nav_tile_entry_t), &dir_bytes) ||
        hdr.tile_dir_offset < (uint32_t)sizeof(nav_blob_header_t) ||
        !nav_checked_add_u32(hdr.tile_dir_offset, dir_bytes, &dir_end) ||
        dir_end > hdr.tile_data_offset ||
        !nav_checked_add_u32(hdr.tile_data_offset, hdr.tile_data_size, &data_end) ||
        data_end > size) {
        set_status(out_status, NAV_CORRUPT_BLOB);
        return NULL;
    }

    for (uint32_t i = 0u; i < hdr.tile_count; ++i) {
        nav_tile_entry_t entry;
        memcpy(&entry, bytes + hdr.tile_dir_offset + i * (uint32_t)sizeof(nav_tile_entry_t), sizeof(entry));
        uint32_t entry_end = 0u;
        if (entry.offset < hdr.tile_data_offset ||
            !nav_checked_add_u32(entry.offset, entry.size, &entry_end) ||
            entry_end > data_end ||
            !validate_tile_payload(bytes + entry.offset, entry.size, hdr.max_polys)) {
            set_status(out_status, NAV_CORRUPT_BLOB);
            return NULL;
        }
    }

    nav_world_t *world = (nav_world_t *)calloc(1u, sizeof(nav_world_t));
    if (world == NULL) {
        set_status(out_status, NAV_OUT_OF_MEMORY);
        return NULL;
    }
    world->id = next_world_id();
    world->source_hash = hdr.source_hash;
    world->mesh = dtAllocNavMesh();
    world->tile_refs = (dtTileRef *)calloc(hdr.tile_count, sizeof(dtTileRef));
    if (world->mesh == NULL || world->tile_refs == NULL) {
        nav_world_destroy(world);
        set_status(out_status, NAV_OUT_OF_MEMORY);
        return NULL;
    }

    dtNavMeshParams params;
    memset(&params, 0, sizeof(params));
    params.orig[0] = hdr.orig[0];
    params.orig[1] = hdr.orig[1];
    params.orig[2] = hdr.orig[2];
    params.tileWidth = hdr.tile_width;
    params.tileHeight = hdr.tile_height;
    params.maxTiles = (int)hdr.max_tiles;
    params.maxPolys = (int)hdr.max_polys;

    if (dtStatusFailed(world->mesh->init(&params))) {
        nav_world_destroy(world);
        set_status(out_status, NAV_CORRUPT_BLOB);
        return NULL;
    }

    for (uint32_t i = 0u; i < hdr.tile_count; ++i) {
        nav_tile_entry_t entry;
        memcpy(&entry, bytes + hdr.tile_dir_offset + i * (uint32_t)sizeof(nav_tile_entry_t), sizeof(entry));

        /* Detour mutates tile links in place, so each world owns a writable copy of its tiles. */
        unsigned char *copy = (unsigned char *)dtAlloc((size_t)entry.size, DT_ALLOC_PERM);
        if (copy == NULL) {
            nav_world_destroy(world);
            set_status(out_status, NAV_OUT_OF_MEMORY);
            return NULL;
        }
        memcpy(copy, bytes + entry.offset, entry.size);
        dtTileRef ref = 0;
        const dtStatus st = world->mesh->addTile(copy, (int)entry.size, DT_TILE_FREE_DATA, 0, &ref);
        if (dtStatusFailed(st)) {
            dtFree(copy);
            nav_world_destroy(world);
            set_status(out_status, NAV_CORRUPT_BLOB);
            return NULL;
        }
        world->tile_refs[world->tile_count++] = ref;
    }

    set_status(out_status, NAV_OK);
    return world;
}

void nav_world_destroy(nav_world_t *world) {
    if (world == NULL) {
        return;
    }
    if (world->mesh != NULL) {
        dtFreeNavMesh(world->mesh);
    }
    free(world->tile_refs);
    free(world);
}

uint32_t nav_world_id(const nav_world_t *world) {
    return world != NULL ? world->id : 0u;
}

uint32_t nav_world_source_hash(const nav_world_t *world) {
    return world != NULL ? world->source_hash : 0u;
}

nav_query_t *nav_query_create(const nav_world_t *world, uint32_t max_nodes, nav_status_t *out_status) {
    if (world == NULL || world->mesh == NULL) {
        set_status(out_status, NAV_INVALID_INPUT);
        return NULL;
    }
    const uint32_t nodes = (max_nodes == 0u) ? 512u : max_nodes;
    if (nodes > 65535u) {
        set_status(out_status, NAV_INVALID_INPUT);
        return NULL;
    }
    nav_query_t *q = (nav_query_t *)calloc(1u, sizeof(nav_query_t));
    if (q == NULL) {
        set_status(out_status, NAV_OUT_OF_MEMORY);
        return NULL;
    }
    q->world = world;
    q->query = dtAllocNavMeshQuery();
    if (q->query == NULL || dtStatusFailed(q->query->init(world->mesh, (int)nodes))) {
        nav_query_destroy(q);
        set_status(out_status, NAV_OUT_OF_MEMORY);
        return NULL;
    }
    set_status(out_status, NAV_OK);
    return q;
}

void nav_query_destroy(nav_query_t *query) {
    if (query == NULL) {
        return;
    }
    if (query->query != NULL) {
        dtFreeNavMeshQuery(query->query);
    }
    free(query);
}

nav_status_t nav_locate(nav_query_t *q, nav_vec3_t point, nav_vec3_t half_extents,
                        const nav_filter_t *filter, nav_loc_t *out_loc) {
    if (out_loc != NULL) {
        memset(out_loc, 0, sizeof(*out_loc));
    }
    if (q == NULL || q->world == NULL || out_loc == NULL ||
        !nav_finite3(point.x, point.y, point.z) ||
        !nav_finite3(half_extents.x, half_extents.y, half_extents.z) ||
        half_extents.x < 0.0F || half_extents.y < 0.0F || half_extents.z < 0.0F) {
        return NAV_INVALID_INPUT;
    }

    const float center[3] = {point.x, point.y, point.z};
    const float ext[3] = {half_extents.x, half_extents.y, half_extents.z};
    const dtQueryFilter dt_filter = make_dt_filter(filter);
    dtPolyRef nearest_ref = 0;
    float nearest_pt[3] = {0.0F, 0.0F, 0.0F};
    const dtStatus st = q->query->findNearestPoly(center, ext, &dt_filter, &nearest_ref, nearest_pt);
    if (dtStatusFailed(st) || nearest_ref == 0) {
        return NAV_NOT_FOUND;
    }

    /* Detour queries polygons overlapping the AABB, so the closest point can still lie outside half_extents. */
    const float eps = 1e-4F;
    if (fabsf(nearest_pt[0] - center[0]) > ext[0] + eps ||
        fabsf(nearest_pt[1] - center[1]) > ext[1] + eps ||
        fabsf(nearest_pt[2] - center[2]) > ext[2] + eps) {
        return NAV_NOT_FOUND;
    }

    out_loc->pos.x = nearest_pt[0];
    out_loc->pos.y = nearest_pt[1];
    out_loc->pos.z = nearest_pt[2];
    out_loc->ref.world_id = q->world->id;
    out_loc->ref.poly = (uint32_t)nearest_ref;
    return NAV_OK;
}

nav_status_t nav_sample_height(nav_query_t *q, nav_loc_t *loc) {
    if (!valid_loc(q, loc)) {
        return NAV_INVALID_INPUT;
    }
    const float pos[3] = {loc->pos.x, loc->pos.y, loc->pos.z};
    float h = loc->pos.y;
    if (dtStatusSucceed(q->query->getPolyHeight((dtPolyRef)loc->ref.poly, pos, &h))) {
        loc->pos.y = h;
        return NAV_OK;
    }
    float closest[3] = {0.0F, 0.0F, 0.0F};
    if (dtStatusSucceed(q->query->closestPointOnPoly((dtPolyRef)loc->ref.poly, pos, closest, NULL))) {
        loc->pos.y = closest[1];
        return NAV_OK;
    }
    return NAV_NOT_FOUND;
}

nav_status_t nav_move_surface(nav_query_t *q, nav_loc_t *loc, nav_vec3_t target,
                              const nav_filter_t *filter, nav_path_t *path) {
    if (!valid_loc(q, loc) || !nav_finite3(target.x, target.y, target.z)) {
        return NAV_INVALID_INPUT;
    }
    if (path != NULL && path->count > 0u && path->world_id != q->world->id) {
        return NAV_INVALID_INPUT;
    }

    const float start_pos[3] = {loc->pos.x, loc->pos.y, loc->pos.z};
    const float end_pos[3] = {target.x, target.y, target.z};
    dtQueryFilter dt_filter = make_dt_filter(filter);

    /* If a gate closed under an actor standing inside a multi-polygon threshold,
       allow stepping out of that gate's polygons instead of freezing on an internal seam. */
    unsigned short start_flags = 0u;
    if (dtStatusSucceed(q->world->mesh->getPolyFlags((dtPolyRef)loc->ref.poly, &start_flags))) {
        const uint16_t standing_in_closed = (uint16_t)(start_flags & dt_filter.getExcludeFlags());
        if (standing_in_closed != 0u) {
            dt_filter.setExcludeFlags((uint16_t)(dt_filter.getExcludeFlags() & ~standing_in_closed));
        }
    }

    enum { MAX_VISITED = 32 };
    dtPolyRef visited[MAX_VISITED];
    int nvisited = 0;
    float result_pos[3] = {0.0F, 0.0F, 0.0F};

    const dtStatus st = q->query->moveAlongSurface(
        (dtPolyRef)loc->ref.poly, start_pos, end_pos, &dt_filter,
        result_pos, visited, &nvisited, MAX_VISITED);
    if (dtStatusFailed(st)) {
        return NAV_INVALID_INPUT;
    }

    nav_status_t out = NAV_OK;
    if (dtStatusDetail(st, DT_BUFFER_TOO_SMALL)) {
        out |= NAV_BUFFER_TOO_SMALL;
    }
    if (nvisited > 0) {
        loc->ref.poly = (uint32_t)visited[nvisited - 1];
    }
    loc->pos.x = result_pos[0];
    loc->pos.y = result_pos[1];
    loc->pos.z = result_pos[2];
    (void)nav_sample_height(q, loc);

    if (path != NULL && path->count > 0u) {
        const int merged = dtMergeCorridorStartMoved(
            (dtPolyRef *)path->polys, (int)path->count, NAV_PATH_MAX, visited, nvisited);
        path->count = (uint16_t)merged;
        if (path->count == 0u || path->polys[0] != loc->ref.poly) {
            out |= NAV_STALE;
        }
    }
    return out;
}

nav_status_t nav_find_path(nav_query_t *q, const nav_loc_t *from, const nav_loc_t *to,
                           const nav_filter_t *filter, nav_path_t *out_path) {
    if (out_path != NULL) {
        memset(out_path, 0, sizeof(*out_path));
    }
    if (!valid_loc(q, from) || !valid_loc(q, to) || out_path == NULL) {
        return NAV_INVALID_INPUT;
    }

    const float sp[3] = {from->pos.x, from->pos.y, from->pos.z};
    const float ep[3] = {to->pos.x, to->pos.y, to->pos.z};
    const dtQueryFilter dt_filter = make_dt_filter(filter);

    dtPolyRef polys[NAV_PATH_MAX];
    int npolys = 0;
    const dtStatus st = q->query->findPath(
        (dtPolyRef)from->ref.poly, (dtPolyRef)to->ref.poly, sp, ep, &dt_filter,
        polys, &npolys, NAV_PATH_MAX);

    nav_status_t extra = 0u;
    if (dtStatusDetail(st, DT_OUT_OF_NODES)) {
        extra |= NAV_OUT_OF_NODES;
    }
    const bool buf_small = dtStatusDetail(st, DT_BUFFER_TOO_SMALL);
    if (buf_small) {
        extra |= NAV_BUFFER_TOO_SMALL;
    }
    if (dtStatusFailed(st) || npolys <= 0) {
        return NAV_NO_PATH | extra;
    }

    out_path->world_id = q->world->id;
    out_path->count = (uint16_t)npolys;
    out_path->requested_target = to->pos;
    out_path->closed_gates = dt_filter.getExcludeFlags();
    for (int i = 0; i < npolys; ++i) {
        out_path->polys[i] = (uint32_t)polys[i];
    }

    const bool reached_goal_poly = (polys[npolys - 1] == (dtPolyRef)to->ref.poly);
    const bool det_partial = dtStatusDetail(st, DT_PARTIAL_RESULT);
    out_path->truncated = buf_small && !reached_goal_poly;
    out_path->partial = (!reached_goal_poly && !out_path->truncated) || det_partial;

    if (reached_goal_poly && !det_partial) {
        out_path->reached_target = to->pos;
        return NAV_OK | extra;
    }

    float boundary[3] = {ep[0], ep[1], ep[2]};
    if (dtStatusSucceed(q->query->closestPointOnPolyBoundary(polys[npolys - 1], ep, boundary))) {
        nav_loc_t end_loc;
        end_loc.pos.x = boundary[0];
        end_loc.pos.y = boundary[1];
        end_loc.pos.z = boundary[2];
        end_loc.ref.world_id = q->world->id;
        end_loc.ref.poly = (uint32_t)polys[npolys - 1];
        (void)nav_sample_height(q, &end_loc);
        out_path->reached_target = end_loc.pos;
    } else {
        out_path->reached_target = from->pos;
    }

    if (out_path->truncated) {
        return NAV_OK | extra;
    }

    /* Distinguish a path blocked specifically by a closed gate from an ordinary partial path. */
    if (dt_filter.getExcludeFlags() != 0u) {
        dtQueryFilter open_filter = dt_filter;
        open_filter.setExcludeFlags(0u);
        dtPolyRef probe[NAV_PATH_MAX];
        int nprobe = 0;
        const dtStatus pst = q->query->findPath(
            (dtPolyRef)from->ref.poly, (dtPolyRef)to->ref.poly, sp, ep, &open_filter,
            probe, &nprobe, NAV_PATH_MAX);
        if (dtStatusSucceed(pst) && nprobe > 0 &&
            (probe[nprobe - 1] == (dtPolyRef)to->ref.poly || dtStatusDetail(pst, DT_BUFFER_TOO_SMALL))) {
            return NAV_BLOCKED_BY_GATE | extra;
        }
    }
    return NAV_PARTIAL | extra;
}

nav_status_t nav_find_corners(nav_query_t *q, const nav_loc_t *from, const nav_path_t *path,
                              nav_vec3_t *out_corners, uint32_t capacity, uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = 0u;
    }
    if (!valid_loc(q, from) || path == NULL || out_count == NULL ||
        (capacity > 0u && out_corners == NULL) ||
        path->world_id != q->world->id || path->count == 0u || path->count > NAV_PATH_MAX) {
        return NAV_INVALID_INPUT;
    }

    const float sp[3] = {from->pos.x, from->pos.y, from->pos.z};
    const float ep[3] = {path->reached_target.x, path->reached_target.y, path->reached_target.z};

    enum { MAX_STRAIGHT = 64 };
    float straight[MAX_STRAIGHT * 3];
    unsigned char flags[MAX_STRAIGHT];
    dtPolyRef refs[MAX_STRAIGHT];
    int nstraight = 0;

    const dtStatus st = q->query->findStraightPath(
        sp, ep, (const dtPolyRef *)path->polys, (int)path->count,
        straight, flags, refs, &nstraight, MAX_STRAIGHT, DT_STRAIGHTPATH_AREA_CROSSINGS);
    if (dtStatusFailed(st)) {
        return NAV_INVALID_INPUT;
    }

    nav_status_t res = NAV_OK;
    if (dtStatusDetail(st, DT_BUFFER_TOO_SMALL)) {
        res |= NAV_BUFFER_TOO_SMALL;
    }

    const float min_dist_sq = 0.01F * 0.01F;
    uint32_t written = 0u;
    for (int i = 0; i < nstraight; ++i) {
        const float cx = straight[i * 3 + 0];
        const float cy = straight[i * 3 + 1];
        const float cz = straight[i * 3 + 2];
        const float dx = cx - from->pos.x;
        const float dy = cy - from->pos.y;
        const float dz = cz - from->pos.z;
        if (written == 0u && (dx * dx + dy * dy + dz * dz) < min_dist_sq) {
            continue;
        }
        if (written >= capacity) {
            res |= NAV_BUFFER_TOO_SMALL;
            break;
        }
        out_corners[written].x = cx;
        out_corners[written].y = cy;
        out_corners[written].z = cz;
        ++written;
    }

    *out_count = written;
    return res;
}

nav_status_t nav_raycast(nav_query_t *q, const nav_loc_t *from, nav_vec3_t to,
                         const nav_filter_t *filter, nav_ray_hit_t *out_hit) {
    if (out_hit != NULL) {
        memset(out_hit, 0, sizeof(*out_hit));
    }
    if (!valid_loc(q, from) || !nav_finite3(to.x, to.y, to.z) || out_hit == NULL) {
        return NAV_INVALID_INPUT;
    }

    const float sp[3] = {from->pos.x, from->pos.y, from->pos.z};
    const float ep[3] = {to.x, to.y, to.z};
    const dtQueryFilter dt_filter = make_dt_filter(filter);

    dtRaycastHit hit;
    memset(&hit, 0, sizeof(hit));
    dtPolyRef visited[NAV_PATH_MAX];
    hit.path = visited;
    hit.maxPath = NAV_PATH_MAX;

    const dtStatus st = q->query->raycast((dtPolyRef)from->ref.poly, sp, ep, &dt_filter, 0u, &hit);
    if (dtStatusFailed(st)) {
        return NAV_INVALID_INPUT;
    }

    nav_status_t res = NAV_OK;
    if (dtStatusDetail(st, DT_BUFFER_TOO_SMALL)) {
        res |= NAV_BUFFER_TOO_SMALL;
    }
    out_hit->hit = (hit.t < 1.0F);
    out_hit->t = out_hit->hit ? hit.t : 1.0F;
    out_hit->normal.x = hit.hitNormal[0];
    out_hit->normal.y = hit.hitNormal[1];
    out_hit->normal.z = hit.hitNormal[2];
    out_hit->last_poly.world_id = q->world->id;
    out_hit->last_poly.poly = (hit.pathCount > 0) ? (uint32_t)visited[hit.pathCount - 1] : from->ref.poly;
    return res;
}

uint32_t nav_debug_tile_count(const nav_world_t *world) {
    return world != NULL ? world->tile_count : 0u;
}

uint32_t nav_debug_tile_poly_count(const nav_world_t *world, uint32_t tile_index) {
    if (world == NULL || world->mesh == NULL || tile_index >= world->tile_count) {
        return 0u;
    }
    const dtMeshTile *tile = world->mesh->getTileByRef(world->tile_refs[tile_index]);
    if (tile == NULL || tile->header == NULL) {
        return 0u;
    }
    return (uint32_t)tile->header->polyCount;
}

uint32_t nav_debug_read_poly(const nav_world_t *world, uint32_t tile_index, uint32_t poly_index,
                             nav_vec3_t *out_verts, uint32_t max_verts, uint16_t *out_flags) {
    if (out_flags != NULL) {
        *out_flags = 0u;
    }
    if (world == NULL || world->mesh == NULL || tile_index >= world->tile_count) {
        return 0u;
    }
    const dtMeshTile *tile = world->mesh->getTileByRef(world->tile_refs[tile_index]);
    if (tile == NULL || tile->header == NULL || (int)poly_index >= tile->header->polyCount) {
        return 0u;
    }
    const dtPoly *poly = &tile->polys[poly_index];
    if (out_flags != NULL) {
        *out_flags = poly->flags;
    }
    const uint32_t count = (uint32_t)poly->vertCount;
    const uint32_t n = (out_verts != NULL && max_verts < count) ? max_verts : count;
    if (out_verts != NULL) {
        for (uint32_t i = 0u; i < n; ++i) {
            const float *v = &tile->verts[poly->verts[i] * 3];
            out_verts[i].x = v[0];
            out_verts[i].y = v[1];
            out_verts[i].z = v[2];
        }
    }
    return count;
}

} /* extern "C" */
