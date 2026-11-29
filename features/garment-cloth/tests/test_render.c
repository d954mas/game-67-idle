#include "garment/garment.h"
#include "garment/debug.h"
#include "math/nt_math.h"
#include "unity.h"

#include <math.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static const ClothFace faces[] = {{0, 1, 2}, {1, 0, 3}};
static const float rest[][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, -2, 0}};
static const ClothMesh panel = {.vertices = 4, .faces = 2, .rest = rest, .face = faces};

static void quat_rotate_vec(const float q[4], const float v[3], float out[3]) {
    float tx = 2.0F * (q[1] * v[2] - q[2] * v[1]);
    float ty = 2.0F * (q[2] * v[0] - q[0] * v[2]);
    float tz = 2.0F * (q[0] * v[1] - q[1] * v[0]);
    out[0] = v[0] + q[3] * tx + (q[1] * tz - q[2] * ty);
    out[1] = v[1] + q[3] * ty + (q[2] * tx - q[0] * tz);
    out[2] = v[2] + q[3] * tz + (q[0] * ty - q[1] * tx);
}

/* Synthetic test builder mirroring garment_blob.build_rest_basis for unbaked test meshes. */
static void build_test_basis(const ClothMesh *mesh, ClothRestBasis *out) {
    float normals[16][3] = {0};
    int best_nb[16];
    float best_score[16];
    for (int i = 0; i < mesh->vertices; ++i) {
        best_nb[i] = -1;
        best_score[i] = -1.0F;
    }
    for (int f = 0; f < mesh->faces; ++f) {
        int ids[3] = {mesh->face[f].a, mesh->face[f].b, mesh->face[f].c};
        vec3 ab, ac, n;
        glm_vec3_sub((float *)mesh->rest[ids[1]], (float *)mesh->rest[ids[0]], ab);
        glm_vec3_sub((float *)mesh->rest[ids[2]], (float *)mesh->rest[ids[0]], ac);
        glm_vec3_cross(ab, ac, n);
        for (int k = 0; k < 3; ++k) {
            glm_vec3_add(normals[ids[k]], n, normals[ids[k]]);
            int u = ids[k], v = ids[(k + 1) % 3];
            float len = glm_vec3_distance((float *)mesh->rest[u], (float *)mesh->rest[v]);
            if (len > best_score[u]) { best_score[u] = len; best_nb[u] = v; }
            if (len > best_score[v]) { best_score[v] = len; best_nb[v] = u; }
        }
    }
    for (int i = 0; i < mesh->vertices; ++i) {
        vec3 n = {normals[i][0], normals[i][1], normals[i][2]};
        if (glm_vec3_norm(n) > 1e-8F) glm_vec3_normalize(n);
        else glm_vec3_copy((vec3){0, 0, 1}, n);
        vec3 e, t, b;
        glm_vec3_sub((float *)mesh->rest[best_nb[i]], (float *)mesh->rest[i], e);
        glm_vec3_muladds(n, -glm_vec3_dot(e, n), e);
        glm_vec3_copy(e, t);
        if (glm_vec3_norm(t) > 1e-8F) glm_vec3_normalize(t);
        else {
            vec3 ref = {fabsf(n[0]) > 0.9F ? 0.0F : 1.0F, fabsf(n[0]) > 0.9F ? 1.0F : 0.0F, 0.0F};
            glm_vec3_cross(n, ref, t);
            glm_vec3_normalize(t);
        }
        glm_vec3_cross(n, t, b);
        glm_vec3_normalize(b);
        mat3 r0;
        glm_vec3_copy(t, r0[0]);
        glm_vec3_copy(b, r0[1]);
        glm_vec3_copy(n, r0[2]);
        versor q0;
        glm_mat3_quat(r0, q0);
        glm_quat_normalize(q0);
        out[i] = (ClothRestBasis){.q0_inv = {-q0[0], -q0[1], -q0[2], q0[3]}, .ref_neighbor = (uint16_t)best_nb[i]};
    }
}

static float round_cone_sdf(const float p[3], const ClothSphere *sa, const ClothSphere *sb) {
    float ba[3] = {sb->c[0] - sa->c[0], sb->c[1] - sa->c[1], sb->c[2] - sa->c[2]};
    float pa[3] = {p[0] - sa->c[0], p[1] - sa->c[1], p[2] - sa->c[2]};
    float l2 = ba[0] * ba[0] + ba[1] * ba[1] + ba[2] * ba[2];
    float rr = sa->r - sb->r;
    float a2 = l2 - rr * rr;
    if (a2 <= 1e-12F) {
        const ClothSphere *big = sa->r >= sb->r ? sa : sb;
        float dx = p[0] - big->c[0], dy = p[1] - big->c[1], dz = p[2] - big->c[2];
        return sqrtf(dx * dx + dy * dy + dz * dz) - big->r;
    }
    float il2 = 1.0F / l2;
    float y = pa[0] * ba[0] + pa[1] * ba[1] + pa[2] * ba[2];
    float z = y - l2;
    float px = pa[0] * l2 - ba[0] * y, py = pa[1] * l2 - ba[1] * y, pz = pa[2] * l2 - ba[2] * y;
    float x2 = px * px + py * py + pz * pz;
    float y2 = y * y * l2;
    float z2 = z * z * l2;
    float k = (rr >= 0.0F ? 1.0F : -1.0F) * rr * rr * x2;
    if ((z >= 0.0F ? 1.0F : -1.0F) * a2 * z2 > k) return sqrtf(x2 + z2) * il2 - sb->r;
    if ((y >= 0.0F ? 1.0F : -1.0F) * a2 * y2 < k) return sqrtf(x2 + y2) * il2 - sa->r;
    return (sqrtf(x2 * a2 * il2) + y * rr) * il2 - sa->r;
}

static void rec_quat(const nt_skeletal_mat34_t *r, float q[4]) {
    q[0] = r->r[0][3];
    q[1] = r->r[1][3];
    q[2] = r->r[2][0];
    q[3] = r->r[2][1];
}

static void test_vertex_quats_preserve_rest_rigid_and_thickness_on_hairpin_fold(void) {
    ClothRestBasis basis[4];
    ClothMesh m = panel;
    build_test_basis(&m, basis);
    m.basis = basis;
    nt_skeletal_mat34_t rec[4];
    TEST_ASSERT_TRUE(cloth_vertex_quats_eval(&m, rest, rec));
    /* Rest pose: exact identity quaternion (0,0,0,1) and P_curr == P_rest. */
    for (int v = 0; v < 4; ++v) {
        float q[4];
        rec_quat(&rec[v], q);
        TEST_ASSERT_TRUE(fabsf(rec[v].r[0][0] - rest[v][0]) < 1e-6F);
        TEST_ASSERT_TRUE(fabsf(rec[v].r[1][0] - rest[v][0]) < 1e-6F);
        TEST_ASSERT_TRUE(fabsf(q[0]) < 1e-6F && fabsf(q[1]) < 1e-6F && fabsf(q[2]) < 1e-6F && fabsf(q[3] - 1.0F) < 1e-6F);
    }
    /* Rigid 90-deg rotation + translation: each record carries exactly that motion for points near its vertex. */
    float moved[4][3];
    for (int i = 0; i < 4; ++i) {
        moved[i][0] = rest[i][2] + 3.0F;
        moved[i][1] = rest[i][1] - 1.5F;
        moved[i][2] = -rest[i][0] + 0.5F;
    }
    TEST_ASSERT_TRUE(cloth_vertex_quats_eval(&m, moved, rec));
    const float p_rest[3] = {0.25F, 0.25F, 0.02F};
    for (int v = 0; v < 4; ++v) {
        float q[4];
        rec_quat(&rec[v], q);
        const float local[3] = {p_rest[0] - rec[v].r[1][0], p_rest[1] - rec[v].r[1][1], p_rest[2] - rec[v].r[1][2]};
        float out[3];
        quat_rotate_vec(q, local, out);
        TEST_ASSERT_TRUE(fabsf(out[0] + rec[v].r[0][0] - (p_rest[2] + 3.0F)) < 1e-5F);
        TEST_ASSERT_TRUE(fabsf(out[1] + rec[v].r[0][1] - (p_rest[1] - 1.5F)) < 1e-5F);
        TEST_ASSERT_TRUE(fabsf(out[2] + rec[v].r[0][2] - (-p_rest[0] + 0.5F)) < 1e-5F);
    }
    /* Extreme 160-deg hairpin fold: inner and outer shell offset stays rigidly separated (no collapse!). */
    float bent[4][3];
    memcpy(bent, rest, sizeof bent);
    bent[3][1] = 1.85F;
    bent[3][2] = 0.65F;
    TEST_ASSERT_TRUE(cloth_vertex_quats_eval(&m, bent, rec));
    float w[3] = {0.4F, 0.4F, 0.2F};
    float q0[4];
    rec_quat(&rec[0], q0);
    float qb[4] = {0};
    for (int k = 0; k < 3; ++k) {
        float qk[4];
        rec_quat(&rec[k], qk);
        float s = (q0[0] * qk[0] + q0[1] * qk[1] + q0[2] * qk[2] + q0[3] * qk[3]) < 0.0F ? -1.0F : 1.0F;
        for (int j = 0; j < 4; ++j) qb[j] += w[k] * s * qk[j];
    }
    float qlen = sqrtf(qb[0] * qb[0] + qb[1] * qb[1] + qb[2] * qb[2] + qb[3] * qb[3]);
    TEST_ASSERT_TRUE(qlen > 0.5F);
    for (int j = 0; j < 4; ++j) qb[j] /= qlen;
    float thick_rest[3] = {0.0F, 0.0F, 0.004F}, thick_rot[3];
    quat_rotate_vec(qb, thick_rest, thick_rot);
    float thick_len = sqrtf(thick_rot[0] * thick_rot[0] + thick_rot[1] * thick_rot[1] + thick_rot[2] * thick_rot[2]);
    TEST_ASSERT_TRUE(fabsf(thick_len - 0.004F) < 1e-6F);
}

static void rot_vec_zyx(float ax, float ay, float az, const float v[3], float out[3]) {
    float cx = cosf(ax), sx = sinf(ax), cy = cosf(ay), sy = sinf(ay), cz = cosf(az), sz = sinf(az);
    float x1 = v[0], y1 = cx * v[1] - sx * v[2], z1 = sx * v[1] + cx * v[2];
    float x2 = cy * x1 + sy * z1, y2 = y1, z2 = -sy * x1 + cy * z1;
    out[0] = cz * x2 - sz * y2;
    out[1] = sz * x2 + cz * y2;
    out[2] = z2;
}

static void test_degenerate_fold_frames_are_world_axis_invariant_and_continuous(void) {
    /* 1. Exact 180-deg symmetric fold along the shared edge (0, 1): face normals at vertices 0 and 1 cancel to 0.
     * Rotating both rest and posed geometry by an arbitrary 3D rotation Q must conjugate the output rotation. */
    const ClothFace sym_faces[] = {{0, 1, 2}, {1, 0, 3}};
    const float sym_rest[][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
    float sym_folded[][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 1, 0}};
    ClothRestBasis base_basis[4], rot_basis[4];
    ClothMesh base_mesh = {.vertices = 4, .faces = 2, .rest = sym_rest, .face = sym_faces, .basis = base_basis};
    build_test_basis(&base_mesh, base_basis);

    nt_skeletal_mat34_t base_rec[4], rot_rec[4];
    TEST_ASSERT_TRUE(cloth_vertex_quats_eval(&base_mesh, sym_folded, base_rec));

    float q_rest[4][3], q_folded[4][3];
    for (int i = 0; i < 4; ++i) {
        rot_vec_zyx(0.73F, -1.12F, 0.41F, sym_rest[i], q_rest[i]);
        rot_vec_zyx(0.73F, -1.12F, 0.41F, sym_folded[i], q_folded[i]);
    }
    ClothMesh rot_mesh = {.vertices = 4, .faces = 2, .rest = q_rest, .face = sym_faces, .basis = rot_basis};
    build_test_basis(&rot_mesh, rot_basis);
    TEST_ASSERT_TRUE(cloth_vertex_quats_eval(&rot_mesh, q_folded, rot_rec));

    const float probe[3] = {0.11F, -0.07F, 0.05F};
    float q_probe[3];
    rot_vec_zyx(0.73F, -1.12F, 0.41F, probe, q_probe);
    for (int v = 0; v < 4; ++v) {
        float qb[4], qr[4];
        rec_quat(&base_rec[v], qb);
        rec_quat(&rot_rec[v], qr);
        float a[3], qa[3], b[3];
        quat_rotate_vec(qb, probe, a);
        rot_vec_zyx(0.73F, -1.12F, 0.41F, a, qa);
        quat_rotate_vec(qr, q_probe, b);
        for (int k = 0; k < 3; ++k) TEST_ASSERT_TRUE(fabsf(qa[k] - b[k]) < 1e-4F);
    }

    /* 2. Neighbor edge collapses onto vertex normal while the normal sweeps continuously across |n.x| == 0.9. */
    const ClothFace sweep_faces[] = {{0, 1, 2}, {0, 2, 3}};
    const float sweep_rest[][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {-1, 0, 0}};
    ClothRestBasis sweep_basis[4];
    ClothMesh sweep_mesh = {.vertices = 4, .faces = 2, .rest = sweep_rest, .face = sweep_faces, .basis = sweep_basis};
    build_test_basis(&sweep_mesh, sweep_basis);
    int nb = sweep_basis[0].ref_neighbor;
    float prev_q[4] = {0, 0, 0, 1};
    bool has_prev = false;
    for (int step = 0; step <= 40; ++step) {
        float angle = -0.3F + 2.2F * ((float)step / 40.0F);
        float posed[4][3];
        for (int i = 0; i < 4; ++i) rot_vec_zyx(0.0F, angle, 0.0F, sweep_rest[i], posed[i]);
        posed[nb][0] = posed[0][0];
        posed[nb][1] = posed[0][1];
        posed[nb][2] = posed[0][2];
        nt_skeletal_mat34_t rec[4];
        TEST_ASSERT_TRUE(cloth_vertex_quats_eval(&sweep_mesh, posed, rec));
        float q[4];
        rec_quat(&rec[0], q);
        float qlen = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        TEST_ASSERT_TRUE(fabsf(qlen - 1.0F) < 1e-5F);
        if (has_prev) {
            float dot = fabsf(q[0] * prev_q[0] + q[1] * prev_q[1] + q[2] * prev_q[2] + q[3] * prev_q[3]);
            TEST_ASSERT_TRUE(dot > 0.99F);
        }
        memcpy(prev_q, q, sizeof prev_q);
        has_prev = true;
    }
}

typedef struct {
    int weights, tethers, shapes, bones;
    float weight_at_origin[3], tether_color[3];
    const ClothSphere *a, *b;
} DebugLines;

static void inspect_line(void *user, unsigned layer, const float a[3], const float b[3], const float rgb[3]) {
    DebugLines *capture = user;
    if (layer == CLOTH_DEBUG_WEIGHTS) {
        ++capture->weights;
        if (a[0] == 0 && a[1] == 0 && a[2] == 0) memcpy(capture->weight_at_origin, rgb, sizeof capture->weight_at_origin);
    } else if (layer == CLOTH_DEBUG_TETHERS) {
        ++capture->tethers;
        memcpy(capture->tether_color, rgb, sizeof capture->tether_color);
        TEST_ASSERT_TRUE(a[0] == 1 && b[0] == 0);
    } else if (layer == CLOTH_DEBUG_SHAPES) {
        ++capture->shapes;
        TEST_ASSERT_TRUE(fabsf(round_cone_sdf(a, capture->a, capture->b)) < 1e-5F);
        TEST_ASSERT_TRUE(fabsf(round_cone_sdf(b, capture->a, capture->b)) < 1e-5F);
    } else if (layer == CLOTH_DEBUG_SKELETON) {
        ++capture->bones;
        TEST_ASSERT_TRUE(a[0] == 0 && b[0] == 1);
    } else {
        TEST_FAIL_MESSAGE("unexpected debug layer");
    }
}

static void test_debug_draw_uses_selected_weights_live_tether_and_round_cone_surface(void) {
    const float inv[] = {0, 1, 1, 1}, r[] = {0, 0.3F, 0.01F, 0.01F}, selected[] = {1, 0, 0, 0};
    const ClothStretchEdge edge = {.a = 0, .b = 1, .length = 1.0F};
    const ClothTether tether[] = {{0, 0}, {0, 0.8F}, {-1, 0}, {-1, 0}};
    ClothMesh m = panel;
    m.kinematic_count = 1;
    m.edges = 1;
    m.warp_edges = 1;
    m.edge = &edge;
    m.inv_area = inv;
    m.max_distance = r;
    m.tether = tether;
    DebugLines lines = {0};
    cloth_debug_mesh(&m, rest, NULL, 0, inspect_line, &lines);
    TEST_ASSERT_EQUAL_INT(0, lines.weights + lines.tethers);
    cloth_debug_mesh(&m, rest, NULL, CLOTH_DEBUG_WEIGHTS, inspect_line, &lines);
    TEST_ASSERT_TRUE(lines.weights > 0 && lines.weight_at_origin[2] > lines.weight_at_origin[0]);
    cloth_debug_mesh(&m, rest, selected, CLOTH_DEBUG_WEIGHTS | CLOTH_DEBUG_TETHERS, inspect_line, &lines);
    TEST_ASSERT_TRUE(lines.weight_at_origin[0] > lines.weight_at_origin[2]);
    TEST_ASSERT_EQUAL_INT(1, lines.tethers);
    TEST_ASSERT_TRUE(lines.tether_color[0] > lines.tether_color[1]);
    cloth_debug_bone(rest[0], rest[1], inspect_line, &lines);
    TEST_ASSERT_EQUAL_INT(1, lines.bones);

    ClothSphere sa = {.c = {0.1F, 0.3F, 0.1F}, .r = 0.18F}, sb = {.c = {0.2F, 0.7F, 0.4F}, .r = 0.09F};
    lines.a = &sa;
    lines.b = &sb;
    cloth_debug_cone(&sa, &sb, inspect_line, &lines);
    TEST_ASSERT_TRUE(lines.shapes > 0);
    sb.r = sa.r;
    cloth_debug_cone(&sa, &sb, inspect_line, &lines);
    lines.b = &sa;
    cloth_debug_cone(&sa, &sa, inspect_line, &lines);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_debug_draw_uses_selected_weights_live_tether_and_round_cone_surface);
    RUN_TEST(test_vertex_quats_preserve_rest_rigid_and_thickness_on_hairpin_fold);
    RUN_TEST(test_degenerate_fold_frames_are_world_axis_invariant_and_continuous);
    return UNITY_END();
}
