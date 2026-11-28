#include "garment/cloth.h"
#include "garment/contact.h"
#include "core/nt_assert.h"
#include "math/nt_math.h"

#include <float.h>
#include <math.h>
#include <string.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

static bool finite_point(const float p[3]) {
    return isfinite(p[0]) && isfinite(p[1]) && isfinite(p[2]);
}

static bool frame_motion_valid(const ClothFrame *frame) {
    if (!frame) return true;
    return finite_point(frame->linear_vel) && finite_point(frame->linear_accel) &&
           finite_point(frame->angular_vel) && finite_point(frame->angular_accel) &&
           isfinite(frame->linear_inertia) && frame->linear_inertia >= 0.0F && frame->linear_inertia <= 1.0F &&
           isfinite(frame->angular_inertia) && frame->angular_inertia >= 0.0F && frame->angular_inertia <= 1.0F;
}

static bool shapes_valid(const ClothShapes *sh, float thickness) {
    if (!sh) return true;
    if (sh->sphere_count < 0 || sh->sphere_count > CLOTH_SHAPES || (sh->sphere_count && !sh->spheres) ||
        sh->cone_count < 0 || sh->cone_count > CLOTH_SHAPES || (sh->cone_count && !sh->cones) ||
        sh->convex_count < 0 || sh->convex_count > CLOTH_CONVEXES || (sh->convex_count && !sh->convexes)) return false;
    for (int i = 0; i < sh->sphere_count; ++i) {
        const ClothSphere *s = &sh->spheres[i];
        if (!finite_point(s->c) || !finite_point(s->prev) || !isfinite(s->r) || s->r < 0 || !isfinite(s->r + thickness))
            return false;
    }
    for (int i = 0; i < sh->cone_count; ++i)
        if (sh->cones[i].a >= sh->sphere_count || sh->cones[i].b >= sh->sphere_count) return false;
    for (int i = 0; i < sh->convex_count; ++i) {
        const ClothConvex *c = &sh->convexes[i];
        if (c->plane_count < 1 || c->plane_count > CLOTH_CONVEX_PLANES) return false;
        for (int f = 0; f < c->plane_count; ++f) {
            float length2 = glm_vec3_norm2((float *)c->planes[f]);
            if (!isfinite(length2) || length2 < 1e-16F || !isfinite(c->planes[f][3])) return false;
        }
    }
    if (sh->convex_move) {
        for (int r = 0; r < 3; ++r)
            for (int k = 0; k < 4; ++k)
                if (!isfinite(sh->convex_move[r][k])) return false;
    }
    return true;
}

static bool inputs_valid(const ClothMesh *mesh, const ClothMaterial *m, const ClothReference *ref,
                         const float *max_distance, const ClothBackstop *backstop, const ClothShapes *shapes) {
    NT_ASSERT(mesh && mesh->vertices >= 3 && mesh->vertices <= CLOTH_VERTICES && m);
    if (!ref) return false;
    const float *r = max_distance ? max_distance : mesh->max_distance;
    for (int i = 0; i < mesh->vertices; ++i) {
        float length2 = glm_vec3_norm2((float *)ref[i].b);
        if (!finite_point(ref[i].x) || !isfinite(length2) || fabsf(length2 - 1.0F) > 0.002F || !isfinite(r[i]) ||
            r[i] < 0.0F) return false;
        if (backstop && !(isfinite(backstop[i].d) && backstop[i].d >= 0.0F && backstop[i].R >= 0.0F)) return false;
    }
    return shapes_valid(shapes, m->thickness);
}

/* Mesh and material are cooked and trusted; only the per-frame inputs are checked. */
bool cloth_frame_valid(const ClothMesh *mesh, const ClothMaterial *m, float dt, const ClothReference *ref,
                       const float *max_distance, const ClothBackstop *backstop, const ClothShapes *shapes) {
    NT_ASSERT(mesh && m);
    if (!isfinite(dt) || dt <= 0) return false;
    float scale = m->density / (dt * dt);
    if (!isfinite(scale) || !isfinite(m->stretch * scale) || !isfinite(m->bend * scale)) return false;
    return inputs_valid(mesh, m, ref, max_distance, backstop, shapes);
}

static inline float fast_atan_unit(float z) {
    float z2 = z * z;
    return z * (0.9998660F + z2 * (-0.3302995F + z2 * (0.1801410F + z2 * (-0.0851330F + z2 * 0.0208351F))));
}

static inline float fast_atan2f(float y, float x) {
    float ay = fabsf(y), ax = fabsf(x);
    if (ax == 0.0F && ay == 0.0F) return 0.0F;
    float r = (ax >= ay) ? fast_atan_unit(ay / ax) : (0.5F * NT_PI - fast_atan_unit(ax / ay));
    if (x < 0.0F) r = NT_PI - r;
    return y < 0.0F ? -r : r;
}

/* First stretch sweep of a substep: lambda starts at 0, so no prior impulse exists to unload or clamp. */
static inline void stretch_first(float (*restrict x)[3], const ClothEdge *e, const float *restrict w, float alpha,
                                 float min_scale, float *lambda) {
    float wa = w[e->a], wb = w[e->b];
    float weight = wa + wb;
    if (weight <= 0.0F) {
        *lambda = 0.0F;
        return;
    }
    float *xa = x[e->a], *xb = x[e->b];
    float dx0 = xb[0] - xa[0], dx1 = xb[1] - xa[1], dx2 = xb[2] - xa[2];
    float len2 = dx0 * dx0 + dx1 * dx1 + dx2 * dx2;
    if (len2 < 1e-16F) {
        *lambda = 0.0F;
        return;
    }
    float elen = e->length;
    float target = elen;
    if (min_scale < 1.0F && len2 < elen * elen) {
        float min_len = elen * min_scale;
        if (len2 < min_len * min_len) {
            target = min_len;
        } else {
            *lambda = 0.0F;
            return;
        }
    }
    float length = sqrtf(len2);
    float dl = (target - length) / (weight + alpha);
    *lambda = dl;
    float inv_len = dl / length;
    float fa = -inv_len * wa;
    xa[0] += dx0 * fa;
    xa[1] += dx1 * fa;
    xa[2] += dx2 * fa;
    float fb = inv_len * wb;
    xb[0] += dx0 * fb;
    xb[1] += dx1 * fb;
    xb[2] += dx2 * fb;
}

static inline void stretch(float (*restrict x)[3], const ClothEdge *e, const float *restrict w, float alpha,
                           float min_scale, float *lambda) {
    float wa = w[e->a], wb = w[e->b];
    float weight = wa + wb;
    if (weight <= 0.0F) return;
    float *xa = x[e->a], *xb = x[e->b];
    float dx0 = xb[0] - xa[0], dx1 = xb[1] - xa[1], dx2 = xb[2] - xa[2];
    float len2 = dx0 * dx0 + dx1 * dx1 + dx2 * dx2;
    if (len2 < 1e-16F) return;
    float elen = e->length;
    float target = elen;
    float lam = *lambda;
    int sign = 0; /* +1 unilateral compression hold, -1 unilateral tension, 0 bilateral */
    if (min_scale < 1.0F) {
        /* Tension field: a compressed edge buckles freely down to its limit and is held there. Checking squared
           lengths first avoids sqrtf on slack edges that carry no active multiplier. */
        if (len2 >= elen * elen) {
            target = elen;
            sign = -1;
        } else {
            float min_len = elen * min_scale;
            if (len2 < min_len * min_len) {
                target = min_len;
                sign = 1;
            } else if (lam < 0.0F) {
                target = elen;
                sign = -1;
            } else if (lam > 0.0F) {
                target = min_len;
                sign = 1;
            } else {
                return;
            }
        }
    }
    float length = sqrtf(len2);
    if (sign != 0 && ((sign > 0 && lam < 0.0F) || (sign < 0 && lam > 0.0F))) {
        /* Unload the prior unilateral impulse if the edge crossed the entire slack band to the opposite limit. */
        float unload = -lam / length;
        float fa = -unload * wa;
        xa[0] += dx0 * fa;
        xa[1] += dx1 * fa;
        xa[2] += dx2 * fa;
        float fb = unload * wb;
        xb[0] += dx0 * fb;
        xb[1] += dx1 * fb;
        xb[2] += dx2 * fb;
        lam = 0.0F;
        dx0 = xb[0] - xa[0];
        dx1 = xb[1] - xa[1];
        dx2 = xb[2] - xa[2];
        len2 = dx0 * dx0 + dx1 * dx1 + dx2 * dx2;
        if (len2 < 1e-16F) {
            *lambda = 0.0F;
            return;
        }
        length = sqrtf(len2);
    }
    float dl = (target - length - alpha * lam) / (weight + alpha);
    if (sign > 0 && lam + dl < 0.0F) dl = -lam;
    else if (sign < 0 && lam + dl > 0.0F) dl = -lam;
    *lambda = lam + dl;
    float inv_len = dl / length;
    float fa = -inv_len * wa;
    xa[0] += dx0 * fa;
    xa[1] += dx1 * fa;
    xa[2] += dx2 * fa;
    float fb = inv_len * wb;
    xb[0] += dx0 * fb;
    xb[1] += dx1 * fb;
    xb[2] += dx2 * fb;
}

static void bend(float (*restrict x)[3], const ClothEdge *e, const float *restrict w, float alpha, float *lambda) {
    const float wa = w[e->a], wb = w[e->b], wc = w[e->c], wd = w[e->d];
    if (wa + wb + wc + wd <= 0.0F) return;
    float *xa = x[e->a], *xb = x[e->b], *xc = x[e->c], *xd = x[e->d];
    const float e0 = xb[0] - xa[0], e1 = xb[1] - xa[1], e2 = xb[2] - xa[2];
    const float ac0 = xc[0] - xa[0], ac1 = xc[1] - xa[1], ac2 = xc[2] - xa[2];
    const float ad0 = xd[0] - xa[0], ad1 = xd[1] - xa[1], ad2 = xd[2] - xa[2];
    const float n1x = e1 * ac2 - e2 * ac1, n1y = e2 * ac0 - e0 * ac2, n1z = e0 * ac1 - e1 * ac0;
    const float n2x = ad1 * e2 - ad2 * e1, n2y = ad2 * e0 - ad0 * e2, n2z = ad0 * e1 - ad1 * e0;
    const float edge2 = e0 * e0 + e1 * e1 + e2 * e2;
    const float a2 = n1x * n1x + n1y * n1y + n1z * n1z;
    const float b2 = n2x * n2x + n2y * n2y + n2z * n2z;
    if (edge2 < 1e-12F || a2 < 1e-15F || b2 < 1e-15F) return;
    /* Guard sliver triangles whose small altitude h = |n| / L explodes dihedral gradients. */
    const float min_norm = 0.05F * edge2;
    const float min_norm2 = min_norm * min_norm;
    if (a2 < min_norm2 || b2 < min_norm2) return;
    const float length = sqrtf(edge2);
    const float inv_length = 1.0F / length;
    const float norm1 = sqrtf(a2), norm2 = sqrtf(b2);
    const float reg_norm = 0.15F * edge2;
    const float reg_norm2 = reg_norm * reg_norm;
    const float a2_reg = a2 > reg_norm2 ? a2 : reg_norm2;
    const float b2_reg = b2 > reg_norm2 ? b2 : reg_norm2;
    const float inv_edge2 = 1.0F / edge2;
    const float cx = n1y * n2z - n1z * n2y, cy = n1z * n2x - n1x * n2z, cz = n1x * n2y - n1y * n2x;
    const float angle = fast_atan2f((e0 * cx + e1 * cy + e2 * cz) * inv_length, n1x * n2x + n1y * n2y + n1z * n2z);
    float error = angle - e->angle;
    if (error > NT_PI) error -= 2.0F * NT_PI;
    if (error < -NT_PI) error += 2.0F * NT_PI;
    const float s2 = -length / a2_reg, s3 = -length / b2_reg;
    const float g2x = n1x * s2, g2y = n1y * s2, g2z = n1z * s2;
    const float g3x = n2x * s3, g3y = n2y * s3, g3z = n2z * s3;
    const float u = (ac0 * e0 + ac1 * e1 + ac2 * e2) * inv_edge2;
    const float v = (ad0 * e0 + ad1 * e1 + ad2 * e2) * inv_edge2;
    const float g1x = -u * g2x - v * g3x, g1y = -u * g2y - v * g3y, g1z = -u * g2z - v * g3z;
    const float um1 = u - 1.0F, vm1 = v - 1.0F;
    const float g0x = um1 * g2x + vm1 * g3x, g0y = um1 * g2y + vm1 * g3y, g0z = um1 * g2z + vm1 * g3z;
    const float weight = wa * (g0x * g0x + g0y * g0y + g0z * g0z) + wb * (g1x * g1x + g1y * g1y + g1z * g1z) +
                         wc * (g2x * g2x + g2y * g2y + g2z * g2z) + wd * (g3x * g3x + g3y * g3y + g3z * g3z);
    if (weight <= 0.0F) return;
    /* Grinspun Discrete Shells geometric compliance factor: (A1 + A2) / (3 * L^2). */
    const float geom = fmaxf(0.15F, fminf(2.0F, (norm1 + norm2) * (inv_edge2 * (1.0F / 6.0F))));
    const float alpha_e = alpha * geom;
    const float lam = lambda ? *lambda : 0.0F;
    const float dl = (-error - alpha_e * lam) / (weight + alpha_e);
    if (lambda) *lambda = lam + dl;
    const float fa = dl * wa, fb = dl * wb, fc = dl * wc, fd = dl * wd;
    xa[0] += g0x * fa; xa[1] += g0y * fa; xa[2] += g0z * fa;
    xb[0] += g1x * fb; xb[1] += g1y * fb; xb[2] += g1z * fb;
    xc[0] += g2x * fc; xc[1] += g2y * fc; xc[2] += g2z * fc;
    xd[0] += g3x * fd; xd[1] += g3y * fd; xd[2] += g3z * fd;
}

typedef struct {
    float min[3], max[3];
    float ac[3], bc[3], u[3], axis[3];
    float ra, rb, ra2, rb2, dr, r_min, r_max, r_max2, face_edge2;
    float len, len2, inv_len, inv_len2, cone_a, inv_cone_a, cos_slope, sin_slope;
    const ClothSphere *a, *b;
    bool degenerate;
} ShapeBox;

enum { CLOTH_Y_BINS = 16 };

typedef struct {
    ShapeBox boxes[2 * CLOTH_SHAPES];
    uint64_t y_mask[CLOTH_Y_BINS];
    float all_min[3], all_max[3];
    float min_face_edge2, y_inv_span;
    int count;
    bool use_y_bins;
} ShapeBroadphase;

typedef struct {
    int plane_count;
    vec4 planes[CLOTH_CONVEX_PLANES];
} ConvexPlanes;

typedef struct {
    float x_prev[CLOTH_VERTICES][3], v_normals[CLOTH_VERTICES][3];
    float w[CLOTH_VERTICES];
    ShapeBroadphase bp;
    ConvexPlanes convex[CLOTH_CONVEXES];
    int convex_count;
} StepWork;

/* Solver arrays stay off the call stack, which is 64 KiB on the web. Public entry points never nest or call user
   code, so they share this. */
static _Thread_local StepWork work;

static inline bool point_in_box(const float p[3], const float bmin[3], const float bmax[3]) {
    /* Y-up characters span tallest along Y, so testing Y first rejects most non-overlapping body cones immediately. */
    return p[1] >= bmin[1] && p[1] <= bmax[1] && p[0] >= bmin[0] && p[0] <= bmax[0] && p[2] >= bmin[2] && p[2] <= bmax[2];
}

static inline bool box_overlaps(const float amin[3], const float amax[3], const float bmin[3], const float bmax[3]) {
    return amin[1] <= bmax[1] && amax[1] >= bmin[1] && amin[0] <= bmax[0] && amax[0] >= bmin[0] &&
           amin[2] <= bmax[2] && amax[2] >= bmin[2];
}

static void add_box(ShapeBroadphase *bp, const ClothSphere *sa, const ClothSphere *sb, float thickness) {
    ShapeBox *b = &bp->boxes[bp->count++];
    b->a = sa;
    b->b = sb;
    b->ac[0] = sa->c[0]; b->ac[1] = sa->c[1]; b->ac[2] = sa->c[2];
    b->bc[0] = sb->c[0]; b->bc[1] = sb->c[1]; b->bc[2] = sb->c[2];
    b->ra = sa->r + thickness;
    b->rb = sb->r + thickness;
    b->ra2 = b->ra * b->ra;
    b->rb2 = b->rb * b->rb;
    b->dr = b->ra - b->rb;
    b->r_min = fminf(b->ra, b->rb);
    b->r_max = fmaxf(b->ra, b->rb);
    b->r_max2 = b->r_max * b->r_max;
    /* A chord of length l over radius r sags l^2 / 8r; above the thickness a vertex test misses the face. */
    b->face_edge2 = 8.0F * b->r_min * thickness;
    bp->min_face_edge2 = fminf(bp->min_face_edge2, b->face_edge2);
    vec3 ba;
    glm_vec3_sub((float *)sb->c, (float *)sa->c, ba);
    float len2 = glm_vec3_norm2(ba);
    glm_vec3_copy(ba, b->axis);
    b->len2 = len2;
    b->inv_len2 = len2 > 1e-16F ? (1.0F / len2) : 0.0F;
    b->degenerate = len2 <= 1e-12F || b->dr * b->dr >= len2;
    if (!b->degenerate) {
        b->len = sqrtf(len2);
        b->inv_len = 1.0F / b->len;
        glm_vec3_scale(ba, b->inv_len, b->u);
        b->cone_a = sqrtf(fmaxf(0.0F, len2 - b->dr * b->dr));
        b->inv_cone_a = b->cone_a > 1e-8F ? (1.0F / b->cone_a) : 0.0F;
        b->cos_slope = b->cone_a * b->inv_len;
        b->sin_slope = b->dr * b->inv_len;
    } else {
        b->len = b->inv_len = b->cone_a = b->inv_cone_a = b->sin_slope = 0.0F;
        b->cos_slope = 1.0F;
        glm_vec3_zero(b->u);
    }
    for (int k = 0; k < 3; ++k) {
        b->min[k] = fminf(sa->c[k], sb->c[k]) - b->r_max;
        b->max[k] = fmaxf(sa->c[k], sb->c[k]) + b->r_max;
        bp->all_min[k] = fminf(bp->all_min[k], b->min[k]);
        bp->all_max[k] = fmaxf(bp->all_max[k], b->max[k]);
    }
}

static inline int y_bin_of(const ShapeBroadphase *bp, float y) {
    float f = (y - bp->all_min[1]) * bp->y_inv_span;
    if (!(f > 0.0F)) return 0;
    if (f >= (float)(CLOTH_Y_BINS - 1)) return CLOTH_Y_BINS - 1;
    return (int)f;
}

static inline int ctz64(uint64_t mask) {
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long idx = 0;
    _BitScanForward64(&idx, mask);
    return (int)idx;
#else
    return __builtin_ctzll(mask);
#endif
}

static void build_broadphase(const ClothShapes *sh, float thickness, ShapeBroadphase *bp) {
    bp->count = 0;
    bp->min_face_edge2 = FLT_MAX;
    bp->use_y_bins = false;
    bp->y_inv_span = 0.0F;
    for (int k = 0; k < 3; ++k) {
        bp->all_min[k] = FLT_MAX;
        bp->all_max[k] = -FLT_MAX;
    }
    if (!sh) return;
    bool in_cone[CLOTH_SHAPES] = {0};
    for (int i = 0; i < sh->cone_count; ++i) {
        const ClothCone c = sh->cones[i];
        in_cone[c.a] = in_cone[c.b] = true;
        add_box(bp, &sh->spheres[c.a], &sh->spheres[c.b], thickness);
    }
    for (int i = 0; i < sh->sphere_count; ++i)
        if (!in_cone[i]) add_box(bp, &sh->spheres[i], &sh->spheres[i], thickness);
    /* Bin body shapes along Y into a 64-bit mask so each vertex/face only visits shapes near its height. */
    if (bp->count > 0 && bp->count <= 64 && bp->all_max[1] > bp->all_min[1] + 1e-4F) {
        bp->use_y_bins = true;
        bp->y_inv_span = (float)CLOTH_Y_BINS / (bp->all_max[1] - bp->all_min[1]);
        memset(bp->y_mask, 0, sizeof bp->y_mask);
        for (int bi = 0; bi < bp->count; ++bi) {
            int b0 = y_bin_of(bp, bp->boxes[bi].min[1] - 1e-4F);
            int b1 = y_bin_of(bp, bp->boxes[bi].max[1] + 1e-4F);
            uint64_t bit = 1ULL << (unsigned)bi;
            for (int b = b0; b <= b1; ++b) bp->y_mask[b] |= bit;
        }
    }
}

static void prepare_convexes(const ClothShapes *sh, StepWork *w) {
    w->convex_count = sh ? sh->convex_count : 0;
    for (int i = 0; i < w->convex_count; ++i) {
        const ClothConvex *c = &sh->convexes[i];
        w->convex[i].plane_count = c->plane_count;
        for (int f = 0; f < c->plane_count; ++f)
            glm_vec4_scale((float *)c->planes[f], 1.0F / glm_vec3_norm((float *)c->planes[f]), w->convex[i].planes[f]);
    }
}

static inline float box_sphere_contact(const float p[3], const float center[3], float radius, float normal[3]) {
    vec3 delta;
    glm_vec3_sub((float *)p, (float *)center, delta);
    float d2 = glm_vec3_norm2(delta);
    if (d2 >= radius * radius) return 0.0F;
    float d = sqrtf(d2);
    if (d > 1e-7F) glm_vec3_scale(delta, 1.0F / d, normal);
    else glm_vec3_copy((vec3){0.0F, 1.0F, 0.0F}, normal);
    return radius - d;
}

/* The round-cone SDF of cloth_point_cone_contact with precomputed terms and no sqrt on a miss. */
static float box_point_contact(const float p[3], const ShapeBox *bx, float normal[3], float *t_out) {
    float depth = 0.0F, t = 0.0F;
    if (bx->degenerate) {
        if (bx->ra >= bx->rb) {
            depth = box_sphere_contact(p, bx->ac, bx->ra, normal);
        } else {
            t = 1.0F;
            depth = box_sphere_contact(p, bx->bc, bx->rb, normal);
        }
    } else {
        float pa0 = p[0] - bx->ac[0], pa1 = p[1] - bx->ac[1], pa2 = p[2] - bx->ac[2];
        float y = pa0 * bx->u[0] + pa1 * bx->u[1] + pa2 * bx->u[2];
        if (y < -bx->ra || y > bx->len + bx->rb) return 0.0F;
        float w0 = pa0 - y * bx->u[0], w1 = pa1 - y * bx->u[1], w2 = pa2 - y * bx->u[2];
        float w2_len = w0 * w0 + w1 * w1 + w2 * w2;
        if (w2_len >= bx->r_max2) return 0.0F;
        float x = sqrtf(w2_len);
        float s = (-x * bx->dr + y * bx->cone_a) * bx->inv_len;
        if (s <= 0.0F) {
            depth = box_sphere_contact(p, bx->ac, bx->ra, normal);
        } else if (s >= bx->cone_a) {
            t = 1.0F;
            depth = box_sphere_contact(p, bx->bc, bx->rb, normal);
        } else {
            float signed_dist = x * bx->cos_slope + y * bx->sin_slope - bx->ra;
            if (signed_dist >= 0.0F) return 0.0F;
            t = glm_clamp(s * bx->inv_cone_a, 0.0F, 1.0F);
            vec3 w_hat;
            if (x > 1e-7F) {
                float inv_x = 1.0F / x;
                w_hat[0] = w0 * inv_x;
                w_hat[1] = w1 * inv_x;
                w_hat[2] = w2 * inv_x;
            } else {
                vec3 ref = {fabsf(bx->u[0]) > 0.9F ? 0.0F : 1.0F, fabsf(bx->u[0]) > 0.9F ? 1.0F : 0.0F, 0.0F};
                glm_vec3_cross((float *)bx->u, ref, w_hat);
                float wlen = glm_vec3_norm(w_hat);
                if (wlen > 1e-7F) glm_vec3_scale(w_hat, 1.0F / wlen, w_hat);
                else glm_vec3_copy((vec3){0.0F, 1.0F, 0.0F}, w_hat);
            }
            for (int k = 0; k < 3; ++k) normal[k] = bx->cos_slope * w_hat[k] + bx->sin_slope * bx->u[k];
            depth = -signed_dist;
        }
    }
    *t_out = t;
    return depth > 0.0F ? depth : 0.0F;
}

static void shape_motion(const ShapeBox *bx, float t, float out[3]) {
    for (int k = 0; k < 3; ++k) {
        float ma = bx->a->c[k] - bx->a->prev[k], mb = bx->b->c[k] - bx->b->prev[k];
        out[k] = ma + t * (mb - ma);
    }
}

/* Push x out along n by depth, then Coulomb friction on the substep's displacement relative to the shape point
   (Macklin et al. 2014, 6.1): static below mu * depth, kinetic above it. */
static void resolve_contact(float x[3], const float x_prev[3], const float n[3], float depth, const float motion[3],
                            float mu) {
    glm_vec3_muladds((float *)n, depth, x);
    if (mu <= 0.0F) return;
    vec3 rel;
    for (int k = 0; k < 3; ++k) rel[k] = x[k] - x_prev[k] - motion[k];
    glm_vec3_muladds((float *)n, -glm_vec3_dot(rel, (float *)n), rel);
    float slip = glm_vec3_norm(rel), limit = mu * depth;
    if (slip <= 1e-12F) return;
    glm_vec3_muladds(rel, slip < limit ? -1.0F : -limit / slip, x);
}

typedef struct {
    float distance2, weights[3], delta[3];
    float t_axis;
} FaceWitness;

static inline void face_candidate(FaceWitness *w, const float delta[3], float u, float v, float t, float t_axis) {
    float d2 = delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2];
    if (d2 >= w->distance2) return;
    w->distance2 = d2;
    w->delta[0] = delta[0];
    w->delta[1] = delta[1];
    w->delta[2] = delta[2];
    w->weights[0] = u;
    w->weights[1] = v;
    w->weights[2] = t;
    w->t_axis = t_axis;
}

static inline void face_edge_witness(FaceWitness *w, const float p[3], const float q[3], int i, const float origin[3],
                                     const float axis[3], float axis2, float inv_axis2) {
    float edge[3] = {q[0] - p[0], q[1] - p[1], q[2] - p[2]};
    float offset[3] = {p[0] - origin[0], p[1] - origin[1], p[2] - origin[2]};
    float len2 = edge[0] * edge[0] + edge[1] * edge[1] + edge[2] * edge[2];
    float cross = edge[0] * axis[0] + edge[1] * axis[1] + edge[2] * axis[2];
    float e = edge[0] * offset[0] + edge[1] * offset[1] + edge[2] * offset[2];
    float f = axis[0] * offset[0] + axis[1] * offset[1] + axis[2] * offset[2];
    float divisor = len2 * axis2 - cross * cross;
    float u = divisor > 1e-12F * len2 * axis2 ? glm_clamp((cross * f - e * axis2) / divisor, 0.0F, 1.0F) : 0.0F;
    float v = inv_axis2 > 0.0F ? glm_clamp((cross * u + f) * inv_axis2, 0.0F, 1.0F) : 0.0F;
    u = len2 > 1e-16F ? glm_clamp((cross * v - e) / len2, 0.0F, 1.0F) : 0.0F;
    float delta[3] = {offset[0] + u * edge[0] - v * axis[0], offset[1] + u * edge[1] - v * axis[1],
                      offset[2] + u * edge[2] - v * axis[2]};
    float weights[3] = {0.0F, 0.0F, 0.0F};
    weights[i] = 1.0F - u;
    weights[(i + 1) % 3] = u;
    face_candidate(w, delta, weights[0], weights[1], weights[2], v);
}

/* Equivalent to cloth_face_contact, reusing precomputed ShapeBox terms and triangle normal with a plane-slab reject. */
static float box_face_contact(const float a[3], const float b[3], const float c[3], const float ab[3],
                              const float ac[3], const float n[3], float n2, const ShapeBox *bx, float weights[3],
                              float normal[3]) {
    float offset[3] = {bx->ac[0] - a[0], bx->ac[1] - a[1], bx->ac[2] - a[2]};
    float start = 0.0F, slope = 0.0F;
    if (n2 > 1e-18F) {
        start = n[0] * offset[0] + n[1] * offset[1] + n[2] * offset[2];
        slope = n[0] * bx->axis[0] + n[1] * bx->axis[1] + n[2] * bx->axis[2];
        float end = start + slope;
        /* If both endpoints lie on the same side of the triangle plane beyond their own sphere radii, the convex hull
           cannot reach the triangle plane. */
        if (start * end > 0.0F && start * start >= bx->ra2 * n2 && end * end >= bx->rb2 * n2) return 0.0F;
    }

    float best_depth = 0.0F;
    if (fabsf(bx->dr) > 1e-6F) {
        /* Vertices were already projected in the vertex loop and are also tested at u = 0, 1 by edge witnesses;
           sampling edge midpoints catches tapered-cone sag along long triangle edges. */
        const float *verts[3] = {a, b, c};
        for (int i = 0; i < 3; ++i) {
            vec3 vn;
            float t_unused;
            const float *next = verts[(i + 1) % 3];
            float mid[3] = {0.5F * (verts[i][0] + next[0]), 0.5F * (verts[i][1] + next[1]),
                            0.5F * (verts[i][2] + next[2])};
            if (!point_in_box(mid, bx->min, bx->max)) continue;
            float d = box_point_contact(mid, bx, vn, &t_unused);
            if (d > best_depth) {
                best_depth = d;
                weights[0] = weights[1] = weights[2] = 0.0F;
                weights[i] = 0.5F;
                weights[(i + 1) % 3] = 0.5F;
                glm_vec3_copy(vn, normal);
            }
        }
    }

    FaceWitness w = {.distance2 = bx->r_max2, .t_axis = 0.0F};
    if (n2 > 1e-18F) {
        float inv_n2 = 1.0F / n2;
        float times[3] = {0.0F, 1.0F, fabsf(slope) > 1e-12F ? glm_clamp(-start / slope, 0.0F, 1.0F) : 0.0F};
        for (int i = 0; i < 3; ++i) {
            float at[3] = {offset[0] + times[i] * bx->axis[0], offset[1] + times[i] * bx->axis[1],
                           offset[2] + times[i] * bx->axis[2]};
            float c1x = at[1] * ac[2] - at[2] * ac[1];
            float c1y = at[2] * ac[0] - at[0] * ac[2];
            float c1z = at[0] * ac[1] - at[1] * ac[0];
            float v = (n[0] * c1x + n[1] * c1y + n[2] * c1z) * inv_n2;
            float c2x = ab[1] * at[2] - ab[2] * at[1];
            float c2y = ab[2] * at[0] - ab[0] * at[2];
            float c2z = ab[0] * at[1] - ab[1] * at[0];
            float t = (n[0] * c2x + n[1] * c2y + n[2] * c2z) * inv_n2;
            if (v < 0.0F || t < 0.0F || v + t > 1.0F) continue;
            float s_n = -(at[0] * n[0] + at[1] * n[1] + at[2] * n[2]) * inv_n2;
            float delta[3] = {n[0] * s_n, n[1] * s_n, n[2] * s_n};
            face_candidate(&w, delta, 1.0F - v - t, v, t, times[i]);
        }
    }
    const float *verts[3] = {a, b, c};
    for (int i = 0; i < 3; ++i)
        face_edge_witness(&w, verts[i], verts[(i + 1) % 3], i, bx->ac, bx->axis, bx->len2, bx->inv_len2);
    if (w.distance2 < bx->r_max2) {
        float r_local = bx->ra - w.t_axis * bx->dr;
        if (w.distance2 < r_local * r_local) {
            float distance = sqrtf(w.distance2);
            float d = r_local - distance;
            if (d > best_depth) {
                best_depth = d;
                glm_vec3_copy(w.weights, weights);
                if (distance > 1e-7F) glm_vec3_scale(w.delta, 1.0F / distance, normal);
                else if (n2 > 1e-18F) glm_vec3_scale((float *)n, 1.0F / sqrtf(n2), normal);
                else glm_vec3_copy((vec3){0.0F, 1.0F, 0.0F}, normal);
            }
        }
    }
    return best_depth;
}

static void project_shapes(ClothState *s, const ClothMesh *mesh, const float *w, const float x_prev[][3],
                           const ShapeBroadphase *bp, float thickness, float mu, bool faces) {
    (void)thickness;
    if (bp->count <= 0) return;
    /* Discrete projection to the nearest exit: the reference constraints, not a remembered side, say where the
       cloth belongs. */
    if (bp->use_y_bins) {
        for (int i = 0; i < mesh->vertices; ++i) {
            if (w[i] == 0.0F || !point_in_box(s->x[i], bp->all_min, bp->all_max)) continue;
            int cur_bin = y_bin_of(bp, s->x[i][1]);
            uint64_t mask = bp->y_mask[cur_bin];
            uint64_t visited = 0;
            while (mask) {
                int bi = ctz64(mask);
                uint64_t bit = 1ULL << (unsigned)bi;
                mask &= ~bit;
                visited |= bit;
                const ShapeBox *bx = &bp->boxes[bi];
                if (!point_in_box(s->x[i], bx->min, bx->max)) continue;
                vec3 normal, motion;
                float t = 0.0F;
                float depth = box_point_contact(s->x[i], bx, normal, &t);
                if (depth <= 0.0F) continue;
                shape_motion(bx, t, motion);
                resolve_contact(s->x[i], x_prev[i], normal, depth, motion, mu);
                int next_bin = y_bin_of(bp, s->x[i][1]);
                if (next_bin != cur_bin) {
                    cur_bin = next_bin;
                    mask |= bp->y_mask[cur_bin] & ~visited;
                }
            }
        }
    } else {
        for (int i = 0; i < mesh->vertices; ++i) {
            if (w[i] == 0.0F || !point_in_box(s->x[i], bp->all_min, bp->all_max)) continue;
            for (int bi = 0; bi < bp->count; ++bi) {
                const ShapeBox *bx = &bp->boxes[bi];
                if (!point_in_box(s->x[i], bx->min, bx->max)) continue;
                vec3 normal, motion;
                float t = 0.0F;
                float depth = box_point_contact(s->x[i], bx, normal, &t);
                if (depth <= 0.0F) continue;
                shape_motion(bx, t, motion);
                resolve_contact(s->x[i], x_prev[i], normal, depth, motion, mu);
            }
        }
    }
    if (!faces || mesh->faces <= 0) return;
    for (int f = 0; f < mesh->faces; ++f) {
        const ClothFace face = mesh->face[f];
        if (w[face.a] == 0.0F && w[face.b] == 0.0F && w[face.c] == 0.0F) continue;
        const float *pa = s->x[face.a], *pb = s->x[face.b], *pc = s->x[face.c];
        float fmin[3], fmax[3];
        fmin[1] = fminf(pa[1], fminf(pb[1], pc[1]));
        fmax[1] = fmaxf(pa[1], fmaxf(pb[1], pc[1]));
        if (fmax[1] < bp->all_min[1] || fmin[1] > bp->all_max[1]) continue;
        uint64_t fmask = 0;
        if (bp->use_y_bins) {
            int b0 = y_bin_of(bp, fmin[1]);
            int b1 = y_bin_of(bp, fmax[1]);
            for (int b = b0; b <= b1; ++b) fmask |= bp->y_mask[b];
            if (!fmask) continue;
        }
        fmin[0] = fminf(pa[0], fminf(pb[0], pc[0]));
        fmax[0] = fmaxf(pa[0], fmaxf(pb[0], pc[0]));
        if (fmax[0] < bp->all_min[0] || fmin[0] > bp->all_max[0]) continue;
        fmin[2] = fminf(pa[2], fminf(pb[2], pc[2]));
        fmax[2] = fmaxf(pa[2], fmaxf(pb[2], pc[2]));
        if (fmax[2] < bp->all_min[2] || fmin[2] > bp->all_max[2]) continue;
        const float *ra = mesh->rest[face.a], *rb = mesh->rest[face.b], *rc = mesh->rest[face.c];
        float d00 = rb[0] - ra[0], d01 = rb[1] - ra[1], d02 = rb[2] - ra[2];
        float d10 = rc[0] - rb[0], d11 = rc[1] - rb[1], d12 = rc[2] - rb[2];
        float d20 = ra[0] - rc[0], d21 = ra[1] - rc[1], d22 = ra[2] - rc[2];
        float e0 = d00 * d00 + d01 * d01 + d02 * d02;
        float e1 = d10 * d10 + d11 * d11 + d12 * d12;
        float e2 = d20 * d20 + d21 * d21 + d22 * d22;
        float max_e2 = fmaxf(e0, fmaxf(e1, e2));
        if (max_e2 <= bp->min_face_edge2) continue;
        float min_e2 = fminf(e0, fminf(e1, e2));
        float ab[3], ac[3], fn[3], mid_f[3];
        float fn2 = 0.0F;
        const int ids[] = {face.a, face.b, face.c};
        bool mid_dirty = true, tri_dirty = true;
        int bi_iter = 0;
        while (bp->use_y_bins ? (fmask != 0) : (bi_iter < bp->count)) {
            int bi;
            if (bp->use_y_bins) {
                bi = ctz64(fmask);
                fmask &= fmask - 1;
            } else {
                bi = bi_iter++;
            }
            const ShapeBox *bx = &bp->boxes[bi];
            if (max_e2 <= bx->face_edge2 || !box_overlaps(fmin, fmax, bx->min, bx->max)) continue;
            if (mid_dirty) {
                mid_f[0] = (pa[0] + pb[0] + pc[0]) * (1.0F / 3.0F);
                mid_f[1] = (pa[1] + pb[1] + pc[1]) * (1.0F / 3.0F);
                mid_f[2] = (pa[2] + pb[2] + pc[2]) * (1.0F / 3.0F);
                mid_dirty = false;
            }
            /* Exact separating-axis reject along the shortest vector from the cone axis to the triangle centroid:
               the round cone is conv(sphere(ac, ra), sphere(bc, rb)), so its support along r is
               max(ra*|r|, axis.r + rb*|r|). If every triangle vertex lies at or beyond that plane, depth is 0. */
            float ma0 = mid_f[0] - bx->ac[0], ma1 = mid_f[1] - bx->ac[1], ma2 = mid_f[2] - bx->ac[2];
            float t_ax = bx->inv_len2 > 0.0F ? glm_clamp((ma0 * bx->axis[0] + ma1 * bx->axis[1] + ma2 * bx->axis[2]) * bx->inv_len2, 0.0F, 1.0F) : 0.0F;
            float rx = ma0 - t_ax * bx->axis[0], ry = ma1 - t_ax * bx->axis[1], rz = ma2 - t_ax * bx->axis[2];
            float r2 = rx * rx + ry * ry + rz * rz;
            if (r2 > 1e-12F) {
                float r_len = sqrtf(r2);
                float cone_a = bx->ra * r_len;
                float cone_b = (bx->axis[0] * rx + bx->axis[1] * ry + bx->axis[2] * rz) + bx->rb * r_len;
                float cone_max = cone_a > cone_b ? cone_a : cone_b;
                float da = (pa[0] - bx->ac[0]) * rx + (pa[1] - bx->ac[1]) * ry + (pa[2] - bx->ac[2]) * rz;
                if (da >= cone_max) {
                    float db = (pb[0] - bx->ac[0]) * rx + (pb[1] - bx->ac[1]) * ry + (pb[2] - bx->ac[2]) * rz;
                    if (db >= cone_max) {
                        float dc = (pc[0] - bx->ac[0]) * rx + (pc[1] - bx->ac[1]) * ry + (pc[2] - bx->ac[2]) * rz;
                        if (dc >= cone_max) continue;
                    }
                }
            }
            if (tri_dirty) {
                ab[0] = pb[0] - pa[0]; ab[1] = pb[1] - pa[1]; ab[2] = pb[2] - pa[2];
                ac[0] = pc[0] - pa[0]; ac[1] = pc[1] - pa[1]; ac[2] = pc[2] - pa[2];
                fn[0] = ab[1] * ac[2] - ab[2] * ac[1];
                fn[1] = ab[2] * ac[0] - ab[0] * ac[2];
                fn[2] = ab[0] * ac[1] - ab[1] * ac[0];
                fn2 = fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2];
                tri_dirty = false;
            }
            vec3 bary, normal;
            float depth = box_face_contact(pa, pb, pc, ab, ac, fn, fn2, bx, bary, normal);
            if (depth <= 0.0F) continue;
            float weight = 0.0F, largest = 0.0F;
            for (int i = 0; i < 3; ++i) {
                float bw = bary[i] * w[ids[i]];
                weight += bary[i] * bw;
                largest = fmaxf(largest, bw);
            }
            if (weight < 1e-8F || largest < 1e-8F) continue;
            /* Clamp against the shortest face edge so an irregular triangle cannot spike strain. */
            float impulse = fminf(depth / weight, 0.25F * sqrtf(min_e2) / largest);
            for (int i = 0; i < 3; ++i) {
                if (w[ids[i]] <= 0.0F) continue;
                glm_vec3_muladds(normal, impulse * bary[i] * w[ids[i]], s->x[ids[i]]);
            }
            mid_dirty = true;
            tri_dirty = true;
        }
    }
}

static void move_point(const float (*move)[4], const float p[3], float out[3]) {
    if (!move) {
        glm_vec3_copy((float *)p, out);
        return;
    }
    for (int r = 0; r < 3; ++r) out[r] = move[r][0] * p[0] + move[r][1] * p[1] + move[r][2] * p[2] + move[r][3];
}

/* A vertex inside a convex leaves through the face it entered by, judged from its previous position carried with the
   convex; a vertex already inside at the substep start takes the nearest face. */
static void project_convexes(ClothState *s, const ClothMesh *mesh, const float *w, const float x_prev[][3],
                             const StepWork *wk, const float (*move)[4], float thickness, float mu) {
    for (int c = 0; c < wk->convex_count; ++c) {
        const ConvexPlanes *cv = &wk->convex[c];
        for (int i = 0; i < mesh->vertices; ++i) {
            if (w[i] == 0.0F) continue;
            int nearest = -1;
            float nearest_d = -FLT_MAX;
            bool inside = true;
            for (int f = 0; f < cv->plane_count && inside; ++f) {
                float d = glm_vec3_dot((float *)cv->planes[f], s->x[i]) + cv->planes[f][3];
                inside = d < thickness;
                if (d > nearest_d) {
                    nearest_d = d;
                    nearest = f;
                }
            }
            if (!inside) continue;
            vec3 from;
            move_point(move, x_prev[i], from);
            int entry = -1;
            float enter = -1.0F;
            for (int f = 0; f < cv->plane_count; ++f) {
                float a = glm_vec3_dot((float *)cv->planes[f], from) + cv->planes[f][3] - thickness;
                float b = glm_vec3_dot((float *)cv->planes[f], s->x[i]) + cv->planes[f][3] - thickness;
                if (a < 0.0F) continue;
                float t = a / (a - b);
                if (t > enter) {
                    enter = t;
                    entry = f;
                }
            }
            int face = entry >= 0 ? entry : nearest;
            float depth = thickness - (glm_vec3_dot((float *)cv->planes[face], s->x[i]) + cv->planes[face][3]);
            vec3 motion;
            glm_vec3_sub(from, (float *)x_prev[i], motion);
            resolve_contact(s->x[i], x_prev[i], cv->planes[face], depth, motion, mu);
        }
    }
}

static void project_max_distance(ClothState *s, const ClothMesh *mesh, const float *w, const ClothReference *ref,
                                 const float *r) {
    for (int i = 0; i < mesh->vertices; ++i) {
        if (w[i] == 0.0F) continue;
        vec3 offset;
        glm_vec3_sub(s->x[i], (float *)ref[i].x, offset);
        float distance2 = glm_vec3_norm2(offset);
        if (distance2 <= r[i] * r[i]) continue;
        glm_vec3_muladds(offset, r[i] / sqrtf(distance2) - 1.0F, s->x[i]);
    }
}

/* How deep x lies inside its backstop, and the push back to its surface. An infinite radius is the half-space
   behind the plane d along b, which is what a flat or concave body gives. */
static float backstop_depth(const float x[3], const ClothReference *ref, ClothBackstop bs, float push[3]) {
    if (bs.R <= 0.0F) return 0.0F;
    vec3 offset;
    glm_vec3_sub((float *)x, (float *)ref->x, offset);
    if (isinf(bs.R)) {
        float depth = glm_vec3_dot(offset, (float *)ref->b) - bs.d;
        glm_vec3_scale((float *)ref->b, -depth, push);
        return depth;
    }
    glm_vec3_muladds((float *)ref->b, -(bs.d + bs.R), offset); /* now from the centre */
    float distance = glm_vec3_norm(offset);
    float depth = bs.R - distance;
    if (depth <= 0.0F) return depth;
    if (distance > 1e-7F) glm_vec3_scale(offset, depth / distance, push);
    else glm_vec3_scale((float *)ref->b, -depth, push);
    return depth;
}

static void project_backstop(ClothState *s, const ClothMesh *mesh, const float *w, const ClothReference *ref,
                             const ClothBackstop *bs) {
    for (int i = 0; i < mesh->vertices; ++i) {
        vec3 push;
        if (w[i] != 0.0F && backstop_depth(s->x[i], &ref[i], bs[i], push) > 0.0F)
            glm_vec3_add(s->x[i], push, s->x[i]);
    }
}

static void project_tethers(ClothState *s, const ClothMesh *mesh, const float *w) {
    for (int i = 0; i < mesh->vertices; ++i) {
        ClothTether t = mesh->tether[i];
        if (t.pin < 0 || w[i] == 0.0F) continue;
        vec3 offset;
        glm_vec3_sub(s->x[i], s->x[t.pin], offset);
        float distance2 = glm_vec3_norm2(offset);
        if (distance2 > t.max_length * t.max_length) {
            glm_vec3_scale(offset, t.max_length / sqrtf(distance2), offset);
            glm_vec3_add(s->x[t.pin], offset, s->x[i]);
        }
    }
}

static void compute_vertex_normals(const ClothMesh *mesh, const float pos[][3], float out[][3]) {
    memset(out, 0, (size_t)mesh->vertices * sizeof out[0]);
    for (int f = 0; f < mesh->faces; ++f) {
        ClothFace face = mesh->face[f];
        vec3 ab, ac, n;
        glm_vec3_sub((float *)pos[face.b], (float *)pos[face.a], ab);
        glm_vec3_sub((float *)pos[face.c], (float *)pos[face.a], ac);
        glm_vec3_cross(ab, ac, n);
        glm_vec3_add(out[face.a], n, out[face.a]);
        glm_vec3_add(out[face.b], n, out[face.b]);
        glm_vec3_add(out[face.c], n, out[face.c]);
    }
    for (int i = 0; i < mesh->vertices; ++i) {
        float len = glm_vec3_norm(out[i]);
        if (len > 1e-8F) glm_vec3_scale(out[i], 1.0F / len, out[i]);
        else glm_vec3_zero(out[i]);
    }
}

static void kinematic_weights(const ClothMesh *mesh, const float *r, float *w) {
    for (int i = 0; i < mesh->vertices; ++i) w[i] = r[i] > 0.0F ? mesh->inv_area[i] : 0.0F;
}

/* Integrate (3D frame inertia + Coriolis + world-relative air drag) -> [max distance -> tethers -> bend, stretch ->
   max distance -> tethers -> backstop -> collision] x iterations -> velocity from positions. Collision has the last
   word, since penetration is the visible defect and the backstop pushes the same way. */
void cloth_step(ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, float dt, const ClothFrame *frame,
                const ClothReference *ref, const float *max_distance, const ClothBackstop *backstop,
                const ClothShapes *shapes) {
    if (!s) return;
    s->frame_valid = s->mesh == mesh && frame_motion_valid(frame) &&
                     cloth_frame_valid(mesh, m, dt, ref, max_distance, backstop, shapes);
    if (!s->frame_valid) return;
    const float *r = max_distance ? max_distance : mesh->max_distance;
    const ClothBackstop *bs = backstop ? backstop : mesh->backstop;
    StepWork *wk = &work;
    float (*x_prev)[3] = wk->x_prev;
    float *w = wk->w;
    kinematic_weights(mesh, r, w);
    build_broadphase(shapes, m->thickness, &wk->bp);
    prepare_convexes(shapes, wk);
    const float (*move)[4] = shapes ? shapes->convex_move : NULL;

    float inv_dt = 1.0F / dt;
    float drag_damp = m->drag > 0.0F ? (1.0F - expf(-m->drag * dt)) : 0.0F;
    float aero_damp = m->aero_drag > 0.0F ? (1.0F - expf(-m->aero_drag * dt)) : 0.0F;
    if (aero_damp > 0.0F) compute_vertex_normals(mesh, s->x, wk->v_normals);

    const bool has_frame_rot = frame && (frame->angular_vel[0] != 0.0F || frame->angular_vel[1] != 0.0F ||
                                         frame->angular_vel[2] != 0.0F || frame->angular_accel[0] != 0.0F ||
                                         frame->angular_accel[1] != 0.0F || frame->angular_accel[2] != 0.0F);
    for (int i = 0; i < mesh->vertices; ++i) {
        glm_vec3_copy(s->x[i], x_prev[i]);
        if (w[i] == 0.0F) {
            glm_vec3_copy((float *)ref[i].x, s->x[i]);
            continue;
        }
        vec3 accel = {0.0F, -9.81F, 0.0F};
        vec3 v_air = {0.0F, 0.0F, 0.0F};
        if (frame) {
            const float li = frame->linear_inertia;
            for (int k = 0; k < 3; ++k) {
                accel[k] -= li * frame->linear_accel[k];
                v_air[k] = frame->linear_vel[k];
            }
            if (has_frame_rot) {
                vec3 omega = {frame->angular_vel[0], frame->angular_vel[1], frame->angular_vel[2]};
                vec3 alpha = {frame->angular_accel[0], frame->angular_accel[1], frame->angular_accel[2]};
                vec3 wxr, wxwxr, axr, wxv;
                glm_vec3_cross(omega, s->x[i], wxr);
                glm_vec3_cross(omega, wxr, wxwxr);
                glm_vec3_cross(alpha, s->x[i], axr);
                glm_vec3_cross(omega, s->velocity[i], wxv);
                /* Non-inertial frame acceleration: Euler (-alpha x r), centrifugal (-omega x (omega x r)),
                   and Coriolis (-2 * omega x v). Still world air moves at -(linear_vel + omega x r) in sim space. */
                const float ai = frame->angular_inertia;
                for (int k = 0; k < 3; ++k) {
                    accel[k] -= ai * (axr[k] + wxwxr[k] + 2.0F * wxv[k]);
                    v_air[k] += wxr[k];
                }
            }
        }
        glm_vec3_muladds(accel, dt, s->velocity[i]);
        vec3 v_rel = {s->velocity[i][0] + v_air[0], s->velocity[i][1] + v_air[1], s->velocity[i][2] + v_air[2]};
        if (drag_damp > 0.0F) {
            glm_vec3_muladds(v_rel, -drag_damp, s->velocity[i]);
            glm_vec3_scale(v_rel, 1.0F - drag_damp, v_rel);
        }
        if (aero_damp > 0.0F) {
            float vn = glm_vec3_dot(v_rel, wk->v_normals[i]);
            glm_vec3_muladds(wk->v_normals[i], -aero_damp * vn, s->velocity[i]);
        }
        glm_vec3_muladds(s->velocity[i], dt, s->x[i]);
    }

    /* Weights are inverse area; multiplying compliance by density cancels the same factor in mass. */
    float scale = m->density / (dt * dt);
    float weft_s = m->weft_stretch_scale > 0.0F ? m->weft_stretch_scale : 1.0F;
    float diag_s = m->diag_stretch_scale > 0.0F ? m->diag_stretch_scale : 1.0F;
    float weft_b = m->weft_bend_scale > 0.0F ? m->weft_bend_scale : 1.0F;
    const float stretch_alpha[3] = {m->stretch * scale, m->stretch * weft_s * scale, m->stretch * diag_s * scale};
    const float cl = m->compression_limit > 0.0F ? m->compression_limit : 0.0F;
    const float stretch_min[3] = {1.0F - cl, 1.0F - 0.5F * cl, 1.0F - cl};
    const float bend_alpha[2] = {m->bend * scale, m->bend * weft_b * scale};
    if (m->iterations > 1) {
        memset(s->bend_lambda, 0, (size_t)mesh->edges * sizeof(float));
        memset(s->stretch_lambda, 0, (size_t)mesh->edges * sizeof(float));
    }
    const float mu = m->friction;

    for (int pass = 0; pass < m->iterations; ++pass) {
        project_max_distance(s, mesh, w, ref, r);
        if (mesh->tether) project_tethers(s, mesh, w);
        for (int k = 0; k < mesh->edges; ++k) {
            int i = (pass % 2 == 0) ? k : mesh->edges - 1 - k;
            const ClothEdge *e = mesh->edge + i;
            if (e->d >= 0) {
                bend(s->x, e, w, bend_alpha[e->kind != CLOTH_EDGE_WARP], m->iterations > 1 ? &s->bend_lambda[i] : NULL);
            }
        }
        /* Three alternating XPBD stretch sweeps keep single-iteration fabrics inextensible across multi-ring skirts
           and fast swings without repeating expensive dihedral bend or collision passes. */
        for (int sp = 0; sp < 3; ++sp) {
            const bool rev = ((pass + sp) & 1) != 0;
            if (pass == 0 && sp == 0) {
                for (int k = 0; k < mesh->edges; ++k) {
                    const ClothEdge *e = mesh->edge + k;
                    unsigned kind = (unsigned)e->kind <= CLOTH_EDGE_DIAG ? (unsigned)e->kind : 0U;
                    stretch_first(s->x, e, w, stretch_alpha[kind], stretch_min[kind], &s->stretch_lambda[k]);
                }
            } else {
                for (int k = 0; k < mesh->edges; ++k) {
                    int i = rev ? mesh->edges - 1 - k : k;
                    const ClothEdge *e = mesh->edge + i;
                    unsigned kind = (unsigned)e->kind <= CLOTH_EDGE_DIAG ? (unsigned)e->kind : 0U;
                    stretch(s->x, e, w, stretch_alpha[kind], stretch_min[kind], &s->stretch_lambda[i]);
                }
            }
        }
        /* Re-clamp leash and tethers after fabric relaxation before the single backstop + collision pass. */
        project_max_distance(s, mesh, w, ref, r);
        if (mesh->tether) project_tethers(s, mesh, w);
        project_backstop(s, mesh, w, ref, bs);
        bool last = pass == m->iterations - 1;
        project_shapes(s, mesh, w, (const float (*)[3])x_prev, &wk->bp, m->thickness, mu, last);
        project_convexes(s, mesh, w, (const float (*)[3])x_prev, wk, move, m->thickness, mu);
    }

    for (int i = 0; i < mesh->vertices; ++i) {
        for (int k = 0; k < 3; ++k) s->velocity[i][k] = (s->x[i][k] - x_prev[i][k]) * inv_dt;
        if (!finite_point(s->x[i]) || !finite_point(s->velocity[i])) s->frame_valid = false;
    }
}

/* Moves p along dir until it leaves the shape; the local sphere at the contact's axial parameter gives the exact ray
   exit for a sphere and converges on a cone. */
static void exit_shape_along(float p[3], const float dir[3], const ShapeBox *bx) {
    for (int iteration = 0; iteration < 8; ++iteration) {
        vec3 normal, q, delta;
        float t = 0.0F;
        if (!point_in_box(p, bx->min, bx->max) || box_point_contact(p, bx, normal, &t) <= 0.0F) return;
        glm_vec3_lerp((float *)bx->a->c, (float *)bx->b->c, t, q);
        glm_vec3_sub(p, q, delta);
        float radius = bx->ra + t * (bx->rb - bx->ra);
        float along = glm_vec3_dot(delta, (float *)dir);
        float disc = along * along - (glm_vec3_norm2(delta) - radius * radius);
        float step = disc > 0.0F ? -along + sqrtf(disc) : 0.0F;
        glm_vec3_muladds((float *)dir, fmaxf(step, 0.0F) + 1e-5F, p);
    }
}

/* b names the side of the body, not of a seat or a floor, so a convex is left through its nearest face. */
static void exit_convex_nearest(float p[3], const ConvexPlanes *cv, float thickness) {
    float nearest_d = -FLT_MAX;
    int nearest = 0;
    for (int f = 0; f < cv->plane_count; ++f) {
        float d = glm_vec3_dot((float *)cv->planes[f], p) + cv->planes[f][3];
        if (d >= thickness) return;
        if (d > nearest_d) {
            nearest_d = d;
            nearest = f;
        }
    }
    glm_vec3_muladds((float *)cv->planes[nearest], thickness - nearest_d, p);
}

bool cloth_reset(ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, const ClothReference *ref,
                 const float *max_distance, const ClothBackstop *backstop, const ClothShapes *shapes) {
    if (!s) return false;
    s->mesh = NULL;
    s->frame_valid = false;
    if (!inputs_valid(mesh, m, ref, max_distance, backstop, shapes)) return false;
    const float *r = max_distance ? max_distance : mesh->max_distance;
    StepWork *wk = &work;
    build_broadphase(shapes, m->thickness, &wk->bp);
    prepare_convexes(shapes, wk);
    for (int i = 0; i < mesh->vertices; ++i) {
        glm_vec3_copy((float *)ref[i].x, s->x[i]);
        glm_vec3_zero(s->velocity[i]);
        if (r[i] <= 0.0F) continue;
        vec3 outward;
        glm_vec3_negate_to((float *)ref[i].b, outward);
        for (int pass = 0; pass < 2; ++pass) {
            for (int bi = 0; bi < wk->bp.count; ++bi) exit_shape_along(s->x[i], outward, &wk->bp.boxes[bi]);
            for (int c = 0; c < wk->convex_count; ++c) exit_convex_nearest(s->x[i], &wk->convex[c], m->thickness);
        }
    }
    memset(s->stretch_lambda, 0, sizeof s->stretch_lambda);
    memset(s->bend_lambda, 0, sizeof s->bend_lambda);
    s->mesh = mesh;
    s->frame_valid = true;
    return true;
}

ClothMetrics cloth_measure(const ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, const ClothReference *ref,
                           const float *max_distance, const ClothBackstop *backstop, const ClothShapes *shapes) {
    if (!s || !s->frame_valid || s->mesh != mesh || !inputs_valid(mesh, m, ref, max_distance, backstop, shapes))
        return (ClothMetrics){0};
    const float *r = max_distance ? max_distance : mesh->max_distance;
    const ClothBackstop *bs = backstop ? backstop : mesh->backstop;
    StepWork *wk = &work;
    build_broadphase(shapes, m->thickness, &wk->bp);
    prepare_convexes(shapes, wk);
    ClothMetrics out = {.finite = true};
    float max_speed2 = 0.0F;
    for (int i = 0; i < mesh->vertices; ++i) {
        out.finite &= finite_point(s->x[i]) && finite_point(s->velocity[i]);
        const float *vi = s->velocity[i];
        float v2 = vi[0] * vi[0] + vi[1] * vi[1] + vi[2] * vi[2];
        if (v2 > max_speed2) max_speed2 = v2;
        float dx = s->x[i][0] - ref[i].x[0], dy = s->x[i][1] - ref[i].x[1], dz = s->x[i][2] - ref[i].x[2];
        float d2 = dx * dx + dy * dy + dz * dz;
        float best_r = r[i] + out.max_distance_excess_m;
        if (d2 > best_r * best_r) out.max_distance_excess_m = sqrtf(d2) - r[i];
        vec3 push;
        if (r[i] > 0.0F)
            out.backstop_depth_m = fmaxf(out.backstop_depth_m, backstop_depth(s->x[i], &ref[i], bs[i], push));
        float held = 0.0F;
        const bool x_in_all = r[i] > 0.0F && point_in_box(s->x[i], wk->bp.all_min, wk->bp.all_max);
        const bool ref_in_all = point_in_box(ref[i].x, wk->bp.all_min, wk->bp.all_max);
        if (x_in_all || ref_in_all) {
            if (wk->bp.use_y_bins) {
                uint64_t mask = (x_in_all ? wk->bp.y_mask[y_bin_of(&wk->bp, s->x[i][1])] : 0ULL) |
                                (ref_in_all ? wk->bp.y_mask[y_bin_of(&wk->bp, ref[i].x[1])] : 0ULL);
                while (mask) {
                    int bi = ctz64(mask);
                    mask &= mask - 1;
                    vec3 normal;
                    float t;
                    const ShapeBox *bx = &wk->bp.boxes[bi];
                    if (x_in_all && point_in_box(s->x[i], bx->min, bx->max))
                        out.penetration = fmaxf(out.penetration, box_point_contact(s->x[i], bx, normal, &t));
                    if (ref_in_all && point_in_box(ref[i].x, bx->min, bx->max))
                        held = fmaxf(held, box_point_contact(ref[i].x, bx, normal, &t));
                }
            } else {
                for (int bi = 0; bi < wk->bp.count; ++bi) {
                    vec3 normal;
                    float t;
                    const ShapeBox *bx = &wk->bp.boxes[bi];
                    if (x_in_all && point_in_box(s->x[i], bx->min, bx->max))
                        out.penetration = fmaxf(out.penetration, box_point_contact(s->x[i], bx, normal, &t));
                    if (ref_in_all && point_in_box(ref[i].x, bx->min, bx->max))
                        held = fmaxf(held, box_point_contact(ref[i].x, bx, normal, &t));
                }
            }
        }
        if (held > r[i]) {
            ++out.held_vertices;
            out.held_depth_m = fmaxf(out.held_depth_m, held - r[i]);
        }
        for (int c = 0; c < wk->convex_count && r[i] > 0.0F; ++c) {
            float outside = -FLT_MAX;
            for (int f = 0; f < wk->convex[c].plane_count; ++f)
                outside = fmaxf(outside, glm_vec3_dot(wk->convex[c].planes[f], (float *)s->x[i]) + wk->convex[c].planes[f][3]);
            out.penetration = fmaxf(out.penetration, m->thickness - outside);
        }
    }
    out.speed = sqrtf(max_speed2);
    float max_ratio2 = 1.0F;
    for (int i = 0; i < mesh->edges; ++i) {
        const ClothEdge *e = mesh->edge + i;
        const float *xa = s->x[e->a], *xb = s->x[e->b];
        float ex = xb[0] - xa[0], ey = xb[1] - xa[1], ez = xb[2] - xa[2];
        float d2 = ex * ex + ey * ey + ez * ez;
        float l2 = e->length * e->length;
        if (d2 > max_ratio2 * l2) max_ratio2 = d2 / l2;
    }
    out.stretch = sqrtf(max_ratio2) - 1.0F;
    out.finite &= isfinite(out.speed) && isfinite(out.stretch) && isfinite(out.penetration) &&
                  isfinite(out.max_distance_excess_m) && isfinite(out.backstop_depth_m) && isfinite(out.held_depth_m);
    return out;
}
