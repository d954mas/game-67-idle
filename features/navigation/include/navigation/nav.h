#ifndef NT_NAVIGATION_NAV_H
#define NT_NAVIGATION_NAV_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nav nav_t;

typedef struct {
    float x;
    float y;
    float z;
} nav_vec3_t;

typedef struct {
    nav_vec3_t pos;
    uint32_t poly;   /* opaque polygon ref; never persist in saves */
    uint32_t nav_id; /* internal instance guard against cross-arena handles */
} nav_loc_t;

enum {
    NAV_MAX_GATES = 15,
    NAV_PATH_MAX  = 128
};

#define NAV_GATE_MASK(gate_id) ((uint16_t)(1u << (uint32_t)(gate_id)))

typedef enum {
    NAV_OK = 0,
    NAV_PARTIAL,
    NAV_TRUNCATED,
    NAV_NO_PATH,
    NAV_STALE
} nav_result_t;

/* Pointer-free POD corridor so callers can memcpy actor state for deterministic previews. */
typedef struct {
    uint32_t nav_id;
    uint32_t polys[NAV_PATH_MAX];
    nav_vec3_t target;     /* endpoint clamped to polys[count - 1] */
    uint16_t closed_gates; /* gate mask used when this corridor was planned */
    uint16_t count;
} nav_path_t;

typedef struct {
    float t;
    nav_vec3_t normal;
    uint32_t last_poly;
    bool hit;
    bool truncated;
} nav_ray_hit_t;

typedef void (*nav_debug_poly_fn)(const nav_vec3_t *verts, uint32_t count, uint16_t gate_mask, void *ctx);

/* Creates a single-threaded runtime nav instance from a trusted .nav blob (copies tiles). */
nav_t *nav_create(const void *blob, uint32_t size, uint32_t max_nodes);
void nav_destroy(nav_t *nav);

/* Finds nearest walkable polygon and confirms the returned point lies inside half_extents. */
bool nav_locate(nav_t *nav, nav_vec3_t point, nav_vec3_t half_extents,
                uint16_t closed_gates, nav_loc_t *out_loc);

/* Samples exact floor Y at loc->pos.xz; returns false if (x, z) is outside loc->poly. */
bool nav_sample_height(nav_t *nav, nav_loc_t *loc);

/* Returns the gate bitmask on loc.poly (0 for normal ground or invalid loc). */
uint16_t nav_poly_gates(const nav_t *nav, nav_loc_t loc);

/* Intersects a 3D ray (origin + t*dir, t >= 0) against walkable detail triangles. */
bool nav_pick_ray(nav_t *nav, nav_vec3_t origin, nav_vec3_t dir,
                  uint16_t closed_gates, nav_loc_t *out_loc);

/* Short-step surface slide (Detour 64-node local pool): returns true on valid step (including zero displacement);
   returns false only on invalid/stale loc or closed-gate start, leaving *loc untouched.
   If opt_path is provided and becomes desynced with loc or closed_gates, opt_path->count is cleared to 0. */
bool nav_move(nav_t *nav, nav_loc_t *loc, nav_vec3_t target,
              uint16_t closed_gates, nav_path_t *opt_path);

nav_result_t nav_find_path(nav_t *nav, nav_loc_t from, nav_loc_t to,
                           uint16_t closed_gates, nav_path_t *out_path);

/* Funnel string-pulling from from.pos (skips start and leading 2D corners < 1 cm). */
nav_result_t nav_find_corners(nav_t *nav, nav_loc_t from, const nav_path_t *path,
                              nav_vec3_t *out_corners, uint32_t capacity, uint32_t *out_count);

/* Walkability-only 2D surface raycast (ignores target.y; not line-of-sight). */
bool nav_raycast(nav_t *nav, nav_loc_t from, nav_vec3_t to,
                 uint16_t closed_gates, nav_ray_hit_t *out_hit);

void nav_debug_polys(const nav_t *nav, nav_debug_poly_fn cb, void *ctx);

#ifdef __cplusplus
}
#endif

#endif
