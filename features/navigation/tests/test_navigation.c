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
    mesh_add_tri(m, top[0], top[1], top[2]);
    mesh_add_tri(m, top[0], top[2], top[3]);
    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) % 4;
        mesh_add_tri(m, bot[i], bot[j], top[j]);
        mesh_add_tri(m, bot[i], top[j], top[i]);
    }
}

typedef struct {
    uint32_t poly_count;
    bool saw_high_roof;
} DebugCounts;

static void debug_cb(const nav_vec3_t *verts, uint32_t count, uint16_t gate_mask, void *ctx) {
    (void)gate_mask;
    DebugCounts *dc = (DebugCounts *)ctx;
    CHECK(count >= 3u && count <= 6u);
    ++dc->poly_count;
    for (uint32_t i = 0u; i < count; ++i) {
        if (verts[i].y > 2.0F) { dc->saw_high_roof = true; }
    }
}

static void test_angled_wall_and_island_pruning(void) {
    MeshBuf m = {0};
    mesh_add_floor(&m, -8.0F, 8.0F, -8.0F, 8.0F, 0.0F);
    const float angle = 37.0F * 3.14159265F / 180.0F;
    mesh_add_obox(&m, 0.0F, 0.0F, 0.0F, 2.5F, 2.6F, 0.45F, angle);
    mesh_add_obox(&m, 5.0F, 5.0F, 0.0F, 2.6F, 1.4F, 1.4F, 0.0F);

    const nav_bake_config_t cfg = nav_bake_config_default();
    const nav_vec3_t seed = {-5.0F, 0.0F, 0.0F};
    nav_bake_input_t in = {
        .verts = m.verts, .vert_count = m.vcount,
        .tris = m.tris, .tri_count = m.tcount,
        .seeds = &seed, .seed_count = 1u
    };

    uint8_t *blob = NULL;
    uint32_t size = 0u;
    char err[256];
    CHECK(nav_bake(&cfg, &in, &blob, &size, err, sizeof(err)));

    nav_t *nav = nav_create(blob, size, 512u);
    CHECK(nav != NULL);

    nav_loc_t roof = {0};
    CHECK(!nav_locate(nav, (nav_vec3_t){5.0F, 2.6F, 5.0F}, (nav_vec3_t){0.6F, 0.6F, 0.6F}, 0u, &roof));

    DebugCounts dc = {0};
    nav_debug_polys(nav, debug_cb, &dc);
    CHECK(dc.poly_count > 0u && !dc.saw_high_roof);

    nav_loc_t start = {0}, goal = {0};
    CHECK(nav_locate(nav, (nav_vec3_t){-2.0F, 0.0F, 2.0F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, 0u, &start));
    CHECK(nav_locate(nav, (nav_vec3_t){ 2.0F, 0.0F,-2.0F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, 0u, &goal));

    nav_path_t path;
    CHECK(nav_find_path(nav, start, goal, 0u, &path) == NAV_OK);
    CHECK(path.count >= 2u);

    nav_vec3_t corners[16];
    uint32_t ncorners = 0u;
    CHECK(nav_find_corners(nav, start, &path, corners, 16u, &ncorners) == NAV_OK);
    CHECK(ncorners >= 2u);
    CHECK(hypotf(corners[0].x - start.pos.x, corners[0].z - start.pos.z) > 0.25F);

    nav_vec3_t one[1];
    uint32_t one_n = 0u;
    CHECK(nav_find_corners(nav, start, &path, one, 1u, &one_n) == NAV_TRUNCATED && one_n == 1u);

    /* Start close to the 37-degree wall face and measure displacement along the wall tangent after contact. */
    const float tx = cosf(angle), tz = sinf(angle);
    const float nx = -tz, nz = tx;
    nav_loc_t walker = {0};
    CHECK(nav_locate(nav, (nav_vec3_t){nx * 0.95F, 0.0F, nz * 0.95F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, 0u, &walker));
    /* First push straight into wall to reach contact, then push diagonally into wall to verify tangential slide. */
    for (int i = 0; i < 6; ++i) {
        CHECK(nav_move(nav, &walker, (nav_vec3_t){walker.pos.x - nx * 0.12F, 0.0F, walker.pos.z - nz * 0.12F}, 0u, NULL));
    }
    const nav_vec3_t contact = walker.pos;
    for (int i = 0; i < 16; ++i) {
        const nav_vec3_t push = {
            walker.pos.x + (tx * 0.7F - nx * 0.7F) * 0.14F,
            0.0F,
            walker.pos.z + (tz * 0.7F - nz * 0.7F) * 0.14F
        };
        CHECK(nav_move(nav, &walker, push, 0u, NULL));
    }
    const float along_wall = (walker.pos.x - contact.x) * tx + (walker.pos.z - contact.z) * tz;
    CHECK(along_wall > 0.9F);

    nav_ray_hit_t hit;
    CHECK(nav_raycast(nav, start, goal.pos, 0u, &hit));
    CHECK(hit.hit && !hit.truncated && hit.t > 0.0F && hit.t < 1.0F);

    nav_destroy(nav);
    nav_bake_free(blob);
    mesh_free(&m);
}

static void test_multifloor_bridge_and_ramp_corners(void) {
    MeshBuf m = {0};
    mesh_add_floor(&m, -6.0F, 6.0F, -6.0F, 8.0F, 0.0F);
    mesh_add_floor(&m, -2.0F, 2.0F, -3.0F, 3.0F, 2.6F);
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
    CHECK(nav_bake(&cfg, &in, &blob, &size, err, sizeof(err)));

    nav_t *nav = nav_create(blob, size, 1024u);
    CHECK(nav != NULL);

    nav_loc_t under = {0}, over = {0}, on_ramp = {0};
    CHECK(nav_locate(nav, (nav_vec3_t){0.0F, 0.0F, 0.0F}, (nav_vec3_t){0.5F, 0.6F, 0.5F}, 0u, &under));
    CHECK(nav_locate(nav, (nav_vec3_t){0.0F, 2.6F, 0.0F}, (nav_vec3_t){0.5F, 0.6F, 0.5F}, 0u, &over));
    CHECK(under.poly != over.poly);
    CHECK(fabsf(under.pos.y - 0.0F) < 0.25F);
    CHECK(fabsf(over.pos.y - 2.6F) < 0.25F);

    nav_loc_t walker = {0};
    CHECK(nav_locate(nav, (nav_vec3_t){-4.0F, 0.0F, 0.0F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, 0u, &walker));
    for (int i = 0; i < 40; ++i) {
        CHECK(nav_move(nav, &walker, (nav_vec3_t){walker.pos.x + 0.20F, walker.pos.y, 0.0F}, 0u, NULL));
        CHECK(walker.pos.y < 0.5F);
    }
    CHECK(walker.pos.x > 3.0F);

    /* 3D ray picking distinguishes bridge deck (from above) from ground floor (from under bridge). */
    nav_loc_t pick_top = {0}, pick_bot = {0};
    CHECK(nav_pick_ray(nav, (nav_vec3_t){0.0F, 8.0F, 0.0F}, (nav_vec3_t){0.0F, -1.0F, 0.0F}, 0u, &pick_top));
    CHECK(fabsf(pick_top.pos.y - 2.6F) < 0.25F);
    CHECK(nav_pick_ray(nav, (nav_vec3_t){-3.0F, 1.4F, 0.0F}, (nav_vec3_t){3.0F, -1.4F, 0.0F}, 0u, &pick_bot));
    CHECK(fabsf(pick_bot.pos.y - 0.0F) < 0.25F);

    /* Ramp corner check: start point on slope must not be emitted underfoot even if detail Y differs. */
    CHECK(nav_locate(nav, (nav_vec3_t){0.0F, 1.3F, 4.5F}, (nav_vec3_t){0.5F, 0.8F, 0.5F}, 0u, &on_ramp));
    nav_path_t ramp_path;
    CHECK(nav_find_path(nav, on_ramp, over, 0u, &ramp_path) == NAV_OK);
    nav_vec3_t corners[16];
    uint32_t nc = 0u;
    CHECK(nav_find_corners(nav, on_ramp, &ramp_path, corners, 16u, &nc) == NAV_OK && nc >= 1u);
    CHECK(hypotf(corners[0].x - on_ramp.pos.x, corners[0].z - on_ramp.pos.z) > 0.25F);

    nav_destroy(nav);
    nav_bake_free(blob);
    mesh_free(&m);
}

static void test_tile_seams_gates_and_errors(void) {
    MeshBuf m = {0};
    mesh_add_floor(&m, -6.0F, 6.0F, -6.0F, 6.0F, 0.0F);
    mesh_add_obox(&m, -2.0F, -4.6F, 0.0F, 2.5F, 0.35F, 1.5F, 0.0F);
    mesh_add_obox(&m, -2.0F,  0.0F, 0.0F, 2.5F, 0.35F, 1.3F, 0.0F);
    mesh_add_obox(&m, -2.0F,  4.6F, 0.0F, 2.5F, 0.35F, 1.5F, 0.0F);

    nav_bake_gate_t gates[2];
    memset(gates, 0, sizeof(gates));
    gates[0].gate_id = 0u;
    gates[0].vert_count = 4u;
    gates[0].verts_xz[0][0] = -2.6F; gates[0].verts_xz[0][1] = -3.2F;
    gates[0].verts_xz[1][0] = -1.4F; gates[0].verts_xz[1][1] = -3.2F;
    gates[0].verts_xz[2][0] = -1.4F; gates[0].verts_xz[2][1] = -1.2F;
    gates[0].verts_xz[3][0] = -2.6F; gates[0].verts_xz[3][1] = -1.2F;
    gates[0].min_y = -0.5F; gates[0].max_y = 2.0F;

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
    CHECK(nav_bake(&cfg, &in, &blob, &size, err, sizeof(err)));

    nav_t *nav = nav_create(blob, size, 1024u);
    CHECK(nav != NULL);

    const uint16_t g0_closed = NAV_GATE_MASK(0u);
    const uint16_t both_closed = (uint16_t)(NAV_GATE_MASK(0u) | NAV_GATE_MASK(1u));

    nav_loc_t left = {0}, right = {0};
    CHECK(nav_locate(nav, (nav_vec3_t){-4.5F, 0.0F, -2.2F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, 0u, &left));
    CHECK(nav_locate(nav, (nav_vec3_t){ 2.5F, 0.0F, -2.2F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, 0u, &right));

    nav_path_t p_open;
    CHECK(nav_find_path(nav, left, right, 0u, &p_open) == NAV_OK);

    /* Closing Gate 0 moves loc cleanly and invalidates cached corridor planned while gates were open. */
    nav_loc_t stale_probe = left;
    nav_path_t p_stale = p_open;
    CHECK(nav_move(nav, &stale_probe, (nav_vec3_t){-4.3F, 0.0F, -2.2F}, g0_closed, &p_stale));
    CHECK(p_stale.count == 0u);

    /* Walk smoothly across tile seam with Gate 0 open. */
    nav_loc_t mover = left;
    for (int step = 0; step < 50; ++step) {
        CHECK(nav_move(nav, &mover, (nav_vec3_t){mover.pos.x + 0.16F, 0.0F, -2.2F}, 0u, &p_open));
    }
    CHECK(mover.pos.x > 1.0F);

    /* Detour through Gate 1 when Gate 0 is closed. */
    nav_path_t p_detour;
    CHECK(nav_find_path(nav, left, right, g0_closed, &p_detour) == NAV_OK);
    nav_vec3_t corners[32];
    uint32_t nc = 0u;
    CHECK(nav_find_corners(nav, left, &p_detour, corners, 32u, &nc) == NAV_OK);
    bool passed_gate1 = false;
    for (uint32_t i = 0u; i < nc; ++i) {
        if (corners[i].z > 0.8F) { passed_gate1 = true; }
    }
    CHECK(passed_gate1);

    /* Both closed -> NAV_PARTIAL stopping cleanly before the -2.6 gate boundary. */
    nav_path_t p_blocked;
    CHECK(nav_find_path(nav, left, right, both_closed, &p_blocked) == NAV_PARTIAL);
    CHECK(p_blocked.target.x < -2.45F);

    /* Walking into closed Gate 0 stops strictly outside the -2.6 threshold (never penetrates 0.8 m into door). */
    nav_loc_t outside = left;
    for (int step = 0; step < 30; ++step) {
        CHECK(nav_move(nav, &outside, (nav_vec3_t){outside.pos.x + 0.20F, 0.0F, -2.2F}, g0_closed, NULL));
    }
    CHECK(outside.pos.x < -2.45F);

    /* Query starting inside a closed gate poly does not return NAV_OK even when from == to; nav_poly_gates reports Gate 0. */
    nav_loc_t on_gate = {0};
    CHECK(nav_locate(nav, (nav_vec3_t){-2.0F, 0.0F, -2.2F}, (nav_vec3_t){0.5F, 0.5F, 0.5F}, 0u, &on_gate));
    CHECK((nav_poly_gates(nav, on_gate) & g0_closed) != 0u);
    CHECK(nav_poly_gates(nav, left) == 0u);
    nav_path_t self_closed;
    CHECK(nav_find_path(nav, on_gate, on_gate, g0_closed, &self_closed) == NAV_NO_PATH);

    /* Stale corridor mismatch rejected by nav_find_corners (p_open already advanced to right). */
    CHECK(nav_find_corners(nav, left, &p_open, corners, 32u, &nc) == NAV_STALE);

    /* Cross-instance handle rejection returns NAV_STALE consistently. */
    nav_t *nav2 = nav_create(blob, size, 512u);
    CHECK(nav2 != NULL);
    nav_path_t bad_path;
    CHECK(nav_find_path(nav2, left, right, 0u, &bad_path) == NAV_STALE);

    /* Invalid max_nodes (1..3) is rejected cleanly instead of triggering OOB in Detour hash table. */
    CHECK(nav_create(blob, size, 1u) == NULL);
    CHECK(nav_create(blob, size, 3u) == NULL);

    /* Tiny node pool returns NAV_PARTIAL when search exhausts nodes. */
    nav_t *tiny = nav_create(blob, size, 4u);
    CHECK(tiny != NULL);
    nav_loc_t t_left = {0}, t_right = {0};
    CHECK(nav_locate(tiny, left.pos, (nav_vec3_t){0.5F, 0.5F, 0.5F}, 0u, &t_left));
    CHECK(nav_locate(tiny, right.pos, (nav_vec3_t){0.5F, 0.5F, 0.5F}, 0u, &t_right));
    nav_path_t tiny_path;
    CHECK(nav_find_path(tiny, t_left, t_right, g0_closed, &tiny_path) == NAV_PARTIAL);

    /* Malformed header / truncated blob rejected cleanly. */
    uint8_t *bad_blob = (uint8_t *)malloc(size);
    CHECK(bad_blob != NULL);
    memcpy(bad_blob, blob, size);
    bad_blob[0] ^= 0xFFu;
    CHECK(nav_create(bad_blob, size, 512u) == NULL);
    CHECK(nav_create(blob, 16u, 512u) == NULL);
    free(bad_blob);

    /* Adjacent touching gates sharing an edge (z = 0) are accepted; strictly overlapping gates are rejected. */
    MeshBuf open_floor = {0};
    mesh_add_floor(&open_floor, -4.0F, 4.0F, -4.0F, 4.0F, 0.0F);
    nav_bake_gate_t touch[2];
    memset(touch, 0, sizeof(touch));
    touch[0].gate_id = 0u; touch[0].vert_count = 4u; touch[0].min_y = -0.5F; touch[0].max_y = 2.0F;
    touch[0].verts_xz[0][0] = -1.0F; touch[0].verts_xz[0][1] = -2.0F;
    touch[0].verts_xz[1][0] =  1.0F; touch[0].verts_xz[1][1] = -2.0F;
    touch[0].verts_xz[2][0] =  1.0F; touch[0].verts_xz[2][1] =  0.0F;
    touch[0].verts_xz[3][0] = -1.0F; touch[0].verts_xz[3][1] =  0.0F;

    touch[1].gate_id = 1u; touch[1].vert_count = 4u; touch[1].min_y = -0.5F; touch[1].max_y = 2.0F;
    touch[1].verts_xz[0][0] = -1.0F; touch[1].verts_xz[0][1] =  0.0F;
    touch[1].verts_xz[1][0] =  1.0F; touch[1].verts_xz[1][1] =  0.0F;
    touch[1].verts_xz[2][0] =  1.0F; touch[1].verts_xz[2][1] =  2.0F;
    touch[1].verts_xz[3][0] = -1.0F; touch[1].verts_xz[3][1] =  2.0F;

    const nav_vec3_t center_seed = {-3.0F, 0.0F, 0.0F};
    nav_bake_input_t touch_in = {
        .verts = open_floor.verts, .vert_count = open_floor.vcount,
        .tris = open_floor.tris, .tri_count = open_floor.tcount,
        .gates = touch, .gate_count = 2u,
        .seeds = &center_seed, .seed_count = 1u
    };
    uint8_t *tblob = NULL;
    uint32_t tsize = 0u;
    CHECK(nav_bake(&cfg, &touch_in, &tblob, &tsize, err, sizeof(err)));
    nav_bake_free(tblob);

    touch[1].verts_xz[0][1] = -0.5F;
    touch[1].verts_xz[1][1] = -0.5F;
    CHECK(!nav_bake(&cfg, &touch_in, &tblob, &tsize, err, sizeof(err)));
    CHECK(tblob == NULL && err[0] != '\0');

    /* Self-intersecting 5-point star gate (0,2,4,1,3) is rejected as non-convex. */
    nav_bake_gate_t star = {0};
    star.gate_id = 0u; star.vert_count = 5u; star.min_y = -0.5F; star.max_y = 2.0F;
    const int order[5] = {0, 2, 4, 1, 3};
    for (int i = 0; i < 5; ++i) {
        const float a = (float)order[i] * 2.0F * 3.14159265F / 5.0F;
        star.verts_xz[i][0] = cosf(a);
        star.verts_xz[i][1] = sinf(a);
    }
    nav_bake_input_t star_in = touch_in;
    star_in.gates = &star;
    star_in.gate_count = 1u;
    CHECK(!nav_bake(&cfg, &star_in, &tblob, &tsize, err, sizeof(err)));

    /* Erosion radius >= 128 cells is rejected (Recast wraps radius*2 in unsigned char). */
    nav_bake_config_t huge_r = cfg;
    huge_r.agent_radius = cfg.cell_size * 128.0F;
    nav_bake_input_t plain_in = touch_in;
    plain_in.gates = NULL;
    plain_in.gate_count = 0u;
    CHECK(!nav_bake(&huge_r, &plain_in, &tblob, &tsize, err, sizeof(err)));

    /* Huge float climb that would overflow int conversion is rejected cleanly. */
    nav_bake_config_t huge_c = cfg;
    huge_c.agent_max_climb = 1e30F;
    CHECK(!nav_bake(&huge_c, &plain_in, &tblob, &tsize, err, sizeof(err)));
    mesh_free(&open_floor);

    nav_destroy(tiny);
    nav_destroy(nav2);
    nav_destroy(nav);
    nav_bake_free(blob);
    mesh_free(&m);
}

int main(void) {
    test_angled_wall_and_island_pruning();
    test_multifloor_bridge_and_ramp_corners();
    test_tile_seams_gates_and_errors();
    printf("navigation_core: all tests passed\n");
    return 0;
}
