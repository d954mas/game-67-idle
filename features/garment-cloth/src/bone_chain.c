#include "../include/garment/bone_chain.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* The step integrates each particle as a damped spring around its animated position, in world
 * space and relative coordinates: inertia enters as the change of the anchor's velocity (body
 * travel and turn smoothed, clip motion as sampled), so nothing is differentiated twice. Then
 * neighbour links, colliders, link lengths and angle limits are enforced in that order. */

static const float G = 9.81F;
static const float JOINT_SPEED_MAX = 6.0F; /* m/s: a pose snap between clips is not a swing */
static const float ROOT_SMOOTH_S = 0.035F; /* per stage: physics steps reach the renderer unevenly */
static const float FRAME_MAX_S = 0.25F;
static const float CLIP_SMOOTH_S = 0.025F;
static const float PUSH_SPEED = 3.0F; /* m/s when the preset gives none: a thigh surface in a sprint */
static const float FOLLOW_RELEASE_S = 0.15F; /* time constant of a follow_skin panel falling off a receding thigh */
static const float SEATED_LAP_LOFT = 0.025F; /* m: a seated lap panel lies this much further off the thigh than it hangs */
static const float SEAT_EDGE_ROUND = 0.05F; /* m: width and depth of the cushion's rounded edge */

typedef float V3[3];

static float dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static float len(const float *a) { return sqrtf(dot(a, a)); }
static void sub(const float *a, const float *b, float *o) { for (int i = 0; i < 3; i++) o[i] = a[i] - b[i]; }
static void add_scaled(float *o, const float *a, float s) { for (int i = 0; i < 3; i++) o[i] += a[i] * s; }
static void cross(const float *a, const float *b, float *o) {
    const float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    o[0] = x, o[1] = y, o[2] = z;
}
static int normalize(float *a) {
    const float n = len(a);
    if (!(n > 1e-9F)) return 0;
    for (int i = 0; i < 3; i++) a[i] /= n;
    return 1;
}
static float clampf(float v, float lo, float hi) { return isfinite(v) ? fminf(hi, fmaxf(lo, v)) : 0; }
/* r (row-major 3x3) times v, and its transpose. */
static void mul(const float *r, const float *v, float *o) {
    const float x = r[0] * v[0] + r[1] * v[1] + r[2] * v[2], y = r[3] * v[0] + r[4] * v[1] + r[5] * v[2],
                z = r[6] * v[0] + r[7] * v[1] + r[8] * v[2];
    o[0] = x, o[1] = y, o[2] = z;
}
static void mul_t(const float *r, const float *v, float *o) {
    const float x = r[0] * v[0] + r[3] * v[1] + r[6] * v[2], y = r[1] * v[0] + r[4] * v[1] + r[7] * v[2],
                z = r[2] * v[0] + r[5] * v[1] + r[8] * v[2];
    o[0] = x, o[1] = y, o[2] = z;
}
static void matmul(const float *a, const float *b, float *o) {
    float t[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) t[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    memcpy(o, t, sizeof t);
}
static void matmul_tb(const float *a, const float *b, float *o) { /* a * b^T */
    float t[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) t[i * 3 + j] = a[i * 3] * b[j * 3] + a[i * 3 + 1] * b[j * 3 + 1] + a[i * 3 + 2] * b[j * 3 + 2];
    memcpy(o, t, sizeof t);
}
static void matmul_ta(const float *a, const float *b, float *o) { /* a^T * b */
    float t[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) t[i * 3 + j] = a[i] * b[j] + a[3 + i] * b[3 + j] + a[6 + i] * b[6 + j];
    memcpy(o, t, sizeof t);
}

/* Rotation of a 3x4 row-major joint matrix with unit columns, and its translation. */
static void joint_rot(const float *m, float *r) {
    for (int c = 0; c < 3; c++) {
        float col[3] = {m[c], m[4 + c], m[8 + c]};
        if (!normalize(col)) col[0] = c == 0, col[1] = c == 1, col[2] = c == 2;
        for (int i = 0; i < 3; i++) r[i * 3 + c] = col[i];
    }
}
static void joint_pos(const float *m, float *p) { p[0] = m[3], p[1] = m[7], p[2] = m[11]; }

static void orthonormalize(float *r) {
    float x[3] = {r[0], r[3], r[6]}, y[3] = {r[1], r[4], r[7]}, z[3];
    if (!normalize(x)) x[0] = 1, x[1] = x[2] = 0;
    add_scaled(y, x, -dot(x, y));
    if (!normalize(y)) {
        const float up[3] = {0, 1, 0}, side[3] = {0, 0, 1};
        cross(fabsf(x[1]) < 0.9F ? up : side, x, y);
        normalize(y);
    }
    cross(x, y, z);
    for (int i = 0; i < 3; i++) r[i * 3] = x[i], r[i * 3 + 1] = y[i], r[i * 3 + 2] = z[i];
}

/* Column-major model-to-world into a rotation (row-major, orthonormal) and a translation. */
static void world_split(const float *w, float *r, float *t) {
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) r[i * 3 + j] = w[j * 4 + i];
    orthonormalize(r);
    t[0] = w[12], t[1] = w[13], t[2] = w[14];
}

/* Smallest rotation turning unit a onto unit b. */
static void min_arc(const float *a, const float *b, float *r) {
    float v[3];
    cross(a, b, v);
    const float c = dot(a, b);
    if (c < -0.9999F) {
        float axis[3], any[3] = {1, 0, 0};
        if (fabsf(a[0]) > 0.9F) any[0] = 0, any[1] = 1;
        cross(a, any, axis);
        normalize(axis);
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) r[i * 3 + j] = 2 * axis[i] * axis[j] - (i == j);
        return;
    }
    const float k = 1.0F / (1.0F + c);
    const float vx[9] = {0, -v[2], v[1], v[2], 0, -v[0], -v[1], v[0], 0};
    float vx2[9];
    matmul(vx, vx, vx2);
    for (int i = 0; i < 9; i++) r[i] = (i % 4 == 0) + vx[i] + vx2[i] * k;
}

/* Rotation by `angle` about unit `axis` (row-major). */
static void axis_angle(const float *axis, float angle, float *out) {
    const float c = cosf(angle), s = sinf(angle), t = 1 - c;
    const float x = axis[0], y = axis[1], z = axis[2];
    const float m[9] = {t * x * x + c, t * x * y - s * z, t * x * z + s * y, t * x * y + s * z, t * y * y + c,
                        t * y * z - s * x, t * x * z - s * y, t * y * z + s * x, t * z * z + c};
    memcpy(out, m, sizeof m);
}

/* A per-link scale from the preset: 0 (left out) reads as 1. */
static float scale_of(float v) { return v > 0 ? v : 1.0F; }

static float wrap_pi(float a) {
    a = fmodf(a, 6.28318531F);
    if (a > 3.14159265F) a -= 6.28318531F;
    if (a < -3.14159265F) a += 6.28318531F;
    return a;
}

size_t lin_chains_size(void) { return sizeof(LinChains); }

static int inverse_vector(const float *m, const float *v, float *out) {
    const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    const float det = a * (e*i-f*h) - b * (d*i-f*g) + c * (d*h-e*g);
    if (!isfinite(det) || fabsf(det) < 1e-10F) return 0;
    out[0] = ((e*i-f*h)*v[0] + (c*h-b*i)*v[1] + (b*f-c*e)*v[2]) / det;
    out[1] = ((f*g-d*i)*v[0] + (a*i-c*g)*v[1] + (c*d-a*f)*v[2]) / det;
    out[2] = ((d*h-e*g)*v[0] + (b*g-a*h)*v[1] + (a*e-b*d)*v[2]) / det;
    return 1;
}

static int bind_surface(LinChains *s, LinJointFind find, void *user, const float (*rest)[12], int count) {
    const LinSurfaceDef *surface = s->preset->surface;
    if (!surface) return 0;
    float (*bind)[3] = s->surface_scratch.base;
    s->surface_invalid = 0;
    memset(s->surface_bind_area, 0, sizeof s->surface_bind_area);
    if (!surface->samples || surface->count < 0 || surface->count > LIN_SURFACE_MAX) return 1;
    if (!isfinite(surface->feedback) || surface->feedback < 0 || surface->feedback > 1) return 1;
    for (int i = 0; i < s->preset->collider_count && i < LIN_COLLIDER_MAX; i++)
        for (int e = 0; e < 2; e++)
            if (!isfinite(s->preset->collider[i].surface_radius[e]) || s->preset->collider[i].surface_radius[e] < 0) return 1;
    if (surface->triangle_count < 0 || surface->triangle_count > LIN_SURFACE_TRIANGLE_MAX ||
        (surface->triangle_count && !surface->triangles)) return 1;
    for (int n = 0; n < surface->triangle_count; n++)
        for (int v = 0; v < 3; v++)
            if (surface->triangles[n].sample[v] >= surface->count) return 1;
    if (!isfinite(surface->max_offset) || surface->max_offset <= 0 || !isfinite(surface->max_stretch) || surface->max_stretch <= 0 ||
        !isfinite(surface->margin) || surface->margin < 0 || !isfinite(surface->release) || surface->release < 0) return 1;
    for (int n = 0; n < surface->count; n++) {
        const LinSurfaceSample *sample = &surface->samples[n];
        for (int axis = 0; axis < 3; axis++)
            if (!isfinite(sample->position[axis]) || !isfinite(sample->normal[axis])) return 1;
        float normal[3], u[3], v[3];
        memcpy(normal, sample->normal, sizeof normal);
        if (!normalize(normal)) return 1;
        const float axis[3] = {fabsf(normal[0]) < 0.8F ? 1.0F : 0.0F, fabsf(normal[0]) < 0.8F ? 0.0F : 1.0F, 0};
        cross(normal, axis, u);
        normalize(u);
        cross(normal, u, v);
        float sum = 0;
        for (int w = 0; w < 4; w++) {
            s->surface_joint[n][w] = s->surface_chain[n][w] = s->surface_link[n][w] = -1;
            if (!isfinite(sample->weight[w]) || sample->weight[w] < 0) return 1;
            if (sample->weight[w] == 0) continue;
            if (!sample->joint[w]) return 1;
            const int j = find(user, sample->joint[w]);
            if (j < 0 || j >= count) return 1;
            const float *point = sample->separate_bind ? sample->bind_position[w] : sample->position;
            for (int k = 0; k < 3; k++) if (!isfinite(point[k])) return 1;
            float delta[3] = {point[0]-rest[j][3], point[1]-rest[j][7], point[2]-rest[j][11]};
            if (!inverse_vector(rest[j], delta, s->surface_local[n][w]) ||
                !inverse_vector(rest[j], u, s->surface_tangent[n][0][w]) ||
                !inverse_vector(rest[j], v, s->surface_tangent[n][1][w])) return 1;
            s->surface_joint[n][w] = j;
            sum += sample->weight[w];
            for (int c = 0; c < s->chain_count; c++)
                for (int k = 0; k < s->links[c]; k++)
                    if (s->joint[c][k] == j) s->surface_chain[n][w] = c, s->surface_link[n][w] = k;
        }
        if (fabsf(sum - 1) > 1e-4F) return 1;
        memset(bind[n], 0, sizeof bind[n]);
        for (int w = 0; w < 4; w++) {
            if (!(sample->weight[w] > 0)) continue;
            const float *m = rest[s->surface_joint[n][w]];
            for (int i = 0; i < 3; i++)
                bind[n][i] += sample->weight[w] * (dot(m + i * 4, s->surface_local[n][w]) + m[i * 4 + 3]);
        }
    }
    for (int t = 0; t < surface->triangle_count; t++) {
        const unsigned short *vertices = surface->triangles[t].sample;
        float ab[3], ac[3], area[3], normal[3];
        sub(bind[vertices[1]], bind[vertices[0]], ab);
        sub(bind[vertices[2]], bind[vertices[0]], ac);
        cross(ab, ac, area);
        for (int axis = 0; axis < 3; axis++)
            normal[axis] = surface->samples[vertices[0]].normal[axis] + surface->samples[vertices[1]].normal[axis] +
                           surface->samples[vertices[2]].normal[axis];
        const float area_length = len(area);
        if (!isfinite(area_length) || area_length <= 1e-8F || !normalize(normal)) return 1;
        const float signed_area = dot(area, normal);
        if (!isfinite(signed_area) || signed_area <= 1e-8F) return 1;
        s->surface_bind_area[t] = signed_area;
    }
    s->surface_count = surface->count;
    return 0;
}

int lin_chains_bind(LinChains *s, const LinChainPreset *preset, LinJointFind find, void *user,
                    const float (*rest)[12], int joint_count) {
    memset(s, 0, sizeof *s);
    if (!preset || !find || !rest || joint_count <= 0 || preset->chain_count < 0 || preset->chain_count > LIN_CHAIN_MAX ||
        preset->collider_count < 0 || preset->collider_count > LIN_COLLIDER_MAX ||
        preset->neighbour_count < 0 || preset->neighbour_count > LIN_NEIGHBOUR_MAX) return 1;
    if (!GARMENT_CHAIN_SURFACE && preset->surface) return 1;
    s->preset = preset;
    int missing = 0;
    const int known = joint_count;
#define FIND(name) ((name) ? find(user, (name)) : -1)
    for (int c = 0; c < preset->chain_count && c < LIN_CHAIN_MAX; c++) {
        const LinChainDef *d = &preset->chain[c];
        int ok = 1;
        s->parent[c] = FIND(d->parent);
        ok &= s->parent[c] >= 0 && s->parent[c] < known;
        int n = 0;
        for (int k = 0; k < LIN_CHAIN_LINKS && d->joint[k]; k++, n++) {
            s->joint[c][k] = FIND(d->joint[k]);
            ok &= s->joint[c][k] >= 0 && s->joint[c][k] < known;
        }
        for (int k = 0; k < n; k++) ok &= isfinite(d->gravity_frame[k]) && d->gravity_frame[k] >= 0 && d->gravity_frame[k] <= 1;
        const char *const sources[LIN_FOLLOW_SOURCES] = {d->follow, d->follow_skin ? d->follow_alt : NULL,
                                                          d->follow_skin ? d->follow_lower[0] : NULL,
                                                          d->follow_skin ? d->follow_lower[1] : NULL};
        for (int j = 0; j < LIN_FOLLOW_SOURCES; j++) {
            s->follow_src[c][j] = sources[j] ? FIND(sources[j]) : -1;
            if (sources[j] && (s->follow_src[c][j] < 0 || s->follow_src[c][j] >= known)) ok = 0;
        }
        s->follow[c] = s->follow_src[c][0];
        for (int j = 0; j < 2; j++) {
            /* The thigh's knee by the rig's naming (..UpLeg -> ..Leg): a seated panel follows the thigh only to it. */
            char knee[96];
            const char *up = sources[j] ? strstr(sources[j], "UpLeg") : NULL;
            s->follow_knee[c][j] = -1;
            if (up != NULL && (size_t)(up - sources[j]) + 4 < sizeof knee) {
                (void)snprintf(knee, sizeof knee, "%.*sLeg%s", (int)(up - sources[j]), sources[j], up + 5);
                const int k = FIND(knee);
                s->follow_knee[c][j] = k >= 0 && k < known ? k : -1;
            }
        }
        if (!ok || n == 0) {
            missing++;
            s->links[c] = 0;
            continue;
        }
        s->links[c] = n;
        float rp[9], rl[9], head[3], tail[3];
        joint_rot(rest[s->parent[c]], rp);
        for (int k = 0; k < n; k++) {
            joint_pos(rest[s->joint[c][k]], head);
            if (k + 1 < n) joint_pos(rest[s->joint[c][k + 1]], tail);
            else memcpy(tail, d->tail, sizeof tail);
            float link[3];
            sub(tail, head, link);
            s->length[c][k] = fmaxf(1e-3F, len(link));
            if (k + 1 == n) {
                joint_rot(rest[s->joint[c][k]], rl);
                mul_t(rl, link, s->tail_local[c]);
            }
        }
        float out[3] = {d->out[0], d->out[1], d->out[2]}, down[3] = {0, -1, 0};
        if (!normalize(out)) out[1] = 1;
        mul_t(rp, out, s->out_local[c]);
        mul_t(rp, down, s->down_local[c]);
        for (int j = 0; j < LIN_FOLLOW_SOURCES; j++) {
            if (s->follow_src[c][j] < 0) continue;
            float rf[9], tf[3], p[3];
            joint_rot(rest[s->follow_src[c][j]], rf);
            matmul_ta(rp, rf, s->follow_rest[c][j]);
            joint_pos(rest[s->follow_src[c][j]], tf);
            for (int k = 0; k <= n; k++) {
                if (k < n) joint_pos(rest[s->joint[c][k]], p);
                else memcpy(p, d->tail, sizeof p);
                sub(p, tf, p);
                mul_t(rf, p, s->follow_local[c][j][k]);
            }
        }
        for (int j = 0; j < 2; j++) {
            if (s->follow_knee[c][j] < 0) continue;
            float rk[9], tk[3], p[3];
            joint_rot(rest[s->follow_knee[c][j]], rk);
            joint_pos(rest[s->follow_knee[c][j]], tk);
            for (int k = 0; k <= n; k++) {
                if (k < n) joint_pos(rest[s->joint[c][k]], p);
                else memcpy(p, d->tail, sizeof p);
                sub(p, tk, p);
                mul_t(rk, p, s->knee_local[c][j][k]);
            }
        }
    }
    s->chain_count = preset->chain_count < LIN_CHAIN_MAX ? preset->chain_count : LIN_CHAIN_MAX;
    for (int i = 0; i < preset->collider_count && i < LIN_COLLIDER_MAX; i++) {
        const LinColliderDef *d = &preset->collider[i];
        for (int e = 0; e < 2; e++) {
            const char *name = e == 0 ? d->joint : (d->joint_end ? d->joint_end : d->joint);
            const int j = FIND(name);
            s->collider_joint[i][e] = j >= 0 && j < known ? j : -1;
            if (s->collider_joint[i][e] < 0) {
                missing += e == 0 || d->joint_end != NULL;
                continue;
            }
            float r[9];
            joint_rot(rest[j], r);
            mul_t(r, e == 1 && d->joint_end ? d->offset_end : d->offset, s->collider_local[i][e]);
        }
    }
#undef FIND
    missing += bind_surface(s, find, user, rest, joint_count);
    s->ready = 1;
    return missing;
}

void lin_chains_reset(LinChains *s) {
    s->primed = 0;
    s->surface_previous_valid = 0;
    memset(s->surface_offset, 0, sizeof s->surface_offset);
}

void lin_chains_set_ground(LinChains *s, float world_y) {
    s->ground_set = isfinite(world_y);
    s->ground_y = s->ground_set ? world_y : 0;
}

/* Model-space animated particle targets of chain c: [0] the root head, [k+1] the tail of link k. */
static void targets(const LinChains *s, int c, const float (*model)[12], V3 *t) {
    const int n = s->links[c];
    for (int k = 0; k < n; k++) joint_pos(model[s->joint[c][k]], t[k]);
    float r[9], tip[3];
    joint_rot(model[s->joint[c][n - 1]], r);
    mul(r, s->tail_local[c], tip);
    for (int i = 0; i < 3; i++) t[n][i] = t[n - 1][i] + tip[i];
}

/* Gravity cancels parent tilt while preserving each segment's authored flare around its bind down axis. */
static void gravity_targets(const LinChains *s, int c, const float *world_rotation, const float *parent_rotation,
                            const V3 *anim, V3 *limit) {
    const int n = s->links[c];
    const LinChainDef *d = &s->preset->chain[c];
    int enabled = 0;
    for (int k = 0; k < n; k++) enabled |= d->gravity_frame[k] > 0;
    if (!enabled) {
        memcpy(limit, anim, sizeof(V3) * (size_t)(n + 1));
        return;
    }
    const float world_down[3] = {0, -1, 0};
    float down[3], animated_down[3], axis[3], turn[9];
    mul_t(world_rotation, world_down, down);
    mul(parent_rotation, s->down_local[c], animated_down);
    if (!normalize(down)) down[1] = -1;
    if (!normalize(animated_down)) memcpy(animated_down, down, sizeof animated_down);
    cross(animated_down, down, axis);
    const float sine = len(axis), cosine = clampf(dot(animated_down, down), -1, 1);
    if (sine > 1e-6F) {
        for (int i = 0; i < 3; i++) axis[i] /= sine;
    } else if (cosine < 0) {
        const float any[3] = {fabsf(animated_down[0]) < 0.9F ? 1.0F : 0.0F,
                              fabsf(animated_down[0]) < 0.9F ? 0.0F : 1.0F, 0};
        cross(animated_down, any, axis);
        normalize(axis);
    } else {
        axis[0] = 1, axis[1] = axis[2] = 0;
    }
    const float tilt = sine > 1e-6F ? atan2f(sine, cosine) : cosine < 0 ? 3.14159265F : 0;
    memcpy(limit[0], anim[0], sizeof limit[0]);
    for (int k = 0; k < n; k++) {
        float dir[3];
        sub(anim[k + 1], anim[k], dir);
        if (!normalize(dir)) memcpy(dir, down, sizeof dir);
        const float weight = d->gravity_frame[k];
        if (weight > 0 && tilt > 0) axis_angle(axis, tilt * weight, turn), mul(turn, dir, dir);
        for (int i = 0; i < 3; i++) limit[k + 1][i] = limit[k][i] + dir[i] * s->length[c][k];
    }
}

static void collider_points(const LinChains *s, int i, const float (*model)[12], V3 *p) {
    for (int e = 0; e < 2; e++) {
        const int j = s->collider_joint[i][e] >= 0 ? s->collider_joint[i][e] : s->collider_joint[i][0];
        float r[9], o[3];
        joint_rot(model[j], r);
        mul(r, s->collider_local[i][e], o);
        joint_pos(model[j], p[e]);
        for (int k = 0; k < 3; k++) p[e][k] += o[k];
    }
}

/* Pushes x out of the capsule by at most `most` metres, so a contact presses the cloth away over a
 * few steps instead of teleporting it. */
static void push_out(float *x, const float *a, const float *b, float ra, float rb, float radius, float most, const float *outward) {
    float ab[3], ax[3];
    sub(b, a, ab);
    sub(x, a, ax);
    const float l2 = dot(ab, ab);
    const float t = l2 > 1e-9F ? clampf(dot(ax, ab) / l2, 0, 1) : 0;
    float c[3] = {a[0] + ab[0] * t, a[1] + ab[1] * t, a[2] + ab[2] * t}, n[3];
    const float reach = ra + (rb - ra) * t + radius;
    sub(x, c, n);
    const float d = len(n);
    if (d >= reach) return;
    if (d < 1e-6F) return; /* on the axis: no direction to push; the length constraint recovers */
    for (int i = 0; i < 3; i++) n[i] /= d;
    /* A one-sided chain leaves on its outer side even when a fast limb has passed its centre. */
    if (outward && dot(n, outward) < 0) add_scaled(n, outward, -2 * dot(n, outward));
    const float depth = fminf(reach - d, most);
    add_scaled(x, n, depth);
}

typedef struct {
    float wr[9], wt[3];            /* world rotation and translation, this frame */
    float pw[9], pt[3];            /* previous frame */
    V3 tgt[LIN_CHAIN_MAX][LIN_CHAIN_LINKS + 1];  /* followed targets, model space, this frame */
    V3 anim[LIN_CHAIN_MAX][LIN_CHAIN_LINKS + 1]; /* animated targets, model space, this frame */
    V3 limit[LIN_CHAIN_MAX][LIN_CHAIN_LINKS + 1]; /* gravity-frame baselines, model space, this frame */
    V3 col[LIN_COLLIDER_MAX][2];
    float parent[LIN_CHAIN_MAX][9];
} Frame;

static void world_at(const Frame *f, float s, float *r, float *t) {
    for (int i = 0; i < 9; i++) r[i] = f->pw[i] + (f->wr[i] - f->pw[i]) * s;
    orthonormalize(r);
    for (int i = 0; i < 3; i++) t[i] = f->pt[i] + (f->wt[i] - f->pt[i]) * s;
}

static void to_world(const float *r, const float *t, const float *p, float *o) {
    mul(r, p, o);
    for (int i = 0; i < 3; i++) o[i] += t[i];
}

void lin_chains_set_seat(LinChains *s, const float *seat) {
    s->seat_set = seat != NULL;
    if (seat) memcpy(s->seat, seat, sizeof s->seat);
}

/* Lifts a model-space point over the seat footprint onto the cushion top plus `radius`. The top falls away by
 * SEAT_EDGE_ROUND over the last SEAT_EDGE_ROUND inside the edge (a smoothstep bevel): with a square edge a hem
 * hanging at it is thrown the full depth up each time it crosses, falls back off, and chatters while she sits. */
static int seat_lift(const LinChains *s, float *m, float radius) {
    const float *q = s->seat;
    if (!s->seat_set) return 0;
    const float inside = fminf(fminf(m[0] - q[1], q[2] - m[0]), fminf(m[2] - q[3], q[4] - m[2]));
    if (inside < 0) return 0;
    const float u = fminf(1, inside / SEAT_EDGE_ROUND), top = q[0] + radius - SEAT_EDGE_ROUND * (1 - u * u * (3 - 2 * u));
    if (m[1] >= top) return 0;
    m[1] = top;
    return 1;
}

static void seat_lift_world(const LinChains *s, const float *wr, const float *wt, float *x, float radius) {
    float rel[3], m[3];
    sub(x, wt, rel);
    mul_t(wr, rel, m);
    if (seat_lift(s, m, radius)) to_world(wr, wt, m, x);
}

static void reseat(LinChains *s, const Frame *f, const float *world) {
    memset(s->r, 0, sizeof s->r);
    memset(s->r_prev, 0, sizeof s->r_prev);
    memset(s->u, 0, sizeof s->u);
    memset(s->root_velocity, 0, sizeof s->root_velocity);
    memset(s->yaw_rate, 0, sizeof s->yaw_rate);
    memset(s->anchor_world_v, 0, sizeof s->anchor_world_v);
    memset(s->anchor_local_v, 0, sizeof s->anchor_local_v);
    memcpy(s->prev_target, f->tgt, sizeof s->prev_target);
    memcpy(s->prev_limit, f->limit, sizeof s->prev_limit);
    for (int c = 0; c < LIN_CHAIN_MAX; c++)
        for (int k = 0; k < LIN_CHAIN_LINKS; k++) memcpy(s->step_target[c][k], f->tgt[c][k + 1], sizeof s->step_target[c][k]);
    memcpy(s->prev_collider, f->col, sizeof s->prev_collider);
    memcpy(s->prev_world, world, sizeof s->prev_world);
    s->yaw = atan2f(f->wr[2], f->wr[8]);
    s->accumulator = 0;
    s->warm = s->preset->warmup;
    s->primed = 1;
}

static void substep(LinChains *s, const Frame *f, float s1, float h, const float *drift, float spin) {
    const LinChainPreset *p = s->preset;
    const int warming = s->warm > 0;
    float wr[9], wt[3];
    world_at(f, s1, wr, wt);
    V3 x[LIN_CHAIN_MAX][LIN_CHAIN_LINKS], integrated[LIN_CHAIN_MAX][LIN_CHAIN_LINKS];
    V3 a[LIN_CHAIN_MAX][LIN_CHAIN_LINKS + 1]; /* spring targets (followed), world */
    V3 b[LIN_CHAIN_MAX][LIN_CHAIN_LINKS + 1]; /* the limit baseline, world: what limits measure from */
    const float ground = s->ground_set ? s->ground_y : wt[1];
    const float push_step = (p->push_speed > 0 ? p->push_speed : PUSH_SPEED) * h * 0.5F;
    for (int c = 0; c < s->chain_count; c++) {
        const int n = s->links[c];
        if (n == 0) continue;
        const LinChainDef *d = &p->chain[c];
        for (int k = 0; k <= n; k++) {
            float m[3], q[3];
            for (int i = 0; i < 3; i++) {
                m[i] = s->prev_target[c][k][i] + (f->tgt[c][k][i] - s->prev_target[c][k][i]) * s1;
                q[i] = s->prev_limit[c][k][i] + (f->limit[c][k][i] - s->prev_limit[c][k][i]) * s1;
            }
            to_world(wr, wt, m, a[c][k]);
            to_world(wr, wt, q, b[c][k]);
        }
        float out[3], down_now[3], gravity[3] = {0, 0, 0};
        float pr[9];
        matmul(f->wr, f->parent[c], pr);
        mul(pr, s->out_local[c], out);
        mul(pr, s->down_local[c], down_now);
        gravity[1] = -1;
        for (int i = 0; i < 3; i++) gravity[i] = (gravity[i] - down_now[i]) * d->gravity * G;
        float speed_v[3];
        for (int k = 0; k < n; k++) {
            /* Spring axes: along the animated link, its outward normal, and sideways. */
            float t[3], o[3], sd[3];
            sub(a[c][k + 1], a[c][k], t);
            if (!normalize(t)) t[1] = -1;
            memcpy(o, out, sizeof o);
            add_scaled(o, t, -dot(o, t));
            if (!normalize(o)) {
                const float any[3] = {0, 0, 1};
                cross(t, any, o);
                normalize(o);
            }
            cross(t, o, sd);
            /* Anchor velocity: smoothed body travel and turn (capped), and the clip's own motion
             * since the last sub-step, which may lie in an earlier frame. */
            float m1[3], rel[3], vl[3], vw[3];
            for (int i = 0; i < 3; i++)
                m1[i] = s->prev_target[c][k + 1][i] + (f->tgt[c][k + 1][i] - s->prev_target[c][k + 1][i]) * s1;
            float dm[3];
            sub(m1, s->step_target[c][k], dm);
            memcpy(s->step_target[c][k], m1, sizeof m1);
            mul(wr, dm, vl);
            for (int i = 0; i < 3; i++) vl[i] /= h;
            const float vn = len(vl);
            if (vn > JOINT_SPEED_MAX)
                for (int i = 0; i < 3; i++) vl[i] *= JOINT_SPEED_MAX / vn;
            mul(wr, m1, rel);
            vw[0] = drift[0] + spin * rel[2];
            vw[1] = drift[1];
            vw[2] = drift[2] - spin * rel[0];
            const float wn = len(vw);
            if (wn > p->speed_limit && wn > 0)
                for (int i = 0; i < 3; i++) vw[i] *= p->speed_limit / wn;
            memcpy(speed_v, vw, sizeof speed_v);
            /* Clips keyed at 30 Hz and played linearly kick at every key; a short low-pass
             * keeps those kicks from depending on where the frames fall. */
            const float smooth_k = 1.0F - expf(-h / CLIP_SMOOTH_S);
            float *u = s->u[c][k], *r = s->r[c][k], *vlf = s->anchor_local_v[c][k];
            for (int i = 0; i < 3; i++) {
                const float before = vlf[i];
                vlf[i] += (vl[i] - vlf[i]) * smooth_k;
                if (!warming) u[i] -= d->inertia[0] * (vw[i] - s->anchor_world_v[c][k][i]) + d->inertia[1] * (vlf[i] - before);
            }
            memcpy(s->anchor_world_v[c][k], vw, sizeof vw);
            const float side = d->side > 0 ? 1.0F : d->side < 0 ? -1.0F : 0.0F;
            const float tune = (1 + side * d->detune) * scale_of(d->link_frequency[k]);
            const float zeta = scale_of(d->link_damping[k]);
            const float wo = 6.28318531F * fmaxf(0.1F, d->frequency[0] * tune), ws = 6.28318531F * fmaxf(0.1F, d->frequency[1] * tune);
            const float zo = d->damping[0] * zeta, zs = d->damping[1] * zeta;
            const float ro = dot(r, o), rs = dot(r, sd), rt = dot(r, t), uo = dot(u, o), us = dot(u, sd), ut = dot(u, t);
            float acc[3];
            for (int i = 0; i < 3; i++) {
                acc[i] = -(wo * wo * ro + 2 * zo * wo * uo) * o[i] - (ws * ws * rs + 2 * zs * ws * us) * sd[i] -
                         (wo * wo * rt + 2 * zo * wo * ut) * t[i] + gravity[i] - d->drag * speed_v[i];
                u[i] += acc[i] * h;
                r[i] += u[i] * h;
                x[c][k][i] = a[c][k + 1][i] + r[i];
            }
        }
    }
    memcpy(integrated, x, sizeof x);
    /* Neighbour links hold the ring's spacing, so panels neither part nor cross. */
    for (int it = 0; it < 2; it++) {
        for (int l = 0; l < p->neighbour_count && l < LIN_NEIGHBOUR_MAX; l++) {
            const LinNeighbourDef *nb = &p->neighbour[l];
            if (nb->a < 0 || nb->b < 0 || nb->a >= s->chain_count || nb->b >= s->chain_count) continue;
            const int n = s->links[nb->a] < s->links[nb->b] ? s->links[nb->a] : s->links[nb->b];
            /* Stiffness is defined per 1/120 s; the same pull per second at any step rate. */
            const float pull = 1.0F - powf(1.0F - clampf(nb->stiffness, 0, 0.999F), h * 120.0F);
            for (int k = 0; k < n; k++) {
                float want[3], now[3];
                sub(a[nb->b][k + 1], a[nb->a][k + 1], want);
                sub(x[nb->b][k], x[nb->a][k], now);
                const float wl = len(want), nl = len(now);
                if (nl < 1e-6F) continue;
                const float e = (nl - wl) / nl * 0.5F * pull;
                add_scaled(x[nb->a][k], now, e);
                add_scaled(x[nb->b][k], now, -e);
            }
        }
    }
    V3 col[LIN_COLLIDER_MAX][2];
    for (int i = 0; i < p->collider_count && i < LIN_COLLIDER_MAX; i++) {
        if (s->collider_joint[i][0] < 0) continue;
        for (int e = 0; e < 2; e++) {
            float m[3];
            for (int k = 0; k < 3; k++) m[k] = s->prev_collider[i][e][k] + (f->col[i][e][k] - s->prev_collider[i][e][k]) * s1;
            to_world(wr, wt, m, col[i][e]);
        }
    }
    for (int c = 0; c < s->chain_count; c++) {
        const int n = s->links[c];
        if (n == 0) continue;
        const LinChainDef *d = &p->chain[c];
        float out[3], pr[9];
        matmul(f->wr, f->parent[c], pr);
        mul(pr, s->out_local[c], out);
        for (int k = 0; k < n; k++) {
            float *xk = x[c][k];
            /* Colliders push the particle out and the link length is restored from the (moved)
             * head; the angle limits around the baseline link come last and always hold, so a
             * leg can lift a panel only as far as its limit. */
            const float *head = k == 0 ? a[c][0] : x[c][k - 1];
            const float radius = d->radius * scale_of(d->link_radius[k]), reach = scale_of(d->link_limit[k]);
            float dir[3], t[3], o[3], sd[3];
            sub(b[c][k + 1], b[c][k], t);
            if (!normalize(t)) t[1] = -1;
            memcpy(o, out, sizeof o);
            add_scaled(o, t, -dot(o, t));
            if (!normalize(o)) {
                const float any[3] = {0, 0, 1};
                cross(t, any, o);
                normalize(o);
            }
            cross(t, o, sd);
            for (int pass = 0; pass < 2; pass++) {
                float rel[3];
                sub(xk, head, rel);
                const float sideways = dot(rel, sd);
                for (int i = 0; i < p->collider_count && i < LIN_COLLIDER_MAX; i++) {
                    if (!(d->colliders & (1u << i)) || s->collider_joint[i][0] < 0) continue;
                    const LinColliderDef *cd = &p->collider[i];
                    push_out(xk, col[i][0], cd->joint_end ? col[i][1] : col[i][0], cd->radius[0],
                             cd->joint_end ? cd->radius[1] : cd->radius[0], radius, push_step,
                             d->push_in_plane ? o : NULL);
                }
                if (p->ground && xk[1] < ground + radius) xk[1] = ground + radius;
                seat_lift_world(s, wr, wt, xk, radius);
                if (d->push_in_plane) {
                    sub(xk, head, rel);
                    add_scaled(xk, sd, sideways - dot(rel, sd));
                }
                sub(xk, head, dir);
                if (!normalize(dir)) break;
                for (int i = 0; i < 3; i++) xk[i] = head[i] + dir[i] * s->length[c][k];
            }
            sub(xk, head, dir);
            if (!normalize(dir)) memcpy(dir, t, sizeof dir);
            const float along = dot(dir, t);
            float ao = atan2f(dot(dir, o), along), as = atan2f(dot(dir, sd), along);
            const float follow_scale = d->follow_limit > 0 ? 1 + (d->follow_limit - 1) * s->follow_ramp[c] : 1;
            const float lo_out = d->limit[0] * reach * follow_scale, lo_in = d->limit[1] * reach * follow_scale,
                        lo_side = d->limit[2] * reach * follow_scale;
            ao = clampf(ao, -lo_in, lo_out);
            as = clampf(as, -lo_side, lo_side);
            for (int i = 0; i < 3; i++) dir[i] = t[i] + tanf(ao) * o[i] + tanf(as) * sd[i];
            normalize(dir);
            for (int i = 0; i < 3; i++) xk[i] = head[i] + dir[i] * s->length[c][k];
            /* The floor wins over everything: a hem may shorten its link for a step, never sink. */
            if (p->ground && xk[1] < ground + radius) xk[1] = ground + radius;
            seat_lift_world(s, wr, wt, xk, radius);
            /* What the constraints took away from the motion is gone; nothing is added back. */
            float moved[3];
            sub(xk, integrated[c][k], moved);
            float *u = s->u[c][k];
            if (normalize(moved) && dot(u, moved) < 0) add_scaled(u, moved, -dot(u, moved));
            memcpy(s->r_prev[c][k], s->r[c][k], sizeof(float) * 3);
            sub(xk, a[c][k + 1], s->r[c][k]);
        }
    }
    if (warming) s->warm -= h;
}

#if GARMENT_CHAIN_SURFACE
#include "bone_chain_surface.inc"
#else
static void solve_surface(LinChains *s, const Frame *f, const float (*model)[12], float dt, const float *group_blend) {
    (void)s;
    (void)f;
    (void)model;
    (void)dt;
    (void)group_blend;
}
#endif

void lin_chains_step(LinChains *s, const float world[16], const float (*model)[12], int joint_count, float dt,
                     const float *group_blend) {
    if (!s->ready) return;
    if (!isfinite(dt)) return;
    if (dt <= 0 && s->primed) return;
    const LinChainPreset *p = s->preset;
    for (int i = 0; i < 16; i++)
        if (!isfinite(world[i])) return;
    for (int j = 0; j < joint_count; j++)
        for (int i = 0; i < 12; i++)
            if (!isfinite(model[j][i])) return;
    if (!isfinite(s->accumulator)) s->primed = 0;
    Frame f;
    world_split(world, f.wr, f.wt);
    for (int c = 0; c < s->chain_count; c++) {
        if (s->links[c] == 0) continue;
        const int n = s->links[c];
        targets(s, c, model, f.anim[c]);
        joint_rot(model[s->parent[c]], f.parent[c]);
        gravity_targets(s, c, f.wr, f.parent[c], f.anim[c], f.limit[c]);
        memcpy(f.tgt[c], f.limit[c], sizeof f.tgt[c]);
        if (s->follow[c] >= 0 && p->chain[c].follow_skin) {
            const LinChainDef *d = &p->chain[c];
            /* Per source: its turn from bind relative to the parent, how far that turn swings the chain's root link
             * out (toward `out`), and its frame now. */
            float rf[LIN_FOLLOW_SOURCES][9], tf[LIN_FOLLOW_SOURCES][3], turned[LIN_FOLLOW_SOURCES] = {0}, swing[LIN_FOLLOW_SOURCES] = {0};
            float rise[LIN_FOLLOW_SOURCES] = {0};
            float t0[3], o0[3];
            sub(f.anim[c][1], f.anim[c][0], t0);
            if (!normalize(t0)) t0[1] = -1;
            mul(f.parent[c], s->out_local[c], o0);
            add_scaled(o0, t0, -dot(o0, t0));
            const int has_out = normalize(o0);
            for (int j = 0; j < LIN_FOLLOW_SOURCES; j++) {
                if (s->follow_src[c][j] < 0) continue;
                float rel[9], q[9], qm[9], swung[3];
                joint_rot(model[s->follow_src[c][j]], rf[j]);
                joint_pos(model[s->follow_src[c][j]], tf[j]);
                matmul_ta(f.parent[c], rf[j], rel);
                matmul_tb(rel, s->follow_rest[c][j], q);
                turned[j] = acosf(clampf((q[0] + q[4] + q[8] - 1) * 0.5F, -1, 1));
                matmul(f.parent[c], q, qm);
                matmul_tb(qm, f.parent[c], qm);
                mul(qm, t0, swung);
                swing[j] = has_out ? fmaxf(0, atan2f(dot(swung, o0), dot(swung, t0))) : 0;
                /* Elevation of the swung link toward `out`: a thigh straight out into the panel is 90 degrees, a thigh
                 * swung across it (a seated thigh under a side panel) stays low. */
                rise[j] = has_out ? fmaxf(0, asinf(clampf(dot(swung, o0), -1, 1))) : 0;
            }
            /* Weights of the upper pair {follow, follow_alt} and the lower pair {follow_lower}: squared swing, even
             * when neither swings out. A lone source carries its points fully. */
            float weight[LIN_FOLLOW_SOURCES] = {0};
            for (int pair = 0; pair < 2; pair++) {
                const int a = pair * 2, b = a + 1;
                const int ha = s->follow_src[c][a] >= 0, hb = s->follow_src[c][b] >= 0;
                if (ha && hb) {
                    const float wa = swing[a] * swing[a], wb = swing[b] * swing[b], sum = wa + wb;
                    weight[a] = sum > 1e-8F ? wa / sum : 0.5F;
                    weight[b] = 1 - weight[a];
                } else if (ha || hb) {
                    weight[ha ? a : b] = 1;
                }
            }
            const int lower = s->follow_src[c][2] >= 0 || s->follow_src[c][3] >= 0;
            const int from = lower && d->follow_lower_from > 0 ? d->follow_lower_from : n + 1;
            /* How far the follow joints have turned from bind relative to the parent (or swung out): the upper pair, weighted. */
            const float turn = d->follow_onset_swing ? rise[0] * weight[0] + rise[1] * weight[1]
                                                     : turned[0] * weight[0] + turned[1] * weight[1];
            const float onset = d->follow_onset[1] > d->follow_onset[0]
                                    ? clampf((turn - d->follow_onset[0]) / (d->follow_onset[1] - d->follow_onset[0]), 0, 1)
                                    : 1.0F;
            /* Seated, every panel that faces forward or sideways lies on the lap (thigh, then shin); left to its onset
             * a side panel hangs from the hip, the cushion props it up and it stands out from the seat as a sheet. */
            const float ramp = s->seat_set && s->out_local[c][2] > -0.3F ? 1.0F : onset * onset * (3 - 2 * onset);
            s->follow_ramp[c] = ramp;
            float skin[3], seg[3], sk[3], path[LIN_CHAIN_LINKS + 1][3];
            /* Seated, a panel lies on the thigh to the knee and on the shin past it: carried on the thigh alone, the
             * part past the knee stands out over the lap as a board. Per upper source: hip, unit thigh axis, its
             * length to the knee, and the shin's frame. */
            float hip[2][3], axis_t[2][3], reach[2] = {0, 0}, rk[2][9], kp[2][3];
            for (int j = 0; j < 2 && s->seat_set; j++) {
                if (s->follow_src[c][j] < 0 || s->follow_knee[c][j] < 0 || weight[j] <= 0) continue;
                joint_pos(model[s->follow_knee[c][j]], kp[j]);
                joint_rot(model[s->follow_knee[c][j]], rk[j]);
                memcpy(hip[j], tf[j], sizeof hip[j]);
                sub(kp[j], hip[j], axis_t[j]);
                reach[j] = len(axis_t[j]);
                if (!normalize(axis_t[j])) reach[j] = 0;
            }
            for (int k = 0; k <= n; k++) {
                const int base = k >= from ? 2 : 0;
                memset(skin, 0, sizeof skin);
                for (int j = base; j < base + 2; j++) {
                    if (weight[j] <= 0) continue;
                    float point[3];
                    mul(rf[j], s->follow_local[c][j][k], point);
                    for (int i = 0; i < 3; i++) skin[i] += (point[i] + tf[j][i]) * weight[j];
                }
                /* The skinned point keeps the gap it hangs at, but on a level thigh the panel's straight run between columns
                 * and the hip-weighted waist band above the crease close it to millimetres, and the thigh shows through
                 * between vertices: the lap lies SEATED_LAP_LOFT further off the thigh. */
                for (int j = 0; j < 2 && base == 0; j++) {
                    if (reach[j] <= 0) continue;
                    float rel[3];
                    sub(skin, hip[j], rel);
                    add_scaled(rel, axis_t[j], -dot(rel, axis_t[j]));
                    if (normalize(rel)) add_scaled(skin, rel, SEATED_LAP_LOFT * weight[j]);
                }
                for (int j = 0; j < 2 && base == 0; j++) {
                    if (reach[j] <= 0) continue;
                    float rel[3], shin[3];
                    sub(skin, hip[j], rel);
                    /* 0 up to 90% of the thigh, 1 from 10% past the knee. */
                    float u = clampf((dot(rel, axis_t[j]) / reach[j] - 0.9F) / 0.2F, 0, 1);
                    u = u * u * (3 - 2 * u) * weight[j];
                    mul(rk[j], s->knee_local[c][j][k], shin);
                    for (int i = 0; i < 3; i++) skin[i] += (shin[i] + kp[j][i] - skin[i]) * u;
                }
                memcpy(path[k], skin, sizeof skin);
            }
            /* Seated, the panel is laid along the skinned points from its own root by arc length. The root stays at the
             * waist, ahead of the thigh's pivot once the thigh is level, so the skinned points it has passed are skipped,
             * and the panel's length left past the last point runs on over the knee and down. Copies of the skinned
             * links' directions would carry the whole panel off the lap by the root's swing, a board past the knees. */
            int first = 1;
            while (s->seat_set && first < n) {
                float ahead[3], next[3];
                sub(path[first], f.tgt[c][0], ahead);
                sub(path[first + 1], path[first], next);
                if (dot(ahead, next) > 0) break;
                first++;
            }
            if (s->seat_set) memcpy(path[first - 1], f.tgt[c][0], sizeof path[0]);
            int at = first - 1; /* the piece being walked: path[at] to path[at + 1] */
            float walked = 0, from_root = 0;
            for (int k = 1; k <= n; k++) {
                sub(f.limit[c][k], f.limit[c][k - 1], seg);
                const float l = len(seg);
                from_root += l;
                if (!s->seat_set) {
                    sub(path[k], path[k - 1], sk);
                } else {
                    float goal[3], piece[3] = {0, 0, 0}, span = 0;
                    while (at < n) {
                        sub(path[at + 1], path[at], piece);
                        span = len(piece);
                        if (walked + span >= from_root) break;
                        walked += span;
                        at++;
                    }
                    if (at < n) {
                        const float u = span > 1e-6F ? (from_root - walked) / span : 0;
                        for (int i = 0; i < 3; i++) goal[i] = path[at][i] + piece[i] * u;
                    } else {
                        sub(path[n], path[n - 1], piece);
                        if (!normalize(piece)) memcpy(piece, seg, sizeof piece), normalize(piece);
                        for (int i = 0; i < 3; i++) goal[i] = path[n][i] + piece[i] * (from_root - walked);
                    }
                    sub(goal, f.tgt[c][k - 1], sk);
                }
                /* Directions blend, lengths stay: the chain is rebuilt from its root link by link. */
                const float share = clampf(d->follow_share * d->follow_link[k - 1] * ramp, 0, 1);
                if (normalize(seg) && normalize(sk)) {
                    for (int i = 0; i < 3; i++) seg[i] += (sk[i] - seg[i]) * share;
                    if (!normalize(seg)) memcpy(seg, sk, sizeof seg);
                }
                for (int i = 0; i < 3; i++) f.tgt[c][k][i] = f.tgt[c][k - 1][i] + seg[i] * l;
            }
            /* The follow pushes a panel at once but lets go of it over FOLLOW_RELEASE_S. The springs ride on the target,
             * so a thigh jerking away within one frame would otherwise drop the panel, levered out to the hem, as fast. */
            float out_now[3];
            mul(f.parent[c], s->out_local[c], out_now);
            const float keep = s->primed && dt > 0 ? expf(-fminf(dt, FRAME_MAX_S) / FOLLOW_RELEASE_S) : 0.0F;
            for (int k = 1; k <= n; k++) {
                float *carry = s->follow_carry[c][k], now[3], step[3];
                sub(f.tgt[c][k], f.limit[c][k], now);
                sub(now, carry, step);
                if (dot(step, out_now) < 0)
                    for (int i = 0; i < 3; i++) now[i] += (carry[i] - now[i]) * keep;
                memcpy(carry, now, sizeof now);
                /* The held point steers the link from its (held) head; lengths stay. */
                sub(f.limit[c][k], f.limit[c][k - 1], seg);
                const float l = len(seg);
                for (int i = 0; i < 3; i++) seg[i] = f.limit[c][k][i] + now[i] - f.tgt[c][k - 1][i];
                if (normalize(seg))
                    for (int i = 0; i < 3; i++) f.tgt[c][k][i] = f.tgt[c][k - 1][i] + seg[i] * l;
            }
            if (d->follow_baseline) memcpy(f.limit[c], f.tgt[c], sizeof f.limit[c]);
        } else if (s->follow[c] >= 0) {
            /* The target hinges outward with a share of the follow joint's outward swing
             * relative to the parent; its other turns (spread, twist) do not move cloth. */
            float rf[9], rel[9], q[9], qm[9], hinge[9], t[3], o[3], axis[3], swung[3];
            joint_rot(model[s->follow[c]], rf);
            matmul_ta(f.parent[c], rf, rel);
            matmul_tb(rel, s->follow_rest[c][0], q);
            matmul(f.parent[c], q, qm);
            matmul_tb(qm, f.parent[c], qm);
            sub(f.anim[c][1], f.anim[c][0], t);
            mul(f.parent[c], s->out_local[c], o);
            if (normalize(t)) {
                add_scaled(o, t, -dot(o, t));
                cross(t, o, axis);
                mul(qm, t, swung);
                if (normalize(o) && normalize(axis)) {
                    const LinChainDef *d = &p->chain[c];
                    const float swing = fmaxf(0, atan2f(dot(swung, o), dot(swung, t)));
                    int per_link = 0;
                    for (int k = 0; k < n; k++) per_link |= d->follow_link[k] != 0;
                    /* Each link turns by its own share about its (moved) head, so a panel can bend at the knee. */
                    float was[3], v[3];
                    memcpy(was, f.tgt[c][0], sizeof was);
                    for (int k = 1; k <= n; k++) {
                        const float share = d->follow_share * (per_link ? d->follow_link[k - 1] : 1.0F);
                        axis_angle(axis, swing * share, hinge);
                        sub(f.tgt[c][k], was, v);
                        memcpy(was, f.tgt[c][k], sizeof was);
                        mul(hinge, v, v);
                        for (int i = 0; i < 3; i++) f.tgt[c][k][i] = f.tgt[c][k - 1][i] + v[i];
                    }
                    if (d->follow_baseline) memcpy(f.limit[c], f.tgt[c], sizeof f.limit[c]);
                }
            }
        }
    }
    for (int i = 0; i < p->collider_count && i < LIN_COLLIDER_MAX; i++)
        if (s->collider_joint[i][0] >= 0) collider_points(s, i, model, f.col[i]);
    world_split(s->prev_world, f.pw, f.pt);
    const float yaw = atan2f(f.wr[2], f.wr[8]);
    if (s->primed && dt > 0) {
        float moved[3];
        sub(f.wt, f.pt, moved);
        if (len(moved) > p->teleport_distance || fabsf(wrap_pi(yaw - s->yaw)) > p->teleport_angle) s->primed = 0;
    }
    if (!s->primed) {
        memset(s->surface_offset, 0, sizeof s->surface_offset);
        s->surface_previous_valid = 0;
        reseat(s, &f, world);
        world_split(s->prev_world, f.pw, f.pt);
    }
    if (dt > 0) {
        const float frame = fminf(dt, FRAME_MAX_S);
        const float k = 1.0F - expf(-frame / ROOT_SMOOTH_S);
        for (int i = 0; i < 3; i++) {
            const float raw = (f.wt[i] - f.pt[i]) / frame;
            s->root_velocity[0][i] += (raw - s->root_velocity[0][i]) * k;
            s->root_velocity[1][i] += (s->root_velocity[0][i] - s->root_velocity[1][i]) * k;
        }
        const float raw = wrap_pi(yaw - s->yaw) / frame;
        s->yaw_rate[0] += (raw - s->yaw_rate[0]) * k;
        s->yaw_rate[1] += (s->yaw_rate[0] - s->yaw_rate[1]) * k;
        s->yaw = yaw;
        const float h = 1.0F / fmaxf(30.0F, p->step_hz);
        const float before = s->accumulator;
        s->accumulator += frame;
        int steps = 0;
        while (s->accumulator >= h && steps < (p->max_steps > 0 ? p->max_steps : 8)) {
            const float end = clampf((float)(steps + 1) * h - before, 0, frame) / frame;
            substep(s, &f, end, h, s->root_velocity[1], s->yaw_rate[1]);
            s->accumulator -= h;
            steps++;
        }
        if (s->accumulator >= h) s->accumulator = fmodf(s->accumulator, h);
        memcpy(s->prev_target, f.tgt, sizeof s->prev_target);
        memcpy(s->prev_limit, f.limit, sizeof s->prev_limit);
        memcpy(s->prev_collider, f.col, sizeof s->prev_collider);
        memcpy(s->prev_world, world, sizeof s->prev_world);
    }

    /* Inputs are checked, so this only trips on a defect; the springs restart instead of spreading NaN. */
    for (int c = 0; c < s->chain_count; c++)
        for (int k = 0; k < s->links[c]; k++)
            for (int i = 0; i < 3; i++)
                if (!isfinite(s->r[c][k][i]) || !isfinite(s->u[c][k][i])) {
                    memset(s->r, 0, sizeof s->r);
                    memset(s->r_prev, 0, sizeof s->r_prev);
                    memset(s->u, 0, sizeof s->u);
                    s->primed = 0;
                    s->surface_previous_valid = 0;
                }
    /* Output: the latest state slid toward the next step by the leftover time, blended with the
     * animated pose, link lengths restored, each joint turned onto its particle. */
    const float h = 1.0F / fmaxf(30.0F, p->step_hz);
    const float alpha = clampf(s->accumulator / h, 0, 1);
    for (int c = 0; c < s->chain_count; c++) {
        const int n = s->links[c];
        if (n == 0) continue;
        const LinChainDef *d = &p->chain[c];
        const float scale = group_blend && d->group >= 0 && d->group < LIN_CHAIN_GROUPS ? group_blend[d->group] : 1.0F;
        const float blend = clampf(d->blend * scale, 0, 1);
        float head[3];
        memcpy(head, f.anim[c][0], sizeof head);
        for (int k = 0; k < n; k++) {
            float rel[3], x[3], target[3];
            float axial_scale = 1;
            for (int i = 0; i < 3; i++) rel[i] = s->r_prev[c][k][i] + (s->r[c][k][i] - s->r_prev[c][k][i]) * alpha;
            mul_t(f.wr, rel, rel); /* world axes to model axes */
            for (int i = 0; i < 3; i++) {
                target[i] = f.anim[c][k + 1][i] + (f.tgt[c][k + 1][i] + rel[i] - f.anim[c][k + 1][i]) * blend;
            }
            float dir[3], was[3], turn[9], r[9];
            sub(target, head, dir);
            if (!normalize(dir)) sub(f.anim[c][k + 1], f.anim[c][k], dir), normalize(dir);
            for (int i = 0; i < 3; i++) x[i] = head[i] + dir[i] * s->length[c][k];
            if (p->ground) {
                /* The slide to the next step must not dip a hem through the floor either. */
                const float floor_y = (s->ground_set ? s->ground_y : f.wt[1]) + d->radius * scale_of(d->link_radius[k]);
                const float y = f.wr[3] * x[0] + f.wr[4] * x[1] + f.wr[5] * x[2] + f.wt[1];
                if (y < floor_y) {
                    const float up[3] = {0, floor_y - y, 0};
                    float lift[3], floor_normal[3];
                    mul_t(f.wr, up, lift);
                    for (int i = 0; i < 3; i++) x[i] += lift[i];
                    sub(x, head, dir);
                    mul_t(f.wr, (float[3]){0, 1, 0}, floor_normal);
                    const float floor_span = dot(dir, floor_normal), link_length = s->length[c][k];
                    if (len(dir) > link_length && fabsf(floor_span) <= link_length) {
                        float planar[3];
                        memcpy(planar, dir, sizeof planar);
                        add_scaled(planar, floor_normal, -floor_span);
                        if (!normalize(planar)) {
                            const float any[3] = {fabsf(floor_normal[0]) < .9F ? 1 : 0,
                                                  fabsf(floor_normal[0]) < .9F ? 0 : 1, 0};
                            cross(floor_normal, any, planar);
                            normalize(planar);
                        }
                        const float horizontal_span = sqrtf(fmaxf(0, link_length * link_length - floor_span * floor_span));
                        for (int i = 0; i < 3; i++) x[i] = head[i] + floor_normal[i] * floor_span + planar[i] * horizontal_span;
                        sub(x, head, dir);
                    }
                    axial_scale = len(dir) / link_length;
                    if (!normalize(dir)) axial_scale = 0;
                }
            }
            if (axial_scale == 1 && seat_lift(s, x, d->radius * scale_of(d->link_radius[k]))) {
                /* As on the floor: the link keeps its length by sliding along the cushion when it can. */
                sub(x, head, dir);
                const float up_span = dir[1], link_length = s->length[c][k];
                if (len(dir) > link_length && fabsf(up_span) <= link_length) {
                    float planar[3] = {dir[0], 0, dir[2]};
                    if (!normalize(planar)) planar[0] = 0, planar[2] = 1;
                    const float horizontal_span = sqrtf(fmaxf(0, link_length * link_length - up_span * up_span));
                    for (int i = 0; i < 3; i++) x[i] = head[i] + planar[i] * horizontal_span;
                    x[1] = head[1] + up_span;
                    sub(x, head, dir);
                }
                axial_scale = len(dir) / link_length;
                if (!normalize(dir)) axial_scale = 0;
            }
            sub(f.anim[c][k + 1], f.anim[c][k], was);
            normalize(was);
            if (axial_scale == 0) memcpy(dir, was, sizeof dir);
            min_arc(was, dir, turn);
            const float *m = model[s->joint[c][k]];
            float scaled[9];
            for (int i = 0; i < 3; i++)
                for (int j = 0; j < 3; j++) scaled[i * 3 + j] = m[i * 4 + j];
            matmul(turn, scaled, r);
            if (fabsf(axial_scale - 1) > 1e-6F) {
                /* A floor-clamped particle needs its skinned tip to share the shortened axial span. */
                float full[9];
                memcpy(full, r, sizeof full);
                for (int j = 0; j < 3; j++) {
                    const float along = dir[0] * full[j] + dir[1] * full[3 + j] + dir[2] * full[6 + j];
                    for (int i = 0; i < 3; i++) r[i * 3 + j] = full[i * 3 + j] + (axial_scale - 1) * dir[i] * along;
                }
            }
            float *o = s->out_model[c][k];
            for (int i = 0; i < 3; i++) {
                o[i * 4] = r[i * 3], o[i * 4 + 1] = r[i * 3 + 1], o[i * 4 + 2] = r[i * 3 + 2];
                o[i * 4 + 3] = head[i];
            }
            sub(x, f.anim[c][k + 1], s->out_offset[c][k]);
            memcpy(head, x, sizeof head);
        }
    }
    solve_surface(s, &f, model, dt, group_blend);
}

void lin_chains_pose(const LinChains *s, float (*model)[12], int joint_count) {
    for (int c = 0; c < s->chain_count; c++)
        for (int k = 0; k < s->links[c]; k++)
            if (s->joint[c][k] < joint_count) memcpy(model[s->joint[c][k]], s->out_model[c][k], sizeof s->out_model[c][k]);
}

int lin_chains_surface_invalid(const LinChains *s) { return s ? s->surface_invalid : 0; }

int lin_chains_offsets(const LinChains *s, int *joint, float (*offset)[3], int max) {
    int n = 0;
    for (int c = 0; c < s->chain_count; c++)
        for (int k = 0; k < s->links[c] && n < max; k++, n++) {
            joint[n] = s->joint[c][k];
            memcpy(offset[n], s->out_offset[c][k], sizeof offset[n]);
        }
    return n;
}
