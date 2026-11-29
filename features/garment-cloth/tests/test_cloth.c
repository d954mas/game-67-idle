#include "garment/garment.h"
#include "unity.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "cloth_fixtures.gen.h"

/* The consumer builds Unity without float support. */
#define NEAR(tolerance, expected, actual) TEST_ASSERT_TRUE(fabsf((float)(expected) - (float)(actual)) <= (tolerance))

void setUp(void) {}
void tearDown(void) {}

static float x_buf[CLOTH_VERTICES][3];
static float v_buf[CLOTH_VERTICES][3];
static ClothState cloth = {.x = x_buf, .velocity = v_buf};
static ClothReference ref[CLOTH_VERTICES];
static float r[CLOTH_VERTICES];
static const ClothMaterial stiff = {.density = 0.2F, .drag = 2, .iterations = 6};
/* Fabric so compliant that only the constraint under test moves a vertex. */
static const ClothMaterial inert = {.density = 0.2F, .stretch = 1e12F, .bend = 1e12F, .iterations = 1};
static const float dt = 1.0F / 180.0F;

static void reference(const ClothMesh *mesh, const float (*x)[3], const float b[3]) {
    for (int i = 0; i < mesh->vertices; ++i) {
        memcpy(ref[i].x, x[i], sizeof ref[i].x);
        memcpy(ref[i].b, b, sizeof ref[i].b);
        r[i] = mesh->max_distance[i];
    }
}

static float distance(const float a[3], const float b[3]) {
    return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

/* Exact analytical round-cone penetration depth for geometric verification in tests. */
static float round_cone_depth(const float p[3], const ClothSphere *sa, const ClothSphere *sb, float margin) {
    float ra = sa->r + margin, rb = sb->r + margin;
    float ba[3] = {sb->c[0] - sa->c[0], sb->c[1] - sa->c[1], sb->c[2] - sa->c[2]};
    float pa[3] = {p[0] - sa->c[0], p[1] - sa->c[1], p[2] - sa->c[2]};
    float l2 = ba[0] * ba[0] + ba[1] * ba[1] + ba[2] * ba[2];
    float rr = ra - rb;
    float a2 = l2 - rr * rr;
    if (a2 <= 1e-12F) {
        const ClothSphere *big = ra >= rb ? sa : sb;
        float rad = ra >= rb ? ra : rb;
        float d = distance(p, big->c);
        return d < rad ? rad - d : 0.0F;
    }
    float il2 = 1.0F / l2;
    float y = pa[0] * ba[0] + pa[1] * ba[1] + pa[2] * ba[2];
    float z = y - l2;
    float px = pa[0] * l2 - ba[0] * y, py = pa[1] * l2 - ba[1] * y, pz = pa[2] * l2 - ba[2] * y;
    float x2 = px * px + py * py + pz * pz;
    float y2 = y * y * l2;
    float z2 = z * z * l2;
    float k = (rr >= 0.0F ? 1.0F : -1.0F) * rr * rr * x2;
    float sd;
    if ((z >= 0.0F ? 1.0F : -1.0F) * a2 * z2 > k)
        sd = sqrtf(x2 + z2) * il2 - rb;
    else if ((y >= 0.0F ? 1.0F : -1.0F) * a2 * y2 < k)
        sd = sqrtf(x2 + y2) * il2 - ra;
    else
        sd = (sqrtf(x2 * a2 * il2) + y * rr) * il2 - ra;
    return sd < 0.0F ? -sd : 0.0F;
}

static const float toward_back[3] = {0, 0, -1};

static void test_max_distance_ends_on_its_sphere(void) {
    reference(&fold, fold.rest, toward_back);
    r[3] = 0.1F;
    cloth_reset(&cloth, &fold, &inert, ref, r, NULL, NULL);
    cloth.x[3][0] += 0.3F;
    cloth.x[3][2] += 0.4F;
    cloth_step(&cloth, &fold, &inert, dt, NULL, ref, r, NULL, NULL);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    NEAR(1e-5F, r[3], distance(cloth.x[3], ref[3].x));
    ClothMetrics m = cloth_measure(&cloth, &fold, &inert, ref, r, NULL, NULL);
    TEST_ASSERT_TRUE(m.finite && m.max_distance_excess_m < 1e-5F);
}

static void test_zero_max_distance_equals_the_reference(void) {
    reference(&fold, fold.rest, toward_back);
    cloth_reset(&cloth, &fold, &stiff, ref, r, NULL, NULL);
    float moved[4][3];
    memcpy(moved, fold.rest, sizeof moved);
    for (int i = 0; i < 4; ++i) moved[i][1] += 0.02F * (float)(i + 1);
    reference(&fold, (const float (*)[3])moved, toward_back);
    memset(r, 0, sizeof r);
    cloth_step(&cloth, &fold, &stiff, dt, NULL, ref, r, NULL, NULL);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    for (int i = 0; i < 4; ++i) {
        TEST_ASSERT_EQUAL_MEMORY(ref[i].x, cloth.x[i], sizeof cloth.x[i]);
        NEAR(1e-3F, 0.02F * (float)(i + 1) / dt, cloth.velocity[i][1]);
    }
}

static void test_backstop_ends_on_its_sphere_along_b(void) {
    const ClothBackstop off = {0, 0}, behind = {0.01F, 0.1F};
    ClothBackstop backstop[4] = {off, off, off, behind};
    ClothMesh mesh = fold;
    mesh.backstop = backstop;
    const float b[3] = {0.0F, -0.6F, -0.8F};
    reference(&mesh, mesh.rest, b);
    r[3] = 0.5F;
    cloth_reset(&cloth, &mesh, &inert, ref, r, NULL, NULL);
    /* Pushed in along b, the vertex comes back to the sphere's nearest point to the reference, d behind it. */
    for (int k = 0; k < 3; ++k) cloth.x[3][k] = ref[3].x[k] + b[k] * 0.06F;
    cloth_step(&cloth, &mesh, &inert, dt, NULL, ref, r, NULL, NULL);
    float center[3], surface[3];
    for (int k = 0; k < 3; ++k) {
        center[k] = ref[3].x[k] + b[k] * (behind.d + behind.R);
        surface[k] = ref[3].x[k] + b[k] * behind.d;
    }
    NEAR(1e-5F, behind.R, distance(cloth.x[3], center));
    TEST_ASSERT_TRUE(distance(cloth.x[3], surface) < 1e-3F);
    TEST_ASSERT_TRUE(cloth_measure(&cloth, &mesh, &inert, ref, r, NULL, NULL).backstop_depth_m < 1e-5F);
}

static void test_a_shape_holding_the_reference_deeper_than_r_is_reported(void) {
    reference(&fold, fold.rest, toward_back);
    ClothSphere sphere = {.r = 0.2F};
    memcpy(sphere.c, fold.rest[3], sizeof sphere.c);
    memcpy(sphere.prev, sphere.c, sizeof sphere.prev);
    ClothShapes shapes = {.spheres = &sphere, .sphere_count = 1};
    r[3] = 0.05F;
    cloth_reset(&cloth, &fold, &stiff, ref, r, NULL, &shapes);
    ClothMetrics held = cloth_measure(&cloth, &fold, &stiff, ref, r, NULL, &shapes);
    TEST_ASSERT_EQUAL_INT(1, held.held_vertices);
    NEAR(1e-5F, sphere.r + stiff.thickness - r[3], held.held_depth_m);
    r[3] = 0.5F;
    TEST_ASSERT_EQUAL_INT(0, cloth_measure(&cloth, &fold, &stiff, ref, r, NULL, &shapes).held_vertices);
}

static void test_tethers_hold(void) {
    ClothMaterial elastic = stiff;
    elastic.stretch = 100.0F;
    elastic.iterations = 1;
    reference(&seam, seam.rest, toward_back);
    cloth_reset(&cloth, &seam, &elastic, ref, r, NULL, NULL);
    cloth.x[2][1] *= 2.0F;
    cloth_step(&cloth, &seam, &elastic, dt, NULL, ref, r, NULL, NULL);
    ClothTether tether = seam.tether[2];
    NEAR(1e-5F, tether.max_length, distance(cloth.x[2], cloth.x[tether.pin]));

    /* Inside its length a tether does not act: the step equals one without it. */
    ClothMesh untethered = seam;
    untethered.tether = NULL;
    float slack[3];
    cloth_reset(&cloth, &untethered, &elastic, ref, r, NULL, NULL);
    cloth.x[2][1] = 0.4F;
    cloth_step(&cloth, &untethered, &elastic, dt, NULL, ref, r, NULL, NULL);
    memcpy(slack, cloth.x[2], sizeof slack);
    cloth_reset(&cloth, &seam, &elastic, ref, r, NULL, NULL);
    cloth.x[2][1] = 0.4F;
    cloth_step(&cloth, &seam, &elastic, dt, NULL, ref, r, NULL, NULL);
    TEST_ASSERT_EQUAL_MEMORY(slack, cloth.x[2], sizeof slack);
}

static void test_a_cone_sweeping_a_pinned_panel_at_15_mps_leaves_no_vertex_inside(void) {
    const ClothMaterial fabric = {.density = 0.2F, .stretch = 1e-5F, .bend = 200.0F, .thickness = 0.004F, .iterations = 1,
                                  .max_edge_strain = 0.12F};
    const float b[3] = {0, 0, 1};
    reference(&panel, panel.rest, b);
    /* A horizontal limb wider than the panel crosses it at mid-height. */
    ClothSphere limb[2] = {{.c = {-0.3F, 0.2F, -0.3F}, .r = 0.05F}, {.c = {0.3F, 0.2F, -0.3F}, .r = 0.04F}};
    const ClothCone cone = {0, 1};
    for (int i = 0; i < 2; ++i) memcpy(limb[i].prev, limb[i].c, sizeof limb[i].prev);
    ClothShapes shapes = {.spheres = limb, .sphere_count = 2, .cones = &cone, .cone_count = 1};
    cloth_reset(&cloth, &panel, &fabric, ref, r, NULL, &shapes);
    int contacts = 0;
    for (int step = 0; step < 12; ++step) {
        for (int i = 0; i < 2; ++i) {
            memcpy(limb[i].prev, limb[i].c, sizeof limb[i].prev);
            limb[i].c[2] += 15.0F * dt;
        }
        cloth_step(&cloth, &panel, &fabric, dt, NULL, ref, r, NULL, &shapes);
        TEST_ASSERT_TRUE(cloth.frame_valid);
        for (int v = 0; v < panel.vertices; ++v) {
            float depth = round_cone_depth(cloth.x[v], &limb[0], &limb[1], 0.0F);
            TEST_ASSERT_TRUE_MESSAGE(depth <= 1e-4F, "a vertex is inside the cone after the substep");
            contacts += round_cone_depth(cloth.x[v], &limb[0], &limb[1], fabric.thickness + 1e-4F) > 0.0F;
        }
    }
    TEST_ASSERT_TRUE(contacts > 0);
}

/* A thin limb (r + thickness = 14 mm) crosses a pinned panel at 15 m/s, 83 mm per substep, and one substep ends with its
   axis 4 mm in front of the panel. Contact is discrete: the vertices it lands on leave by the nearest exit, backward,
   and the reference constraints keep every vertex within its max distance of where it belongs. */
static void test_a_thin_cone_at_15_mps_leaves_the_panel_outside_and_within_max_distance(void) {
    const ClothMaterial fabric = {.density = 0.2F, .stretch = 1e-5F, .bend = 200.0F, .thickness = 0.004F, .iterations = 1,
                                  .max_edge_strain = 0.12F};
    const float b[3] = {0, 0, 1};
    reference(&panel, panel.rest, b);
    for (int i = 0; i < panel.vertices; ++i) r[i] = panel.max_distance[i] > 0.0F ? 0.1F : 0.0F;
    ClothSphere limb[2] = {{.c = {-0.3F, 0.2F, -0.246F}, .r = 0.01F}, {.c = {0.3F, 0.2F, -0.246F}, .r = 0.01F}};
    const ClothCone cone = {0, 1};
    for (int i = 0; i < 2; ++i) memcpy(limb[i].prev, limb[i].c, sizeof limb[i].prev);
    ClothShapes shapes = {.spheres = limb, .sphere_count = 2, .cones = &cone, .cone_count = 1};
    cloth_reset(&cloth, &panel, &fabric, ref, r, NULL, &shapes);
    int contacts = 0;
    float pushed = 0.0F;
    for (int step = 0; step < 6; ++step) {
        for (int i = 0; i < 2; ++i) {
            memcpy(limb[i].prev, limb[i].c, sizeof limb[i].prev);
            limb[i].c[2] += 15.0F * dt;
        }
        cloth_step(&cloth, &panel, &fabric, dt, NULL, ref, r, NULL, &shapes);
        TEST_ASSERT_TRUE(cloth.frame_valid);
        for (int v = 0; v < panel.vertices; ++v) {
            TEST_ASSERT_TRUE(round_cone_depth(cloth.x[v], &limb[0], &limb[1], 0.0F) <= 1e-4F);
            /* Left on the surface after the contact pass, within two thicknesses of the cone. */
            contacts += round_cone_depth(cloth.x[v], &limb[0], &limb[1], 2.0F * fabric.thickness) > 0.0F;
            TEST_ASSERT_TRUE(distance(cloth.x[v], ref[v].x) <= r[v] + 1e-4F);
            pushed = fmaxf(pushed, ref[v].x[2] - cloth.x[v][2]);
        }
    }
    TEST_ASSERT_TRUE(contacts > 0);
    /* Gravity and the fabric move the panel in its plane only, so a step back from the reference is the exit. */
    TEST_ASSERT_TRUE(pushed >= 0.5F * (limb[0].r + fabric.thickness));
}

/* A free vertex b on a warp edge from a pin a, the third corner a pin far enough that its edges stay inside their
   limit. Compressed inside the limit the edge is free; past it, it is held at the limit. The response is continuous
   at the limit, since a jump there keeps a resting drape in motion. */
static float compressed_step(float length) {
    static const float rest3[][3] = {{0, 0, 0}, {1, 0, 0}, {0, 0, -1}};
    static const ClothFace face3 = {0, 1, 2};
    static const ClothEdge edges3[] = {{0, 1, 2, -1, 1, 0, CLOTH_EDGE_WARP}, {1, 2, 0, -1, 1.41421356F, 0, CLOTH_EDGE_DIAG},
                                       {2, 0, 1, -1, 1, 0, CLOTH_EDGE_WARP}};
    static const float inv_area3[] = {6, 6, 6};
    static const float r3[] = {0, 0.5F, 0};
    static const ClothBackstop off3[] = {{0, 0}, {0, 0}, {0, 0}};
    static const ClothMesh edge = {.vertices = 3, .faces = 1, .edges = 3, .rest = rest3, .inv_area = inv_area3,
                                   .face = &face3, .edge = edges3, .max_distance = r3, .backstop = off3};
    const ClothMaterial m = {.density = 0.2F, .stretch = 1e-7F, .bend = 1e12F, .iterations = 1, .compression_limit = 0.2F};
    reference(&edge, edge.rest, toward_back);
    cloth_reset(&cloth, &edge, &m, ref, r, NULL, NULL);
    cloth.x[1][0] = length;
    cloth_step(&cloth, &edge, &m, dt, NULL, ref, r, NULL, NULL);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    return cloth.x[1][0];
}

static void test_a_compressed_edge_is_free_inside_its_limit_and_held_at_it(void) {
    NEAR(1e-6F, 0.9F, compressed_step(0.9F));
    NEAR(1e-6F, 0.801F, compressed_step(0.801F));
    NEAR(1e-4F, 0.8F, compressed_step(0.7F));
    NEAR(1e-4F, 0.8F, compressed_step(0.799F));
}

static void test_a_plane_backstop_puts_a_vertex_pushed_past_it_back_on_the_plane(void) {
    const ClothBackstop off = {0, 0}, plane = {0.01F, INFINITY};
    ClothBackstop backstop[4] = {off, off, off, plane};
    ClothMesh mesh = fold;
    mesh.backstop = backstop;
    const float b[3] = {0.0F, -0.6F, -0.8F};
    reference(&mesh, mesh.rest, b);
    r[3] = 0.5F;
    cloth_reset(&cloth, &mesh, &inert, ref, r, NULL, NULL);
    for (int k = 0; k < 3; ++k) cloth.x[3][k] = ref[3].x[k] + b[k] * 0.06F + (k == 0 ? 0.03F : 0.0F);
    cloth_step(&cloth, &mesh, &inert, dt, NULL, ref, r, NULL, NULL);
    float along = 0.0F;
    for (int k = 0; k < 3; ++k) along += (cloth.x[3][k] - ref[3].x[k]) * b[k];
    NEAR(1e-5F, plane.d, along);
    /* The plane pushes along b only: the step across it stays. */
    NEAR(1e-5F, ref[3].x[0] + 0.03F, cloth.x[3][0]);
    TEST_ASSERT_TRUE(cloth_measure(&cloth, &mesh, &inert, ref, r, NULL, NULL).backstop_depth_m < 1e-5F);
}

static void test_reset_leaves_a_seat_through_its_nearest_face_not_along_b(void) {
    /* The seat top is at y = 0.05; the reference lies 3 mm inside it and its body direction points up at the thigh. */
    ClothConvex seat = {.plane_count = 6, .planes = {{0, 1, 0, -0.05F}, {0, -1, 0, -0.05F}, {1, 0, 0, -0.2F},
                                                      {-1, 0, 0, -0.2F}, {0, 0, 1, -0.2F}, {0, 0, -1, -0.2F}}};
    ClothShapes shapes = {.convexes = &seat, .convex_count = 1};
    ClothMaterial m = stiff;
    m.thickness = 0.004F;
    float placed[4][3];
    memcpy(placed, fold.rest, sizeof placed);
    for (int i = 0; i < 3; ++i) placed[i][1] += 1.0F;
    placed[3][0] = 0.0F;
    placed[3][1] = 0.047F;
    placed[3][2] = 0.0F;
    const float up[3] = {0, 1, 0};
    reference(&fold, (const float (*)[3])placed, up);
    cloth_reset(&cloth, &fold, &m, ref, r, NULL, &shapes);
    NEAR(1e-5F, 0.05F + m.thickness, cloth.x[3][1]);
}

static void test_reset_gives_the_reference_and_exits_along_minus_b(void) {
    const float b[3] = {0.0F, 0.6F, -0.8F};
    reference(&fold, fold.rest, b);
    ClothSphere sphere = {.c = {0.02F, 0.01F, 0.97F}, .r = 0.1F};
    memcpy(sphere.prev, sphere.c, sizeof sphere.prev);
    ClothShapes shapes = {.spheres = &sphere, .sphere_count = 1};
    cloth_reset(&cloth, &fold, &stiff, ref, r, NULL, &shapes);
    for (int i = 0; i < 3; ++i) TEST_ASSERT_EQUAL_MEMORY(ref[i].x, cloth.x[i], sizeof cloth.x[i]);
    float offset[3], length = 0.0F, along = 0.0F;
    for (int k = 0; k < 3; ++k) {
        offset[k] = cloth.x[3][k] - ref[3].x[k];
        length += offset[k] * offset[k];
        along -= offset[k] * b[k];
    }
    length = sqrtf(length);
    TEST_ASSERT_TRUE(length > 0.01F);
    NEAR(1e-5F, length, along);
    NEAR(1e-4F, sphere.r + stiff.thickness, distance(cloth.x[3], sphere.c));
    for (int i = 0; i < 4; ++i) TEST_ASSERT_TRUE(cloth.velocity[i][0] == 0 && cloth.velocity[i][1] == 0 && cloth.velocity[i][2] == 0);
}

/* A vertex resting on a plane tilted by angle under gravity for one second. */
static float slide_on_slope(float angle, float mu) {
    ClothMaterial m = inert;
    m.friction = mu;
    m.thickness = 0.002F;
    reference(&fold, fold.rest, toward_back);
    r[3] = 10.0F;
    const float n[3] = {-sinf(angle), cosf(angle), 0.0F};
    ClothConvex slope = {.plane_count = 1};
    float start[3] = {fold.rest[3][0], fold.rest[3][1], fold.rest[3][2]};
    memcpy(slope.planes[0], n, sizeof n);
    slope.planes[0][3] = -(n[0] * start[0] + n[1] * start[1] + n[2] * start[2]) + m.thickness;
    ClothShapes shapes = {.convexes = &slope, .convex_count = 1};
    cloth_reset(&cloth, &fold, &m, ref, r, NULL, &shapes);
    for (int s = 0; s < 180; ++s) cloth_step(&cloth, &fold, &m, dt, NULL, ref, r, NULL, &shapes);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    float height = n[0] * cloth.x[3][0] + n[1] * cloth.x[3][1] + n[2] * cloth.x[3][2] + slope.planes[0][3];
    NEAR(1e-4F, m.thickness, height);
    return distance(cloth.x[3], start);
}

static void test_friction_holds_below_mu_and_slides_above(void) {
    const float mu = 0.5F;
    TEST_ASSERT_TRUE(slide_on_slope(atanf(0.8F * mu), mu) < 1e-3F);
    TEST_ASSERT_TRUE(slide_on_slope(atanf(1.4F * mu), mu) > 0.1F);
    TEST_ASSERT_TRUE(slide_on_slope(atanf(1.4F * mu), 0.0F) > slide_on_slope(atanf(1.4F * mu), mu));
}

static void test_a_vertex_entering_a_convex_through_its_top_leaves_through_the_top(void) {
    /* A 0.4 x 0.1 x 0.4 m seat with its top at y = 0.05. */
    ClothConvex seat = {.plane_count = 6, .planes = {{0, 1, 0, -0.05F}, {0, -1, 0, -0.05F}, {1, 0, 0, -0.2F},
                                                      {-1, 0, 0, -0.2F}, {0, 0, 1, -0.2F}, {0, 0, -1, -0.2F}}};
    ClothShapes shapes = {.convexes = &seat, .convex_count = 1};
    ClothMaterial m = inert;
    m.thickness = 0.003F;
    float placed[4][3];
    memcpy(placed, fold.rest, sizeof placed);
    for (int i = 0; i < 4; ++i) placed[i][1] += 1.0F;
    placed[3][0] = 0.05F;
    placed[3][1] = 0.06F;
    placed[3][2] = 0.0F;
    reference(&fold, (const float (*)[3])placed, toward_back);
    r[3] = 2.0F;
    cloth_reset(&cloth, &fold, &m, ref, r, NULL, &shapes);
    /* In one substep it falls 0.083 m and ends nearer the underside than the top. */
    cloth.velocity[3][1] = -15.0F;
    cloth_step(&cloth, &fold, &m, dt, NULL, ref, r, NULL, &shapes);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    NEAR(1e-5F, 0.05F + m.thickness, cloth.x[3][1]);
    NEAR(1e-5F, 0.05F, cloth.x[3][0]);
}

static void test_material_restores_signed_fold(void) {
    reference(&fold, fold.rest, toward_back);
    cloth_reset(&cloth, &fold, &stiff, ref, r, NULL, NULL);
    cloth.x[3][1] = -0.5F;
    cloth.x[3][2] = 0.8660254F;
    float before = atan2f(cloth.x[3][2], -cloth.x[3][1]);
    cloth_step(&cloth, &fold, &stiff, dt, NULL, ref, r, NULL, NULL);
    float after = atan2f(cloth.x[3][2], -cloth.x[3][1]);
    TEST_ASSERT_TRUE(after > before && fabsf(after - 1.5707963F) < 0.05F);
    TEST_ASSERT_TRUE(cloth_measure(&cloth, &fold, &stiff, ref, r, NULL, NULL).finite);
}

static void test_round_cone_geometry_and_degeneracy(void) {
    /* Tapered limb from y=0 (r=0.2) to y=1 (r=0.1) pushes a free vertex along its slant normal (+X, +Y). */
    const ClothFrame zero_g = {.linear_accel = {0.0F, -9.81F, 0.0F}, .linear_inertia = 1.0F};
    ClothSphere sp[2] = {{.c = {0, 0, 0}, .prev = {0, 0, 0}, .r = 0.2F}, {.c = {0, 1, 0}, .prev = {0, 1, 0}, .r = 0.1F}};
    const ClothCone cone = {0, 1};
    ClothShapes sh = {.spheres = sp, .sphere_count = 2, .cones = &cone, .cone_count = 1};
    reference(&fold, fold.rest, toward_back);
    r[3] = 2.0F;
    cloth_reset(&cloth, &fold, &inert, ref, r, NULL, NULL);
    cloth.x[3][0] = 0.10F; cloth.x[3][1] = 0.5F; cloth.x[3][2] = 0.0F;
    cloth_step(&cloth, &fold, &inert, dt, &zero_g, ref, r, NULL, &sh);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    TEST_ASSERT_TRUE(cloth.x[3][0] > 0.14F && cloth.x[3][1] > 0.504F && fabsf(cloth.x[3][2]) < 1e-5F);
    TEST_ASSERT_TRUE(round_cone_depth(cloth.x[3], &sp[0], &sp[1], 0.0F) <= 1e-4F);
    /* Nested sphere reduces to the larger sphere without NaN; identical endpoints act as a single sphere. */
    sp[1] = (ClothSphere){.c = {0, 0.05F, 0}, .prev = {0, 0.05F, 0}, .r = 0.05F};
    cloth_reset(&cloth, &fold, &inert, ref, r, NULL, NULL);
    cloth.x[3][0] = 0.1F; cloth.x[3][1] = 0.0F; cloth.x[3][2] = 0.0F;
    cloth_step(&cloth, &fold, &inert, dt, &zero_g, ref, r, NULL, &sh);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    NEAR(1e-4F, 0.2F, cloth.x[3][0]);
    sp[1] = sp[0];
    cloth_reset(&cloth, &fold, &inert, ref, r, NULL, NULL);
    cloth.x[3][0] = 0.1F; cloth.x[3][1] = 0.0F; cloth.x[3][2] = 0.0F;
    cloth_step(&cloth, &fold, &inert, dt, &zero_g, ref, r, NULL, &sh);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    NEAR(1e-4F, 0.2F, cloth.x[3][0]);
}

static void test_3d_frame_inertia_euler_centrifugal_coriolis_and_no_clamp(void) {
    reference(&fold, fold.rest, toward_back);
    r[3] = 2.0F;
    /* High linear acceleration (50 m/s^2) applies full un-clamped linear inertia. */
    const ClothFrame surge = {.linear_accel = {50.0F, 0.0F, 0.0F}, .linear_inertia = 1.0F};
    cloth_reset(&cloth, &fold, &inert, ref, r, NULL, NULL);
    cloth_step(&cloth, &fold, &inert, dt, &surge, ref, r, NULL, NULL);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    NEAR(1e-3F, -50.0F * dt, cloth.velocity[3][0]);

    /* 3D rotation around +X (pitch) produces centrifugal (+Z) and Euler (+Y) acceleration at r = (0, 0, 1). */
    const ClothFrame pitch = {.angular_vel = {4.0F, 0.0F, 0.0F}, .angular_accel = {6.0F, 0.0F, 0.0F}, .angular_inertia = 1.0F};
    cloth_reset(&cloth, &fold, &inert, ref, r, NULL, NULL);
    cloth.x[3][0] = 0.0F;
    cloth.x[3][1] = 0.0F;
    cloth.x[3][2] = 1.0F;
    cloth_step(&cloth, &fold, &inert, dt, &pitch, ref, r, NULL, NULL);
    /* Centrifugal: -w x (w x r) = (0, 0, +16); Euler: -alpha x r = (0, +6, 0); gravity = (0, -9.81, 0). */
    NEAR(2e-3F, 16.0F * dt, cloth.velocity[3][2]);
    NEAR(2e-3F, (6.0F - 9.81F) * dt, cloth.velocity[3][1]);

    /* Coriolis: omega = (0, 5, 0), v = (2, 0, 0) at origin -> -2*(w x v) = (0, 0, +20). */
    const ClothFrame spin = {.angular_vel = {0.0F, 5.0F, 0.0F}, .angular_inertia = 1.0F};
    cloth_reset(&cloth, &fold, &inert, ref, r, NULL, NULL);
    cloth.x[3][0] = cloth.x[3][1] = cloth.x[3][2] = 0.0F;
    cloth.velocity[3][0] = 2.0F;
    cloth_step(&cloth, &fold, &inert, dt, &spin, ref, r, NULL, NULL);
    NEAR(2e-3F, 20.0F * dt, cloth.velocity[3][2]);
}

static void test_world_relative_air_drag_trails_constant_frame_velocity(void) {
    ClothMaterial airy = inert;
    airy.drag = 2.0F;
    reference(&fold, fold.rest, toward_back);
    r[3] = 2.0F;
    const ClothFrame run_fwd = {.linear_vel = {0.0F, 0.0F, 4.0F}, .linear_inertia = 0.0F, .angular_inertia = 0.0F};
    cloth_reset(&cloth, &fold, &airy, ref, r, NULL, NULL);
    cloth_step(&cloth, &fold, &airy, dt, &run_fwd, ref, r, NULL, NULL);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    const float expected_vz = -4.0F * (1.0F - expf(-airy.drag * dt));
    NEAR(1e-4F, expected_vz, cloth.velocity[3][2]);

    /* Rotational air drag: omega = (0, 4, 0) at r = (1, 0, 0) gives v_air = omega x r = (0, 0, -4), trailing +Z. */
    const ClothFrame spin_air = {.angular_vel = {0.0F, 4.0F, 0.0F}, .linear_inertia = 0.0F, .angular_inertia = 0.0F};
    cloth_reset(&cloth, &fold, &airy, ref, r, NULL, NULL);
    cloth.x[3][0] = 1.0F;
    cloth.x[3][1] = 0.0F;
    cloth.x[3][2] = 0.0F;
    cloth_step(&cloth, &fold, &airy, dt, &spin_air, ref, r, NULL, NULL);
    NEAR(1e-4F, 4.0F * (1.0F - expf(-airy.drag * dt)), cloth.velocity[3][2]);

    /* Normal aero_drag with a moving frame couples multiplicatively with isotropic drag without reversing velocity. */
    ClothMaterial sail = inert;
    sail.drag = 2.0F;
    sail.aero_drag = 3.0F;
    cloth_reset(&cloth, &fold, &sail, ref, r, NULL, NULL);
    cloth.x[3][1] = -1.0F;
    cloth.x[3][2] = 0.0F; /* place face {1,0,3} in XY so vertex 3 normal is along +-Z */
    cloth_step(&cloth, &fold, &sail, dt, &run_fwd, ref, r, NULL, NULL);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    const float expected_sail = -4.0F * (1.0F - expf(-(sail.drag + sail.aero_drag) * dt));
    NEAR(2e-4F, expected_sail, cloth.velocity[3][2]);
}

static void test_unilateral_compression_unloads_continuously_across_iterations(void) {
    static const float rest3[][3] = {{0, 0, 0}, {1, 0, 0}, {0, 0, -1}};
    static const ClothFace face3 = {0, 1, 2};
    static const ClothEdge edges3[] = {{0, 1, 2, -1, 1, 0, CLOTH_EDGE_WARP}, {1, 2, 0, -1, 1.41421356F, 0, CLOTH_EDGE_DIAG},
                                       {2, 0, 1, -1, 1, 0, CLOTH_EDGE_WARP}};
    static const float inv_area3[] = {6, 6, 6};
    static const float r3[] = {0, 2, 0};
    static const ClothBackstop bs3[3] = {0};
    static const ClothMesh tri = {3, 1, 3, rest3, inv_area3, &face3, edges3, NULL, r3, bs3};
    static const ClothMaterial multi = {.density = 0.2F, .stretch = 1e-4F, .bend = 1e6F, .iterations = 4,
                                        .compression_limit = 0.3F};
    ClothReference tref[3];
    for (int i = 0; i < 3; ++i) {
        memcpy(tref[i].x, rest3[i], sizeof tref[i].x);
        memcpy(tref[i].b, (float[3]){0, 1, 0}, sizeof tref[i].b);
    }
    /* Probe just above and just below rest length with iterations = 4 so multi-pass unilateral unloading is exercised. */
    float eps = 1e-4F, out[2];
    for (int k = 0; k < 2; ++k) {
        cloth_reset(&cloth, &tri, &multi, tref, r3, bs3, NULL);
        cloth.x[1][0] = 1.0F + (k == 0 ? -eps : eps);
        cloth_step(&cloth, &tri, &multi, dt, NULL, tref, r3, bs3, NULL);
        TEST_ASSERT_TRUE(cloth.frame_valid);
        out[k] = cloth.x[1][0];
    }
    TEST_ASSERT_TRUE(fabsf(out[1] - out[0]) < 1e-3F);
}

static void test_bend_conserves_center_of_mass(void) {
    /* Asymmetric 2-triangle hinge with all vertices free and equal mass: dihedral bend is purely internal, so its
       gradients must sum to zero and leave the center of mass stationary when frame acceleration cancels gravity. */
    const float hrest[4][3] = {{0.0F, 0.0F, 0.0F}, {1.0F, 0.3F, 0.0F}, {0.2F, 0.9F, 0.4F}, {0.8F, -0.7F, 0.3F}};
    const float hinv_area[4] = {4.0F, 4.0F, 4.0F, 4.0F};
    const float hmax[4] = {10.0F, 10.0F, 10.0F, 10.0F};
    const ClothBackstop hbs[4] = {{0}};
    const ClothFace hfaces[2] = {{0, 1, 2}, {0, 3, 1}};
    const ClothEdge hedge[1] = {{.a = 0, .b = 1, .c = 2, .d = 3, .length = 1.04403F, .angle = 0.0F, .kind = CLOTH_EDGE_WARP}};
    const ClothMesh hinge = {.rest = hrest,
                             .inv_area = hinv_area,
                             .face = hfaces,
                             .max_distance = hmax,
                             .backstop = hbs,
                             .edge = hedge,
                             .vertices = 4,
                             .faces = 2,
                             .edges = 1};
    const ClothMaterial bend_only = {.density = 1.0F, .stretch = 1e12F, .bend = 1e-3F, .iterations = 4};
    ClothReference href[4];
    float hr[4] = {10.0F, 10.0F, 10.0F, 10.0F};
    for (int i = 0; i < 4; ++i) {
        memcpy(href[i].x, hrest[i], sizeof href[i].x);
        memcpy(href[i].b, toward_back, sizeof href[i].b);
    }
    const ClothFrame zero_g = {.linear_accel = {0.0F, -9.81F, 0.0F}, .linear_inertia = 1.0F};
    cloth_reset(&cloth, &hinge, &bend_only, href, hr, hbs, NULL);
    float cm0[3] = {0, 0, 0};
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 3; ++k) cm0[k] += cloth.x[i][k] * 0.25F;
    cloth_step(&cloth, &hinge, &bend_only, dt, &zero_g, href, hr, hbs, NULL);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    float cm1[3] = {0, 0, 0};
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 3; ++k) cm1[k] += cloth.x[i][k] * 0.25F;
    for (int k = 0; k < 3; ++k) NEAR(1e-5F, cm0[k], cm1[k]);
    /* Verify the bend constraint actually moved the wings toward the flat rest angle. */
    TEST_ASSERT_TRUE(distance(cloth.x[2], hrest[2]) > 1e-3F);
}

static void test_stretched_face_and_tapered_parallel_cone_collide(void) {
    /* Tapered cone parallel to a triangle: thin end is nearer the axis (no penetration) while thick end penetrates
       the triangle interior deeply. Solver face collision pushes the triangle out along +Z. */
    const float prest[3][3] = {{-0.06F, 0.15F, 0.055F}, {0.06F, 0.15F, 0.055F}, {0.00F, -0.15F, 0.036F}};
    const float pinv[3] = {100.0F, 100.0F, 100.0F};
    const float pmax[3] = {1.0F, 1.0F, 1.0F};
    const ClothBackstop pbs[3] = {{0}};
    const ClothFace pface = {0, 1, 2};
    const ClothEdge pedges[3] = {{0, 1, 2, -1, 0.12F, 0.0F, CLOTH_EDGE_WEFT},
                                 {1, 2, 0, -1, 0.306F, 0.0F, CLOTH_EDGE_WARP},
                                 {2, 0, 1, -1, 0.306F, 0.0F, CLOTH_EDGE_WARP}};
    const ClothMesh ptri = {.rest = prest, .inv_area = pinv, .face = &pface, .edge = pedges,
                            .max_distance = pmax, .backstop = pbs, .vertices = 3, .faces = 1, .edges = 3};
    const ClothMaterial soft = {.density = 0.2F, .stretch = 1e6F, .bend = 1e6F, .thickness = 0.005F, .iterations = 1};
    ClothReference pref[3];
    for (int i = 0; i < 3; ++i) {
        memcpy(pref[i].x, prest[i], sizeof pref[i].x);
        memcpy(pref[i].b, (float[3]){0.0F, 0.0F, -1.0F}, sizeof pref[i].b);
    }
    const ClothSphere taper[2] = {{.c = {0.0F, 0.30F, 0.0F}, .prev = {0.0F, 0.30F, 0.0F}, .r = 0.08F},
                                  {.c = {0.0F, -0.30F, 0.0F}, .prev = {0.0F, -0.30F, 0.0F}, .r = 0.03F}};
    const ClothCone cone = {0, 1};
    const ClothShapes tsh = {.spheres = taper, .sphere_count = 2, .cones = &cone, .cone_count = 1};
    const ClothFrame zero_g = {.linear_accel = {0.0F, -9.81F, 0.0F}, .linear_inertia = 1.0F};
    cloth_reset(&cloth, &ptri, &soft, pref, pmax, pbs, NULL);
    cloth_step(&cloth, &ptri, &soft, dt, &zero_g, pref, pmax, pbs, &tsh);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    float top_mid[3] = {0.5F * (cloth.x[0][0] + cloth.x[1][0]), 0.5F * (cloth.x[0][1] + cloth.x[1][1]),
                        0.5F * (cloth.x[0][2] + cloth.x[1][2])};
    TEST_ASSERT_TRUE(top_mid[2] > 0.070F);

    /* A triangle with short rest edges (below face_edge2) that stretches across a cone must still trigger
       face collision and push its midpoint outside the cone. */
    const float srest[3][3] = {{-0.012F, 0.0F, 0.0F}, {0.012F, 0.0F, 0.0F}, {0.0F, 0.012F, 0.0F}};
    const ClothEdge sedges[3] = {{0, 1, 2, -1, 0.024F, 0.0F, CLOTH_EDGE_WARP},
                                 {1, 2, 0, -1, 0.01697F, 0.0F, CLOTH_EDGE_WEFT},
                                 {2, 0, 1, -1, 0.01697F, 0.0F, CLOTH_EDGE_WEFT}};
    const ClothMesh tri = {.rest = srest, .inv_area = pinv, .face = &pface, .edge = sedges,
                           .max_distance = pmax, .backstop = pbs, .vertices = 3, .faces = 1, .edges = 3};
    ClothReference sref[3];
    for (int i = 0; i < 3; ++i) {
        memcpy(sref[i].x, srest[i], sizeof sref[i].x);
        memcpy(sref[i].b, (float[3]){0.0F, 0.0F, -1.0F}, sizeof sref[i].b);
    }
    const ClothSphere sc[2] = {{.c = {0.0F, 0.2F, 0.0F}, .prev = {0.0F, 0.2F, 0.0F}, .r = 0.06F},
                               {.c = {0.0F, -0.2F, 0.0F}, .prev = {0.0F, -0.2F, 0.0F}, .r = 0.06F}};
    const ClothShapes sh = {.spheres = sc, .sphere_count = 2, .cones = &cone, .cone_count = 1};
    cloth_reset(&cloth, &tri, &soft, sref, pmax, pbs, NULL);
    /* Place vertices outside radius 0.065 while their stretched chord cuts through the cone at z = 0.035. */
    cloth.x[0][0] = -0.060F; cloth.x[0][1] = 0.0F; cloth.x[0][2] = 0.035F;
    cloth.x[1][0] =  0.060F; cloth.x[1][1] = 0.0F; cloth.x[1][2] = 0.035F;
    cloth.x[2][0] =  0.000F; cloth.x[2][1] = 0.06F; cloth.x[2][2] = 0.068F;
    for (int s = 0; s < 3; ++s) {
        cloth_step(&cloth, &tri, &soft, dt, &zero_g, sref, pmax, pbs, &sh);
        TEST_ASSERT_TRUE(cloth.frame_valid);
    }
    float emid[3] = {0.5F * (cloth.x[0][0] + cloth.x[1][0]), 0.5F * (cloth.x[0][1] + cloth.x[1][1]),
                     0.5F * (cloth.x[0][2] + cloth.x[1][2])};
    TEST_ASSERT_TRUE(round_cone_depth(emid, &sc[0], &sc[1], soft.thickness) < 1e-4F);
}

static void test_vertex_pinched_between_two_shapes_exits_both(void) {
    /* A free vertex inside two overlapping spheres must exit both after the follow-up pass. */
    const float prest[3][3] = {{0.0F, 0.1F, 0.0F}, {0.1F, 0.1F, 0.0F}, {0.0F, 0.0F, 0.0F}};
    const float pinv[3] = {100.0F, 100.0F, 100.0F};
    const float pmax[3] = {0.0F, 0.0F, 1.0F};
    const ClothBackstop pbs[3] = {{0}};
    const ClothFace pface = {0, 1, 2};
    const ClothEdge pedges[3] = {{0, 1, 2, -1, 0.1F, 0.0F, CLOTH_EDGE_WARP},
                                 {1, 2, 0, -1, 0.141421F, 0.0F, CLOTH_EDGE_DIAG},
                                 {2, 0, 1, -1, 0.1F, 0.0F, CLOTH_EDGE_WARP}};
    const ClothMesh tri = {.rest = prest, .inv_area = pinv, .face = &pface, .edge = pedges,
                           .max_distance = pmax, .backstop = pbs, .vertices = 3, .faces = 1, .edges = 3};
    const ClothMaterial soft = {.density = 0.2F, .stretch = 1e6F, .bend = 1e6F, .thickness = 0.005F, .iterations = 1};
    ClothReference pref[3];
    for (int i = 0; i < 3; ++i) {
        memcpy(pref[i].x, prest[i], sizeof pref[i].x);
        memcpy(pref[i].b, (float[3]){0.0F, 0.0F, -1.0F}, sizeof pref[i].b);
    }
    const ClothSphere sp[2] = {{.c = {-0.03F, 0.0F, 0.0F}, .prev = {-0.03F, 0.0F, 0.0F}, .r = 0.05F},
                               {.c = { 0.03F, 0.0F, 0.0F}, .prev = { 0.03F, 0.0F, 0.0F}, .r = 0.05F}};
    const ClothShapes sh = {.spheres = sp, .sphere_count = 2};
    cloth_reset(&cloth, &tri, &soft, pref, pmax, pbs, NULL);
    cloth.x[2][0] = 0.0F; cloth.x[2][1] = 0.0F; cloth.x[2][2] = 0.025F;
    const ClothFrame zero_g = {.linear_accel = {0.0F, -9.81F, 0.0F}, .linear_inertia = 1.0F};
    cloth_step(&cloth, &tri, &soft, dt, &zero_g, pref, pmax, pbs, &sh);
    TEST_ASSERT_TRUE(cloth.frame_valid);
    ClothMetrics met = cloth_measure(&cloth, &tri, &soft, pref, pmax, pbs, &sh);
    TEST_ASSERT_TRUE(met.penetration < 2e-3F);
}

static void test_reset_exits_along_normal_when_body_dir_faces_away(void) {
    /* A vertex inside a sphere whose authored outward -b points back through the sphere center exits along the
       sphere's outward normal rather than shooting through the far side of the sphere. */
    const float rest[3][3] = {{0.0F, 0.2F, 0.0F}, {0.2F, 0.2F, 0.0F}, {0.08F, 0.0F, 0.0F}};
    const float inv_area[3] = {1.0F, 1.0F, 1.0F};
    const ClothFace faces[1] = {{0, 1, 2}};
    const ClothEdge edges[3] = {
        {0, 1, 2, -1, 0.2F, 0.0F, CLOTH_EDGE_WEFT},
        {1, 2, 0, -1, 0.2332F, 0.0F, CLOTH_EDGE_WARP},
        {2, 0, 1, -1, 0.2154F, 0.0F, CLOTH_EDGE_WARP},
    };
    const float pmax[3] = {0.0F, 0.0F, 0.2F};
    const ClothMesh tri = {.vertices = 3, .faces = 1, .edges = 3, .rest = rest, .inv_area = inv_area,
                           .face = faces, .edge = edges, .max_distance = pmax};
    ClothReference pref[3] = {
        {.x = {0.0F, 0.2F, 0.0F}, .b = {0.0F, 0.0F, -1.0F}},
        {.x = {0.2F, 0.2F, 0.0F}, .b = {0.0F, 0.0F, -1.0F}},
        {.x = {0.08F, 0.0F, 0.0F}, .b = {1.0F, 0.0F, 0.0F}}, /* -b points -X straight through sphere at origin */
    };
    ClothSphere sp = {.c = {0.0F, 0.0F, 0.0F}, .prev = {0.0F, 0.0F, 0.0F}, .r = 0.1F};
    ClothShapes sh = {.spheres = &sp, .sphere_count = 1};
    cloth_reset(&cloth, &tri, &stiff, pref, pmax, NULL, &sh);
    TEST_ASSERT_TRUE(cloth.x[2][0] > 0.1F);
}

static void test_triangle_edge_collides_with_lone_sphere(void) {
    /* A lone sphere (zero-length cone) slicing purely across a triangle edge while all vertices, centroid, and
       sphere-center projection lie outside must still push the edge out of the sphere. */
    const float rest[3][3] = {{-0.15F, 0.0F, 0.0F}, {0.15F, 0.0F, 0.0F}, {0.0F, 0.30F, 0.0F}};
    const float inv_area[3] = {1.0F, 1.0F, 1.0F};
    const ClothFace faces[1] = {{0, 1, 2}};
    const ClothEdge edges[3] = {
        {0, 1, 2, -1, 0.30F, 0.0F, CLOTH_EDGE_WEFT},
        {1, 2, 0, -1, 0.3354F, 0.0F, CLOTH_EDGE_WARP},
        {2, 0, 1, -1, 0.3354F, 0.0F, CLOTH_EDGE_WARP},
    };
    const float tmax[3] = {0.2F, 0.2F, 0.2F};
    const ClothBackstop tbs[3] = {{0}};
    const ClothMesh tri = {.vertices = 3, .faces = 1, .edges = 3, .rest = rest, .inv_area = inv_area,
                           .face = faces, .edge = edges, .max_distance = tmax, .backstop = tbs};
    ClothReference tref[3] = {
        {.x = {-0.15F, 0.0F, 0.0F}, .b = {0.0F, 0.0F, -1.0F}},
        {.x = {0.15F, 0.0F, 0.0F}, .b = {0.0F, 0.0F, -1.0F}},
        {.x = {0.0F, 0.30F, 0.0F}, .b = {0.0F, 0.0F, -1.0F}},
    };
    ClothSphere sp = {.c = {0.0F, -0.02F, -0.03F}, .prev = {0.0F, -0.02F, -0.03F}, .r = 0.05F};
    ClothShapes sh = {.spheres = &sp, .sphere_count = 1};
    const ClothFrame zero_g = {.linear_accel = {0.0F, -9.81F, 0.0F}, .linear_inertia = 1.0F};
    cloth_reset(&cloth, &tri, &stiff, tref, tmax, tbs, NULL);
    cloth_step(&cloth, &tri, &stiff, dt, &zero_g, tref, tmax, tbs, &sh);
    float mid[3] = {0.5F * (cloth.x[0][0] + cloth.x[1][0]), 0.5F * (cloth.x[0][1] + cloth.x[1][1]),
                    0.5F * (cloth.x[0][2] + cloth.x[1][2])};
    float dx = mid[0] - sp.c[0], dy = mid[1] - sp.c[1], dz = mid[2] - sp.c[2];
    float dist = sqrtf(dx * dx + dy * dy + dz * dz);
    TEST_ASSERT_TRUE(dist >= sp.r + stiff.thickness - 1e-3F);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_max_distance_ends_on_its_sphere);
    RUN_TEST(test_zero_max_distance_equals_the_reference);
    RUN_TEST(test_backstop_ends_on_its_sphere_along_b);
    RUN_TEST(test_a_shape_holding_the_reference_deeper_than_r_is_reported);
    RUN_TEST(test_tethers_hold);
    RUN_TEST(test_a_cone_sweeping_a_pinned_panel_at_15_mps_leaves_no_vertex_inside);
    RUN_TEST(test_a_thin_cone_at_15_mps_leaves_the_panel_outside_and_within_max_distance);
    RUN_TEST(test_a_plane_backstop_puts_a_vertex_pushed_past_it_back_on_the_plane);
    RUN_TEST(test_a_compressed_edge_is_free_inside_its_limit_and_held_at_it);
    RUN_TEST(test_reset_leaves_a_seat_through_its_nearest_face_not_along_b);
    RUN_TEST(test_reset_gives_the_reference_and_exits_along_minus_b);
    RUN_TEST(test_friction_holds_below_mu_and_slides_above);
    RUN_TEST(test_a_vertex_entering_a_convex_through_its_top_leaves_through_the_top);
    RUN_TEST(test_material_restores_signed_fold);
    RUN_TEST(test_round_cone_geometry_and_degeneracy);
    RUN_TEST(test_3d_frame_inertia_euler_centrifugal_coriolis_and_no_clamp);
    RUN_TEST(test_world_relative_air_drag_trails_constant_frame_velocity);
    RUN_TEST(test_unilateral_compression_unloads_continuously_across_iterations);
    RUN_TEST(test_bend_conserves_center_of_mass);
    RUN_TEST(test_stretched_face_and_tapered_parallel_cone_collide);
    RUN_TEST(test_vertex_pinched_between_two_shapes_exits_both);
    RUN_TEST(test_reset_exits_along_normal_when_body_dir_faces_away);
    RUN_TEST(test_triangle_edge_collides_with_lone_sphere);
    return UNITY_END();
}
