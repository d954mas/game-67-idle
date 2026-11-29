#include "garment/actor.h"
#include "garment/contact.h"
#include "core/nt_assert.h"
#include "hash/nt_hash.h"
#include "math/nt_math.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct GarmentPiece {
    ClothState cloth;
    ClothReference frame[CLOTH_VERTICES]; /* Reference at the frame pose. */
    float step[CLOTH_VERTICES][3];        /* Reference at the last substep. */
    float r[CLOTH_VERTICES];              /* Runtime max distance. */
    /* Backstop at the frame weights, read where frame_blended says a corrective moved it (else the mesh's). */
    ClothBackstop frame_backstop[CLOTH_VERTICES];
    bool frame_blended;
} GarmentPiece;

/* Concurrent actor updates use separate scratch; simulation never calls back into user code. */
static _Thread_local struct {
    nt_skeletal_trs_t current[GARMENT_JOINTS_MAX];
    nt_skeletal_mat34_t model[GARMENT_JOINTS_MAX]; /* Chain joints at the evaluated time. */
    nt_skeletal_mat34_t skin[GARMENT_BONES_MAX];
    ClothReference ref[CLOTH_VERTICES];
    ClothBackstop backstop[CLOTH_VERTICES];
    ClothSphere spheres[CLOTH_SHAPES];
    ClothSphere frame_spheres[CLOTH_SHAPES];
    ClothCone cones[CLOTH_SHAPES];
    ClothConvex convexes[CLOTH_CONVEXES];
    float move[3][4];
    float dressed[CLOTH_VERTICES][3];
    ClothVertexBasis basis[CLOTH_VERTICES];
    float mats[CLOTH_VERTICES][12];
    /* Held across emit callbacks, so an update called from emit must not share them. */
    float weights[CLOTH_VERTICES], display[CLOTH_VERTICES][3];
} scratch;

void garment_actor_clear(GarmentActor *actor) {
    if (!actor) return;
    free(actor->pieces);
    free(actor->palette);
    free(actor->vertex_basis);
    memset(actor, 0, sizeof *actor);
}

/* Position of each outfit bone's joint in the chain, or -1 for a joint the skeleton lacks. */
static int chain_slot(const GarmentActor *a, int joint) {
    for (int i = 0; i < a->chain_count; ++i)
        if (a->chain[i] == joint) return i;
    return -1;
}

/* The set comes from garment_asset_view, which asserted its structure; only the skeleton is checked here. */
static bool bind_actor(GarmentActor *a, const GarmentSet *set, const nt_skeletal_skeleton_t *skel) {
    garment_actor_clear(a);
    a->set = set;
    a->rig = skel->rig_compat_id.value;
    a->stats.id = set->id;
    a->stats.finite = true;
    NT_ASSERT(set->pieces && set->piece_count > 0 && set->piece_count <= GARMENT_PIECES_MAX);
    NT_ASSERT(set->corrective_count >= 0 && set->corrective_count <= GARMENT_CORRECTIVES_MAX);
    if (!skel->joint_id || !skel->parent) return false;
    a->pieces = calloc((size_t)set->piece_count, sizeof *a->pieces);
    if (!a->pieces) {
        a->set = NULL;
        return false;
    }
    uint8_t *used = calloc(skel->joint_count, 1);
    if (!used) return false;
    for (int i = 0; i < set->bone_count; ++i) {
        uint32_t id = nt_hash32_str(set->bones[i].name).value;
        int j = 0;
        while (j < skel->joint_count && skel->joint_id[j] != id) ++j;
        if (j == skel->joint_count) {
            ++a->stats.missing_bindings;
            a->joint[i] = -1;
            continue;
        }
        a->joint[i] = j;
        for (int k = j; k != NT_SKELETAL_NO_PARENT; k = skel->parent[k]) used[k] = true;
    }
    /* The skeleton is in preorder, so ascending indices put every parent before its children. */
    bool fits = true;
    for (int j = 0; j < skel->joint_count && fits; ++j) {
        if (!used[j]) continue;
        fits = a->chain_count < GARMENT_JOINTS_MAX;
        if (fits) a->chain[a->chain_count++] = (uint16_t)j;
    }
    free(used);
    if (!fits) return false;
    for (int i = 0; i < a->chain_count; ++i) {
        uint16_t parent = skel->parent[a->chain[i]];
        a->chain_parent[i] = (int16_t)(parent == NT_SKELETAL_NO_PARENT ? -1 : chain_slot(a, parent));
    }
    for (int i = 0; i < set->bone_count; ++i)
        if (a->joint[i] >= 0) a->joint[i] = chain_slot(a, a->joint[i]);
    for (int p = 0; p < set->piece_count; ++p) {
        a->stats.vertices += set->pieces[p].mesh->vertices;
        a->stats.render_vertices += set->pieces[p].render_vertices;
    }
    a->stats.pieces = set->piece_count;
    a->stats.ready = a->stats.missing_bindings == 0;
    return a->stats.ready;
}

bool garment_actor_prepare(GarmentActor *a, const GarmentSet *set, const nt_skeletal_skeleton_t *skel) {
    if (!a || !set || !skel) return false;
    if (a->set != set || a->rig != skel->rig_compat_id.value) return bind_actor(a, set, skel);
    return a->stats.ready;
}

static void point(const nt_skeletal_mat34_t *m, const float p[3], float out[3]) {
    for (int k = 0; k < 3; ++k) out[k] = m->r[k][0] * p[0] + m->r[k][1] * p[1] + m->r[k][2] * p[2] + m->r[k][3];
}

static bool normalize(float p[3]) {
    float length = sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
    if (!isfinite(length) || length < 1e-8F) return false;
    for (int k = 0; k < 3; ++k) p[k] /= length;
    return true;
}

/* World-space angular velocity turning prev_q into curr_q over 1 / inv_dt seconds (shortest arc). */
static void quat_angular_velocity(const float prev_q[4], const float curr_q[4], float inv_dt, float out[3]) {
    versor q0, q1, inv_q0, dq;
    glm_quat_copy((float *)prev_q, q0);
    glm_quat_copy((float *)curr_q, q1);
    if (glm_quat_dot(q0, q1) < 0.0F) glm_vec4_negate(q1);
    glm_quat_conjugate(q0, inv_q0);
    glm_quat_mul(q1, inv_q0, dq);
    float sin_half = sqrtf(dq[0] * dq[0] + dq[1] * dq[1] + dq[2] * dq[2]);
    if (sin_half <= 1e-7F) {
        glm_vec3_zero(out);
        return;
    }
    float angle = 2.0F * atan2f(sin_half, dq[3]);
    float scale = (angle * inv_dt) / sin_half;
    for (int k = 0; k < 3; ++k) out[k] = dq[k] * scale;
}

static bool invert(const nt_skeletal_mat34_t *m, nt_skeletal_mat34_t *out) {
    mat3 a, inv;
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r) a[c][r] = m->r[r][c];
    float det = glm_mat3_det(a);
    if (!isfinite(det) || fabsf(det) < 1e-12F) return false;
    glm_mat3_inv(a, inv);
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) out->r[r][c] = inv[c][r];
        out->r[r][3] = -(inv[0][r] * m->r[0][3] + inv[1][r] * m->r[1][3] + inv[2][r] * m->r[2][3]);
    }
    return true;
}

/* Rotation and per-axis scale of an affine transform without shear, which is what a TRS hierarchy of uniform
   scales produces. */
static bool decompose(const nt_skeletal_mat34_t *m, nt_skeletal_trs_t *out) {
    mat3 rotation;
    for (int c = 0; c < 3; ++c) {
        float s = sqrtf(m->r[0][c] * m->r[0][c] + m->r[1][c] * m->r[1][c] + m->r[2][c] * m->r[2][c]);
        if (!isfinite(s) || s < 1e-8F) return false;
        out->s[c] = s;
        for (int r = 0; r < 3; ++r) rotation[c][r] = m->r[r][c] / s;
    }
    if (glm_mat3_det(rotation) < 0.0F) {
        out->s[0] = -out->s[0];
        glm_vec3_negate(rotation[0]);
    }
    glm_mat3_quat(rotation, out->q);
    glm_quat_normalize(out->q);
    for (int k = 0; k < 3; ++k) out->t[k] = m->r[k][3];
    return true;
}

/* Parent-local transforms of the chain from model-space joints. */
static bool chain_locals(const GarmentActor *a, const nt_skeletal_skeleton_t *skel, const nt_skeletal_mat34_t *pose,
                         nt_skeletal_trs_t *out) {
    for (int i = 0; i < a->chain_count; ++i) {
        int j = a->chain[i];
        nt_skeletal_mat34_t local = pose[j];
        uint16_t parent = skel->parent[j];
        if (parent != NT_SKELETAL_NO_PARENT) {
            nt_skeletal_mat34_t inverse;
            if (!invert(&pose[parent], &inverse)) return false;
            nt_skeletal_mat34_mul(&inverse, &pose[j], &local);
        }
        if (!decompose(&local, &out[i])) return false;
    }
    return true;
}

/* q and -q are one rotation; the pair is put in one hemisphere first, since glm_quat_slerp's near-equal fallback
   lerps the inputs as given. */
static void slerp(const float a[4], const float b[4], float u, float out[4]) {
    versor from, to;
    glm_quat_copy((float *)a, from);
    glm_quat_copy((float *)b, to);
    float dot = glm_quat_dot(from, to);
    if (dot < 0.0F) {
        glm_vec4_negate(to);
        dot = -dot;
    }
    if (dot > 0.9995F) {
        for (int k = 0; k < 4; ++k) out[k] = from[k] + u * (to[k] - from[k]);
        glm_quat_normalize(out);
        return;
    }
    glm_quat_slerp(from, to, u, out);
    glm_quat_normalize(out);
}

/* Slerp of the local rotations and lerp of the local translations and scales, then forward kinematics. u = 1 takes the
   sampled pose itself, so a substep on a sample is exact. */
static void interpolate_joints(const GarmentActor *a, const nt_skeletal_mat34_t *pose, float u) {
    if (u >= 1.0F) {
        for (int i = 0; i < a->chain_count; ++i) scratch.model[i] = pose[a->chain[i]];
        return;
    }
    for (int i = 0; i < a->chain_count; ++i) {
        const nt_skeletal_trs_t *p = &a->previous[i], *c = &scratch.current[i];
        nt_skeletal_trs_t trs;
        for (int k = 0; k < 3; ++k) {
            trs.t[k] = p->t[k] + u * (c->t[k] - p->t[k]);
            trs.s[k] = p->s[k] + u * (c->s[k] - p->s[k]);
        }
        slerp(p->q, c->q, u, trs.q);
        nt_skeletal_mat34_t local;
        nt_skeletal_mat34_from_trs(&trs, &local);
        int slot = a->chain_parent[i];
        if (slot < 0) scratch.model[i] = local;
        else nt_skeletal_mat34_mul(&scratch.model[slot], &local, &scratch.model[i]);
    }
}

static void skin_matrices(const GarmentActor *a) {
    const GarmentSet *set = a->set;
    for (int i = 0; i < set->bone_count; ++i) {
        nt_skeletal_mat34_t inverse;
        memcpy(&inverse, set->bones[i].inverse_bind, sizeof inverse);
        nt_skeletal_mat34_mul(&scratch.model[a->joint[i]], &inverse, &scratch.skin[i]);
    }
}

int garment_set_corrective(const GarmentSet *set, const char *name) {
    if (!set || !name) return -1;
    for (int k = 0; k < set->corrective_count; ++k)
        if (strcmp(set->corrective_names[k], name) == 0) return k;
    return -1;
}

/* The correctives with a nonzero weight at one instant; an empty blend evaluates the plain reference. */
typedef struct {
    int count;
    int index[GARMENT_CORRECTIVES_MAX];
    float weight[GARMENT_CORRECTIVES_MAX];
} Blend;

/* Weights a fraction u from the last update's to this one's. */
static Blend blend_at(const GarmentActor *a, const float *current, float u) {
    Blend out = {0};
    for (int k = 0; current && k < a->set->corrective_count; ++k) {
        const float w = a->corrective_weight[k] + u * (current[k] - a->corrective_weight[k]);
        if (w == 0.0F) continue;
        out.index[out.count] = k;
        out.weight[out.count++] = w;
    }
    return out;
}

static float length3(const float p[3]) {
    return sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
}

/* Below this length, relative to the direction it blends, the bones' blend of a body direction has cancelled and
   says less about where the body is than the vertex's heaviest bone does. */
#define DIRECTION_MIN 0.1F

/* Weight of the rest configuration in a blend: 1 - sum of the corrective weights, 0 when they carry it all (the
   update refuses a sum above 1 by more than GARMENT_WEIGHT_SUM_TOLERANCE). */
static float rest_coefficient(const Blend *blend) {
    float c = 1.0F;
    for (int k = 0; k < blend->count; ++k) c -= blend->weight[k];
    return c < GARMENT_WEIGHT_SUM_TOLERANCE ? 0.0F : c;
}

/* The backstop of a blend at a vertex whose runtime max distance is `reach`. d and the curvature 1/R (0 for the plane
   form) blend linearly with the configurations' coefficients, the rest's 1 - sum(w) and each corrective's w, a form
   defined for a flat body where R is not; a non-positive curvature is the plane form. A configuration with no body
   behind the vertex (R = 0) takes part as a flat body at the vertex's reach, where a backstop never acts, so the
   surface moves in and out of reach continuously. The backstop is off only where every configuration with a
   nonzero coefficient is off, and a configuration that carries the whole weight gives its own values. */
static ClothBackstop blend_backstop(ClothBackstop rest, float rest_c, const Blend *blend,
                                    const GarmentCorrective *const *shape, float reach) {
    int counted = 0, on = 0;
    ClothBackstop only = rest;
    float d = 0.0F, curvature = 0.0F, sole = 0.0F;
    for (int c = -1; c < blend->count; ++c) {
        const float w = c < 0 ? rest_c : blend->weight[c];
        const ClothBackstop bs = c < 0 ? rest : shape[c]->backstop;
        if (w == 0.0F) continue;
        ++counted;
        only = bs;
        sole = w;
        if (bs.R <= 0.0F) {
            d += w * reach;
            continue;
        }
        ++on;
        d += w * bs.d;
        curvature += w * (isinf(bs.R) ? 0.0F : 1.0F / bs.R);
    }
    if (counted == 1 && sole == 1.0F) return only;
    if (on == 0) return (ClothBackstop){only.d, 0.0F};
    return (ClothBackstop){fmaxf(d, 0.0F), curvature > 0.0F ? 1.0F / curvature : INFINITY};
}

/* The tangent at the unit `rest` that the exponential map takes to the direction of `key` (log map): along the arc
   from rest to key, as long as the angle between them. 0 for a zero key. */
static void direction_log(const float rest[3], const float key[3], float out[3]) {
    const float length = length3(key);
    if (!(length > 0.0F)) {
        memset(out, 0, 3 * sizeof(float));
        return;
    }
    const float cosine = (rest[0] * key[0] + rest[1] * key[1] + rest[2] * key[2]) / length;
    float t[3];
    for (int k = 0; k < 3; ++k) t[k] = key[k] / length - cosine * rest[k];
    const float sine = length3(t);
    const float scale = sine > 0.0F ? atan2f(sine, cosine) / sine : 1.0F;
    for (int k = 0; k < 3; ++k) out[k] = scale * t[k];
}

/* The direction a tangent at the unit `rest` points to (exponential map): rest turned along v by |v|. */
static void direction_exp(const float rest[3], const float v[3], float out[3]) {
    const float angle = length3(v), along = angle > 0.0F ? sinf(angle) / angle : 1.0F, c = cosf(angle);
    for (int k = 0; k < 3; ++k) out[k] = c * rest[k] + along * v[k];
}

/* ref = sum_j w_j S_j (rest + sum_k a_k delta_k) at the evaluated joints. The body direction of a blend of
   configurations is the exponential at the rest direction of the coefficient-weighted log maps of the key directions
   (b_rest + delta_b_k): continuous in the weights wherever no key points directly away from the rest one, which the
   writer refuses; a configuration that carries the whole weight gives its own direction. It is skinned by the bones'
   blend, which where it gets shorter than DIRECTION_MIN of the direction moves continuously onto the heaviest bone's
   turn of it, and normalized. Where a corrective weighs on the piece, backstop gets the blended backstop and
   *blended is set; else the mesh's holds. reach: the runtime max distance per vertex. */
static bool evaluate_reference(const GarmentAsset *g, const Blend *blend, const float *reach, ClothReference *out,
                               ClothBackstop *backstop, bool *blended) {
    const int n = g->mesh->vertices;
    const int shapes = g->corrective ? blend->count : 0;
    const float rest_c = rest_coefficient(blend);
    const bool sole_full = shapes == 1 && rest_c == 0.0F && blend->weight[0] == 1.0F;
    *blended = shapes > 0;
    for (int i = 0; i < n; ++i) {
        const GarmentSkin *v = &g->skin[i];
        float *x = out[i].x, *b = out[i].b;
        const float *rest = g->mesh->rest[i], *d = g->direction[i];
        float corrected[3], turned[3];
        if (shapes > 0) {
            if (sole_full) {
                const GarmentCorrective *shape0 = &g->corrective[(size_t)blend->index[0] * (size_t)n + (size_t)i];
                for (int k = 0; k < 3; ++k) {
                    corrected[k] = rest[k] + shape0->delta[k];
                    turned[k] = d[k] + shape0->direction[k];
                }
                backstop[i] = shape0->backstop;
            } else {
                const GarmentCorrective *shape[GARMENT_CORRECTIVES_MAX];
                float axis[3], tangent[3] = {0, 0, 0};
                memcpy(corrected, rest, sizeof corrected);
                memcpy(axis, d, sizeof axis);
                const bool unit = normalize(axis);
                for (int c = 0; c < shapes; ++c) {
                    shape[c] = &g->corrective[(size_t)blend->index[c] * (size_t)n + (size_t)i];
                    float key[3], arc[3];
                    for (int k = 0; k < 3; ++k) {
                        corrected[k] += blend->weight[c] * shape[c]->delta[k];
                        key[k] = d[k] + shape[c]->direction[k];
                    }
                    direction_log(axis, key, arc);
                    for (int k = 0; k < 3; ++k) tangent[k] += blend->weight[c] * arc[k];
                }
                if (unit) direction_exp(axis, tangent, turned);
                else memcpy(turned, d, sizeof turned);
                backstop[i] = blend_backstop(g->mesh->backstop[i], rest_c, blend, shape, reach[i]);
            }
            rest = corrected;
            d = turned;
        }
        if (v->weight[0] == 1.0F) {
            const nt_skeletal_mat34_t *m = &scratch.skin[v->bone[0]];
            point(m, rest, x);
            for (int k = 0; k < 3; ++k) b[k] = m->r[k][0] * d[0] + m->r[k][1] * d[1] + m->r[k][2] * d[2];
            if (!normalize(b)) return false;
            continue;
        }
        x[0] = x[1] = x[2] = 0.0F;
        b[0] = b[1] = b[2] = 0.0F;
        int heaviest = 0;
        for (int j = 0; j < 4; ++j) {
            const float wj = v->weight[j];
            if (wj == 0.0F) continue;
            if (wj > v->weight[heaviest]) heaviest = j;
            const nt_skeletal_mat34_t *m = &scratch.skin[v->bone[j]];
            float influenced[3];
            point(m, rest, influenced);
            for (int k = 0; k < 3; ++k) {
                x[k] += wj * influenced[k];
                b[k] += wj * (m->r[k][0] * d[0] + m->r[k][1] * d[1] + m->r[k][2] * d[2]);
            }
        }
        const float scale = shapes > 0 ? length3(d) : 1.0F;
        const float blend_length = length3(b);
        if (blend_length < DIRECTION_MIN * scale) {
            /* Grows from 0 where the blend is DIRECTION_MIN long to all of the heaviest bone's turn where it vanishes. */
            const float share = DIRECTION_MIN - blend_length / scale;
            const nt_skeletal_mat34_t *m = &scratch.skin[v->bone[heaviest]];
            float own[3];
            for (int k = 0; k < 3; ++k) {
                own[k] = m->r[k][0] * d[0] + m->r[k][1] * d[1] + m->r[k][2] * d[2];
                b[k] += share * own[k];
            }
            /* Only a blend exactly opposite the heaviest bone's turn, of exactly that length, cancels here. */
            if (!(length3(b) > 0.0F)) memcpy(b, own, sizeof own);
            if (!normalize(b)) return false;
        } else if (blend_length > 1e-8F && isfinite(blend_length)) {
            const float inv = 1.0F / blend_length;
            b[0] *= inv;
            b[1] *= inv;
            b[2] *= inv;
        } else {
            return false;
        }
    }
    return true;
}

static void pose_spheres(const GarmentActor *a, ClothSphere *out) {
    const GarmentSet *set = a->set;
    for (int i = 0; i < set->sphere_count; ++i) {
        const GarmentSphere *s = &set->spheres[i];
        point(&scratch.model[a->joint[s->bone]], s->center, out[i].c);
        out[i].r = s->radius;
    }
}

/* Root rotation and translation of a column-major world matrix whose axes are normalized. */
static bool root_of(const float world[16], float q[4], float t[3]) {
    mat3 rotation;
    for (int c = 0; c < 3; ++c) {
        float axis[3] = {world[4 * c], world[4 * c + 1], world[4 * c + 2]};
        if (!normalize(axis) || !isfinite(world[12 + c])) return false;
        glm_vec3_copy(axis, rotation[c]);
        t[c] = world[12 + c];
    }
    glm_mat3_quat(rotation, q);
    glm_quat_normalize(q);
    return true;
}

/* World-space convexes in actor space at root (q, t), and the map from the last substep's actor space to this one for
   a world-fixed point. */
static bool local_convexes(GarmentActor *a, const GarmentInput *in, const float q[4], const float t[3]) {
    mat3 r, prev_r;
    glm_quat_mat3((float *)q, r);
    glm_quat_mat3(a->sim_root_q, prev_r);
    for (int c = 0; c < in->convex_count; ++c) {
        const ClothConvex *source = &in->convexes[c];
        ClothConvex *local = &scratch.convexes[c];
        if (source->plane_count < 1 || source->plane_count > CLOTH_CONVEX_PLANES) return false;
        local->plane_count = source->plane_count;
        for (int f = 0; f < source->plane_count; ++f) {
            const float *n = source->planes[f];
            for (int k = 0; k < 3; ++k) local->planes[f][k] = glm_vec3_dot(r[k], (float *)n);
            local->planes[f][3] = glm_vec3_dot((float *)n, (float *)t) + n[3];
        }
    }
    vec3 offset;
    glm_vec3_sub(a->sim_root_t, (float *)t, offset);
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) scratch.move[row][col] = glm_vec3_dot(r[row], prev_r[col]);
        scratch.move[row][3] = glm_vec3_dot(r[row], offset);
    }
    return true;
}

static void runtime_max_distance(const GarmentAsset *g, const GarmentInput *in, float *out) {
    for (int i = 0; i < g->mesh->vertices; ++i)
        out[i] = g->mesh->max_distance[i] > 0.0F
                     ? fmaxf(0.0F, g->mesh->max_distance[i] * in->max_distance_scale + in->max_distance_bias)
                     : 0.0F;
}

static void record_measure(GarmentStats *stats, const ClothMetrics *mt) {
    stats->max_distance_excess_m = fmaxf(stats->max_distance_excess_m, mt->max_distance_excess_m);
    stats->backstop_depth_m = fmaxf(stats->backstop_depth_m, mt->backstop_depth_m);
    stats->held_depth_m = fmaxf(stats->held_depth_m, mt->held_depth_m);
    stats->penetration_m = fmaxf(stats->penetration_m, mt->penetration);
    stats->held_vertices += mt->held_vertices;
    stats->max_strain = fmaxf(stats->max_strain, mt->stretch);
    if (!mt->finite) stats->finite = false;
}

static bool inputs_valid(const GarmentSet *set, const GarmentInput *in) {
    if (!in || !in->pose || !in->world || !isfinite(in->dt) || in->dt < 0 || in->convex_count < 0 ||
        in->convex_count > CLOTH_CONVEXES || (in->convex_count && !in->convexes) || !isfinite(in->max_distance_scale) ||
        in->max_distance_scale < 0 || !isfinite(in->max_distance_bias))
        return false;
    return !in->corrective_weight || garment_corrective_weights_valid(set, in->corrective_weight);
}

bool garment_corrective_weights_valid(const GarmentSet *set, const float *weight) {
    if (!set || !weight) return false;
    float sum = 0.0F;
    for (int k = 0; k < set->corrective_count; ++k) {
        if (!(weight[k] >= 0.0F && weight[k] <= 1.0F)) return false;
        sum += weight[k];
    }
    return sum <= 1.0F + GARMENT_WEIGHT_SUM_TOLERANCE;
}

static bool simulate(GarmentActor *a, const GarmentSet *set, const nt_skeletal_skeleton_t *skel, const GarmentInput *in) {
    if (!set || !skel || !inputs_valid(set, in) || !garment_actor_prepare(a, set, skel)) return false;
    float root_q[4], root_t[3];
    if (!root_of(in->world, root_q, root_t) || !chain_locals(a, skel, in->pose, scratch.current)) return false;
    const bool reset = in->reset || !a->primed;
    if (reset) {
        memcpy(a->previous, scratch.current, (size_t)a->chain_count * sizeof a->previous[0]);
        memcpy(a->root_q, root_q, sizeof root_q);
        memcpy(a->root_t, root_t, sizeof root_t);
        memcpy(a->sim_root_q, root_q, sizeof root_q);
        memcpy(a->sim_root_t, root_t, sizeof root_t);
        a->remainder = 0.0F;
        for (int k = 0; k < set->corrective_count; ++k)
            a->corrective_weight[k] = in->corrective_weight ? in->corrective_weight[k] : 0.0F;
    }
    static const float none[GARMENT_CORRECTIVES_MAX];
    const float *weights = in->corrective_weight ? in->corrective_weight : none;
    const float step = 1.0F / (float)GARMENT_SIM_HZ;
    float clamped_dt = fminf(in->dt, (float)GARMENT_MAX_SUBSTEPS * step);
    float elapsed = reset ? 0.0F : a->remainder + clamped_dt;
    int steps = (int)floorf(elapsed / step + 1e-5F);
    if (steps > GARMENT_MAX_SUBSTEPS) steps = GARMENT_MAX_SUBSTEPS;
    const bool kinematic = in->max_distance_scale == 0.0F && in->max_distance_bias <= 0.0F;

    /* 3D actor-root kinematics in world space, differentiated over the true frame interval in->dt and rotated into
       each substep's simulation frame below. A stall that drops time (in->dt > max substep window) resets velocity
       history and omits acceleration so a dropped frame does not spike fictitious forces; a zero-dt pause keeps the
       prior velocity history. */
    float world_vel[3] = {0, 0, 0}, world_accel[3] = {0, 0, 0};
    float world_omega[3] = {0, 0, 0}, world_alpha[3] = {0, 0, 0};
    const bool stalled = !reset && in->dt > (float)GARMENT_MAX_SUBSTEPS * step;
    if (reset) {
        a->velocity_known = false;
    } else if (in->dt > 1e-5F) {
        float inv_dt = 1.0F / in->dt;
        for (int k = 0; k < 3; ++k) world_vel[k] = (root_t[k] - a->origin[k]) * inv_dt;
        quat_angular_velocity(a->root_q, root_q, inv_dt, world_omega);
        if (a->velocity_known && !stalled) {
            for (int k = 0; k < 3; ++k) {
                world_accel[k] = (world_vel[k] - a->prev_vel[k]) * inv_dt;
                world_alpha[k] = (world_omega[k] - a->prev_omega[k]) * inv_dt;
            }
        }
        memcpy(a->prev_vel, world_vel, sizeof a->prev_vel);
        memcpy(a->prev_omega, world_omega, sizeof a->prev_omega);
        a->velocity_known = !stalled;
    }

    GarmentStats *stats = &a->stats;
    stats->max_strain = stats->max_displacement_m = 0;
    stats->max_distance_excess_m = stats->backstop_depth_m = stats->held_depth_m = stats->penetration_m = 0;
    stats->held_vertices = 0;
    stats->finite = true;
    stats->surface_faces = 0;
    for (int i = 0; i < set->cone_count; ++i) scratch.cones[i] = (ClothCone){(uint8_t)set->cones[i].a, (uint8_t)set->cones[i].b};
    ClothShapes shapes = {.spheres = scratch.spheres, .sphere_count = set->sphere_count, .cones = scratch.cones,
                          .cone_count = set->cone_count, .convexes = scratch.convexes, .convex_count = in->convex_count};

    /* The frame pose: every piece's frame reference, its posed spheres, and the whole state on a reset. */
    interpolate_joints(a, in->pose, 1.0F);
    skin_matrices(a);
    pose_spheres(a, scratch.frame_spheres);
    const Blend at_frame = blend_at(a, weights, 1.0F);
    for (int p = 0; p < set->piece_count; ++p) {
        GarmentPiece *s = &a->pieces[p];
        runtime_max_distance(&set->pieces[p], in, s->r);
        if (!evaluate_reference(&set->pieces[p], &at_frame, s->r, s->frame, s->frame_backstop, &s->frame_blended))
            return false;
    }
    if (reset || kinematic) {
        memcpy(a->spheres, scratch.frame_spheres, (size_t)set->sphere_count * sizeof a->spheres[0]);
        for (int i = 0; i < set->sphere_count; ++i) memcpy(a->spheres[i].prev, a->spheres[i].c, sizeof a->spheres[i].prev);
        memcpy(scratch.spheres, a->spheres, (size_t)set->sphere_count * sizeof scratch.spheres[0]);
        if (!local_convexes(a, in, root_q, root_t)) return false;
        for (int p = 0; p < set->piece_count; ++p) {
            const GarmentAsset *g = &set->pieces[p];
            GarmentPiece *s = &a->pieces[p];
            const ClothBackstop *bs = s->frame_blended ? s->frame_backstop : NULL;
            if (!cloth_reset(&s->cloth, g->mesh, &g->material, s->frame, s->r, bs, &shapes)) return false;
            for (int i = 0; i < g->mesh->vertices; ++i) memcpy(s->step[i], s->frame[i].x, sizeof s->step[i]);
            if (in->measure) {
                ClothMetrics mt = cloth_measure(&s->cloth, g->mesh, &g->material, s->frame, s->r, bs, &shapes);
                record_measure(stats, &mt);
            }
        }
        steps = reset ? 0 : steps;
        if (kinematic) {
            memcpy(a->sim_root_q, root_q, sizeof root_q);
            memcpy(a->sim_root_t, root_t, sizeof root_t);
        }
    }
    shapes.convex_move = (const float (*)[4])scratch.move;
    for (int k = 0; k < steps && !kinematic; ++k) {
        float u = clamped_dt > 1e-6F ? fminf(1.0F, ((float)(k + 1) * step - a->remainder) / clamped_dt) : 1.0F;
        const bool at_frame_pose = u >= 1.0F - 1e-6F;
        float q[4], t[3];
        if (at_frame_pose) {
            memcpy(q, root_q, sizeof q);
            memcpy(t, root_t, sizeof t);
        } else {
            slerp(a->root_q, root_q, u, q);
            for (int i = 0; i < 3; ++i) t[i] = a->root_t[i] + u * (root_t[i] - a->root_t[i]);
        }
        if (!local_convexes(a, in, q, t)) return false;
        if (at_frame_pose) {
            memcpy(scratch.spheres, scratch.frame_spheres, (size_t)set->sphere_count * sizeof scratch.spheres[0]);
        } else {
            interpolate_joints(a, in->pose, u);
            skin_matrices(a);
            pose_spheres(a, scratch.spheres);
        }
        /* A frame can end between substeps; the next substep sweeps from the last solved centres. */
        for (int i = 0; i < set->sphere_count; ++i) memcpy(scratch.spheres[i].prev, a->spheres[i].c, sizeof scratch.spheres[i].prev);
        mat3 r_sub;
        glm_quat_mat3(q, r_sub);
        ClothFrame frame = {0};
        for (int i = 0; i < 3; ++i) {
            frame.linear_vel[i] = glm_vec3_dot(r_sub[i], world_vel);
            frame.linear_accel[i] = glm_vec3_dot(r_sub[i], world_accel);
            frame.angular_vel[i] = glm_vec3_dot(r_sub[i], world_omega);
            frame.angular_accel[i] = glm_vec3_dot(r_sub[i], world_alpha);
        }
        const Blend at_step = at_frame_pose ? at_frame : blend_at(a, weights, u);
        const bool last_substep = k + 1 == steps;
        for (int p = 0; p < set->piece_count; ++p) {
            const GarmentAsset *g = &set->pieces[p];
            GarmentPiece *s = &a->pieces[p];
            const ClothReference *ref_use = s->frame;
            const ClothBackstop *bs = s->frame_blended ? s->frame_backstop : NULL;
            if (!at_frame_pose) {
                bool blended;
                if (!evaluate_reference(g, &at_step, s->r, scratch.ref, scratch.backstop, &blended)) return false;
                ref_use = scratch.ref;
                bs = blended ? scratch.backstop : NULL;
            }
            frame.linear_inertia = g->linear_inertia;
            frame.angular_inertia = g->angular_inertia;
            cloth_step(&s->cloth, g->mesh, &g->material, step, &frame, ref_use, s->r, bs, &shapes);
            if (!s->cloth.frame_valid) {
                stats->finite = false;
                return false;
            }
            if (last_substep) {
                for (int i = 0; i < g->mesh->vertices; ++i) memcpy(s->step[i], ref_use[i].x, sizeof s->step[i]);
                if (in->measure) {
                    ClothMetrics mt = cloth_measure(&s->cloth, g->mesh, &g->material, ref_use, s->r, bs, &shapes);
                    record_measure(stats, &mt);
                }
            }
        }
        memcpy(a->spheres, scratch.spheres, (size_t)set->sphere_count * sizeof a->spheres[0]);
        memcpy(a->sim_root_q, q, sizeof q);
        memcpy(a->sim_root_t, t, sizeof t);
    }
    if (!stats->finite) return false;
    memcpy(a->previous, scratch.current, (size_t)a->chain_count * sizeof a->previous[0]);
    memcpy(a->corrective_weight, weights, (size_t)set->corrective_count * sizeof a->corrective_weight[0]);
    memcpy(a->root_q, root_q, sizeof root_q);
    memcpy(a->root_t, root_t, sizeof root_t);
    a->primed = true;
    stats->steps = (reset ? 0U : stats->steps) + (kinematic ? 0U : (unsigned)steps);
    a->remainder = reset ? 0.0F : fmaxf(0.0F, elapsed - (float)steps * step);
    memcpy(a->origin, root_t, sizeof a->origin);
    return true;
}

static bool prepare_vertex_frames(GarmentActor *a) {
    if (a->palette_count) return true;
    int total_verts = 0;
    for (int p = 0; p < a->set->piece_count; ++p) total_verts += a->set->pieces[p].mesh->vertices;
    if (total_verts <= 0) return false;
    ClothVertexBasis *basis = calloc((size_t)total_verts, sizeof *basis);
    nt_skeletal_mat34_t *frames = calloc((size_t)total_verts, sizeof *frames);
    if (!basis || !frames) {
        free(basis);
        free(frames);
        return false;
    }
    int offset = 0;
    for (int p = 0; p < a->set->piece_count; ++p) {
        const ClothMesh *m = a->set->pieces[p].mesh;
        if (!cloth_vertex_frames_prepare(m, scratch.basis)) {
            free(basis);
            free(frames);
            return false;
        }
        memcpy(basis + offset, scratch.basis, (size_t)m->vertices * sizeof *basis);
        offset += m->vertices;
    }
    a->vertex_basis = basis;
    a->palette = frames;
    a->palette_count = total_verts;
    return true;
}

bool garment_actor_update(GarmentActor *a, const GarmentSet *set, const nt_skeletal_skeleton_t *skel,
                          const GarmentInput *in) {
    if (!a) return false;
    if (!simulate(a, set, skel, in)) {
        a->primed = false;
        return false;
    }
    if (!in->render) return true;
    if (!prepare_vertex_frames(a)) return false;
    int offset = 0;
    for (int p = 0; p < set->piece_count; ++p) {
        const ClothMesh *m = set->pieces[p].mesh;
        const GarmentPiece *piece = &a->pieces[p];
        for (int v = 0; v < m->vertices; ++v) {
            float d2 = 0.0F;
            for (int k = 0; k < 3; ++k) {
                float d = piece->cloth.x[v][k] - piece->step[v][k];
                d2 += d * d;
                /* The frame can end between substeps: the offset from the last substep's reference rides on the
                   frame's reference, so kinematic vertices sit exactly on the frame pose. */
                scratch.dressed[v][k] = d + piece->frame[v].x[k];
            }
            a->stats.max_displacement_m = fmaxf(a->stats.max_displacement_m, sqrtf(d2));
        }
        if (!cloth_vertex_quats_eval(m, a->vertex_basis + offset, scratch.dressed, scratch.mats)) return false;
        for (int v = 0; v < m->vertices; ++v) memcpy(&a->palette[offset + v], scratch.mats[v], sizeof a->palette[0]);
        offset += m->vertices;
    }
    return true;
}

bool garment_actor_piece(const GarmentActor *a, int piece, const ClothState **cloth, const ClothReference **reference) {
    if (!a || !a->primed || !a->pieces || piece < 0 || piece >= a->set->piece_count) return false;
    if (cloth) *cloth = &a->pieces[piece].cloth;
    if (reference) *reference = a->pieces[piece].frame;
    return true;
}

const ClothBackstop *garment_actor_backstop(const GarmentActor *a, int piece) {
    if (!a || !a->primed || !a->pieces || piece < 0 || piece >= a->set->piece_count) return NULL;
    const GarmentPiece *s = &a->pieces[piece];
    return s->frame_blended ? s->frame_backstop : a->set->pieces[piece].mesh->backstop;
}

bool garment_actor_debug_lines(const GarmentActor *actor, const nt_skeletal_skeleton_t *skel,
                              const nt_skeletal_mat34_t *pose, unsigned layers, int weight_joint,
                              ClothDebugLine emit, void *user) {
    if (!skel || !pose || !emit || weight_joint >= skel->joint_count) return false;
    if (layers & CLOTH_DEBUG_SKELETON) {
        if (!skel->parent) return false;
        for (int j = 0; j < skel->joint_count; ++j) {
            uint16_t parent = skel->parent[j];
            if (parent >= skel->joint_count) continue;
            float a[3], b[3];
            for (int k = 0; k < 3; ++k) {
                a[k] = pose[parent].r[k][3];
                b[k] = pose[j].r[k][3];
            }
            cloth_debug_bone(a, b, emit, user);
        }
    }
    const unsigned cloth_layers = CLOTH_DEBUG_WEIGHTS | CLOTH_DEBUG_TETHERS | CLOTH_DEBUG_SHAPES |
                                  CLOTH_DEBUG_REFERENCE | CLOTH_DEBUG_MAX_DISTANCE | CLOTH_DEBUG_BACKSTOP;
    if (!(layers & cloth_layers)) return true;
    if (!actor || !actor->primed || !actor->pieces || actor->rig != skel->rig_compat_id.value) return false;
    const GarmentSet *set = actor->set;
    if (layers & CLOTH_DEBUG_SHAPES) {
        bool in_cone[CLOTH_SHAPES] = {0};
        for (int i = 0; i < set->cone_count; ++i) {
            in_cone[set->cones[i].a] = in_cone[set->cones[i].b] = true;
            cloth_debug_cone(&actor->spheres[set->cones[i].a], &actor->spheres[set->cones[i].b], emit, user);
        }
        for (int i = 0; i < set->sphere_count; ++i)
            if (!in_cone[i]) cloth_debug_cone(&actor->spheres[i], &actor->spheres[i], emit, user);
    }
    int offset = 0;
    for (int p = 0; p < set->piece_count; ++p) {
        const GarmentAsset *asset = &set->pieces[p];
        const GarmentPiece *piece = &actor->pieces[p];
        const int n = asset->mesh->vertices;
        if (layers & (CLOTH_DEBUG_WEIGHTS | CLOTH_DEBUG_REFERENCE | CLOTH_DEBUG_MAX_DISTANCE | CLOTH_DEBUG_BACKSTOP)) {
            if (!actor->palette || offset + n > actor->palette_count) return false;
            float *weights = scratch.weights, (*display)[3] = scratch.display;
            float largest = 0.0F;
            for (int i = 0; i < n; ++i) largest = fmaxf(largest, piece->r[i]);
            for (int i = 0; i < n; ++i) {
                memcpy(display[i], actor->palette[offset + i].r[0], sizeof display[i]);
                /* Without a joint the layer shows the runtime max distance, relative to its largest. */
                weights[i] = weight_joint < 0 && largest > 0.0F ? piece->r[i] / largest : 0.0F;
                if (weight_joint < 0) continue;
                for (int j = 0; j < 4; ++j) {
                    int slot = actor->joint[asset->skin[i].bone[j]];
                    if (slot >= 0 && actor->chain[slot] == weight_joint) weights[i] += asset->skin[i].weight[j];
                }
            }
            if (layers & CLOTH_DEBUG_WEIGHTS)
                cloth_debug_mesh(asset->mesh, display, weights, CLOTH_DEBUG_WEIGHTS, emit, user);
            cloth_debug_reference(asset->mesh, display, piece->frame, piece->r,
                                  piece->frame_blended ? piece->frame_backstop : NULL, layers, emit, user);
        }
        offset += n;
        if (layers & CLOTH_DEBUG_TETHERS) cloth_debug_mesh(asset->mesh, piece->cloth.x, NULL, CLOTH_DEBUG_TETHERS, emit, user);
    }
    return true;
}
