#include "navigation/nav.h"
#include "navigation/nav_bake.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

typedef struct {
    float *verts;
    uint32_t vcount, vcap;
    uint32_t *tris;
    uint32_t tcount, tcap;
} MeshBuf;

static void mesh_free(MeshBuf *m) {
    free(m->verts);
    free(m->tris);
    memset(m, 0, sizeof(*m));
}

static uint32_t mesh_add_vert(MeshBuf *m, float x, float y, float z) {
    if (m->vcount >= m->vcap) {
        m->vcap = m->vcap ? m->vcap * 2u : 256u;
        m->verts = (float *)realloc(m->verts, (size_t)m->vcap * 3u * sizeof(float));
        CHECK(m->verts != NULL);
    }
    const uint32_t idx = m->vcount++;
    m->verts[idx * 3u + 0u] = x;
    m->verts[idx * 3u + 1u] = y;
    m->verts[idx * 3u + 2u] = z;
    return idx;
}

static void mesh_add_tri(MeshBuf *m, uint32_t a, uint32_t b, uint32_t c) {
    if (m->tcount >= m->tcap) {
        m->tcap = m->tcap ? m->tcap * 2u : 256u;
        m->tris = (uint32_t *)realloc(m->tris, (size_t)m->tcap * 3u * sizeof(uint32_t));
        CHECK(m->tris != NULL);
    }
    const uint32_t idx = m->tcount++;
    m->tris[idx * 3u + 0u] = a;
    m->tris[idx * 3u + 1u] = b;
    m->tris[idx * 3u + 2u] = c;
}

/* Adds a top-facing CCW quad in Y-up coordinates (normal +Y). */
static void mesh_add_quad_up(MeshBuf *m,
                             float x0, float y0, float z0,
                             float x1, float y1, float z1,
                             float x2, float y2, float z2,
                             float x3, float y3, float z3) {
    const uint32_t i0 = mesh_add_vert(m, x0, y0, z0);
    const uint32_t i1 = mesh_add_vert(m, x1, y1, z1);
    const uint32_t i2 = mesh_add_vert(m, x2, y2, z2);
    const uint32_t i3 = mesh_add_vert(m, x3, y3, z3);
    mesh_add_tri(m, i0, i1, i2);
    mesh_add_tri(m, i0, i2, i3);
}

static void mesh_add_floor(MeshBuf *m, float minx, float maxx, float minz, float maxz, float y) {
    mesh_add_quad_up(m, minx, y, maxz, maxx, y, maxz, maxx, y, minz, minx, y, minz);
}

/* Adds a solid box oriented by yaw around Y (center cx, cz; base y0 to y1; half-extents hx, hz). */
static void mesh_add_obox(MeshBuf *m, float cx, float cz, float y0, float y1, float hx, float hz, float yaw) {
    const float c = cosf(yaw), s = sinf(yaw);
    const float lx[4] = {-hx, hx, hx, -hx};
    const float lz[4] = {hz, hz, -hz, -hz};
    uint32_t bot[4], top[4];
    for (int i = 0; i < 4; ++i) {
        const float wx = cx + lx[i] * c - lz[i] * s;
        const float wz = cz + lx[i] * s + lz[i] * c;
        bot[i] = mesh_add_vert(m, wx, y0, wz);
        top[i] = mesh_add_vert(m, wx, y1, wz);
    }
    /* Top face (+Y) */
    mesh_add_tri(m, top[0], top[1], top[2]);
    mesh_add_tri(m, top[0], top[2], top[3]);
    /* Four outward side walls */
    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) % 4;
        mesh_add_tri(m, bot[i], bot[j], top[j]);
        mesh_add_tri(m, bot[i], top[j], top[i]);
    }
}

static void test_angled_wall_and_island_pruning(void) {
    MeshBuf m = {0};
    mesh_add_floor(&m, -8.0F, 8.0F, -8.0F, 8.0F, 0.0F);
    /* 37-degree rotated wall block in the center + high unreachable roof box. */
    const float angle = 37.0F * 3.14159265F / 180.0F;
    mesh_add_obox(&m, 0.0F, 0.0F, 0.0F, 2.5F, 2.2F, 0.45F, angle);
    mesh_add_obox(&m, 5.0F, 5.0F, 0.0F, 2.6F, 1.4F, 1.4F, 0.0F);

    const nav_bake_config_t cfg = nav_bake_config_default();
    const nav_vec3_t seed = {-5.0F, 0.0F, 0.0F};
    nav_bake_input_t in = {
        .verts = m.verts, .vert_count = m.vcount,
        .tris = m.tris, .tri_count = m.tcount,
        .seeds = &seed, .seed_count = 1u,
        .source_hash = 0x12345678u
    };

    uint8_t *blob = NULL;
    uint32_t size = 0u;
    char err[256];
    CHECK(nav_bake(&cfg, &in, &blob, &size, err, sizeof(err)) == NAV_OK);

    nav_status_t st = 0u;
    nav_world_t *w = nav_world_create(blob, size, &st);
    CHECK(w != NULL && st == NAV_OK);
    CHECK(nav_world_source_hash(w) == 0x12345678u);

    nav_query_t *q = nav_query_create(w, 512u, &st);
    CHECK(q != NULL && st == NAV_OK);

    const nav_filter_t f = nav_filter_for_gates(0u);

    /* Unreachable roof at (5, 2.6, 5) must be pruned away permanently. */
    nav_loc_t roof = {0};
    CHECK(nav_locate(q, (nav_vec3_t){5.0F, 2.6F, 5.0F}, (nav_vec3_t){0.6F, 0.6F, 0.6F}, &f, &roof) == NAV_NOT_FOUND);

    /* Path around the 37-degree angled wall must succeed and find smooth corners. */
    nav_loc_t start = {0}, goal = {0};
    CHECK(nav_locate(q, (nav_vec3_t){-2.0F, 0.0F, 2.0F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, &f, &start) == NAV_OK);
    CHECK(nav_locate(q, (nav_vec3_t){2.0F, 0.0F, -2.0F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, &f, &goal) == NAV_OK);

    nav_path_t path;
    CHECK(nav_find_path(q, &start, &goal, &f, &path) == NAV_OK);
    CHECK(path.count >= 2u && !path.partial && !path.truncated);

    nav_vec3_t corners[16];
    uint32_t ncorners = 0u;
    CHECK(nav_find_corners(q, &start, &path, corners, 16u, &ncorners) == NAV_OK);
    CHECK(ncorners >= 2u);

    /* Small corner capacity reports NAV_BUFFER_TOO_SMALL honestly. */
    nav_vec3_t one_corner[1];
    uint32_t one_n = 0u;
    const nav_status_t cst = nav_find_corners(q, &start, &path, one_corner, 1u, &one_n);
    CHECK((cst & NAV_OK) != 0u && (cst & NAV_BUFFER_TOO_SMALL) != 0u && one_n == 1u);

    /* Walk directly into the 37-degree wall: hero must slide laterally along the wall instead of freezing. */
    nav_loc_t walker = start;
    for (int step = 0; step < 30; ++step) {
        nav_vec3_t next = {walker.pos.x + 0.12F, walker.pos.y, walker.pos.z - 0.12F};
        CHECK((nav_move_surface(q, &walker, next, &f, &path) & NAV_OK) != 0u);
    }
    const float moved = hypotf(walker.pos.x - start.pos.x, walker.pos.z - start.pos.z);
    CHECK(moved > 1.2F);

    /* Verify raycast reports wall hit on the blocked segment. */
    nav_ray_hit_t hit;
    CHECK(nav_raycast(q, &start, goal.pos, &f, &hit) == NAV_OK);
    CHECK(hit.hit && hit.t > 0.0F && hit.t < 1.0F);

    nav_query_destroy(q);
    nav_world_destroy(w);
    nav_bake_free(blob);
    mesh_free(&m);
}

static void test_multifloor_bridge_over_underpass(void) {
    MeshBuf m = {0};
    /* Lower corridor floor at y = 0 spanning x in [-6, 6], z in [-6, 8]. */
    mesh_add_floor(&m, -6.0F, 6.0F, -6.0F, 8.0F, 0.0F);
    /* Upper bridge at y = 2.6 spanning x in [-2, 2], z in [-3, 3], directly over the underpass! */
    mesh_add_floor(&m, -2.0F, 2.0F, -3.0F, 3.0F, 2.6F);
    /* Gentle ramp on the +Z side landing inside the floor at z = 6.0 (slope ~41 deg < 45 deg). */
    mesh_add_quad_up(&m,
                     -2.0F, 0.0F, 6.0F,
                      2.0F, 0.0F, 6.0F,
                      2.0F, 2.6F, 3.0F,
                     -2.0F, 2.6F, 3.0F);

    nav_bake_config_t cfg = nav_bake_config_default();
    cfg.tile_size = 6.0F;
    const nav_vec3_t seed = {-4.0F, 0.0F, 0.0F};
    nav_bake_input_t in = {
        .verts = m.verts, .vert_count = m.vcount,
        .tris = m.tris, .tri_count = m.tcount,
        .seeds = &seed, .seed_count = 1u
    };

    uint8_t *blob = NULL;
    uint32_t size = 0u;
    char err[256];
    CHECK(nav_bake(&cfg, &in, &blob, &size, err, sizeof(err)) == NAV_OK);

    nav_world_t *w = nav_world_create(blob, size, NULL);
    nav_query_t *q = nav_query_create(w, 1024u, NULL);
    CHECK(w != NULL && q != NULL);

    const nav_filter_t f = nav_filter_for_gates(0u);

    /* Same XZ (0, 0), two distinct heights: y = 0 underpass vs y = 2.6 bridge. */
    nav_loc_t under = {0}, over = {0};
    CHECK(nav_locate(q, (nav_vec3_t){0.0F, 0.0F, 0.0F}, (nav_vec3_t){0.5F, 0.6F, 0.5F}, &f, &under) == NAV_OK);
    CHECK(nav_locate(q, (nav_vec3_t){0.0F, 2.6F, 0.0F}, (nav_vec3_t){0.5F, 0.6F, 0.5F}, &f, &over) == NAV_OK);
    CHECK(under.ref.poly != over.ref.poly);
    CHECK(fabsf(under.pos.y - 0.0F) < 0.25F);
    CHECK(fabsf(over.pos.y - 2.6F) < 0.25F);

    /* Walking straight underneath the bridge from x = -4 to x = +4 must stay on the lower floor! */
    nav_loc_t walker = {0};
    CHECK(nav_locate(q, (nav_vec3_t){-4.0F, 0.0F, 0.0F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, &f, &walker) == NAV_OK);
    for (int i = 0; i < 40; ++i) {
        nav_vec3_t step = {walker.pos.x + 0.20F, walker.pos.y, 0.0F};
        CHECK((nav_move_surface(q, &walker, step, &f, NULL) & NAV_OK) != 0u);
        CHECK(walker.pos.y < 0.5F);
    }
    CHECK(walker.pos.x > 3.0F);

    /* Path from underpass to bridge top must climb the ramp cleanly. */
    nav_path_t path;
    CHECK(nav_find_path(q, &under, &over, &f, &path) == NAV_OK);
    CHECK(!path.partial && path.count >= 3u);

    nav_query_destroy(q);
    nav_world_destroy(w);
    nav_bake_free(blob);
    mesh_free(&m);
}

static void test_tile_seam_and_adjacent_gates(void) {
    MeshBuf m = {0};
    /* Floor spanning x in [-6, 6], z in [-6, 6]. With tile_size = 4.0, seams sit at x = -2 and x = +2. */
    mesh_add_floor(&m, -6.0F, 6.0F, -6.0F, 6.0F, 0.0F);

    /* Dividing wall along x = -2 (right on the tile seam!) with TWO adjacent 1.8m doorways:
       Door 0 centered at z = -2.2, Door 1 centered at z = +2.2. */
    mesh_add_obox(&m, -2.0F, -4.6F, 0.0F, 2.5F, 0.35F, 1.5F, 0.0F); /* bottom wall segment [-6.1..-3.1] */
    mesh_add_obox(&m, -2.0F,  0.0F, 0.0F, 2.5F, 0.35F, 1.3F, 0.0F); /* middle pillar [-1.3..+1.3] */
    mesh_add_obox(&m, -2.0F,  4.6F, 0.0F, 2.5F, 0.35F, 1.5F, 0.0F); /* top wall segment [+3.1..+6.1] */

    nav_bake_gate_t gates[2];
    memset(gates, 0, sizeof(gates));
    /* Gate 0 spans the seam x in [-2.6, -1.4], z in [-3.2, -1.2] */
    gates[0].gate_id = 0u;
    gates[0].vert_count = 4u;
    gates[0].verts_xz[0][0] = -2.6F; gates[0].verts_xz[0][1] = -3.2F;
    gates[0].verts_xz[1][0] = -1.4F; gates[0].verts_xz[1][1] = -3.2F;
    gates[0].verts_xz[2][0] = -1.4F; gates[0].verts_xz[2][1] = -1.2F;
    gates[0].verts_xz[3][0] = -2.6F; gates[0].verts_xz[3][1] = -1.2F;
    gates[0].min_y = -0.5F; gates[0].max_y = 2.0F;

    /* Gate 1 spans the seam x in [-2.6, -1.4], z in [+1.2, +3.2] */
    gates[1].gate_id = 1u;
    gates[1].vert_count = 4u;
    gates[1].verts_xz[0][0] = -2.6F; gates[1].verts_xz[0][1] = 1.2F;
    gates[1].verts_xz[1][0] = -1.4F; gates[1].verts_xz[1][1] = 1.2F;
    gates[1].verts_xz[2][0] = -1.4F; gates[1].verts_xz[2][1] = 3.2F;
    gates[1].verts_xz[3][0] = -2.6F; gates[1].verts_xz[3][1] = 3.2F;
    gates[1].min_y = -0.5F; gates[1].max_y = 2.0F;

    nav_bake_config_t cfg = nav_bake_config_default();
    cfg.tile_size = 4.0F;
    const nav_vec3_t seed = {-4.5F, 0.0F, 0.0F};
    nav_bake_input_t in = {
        .verts = m.verts, .vert_count = m.vcount,
        .tris = m.tris, .tri_count = m.tcount,
        .gates = gates, .gate_count = 2u,
        .seeds = &seed, .seed_count = 1u
    };

    uint8_t *blob = NULL;
    uint32_t size = 0u;
    char err[256];
    CHECK(nav_bake(&cfg, &in, &blob, &size, err, sizeof(err)) == NAV_OK);

    nav_world_t *w = nav_world_create(blob, size, NULL);
    CHECK(w != NULL);
    CHECK(nav_debug_tile_count(w) >= 4u);

    nav_query_t *q = nav_query_create(w, 1024u, NULL);
    CHECK(q != NULL);

    const nav_filter_t all_open = nav_filter_for_gates(0u);
    const nav_filter_t gate0_closed = nav_filter_for_gates(NAV_GATE_BIT(0u));
    const nav_filter_t both_closed = nav_filter_for_gates((uint16_t)(NAV_GATE_BIT(0u) | NAV_GATE_BIT(1u)));

    nav_loc_t left = {0}, right = {0};
    CHECK(nav_locate(q, (nav_vec3_t){-4.5F, 0.0F, -2.2F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, &all_open, &left) == NAV_OK);
    CHECK(nav_locate(q, (nav_vec3_t){ 2.5F, 0.0F, -2.2F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, &all_open, &right) == NAV_OK);

    /* 1. Both open -> direct path straight through Gate 0 across the tile seam. */
    nav_path_t p_open;
    CHECK(nav_find_path(q, &left, &right, &all_open, &p_open) == NAV_OK);
    nav_vec3_t corners[32];
    uint32_t nc = 0u;
    CHECK(nav_find_corners(q, &left, &p_open, corners, 32u, &nc) == NAV_OK);
    CHECK(nc >= 1u);

    /* Walk across the tile seam via nav_move_surface + corridor splice. */
    nav_loc_t mover = left;
    for (int step = 0; step < 50; ++step) {
        nav_vec3_t step_to = {mover.pos.x + 0.16F, mover.pos.y, -2.2F};
        CHECK((nav_move_surface(q, &mover, step_to, &all_open, &p_open) & NAV_OK) != 0u);
    }
    CHECK(mover.pos.x > 1.0F);

    /* 2. Close Gate 0 only -> must detour cleanly through Gate 1 (positive Z)! */
    nav_path_t p_detour;
    CHECK(nav_find_path(q, &left, &right, &gate0_closed, &p_detour) == NAV_OK);
    CHECK(!p_detour.partial);
    CHECK(nav_find_corners(q, &left, &p_detour, corners, 32u, &nc) == NAV_OK);
    bool passed_gate1 = false;
    for (uint32_t i = 0u; i < nc; ++i) {
        if (corners[i].z > 0.8F) { passed_gate1 = true; }
    }
    CHECK(passed_gate1);

    /* 3. Close both gates -> must report NAV_BLOCKED_BY_GATE (not silent NAV_OK). */
    nav_path_t p_blocked;
    const nav_status_t bst = nav_find_path(q, &left, &right, &both_closed, &p_blocked);
    CHECK((bst & NAV_BLOCKED_BY_GATE) != 0u && p_blocked.partial);
    CHECK(p_blocked.reached_target.x < -1.2F);

    /* 4. Actor standing ON Gate 0 when it closes can still step out onto open ground,
          while an actor outside cannot step into closed Gate 0. */
    nav_loc_t on_gate = {0};
    CHECK(nav_locate(q, (nav_vec3_t){-2.0F, 0.0F, -2.2F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, &all_open, &on_gate) == NAV_OK);
    nav_loc_t escaped = on_gate;
    for (int step = 0; step < 15; ++step) {
        CHECK((nav_move_surface(q, &escaped, (nav_vec3_t){escaped.pos.x - 0.15F, 0.0F, -2.2F}, &gate0_closed, NULL) & NAV_OK) != 0u);
    }
    CHECK(escaped.pos.x < -3.0F);

    nav_loc_t outside = left;
    for (int step = 0; step < 30; ++step) {
        CHECK((nav_move_surface(q, &outside, (nav_vec3_t){outside.pos.x + 0.20F, 0.0F, -2.2F}, &gate0_closed, NULL) & NAV_OK) != 0u);
    }
    CHECK(outside.pos.x < -1.8F);

    /* 5. Two simultaneous worlds reject cross-world handles. */
    nav_world_t *w2 = nav_world_create(blob, size, NULL);
    nav_query_t *q2 = nav_query_create(w2, 512u, NULL);
    CHECK(w2 != NULL && q2 != NULL && nav_world_id(w2) != nav_world_id(w));
    nav_path_t bad_path;
    CHECK(nav_find_path(q2, &left, &right, &all_open, &bad_path) == NAV_INVALID_INPUT);

    /* 6. Tiny node pool reports NAV_OUT_OF_NODES explicitly. */
    nav_query_t *tiny_q = nav_query_create(w, 4u, NULL);
    CHECK(tiny_q != NULL);
    nav_path_t tiny_path;
    const nav_status_t tst = nav_find_path(tiny_q, &left, &right, &gate0_closed, &tiny_path);
    CHECK((tst & NAV_OUT_OF_NODES) != 0u);

    /* 7. Corrupted blob bytes (bad CRC AND valid CRC with corrupted dtMeshHeader) are rejected safely. */
    uint8_t *corrupt = (uint8_t *)malloc(size);
    CHECK(corrupt != NULL);
    memcpy(corrupt, blob, size);
    corrupt[size - 17u] ^= 0xFFu;
    nav_status_t cst = 0u;
    CHECK(nav_world_create(corrupt, size, &cst) == NULL && cst == NAV_CORRUPT_BLOB);
    CHECK(nav_world_create(blob, 16u, &cst) == NULL && cst == NAV_CORRUPT_BLOB);

    /* Corrupt dtMeshHeader.polyCount inside first tile AND recompute outer CRC32 to exercise payload validator. */
    memcpy(corrupt, blob, size);
    uint32_t tile_dir_off = 0u, first_tile_off = 0u;
    memcpy(&tile_dir_off, corrupt + 100u, 4u); /* offset of tile_dir_offset in nav_blob_header_t */
    if (tile_dir_off >= 116u && tile_dir_off + 4u <= size) {
        memcpy(&first_tile_off, corrupt + tile_dir_off, 4u);
        if (first_tile_off + 28u <= size) {
            int32_t bogus_polys = 999999;
            memcpy(corrupt + first_tile_off + 24u, &bogus_polys, 4u);
            uint32_t crc = 0xFFFFFFFFu;
            for (uint32_t i = 116u; i < size; ++i) {
                crc ^= (uint32_t)corrupt[i];
                for (int b = 0; b < 8; ++b) {
                    const uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
                    crc = (crc >> 1) ^ (0xEDB88320u & mask);
                }
            }
            crc = ~crc;
            memcpy(corrupt + 16u, &crc, 4u);
            CHECK(nav_world_create(corrupt, size, &cst) == NULL && cst == NAV_CORRUPT_BLOB);
        }
    }
    free(corrupt);

    /* 8. Overlapping gates fail bake explicitly. */
    nav_bake_gate_t bad_gates[2] = {gates[0], gates[0]};
    bad_gates[1].gate_id = 1u;
    in.gates = bad_gates;
    uint8_t *bad_blob = NULL;
    uint32_t bad_size = 0u;
    CHECK(nav_bake(&cfg, &in, &bad_blob, &bad_size, err, sizeof(err)) == NAV_INVALID_INPUT);
    CHECK(bad_blob == NULL && err[0] != '\0');

    /* 9. Debug polygon reader works O(1) by (tile, poly). */
    uint32_t total_debug_polys = 0u;
    for (uint32_t t = 0u; t < nav_debug_tile_count(w); ++t) {
        const uint32_t np = nav_debug_tile_poly_count(w, t);
        for (uint32_t p = 0u; p < np; ++p) {
            nav_vec3_t verts[6];
            uint16_t flags = 0u;
            const uint32_t nv = nav_debug_read_poly(w, t, p, verts, 6u, &flags);
            CHECK(nv >= 3u && nv <= 6u);
            ++total_debug_polys;
        }
    }
    CHECK(total_debug_polys > 0u);

    nav_query_destroy(tiny_q);
    nav_query_destroy(q2);
    nav_world_destroy(w2);
    nav_query_destroy(q);
    nav_world_destroy(w);
    nav_bake_free(blob);
    mesh_free(&m);
}

int main(void) {
    test_angled_wall_and_island_pruning();
    test_multifloor_bridge_over_underpass();
    test_tile_seam_and_adjacent_gates();
    printf("navigation_core: all tests passed\n");
    return 0;
}
