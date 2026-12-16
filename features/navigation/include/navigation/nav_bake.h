#ifndef NT_NAVIGATION_NAV_BAKE_H
#define NT_NAVIGATION_NAV_BAKE_H

#include "navigation/nav.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float agent_radius;             /* meters, e.g. 0.32 */
    float agent_height;             /* meters, e.g. 1.80 */
    float agent_max_climb;          /* meters, e.g. 0.35 */
    float agent_max_slope_deg;      /* degrees, e.g. 45.0 */
    float cell_size;                /* XZ voxel size; pick so agent_radius / cell_size is exact */
    float cell_height;              /* Y voxel height, e.g. 0.04 */
    float tile_size;                /* world meters per tile (rounded to integer cells) */
    float max_edge_len;             /* meters, limits giant polygons that skew A* */
    float max_simplification_error; /* voxel units, e.g. 0.8 */
    float detail_sample_dist;       /* meters, e.g. 2.0 */
    float detail_sample_max_error;  /* meters, e.g. 0.25 */
    uint32_t min_region_area;       /* cells^2 */
    uint32_t merge_region_area;     /* cells^2 */
} nav_bake_config_t;

typedef struct {
    uint32_t gate_id;      /* unique in [0, NAV_MAX_GATES - 1] */
    float verts_xz[8][2];  /* convex 2D footprint in XZ */
    uint32_t vert_count;   /* 3..8 */
    float min_y;
    float max_y;
} nav_bake_gate_t;

typedef struct {
    const float *verts;           /* packed [x, y, z] * vert_count */
    uint32_t vert_count;
    const uint32_t *tris;         /* packed [i0, i1, i2] * tri_count (CCW Y-up) */
    uint32_t tri_count;
    const nav_bake_gate_t *gates;
    uint32_t gate_count;
    const nav_vec3_t *seeds;      /* reachable spawn anchors for island pruning */
    uint32_t seed_count;
    uint32_t source_hash;
} nav_bake_input_t;

nav_bake_config_t nav_bake_config_default(void);

/* Bakes a versioned, CRC-checked tiled .nav blob on the host. Free *out_blob with nav_bake_free. */
nav_status_t nav_bake(const nav_bake_config_t *cfg, const nav_bake_input_t *in,
                      uint8_t **out_blob, uint32_t *out_size,
                      char *err_buf, uint32_t err_cap);

void nav_bake_free(void *ptr);

#ifdef __cplusplus
}
#endif

#endif
