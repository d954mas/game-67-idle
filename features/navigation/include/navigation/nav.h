#ifndef NT_NAVIGATION_NAV_H
#define NT_NAVIGATION_NAV_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nav_world nav_world_t;
typedef struct nav_query nav_query_t;

typedef struct {
    float x;
    float y;
    float z;
} nav_vec3_t;

typedef struct {
    uint32_t world_id; /* 0 = invalid; prevents mixing handles across worlds */
    uint32_t poly;     /* opaque polygon handle; do not persist in saves */
} nav_poly_t;

typedef struct {
    nav_vec3_t pos;
    nav_poly_t ref;
} nav_loc_t;

enum {
    NAV_FLAG_GROUND = 1u << 0,
    NAV_MAX_GATES   = 15
};

#define NAV_GATE_BIT(gate_id) ((uint16_t)(1u << (1u + (uint32_t)(gate_id))))

typedef struct {
    uint16_t include_flags; /* defaults to NAV_FLAG_GROUND */
    uint16_t exclude_flags; /* bitmask of closed gates for the calling scene */
} nav_filter_t;

typedef uint32_t nav_status_t;

enum {
    NAV_OK               = 1u << 0,
    NAV_PARTIAL          = 1u << 1, /* path stops at the nearest reachable polygon */
    NAV_BLOCKED_BY_GATE  = 1u << 2, /* goal is reachable only if a gate in exclude_flags opens */
    NAV_NO_PATH          = 1u << 3, /* start or goal cannot produce any corridor */
    NAV_NOT_FOUND        = 1u << 4, /* no valid polygon within the requested half_extents */
    NAV_INVALID_INPUT    = 1u << 5, /* NULL, NaN, out-of-range, or mismatched world_id */
    NAV_BUFFER_TOO_SMALL = 1u << 6, /* output array was truncated */
    NAV_OUT_OF_NODES     = 1u << 7, /* A* node pool exhausted */
    NAV_STALE            = 1u << 8, /* corridor no longer connects to current polygon */
    NAV_CORRUPT_BLOB     = 1u << 9, /* failed header, CRC32, or tile payload validation */
    NAV_OUT_OF_MEMORY    = 1u << 10
};

enum { NAV_PATH_MAX = 128 };

/* Pointer-free POD corridor so callers can memcpy actor state for deterministic previews. */
typedef struct {
    uint32_t world_id;
    uint32_t polys[NAV_PATH_MAX];
    nav_vec3_t requested_target;
    nav_vec3_t reached_target;
    uint16_t closed_gates;
    uint16_t count;
    bool partial;
    bool truncated;
} nav_path_t;

typedef struct {
    float t;
    nav_vec3_t normal;
    nav_poly_t last_poly;
    bool hit;
} nav_ray_hit_t;

nav_filter_t nav_filter_for_gates(uint16_t closed_gates);

/* Immutable navigation world built from validated .nav bytes (makes its own tile copies). */
nav_world_t *nav_world_create(const void *blob, uint32_t size, nav_status_t *out_status);
void nav_world_destroy(nav_world_t *world);
uint32_t nav_world_id(const nav_world_t *world);
uint32_t nav_world_source_hash(const nav_world_t *world);

/* Reusable query context with preallocated A* node pool (zero allocations per movement tick). */
nav_query_t *nav_query_create(const nav_world_t *world, uint32_t max_nodes, nav_status_t *out_status);
void nav_query_destroy(nav_query_t *query);

/* Finds nearest walkable polygon and verifies the returned point lies inside half_extents. */
nav_status_t nav_locate(nav_query_t *q, nav_vec3_t point, nav_vec3_t half_extents,
                        const nav_filter_t *filter, nav_loc_t *out_loc);

nav_status_t nav_sample_height(nav_query_t *q, nav_loc_t *loc);

/* Slides along connected walkable polygons, updates Y height, and maintains an optional corridor. */
nav_status_t nav_move_surface(nav_query_t *q, nav_loc_t *loc, nav_vec3_t target,
                              const nav_filter_t *filter, nav_path_t *path);

nav_status_t nav_find_path(nav_query_t *q, const nav_loc_t *from, const nav_loc_t *to,
                           const nav_filter_t *filter, nav_path_t *out_path);

/* Funnel string-pulling from from->pos (omits start and corners closer than 1 cm). */
nav_status_t nav_find_corners(nav_query_t *q, const nav_loc_t *from, const nav_path_t *path,
                              nav_vec3_t *out_corners, uint32_t capacity, uint32_t *out_count);

/* Walkability-only segment test on the navmesh surface (not line-of-sight). */
nav_status_t nav_raycast(nav_query_t *q, const nav_loc_t *from, nav_vec3_t to,
                         const nav_filter_t *filter, nav_ray_hit_t *out_hit);

/* O(1) diagnostic access to baked polygons by (tile, poly) index. */
uint32_t nav_debug_tile_count(const nav_world_t *world);
uint32_t nav_debug_tile_poly_count(const nav_world_t *world, uint32_t tile_index);
uint32_t nav_debug_read_poly(const nav_world_t *world, uint32_t tile_index, uint32_t poly_index,
                             nav_vec3_t *out_verts, uint32_t max_verts, uint16_t *out_flags);

#ifdef __cplusplus
}
#endif

#endif
