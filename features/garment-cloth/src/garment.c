#include "garment/garment.h"
#include "garment/record_layout.h"
#include "core/nt_assert.h"
#include "hash/nt_hash.h"
#include "math/nt_math.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

_Static_assert(GARMENT_RECORD_FLOATS == 12, "packed transfer record is 12 floats");
_Static_assert(sizeof(nt_skeletal_mat34_t) == 12 * sizeof(float), "palette record is 12 floats");

/* Inputs are finite at entry, so compare-select avoids IEEE NaN fminf/fmaxf branches in WASM. */
static inline float fast_minf(float a, float b) { return a < b ? a : b; }
static inline float fast_maxf(float a, float b) { return a > b ? a : b; }
static inline float fast_clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static inline bool finite_point(const float p[3]) {
    return isfinite(p[0]) && isfinite(p[1]) && isfinite(p[2]);
}

static inline float length3(const float p[3]) {
    return sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
}

static inline bool normalize3(float v[3]) {
    float len = length3(v);
    if (!isfinite(len) || len <= 1e-8F) return false;
    float inv = 1.0F / len;
    v[0] *= inv;
    v[1] *= inv;
    v[2] *= inv;
    return true;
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

// #region view

_Static_assert(sizeof(GarmentBlobHeader) == 64 && offsetof(GarmentBlobHeader, pieces_off) == 56, "blob header layout");
_Static_assert(sizeof(ClothMaterial) == 56 && offsetof(ClothMaterial, iterations) == 20 &&
                   offsetof(ClothMaterial, aero_drag) == 28 && offsetof(ClothMaterial, friction) == 48 &&
                   offsetof(ClothMaterial, compression_limit) == 52,
               "material layout");
_Static_assert(sizeof(GarmentBlobPiece) == 132 && offsetof(GarmentBlobPiece, material) == 28 &&
                   offsetof(GarmentBlobPiece, rest_off) == 84,
               "piece layout");
_Static_assert(sizeof(ClothFace) == 6 && sizeof(ClothTether) == 8 && sizeof(ClothBackstop) == 8,
               "face, tether and backstop layout");
_Static_assert(sizeof(ClothStretchEdge) == 8 && offsetof(ClothStretchEdge, length) == 4, "stretch edge layout");
_Static_assert(sizeof(ClothBendHinge) == 16 && offsetof(ClothBendHinge, rest_angle) == 8 &&
                   offsetof(ClothBendHinge, rest_geom) == 12,
               "bend hinge layout");
_Static_assert(sizeof(ClothRestBasis) == 20 && offsetof(ClothRestBasis, ref_neighbor) == 16, "rest basis layout");
_Static_assert(sizeof(GarmentSkin) == 24 && offsetof(GarmentSkin, weight) == 8, "skin layout");
_Static_assert(sizeof(GarmentSphere) == 20 && offsetof(GarmentSphere, center) == 4 && offsetof(GarmentSphere, radius) == 16,
               "sphere layout");
_Static_assert(sizeof(ClothCone) == 2, "cone layout");
_Static_assert(sizeof(GarmentCorrective) == 32 && offsetof(GarmentCorrective, direction) == 12 &&
                   offsetof(GarmentCorrective, backstop) == 24,
               "corrective layout");

static inline const void *blob_ptr(const uint8_t *base, uint32_t size, uint32_t off, uint32_t bytes, uint32_t align) {
    NT_ASSERT(off >= sizeof(GarmentBlobHeader) && (off % align) == 0 && bytes <= size && off <= size - bytes);
    return base + off;
}

static inline const char *blob_string(const char *strings, uint32_t strings_size, uint32_t off) {
    NT_ASSERT(off < strings_size);
    return strings + off;
}

const GarmentSet *garment_view(const void *blob, uint32_t size, GarmentView *out) {
    NT_ASSERT(blob && out && ((uintptr_t)blob & 3U) == 0 && size >= sizeof(GarmentBlobHeader));
    const uint8_t *base = blob;
    const GarmentBlobHeader *h = (const GarmentBlobHeader *)base;
    NT_ASSERT(h->magic == GARMENT_BLOB_MAGIC && h->version == GARMENT_BLOB_VERSION &&
              h->header_size == sizeof(GarmentBlobHeader) && h->size == size);
    NT_ASSERT(h->piece_count <= GARMENT_PIECES_MAX && h->bone_count <= GARMENT_BONES_MAX &&
              h->sphere_count <= CLOTH_SHAPES && h->cone_count <= CLOTH_SHAPES &&
              h->corrective_count <= GARMENT_CORRECTIVES_MAX);
    memset(out, 0, sizeof *out);
    if (h->piece_count == 0) return NULL;
    NT_ASSERT(h->bone_count > 0 && h->strings_size > 0);
    const char *strings = blob_ptr(base, size, h->strings_off, h->strings_size, 1);
    NT_ASSERT(strings[h->strings_size - 1] == '\0');
    const uint32_t *bone_name_offs = blob_ptr(base, size, h->bone_names_off, (uint32_t)h->bone_count * 4U, 4);
    for (int i = 0; i < h->bone_count; ++i) out->bone_names[i] = blob_string(strings, h->strings_size, bone_name_offs[i]);
    out->set.id = blob_string(strings, h->strings_size, h->id_off);
    out->set.bone_names = out->bone_names;
    out->set.inverse_binds =
        blob_ptr(base, size, h->inverse_binds_off, (uint32_t)h->bone_count * sizeof(nt_skeletal_mat34_t), 4);
    out->set.bone_count = h->bone_count;
    if (h->sphere_count > 0) {
        out->set.spheres = blob_ptr(base, size, h->spheres_off, (uint32_t)h->sphere_count * sizeof(GarmentSphere), 4);
        out->set.sphere_count = h->sphere_count;
        for (int i = 0; i < h->sphere_count; ++i) NT_ASSERT(out->set.spheres[i].bone < h->bone_count);
    }
    if (h->cone_count > 0) {
        out->set.cones = blob_ptr(base, size, h->cones_off, (uint32_t)h->cone_count * sizeof(ClothCone), 1);
        out->set.cone_count = h->cone_count;
        for (int i = 0; i < h->cone_count; ++i)
            NT_ASSERT(out->set.cones[i].a < h->sphere_count && out->set.cones[i].b < h->sphere_count);
    }
    if (h->corrective_count > 0) {
        const uint32_t *cn_offs = blob_ptr(base, size, h->corrective_names_off, (uint32_t)h->corrective_count * 4U, 4);
        for (int i = 0; i < h->corrective_count; ++i) {
            out->corrective_names[i] = blob_string(strings, h->strings_size, cn_offs[i]);
            for (int j = 0; j < i; ++j) NT_ASSERT(strcmp(out->corrective_names[i], out->corrective_names[j]) != 0);
        }
        out->set.corrective_names = out->corrective_names;
        out->set.corrective_count = h->corrective_count;
    }
    const GarmentBlobPiece *bp = blob_ptr(base, size, h->pieces_off, (uint32_t)h->piece_count * sizeof(GarmentBlobPiece), 4);
    for (int p = 0; p < h->piece_count; ++p) {
        const GarmentBlobPiece *s = &bp[p];
        const uint32_t nv = s->vertices;
        NT_ASSERT(nv >= 3 && nv <= CLOTH_VERTICES && s->kinematic_count <= nv && s->faces >= 1 &&
                  s->edges >= 3 && s->edges <= CLOTH_EDGES &&
                  (uint32_t)s->warp_edges + (uint32_t)s->weft_edges <= s->edges &&
                  s->hinges <= s->edges && s->warp_hinges <= s->hinges &&
                  (s->corrective_off == 0 || h->corrective_count > 0));
        const float *inv_area = blob_ptr(base, size, s->inv_area_off, nv * sizeof(float), 4);
        const ClothFace *face = blob_ptr(base, size, s->faces_off, (uint32_t)s->faces * sizeof(ClothFace), 2);
        const ClothStretchEdge *edge = blob_ptr(base, size, s->edges_off, (uint32_t)s->edges * sizeof(ClothStretchEdge), 4);
        const ClothBendHinge *hinge =
            s->hinges ? blob_ptr(base, size, s->hinges_off, (uint32_t)s->hinges * sizeof(ClothBendHinge), 4) : NULL;
        const ClothTether *tether =
            s->tethers_off ? blob_ptr(base, size, s->tethers_off, nv * sizeof(ClothTether), 4) : NULL;
        const float *max_distance = blob_ptr(base, size, s->max_distance_off, nv * sizeof(float), 4);
        const ClothBackstop *backstop = blob_ptr(base, size, s->backstop_off, nv * sizeof(ClothBackstop), 4);
        const ClothRestBasis *basis = blob_ptr(base, size, s->basis_off, nv * sizeof(ClothRestBasis), 4);
        const GarmentSkin *skin = blob_ptr(base, size, s->skin_off, nv * sizeof(GarmentSkin), 4);
        const GarmentCorrective *corrective =
            s->corrective_off
                ? blob_ptr(base, size, s->corrective_off,
                           (uint32_t)h->corrective_count * nv * sizeof(GarmentCorrective), 4)
                : NULL;
        for (uint32_t i = 0; i < nv; ++i) {
            if (i < s->kinematic_count) NT_ASSERT(max_distance[i] == 0.0F && inv_area[i] == 0.0F);
            else NT_ASSERT(max_distance[i] > 0.0F && isfinite(inv_area[i]) && inv_area[i] > 0.0F);
            NT_ASSERT(isfinite(backstop[i].d) && backstop[i].d >= 0.0F && isfinite(backstop[i].k));
            NT_ASSERT(basis[i].ref_neighbor < nv && isfinite(basis[i].q0_inv[0]) && isfinite(basis[i].q0_inv[1]) &&
                      isfinite(basis[i].q0_inv[2]) && isfinite(basis[i].q0_inv[3]));
            for (int j = 0; j < 4; ++j) NT_ASSERT(skin[i].bone[j] < h->bone_count);
            if (tether) NT_ASSERT(tether[i].pin >= -1 && tether[i].pin < (int)s->kinematic_count);
        }
        for (uint32_t i = 0; i < s->faces; ++i) NT_ASSERT(face[i].a < nv && face[i].b < nv && face[i].c < nv);
        for (uint32_t i = 0; i < s->edges; ++i) NT_ASSERT(edge[i].a < nv && edge[i].b < nv);
        for (uint32_t i = 0; i < s->hinges; ++i)
            NT_ASSERT(hinge[i].a < nv && hinge[i].b < nv && hinge[i].c < nv && hinge[i].d < nv);
        if (corrective) {
            for (uint32_t i = 0; i < (uint32_t)h->corrective_count * nv; ++i)
                NT_ASSERT(isfinite(corrective[i].backstop.d) && corrective[i].backstop.d >= 0.0F &&
                          isfinite(corrective[i].backstop.k));
        }
        out->meshes[p] = (ClothMesh){
            .vertices = (int)nv,
            .kinematic_count = (int)s->kinematic_count,
            .faces = (int)s->faces,
            .edges = (int)s->edges,
            .warp_edges = (int)s->warp_edges,
            .weft_edges = (int)s->weft_edges,
            .hinges = (int)s->hinges,
            .warp_hinges = (int)s->warp_hinges,
            .rest = blob_ptr(base, size, s->rest_off, nv * 3U * sizeof(float), 4),
            .inv_area = inv_area,
            .face = face,
            .edge = edge,
            .hinge = hinge,
            .tether = tether,
            .max_distance = max_distance,
            .backstop = backstop,
            .basis = basis,
        };
        out->pieces[p] = (GarmentAsset){
            .id = blob_string(strings, h->strings_size, s->id_off),
            .mesh = &out->meshes[p],
            .skin = skin,
            .direction = blob_ptr(base, size, s->direction_off, nv * 3U * sizeof(float), 4),
            .corrective = corrective,
            .material = s->material,
            .linear_inertia = s->linear_inertia,
            .angular_inertia = s->angular_inertia,
        };
    }
    out->set.pieces = out->pieces;
    out->set.piece_count = h->piece_count;
    return &out->set;
}

// #endregion

// #region scratch

enum { CLOTH_Y_BINS = 16, CLOTH_XZ_BINS = 8 };

/* Thickness-invariant round-cone geometry computed once per substep and shared across pieces. */
typedef struct {
    const ClothSphere *a, *b;
    float ac[3], bc[3], axis[3], u[3];
    float ra_raw, rb_raw, dr;
    float len, len2, inv_len, inv_len2;
    float cone_a, inv_cone_a, cos_slope, cos_slope2, inv_cos_slope, sin_slope;
    bool degenerate;
} ConeGeom;

typedef struct {
    int plane_count;
    vec4 planes[CLOTH_CONVEX_PLANES];
} ConvexPlanes;

typedef struct {
    ConeGeom cones[2 * CLOTH_SHAPES];
    int cone_count;
    ConvexPlanes convex[CLOTH_CONVEXES];
    int convex_count;
} SubstepShapes;

typedef struct {
    float min[3], max[3];
    float face_edge2;
    float pad;
} ShapeBounds;

typedef struct {
    const ConeGeom *g;
    float min[3], max[3];
    float ra, rb, ra2, rb2, r_min, r_max, r_max2, face_edge2;
} ShapeBox;

typedef struct {
    ShapeBounds bounds[2 * CLOTH_SHAPES];
    ShapeBox boxes[2 * CLOTH_SHAPES];
    uint64_t y_mask[CLOTH_Y_BINS];
    uint64_t x_mask[CLOTH_XZ_BINS];
    uint64_t z_mask[CLOTH_XZ_BINS];
    float y_min_edge2[CLOTH_Y_BINS];
    float all_min[3], all_max[3];
    float min_face_edge2, y_inv_span, x_inv_span, z_inv_span;
    int count;
    bool use_y_bins;
} ShapeBroadphase;

/* Single thread-local scratch shared across non-overlapping update phases so the 64 KiB web stack stays tiny. */
static _Thread_local struct {
    nt_skeletal_trs_t current[GARMENT_JOINTS_MAX];
    nt_skeletal_mat34_t model[GARMENT_JOINTS_MAX];
    nt_skeletal_mat34_t skin[GARMENT_BONES_MAX];
    ClothReference ref[CLOTH_VERTICES];
    ClothBackstop backstop[CLOTH_VERTICES];
    ClothSphere spheres[CLOTH_SHAPES];
    ClothSphere frame_spheres[CLOTH_SHAPES];
    ClothConvex convexes[CLOTH_CONVEXES];
    float move[3][4];
    SubstepShapes sub;
    union {
        struct {
            nt_skeletal_mat34_t inv_pose[GARMENT_JOINTS_MAX];
            bool has_inv[GARMENT_JOINTS_MAX];
        } kin;
        struct {
            float x_prev[CLOTH_VERTICES][3];
            float v_normals[CLOTH_VERTICES][3];
            float w[CLOTH_VERTICES];
            float stretch_lambda[CLOTH_EDGES];
            float bend_lambda[CLOTH_EDGES];
            uint64_t face_cone[CLOTH_VERTICES];
            ShapeBroadphase bp;
        } solve;
        struct {
            float dressed[CLOTH_VERTICES][3];
            float normals[CLOTH_VERTICES][3];
        } xfer;
    } u;
} scratch;

// #endregion

// #region solver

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
static inline void stretch_first(float (*restrict x)[3], const ClothStretchEdge *e, const float *restrict w, float alpha,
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
    float inv_denom = 1.0F / ((weight + alpha) * length);
    float inv_len = (target - length) * inv_denom;
    *lambda = inv_len * length;
    float fa = -inv_len * wa;
    xa[0] += dx0 * fa;
    xa[1] += dx1 * fa;
    xa[2] += dx2 * fa;
    float fb = inv_len * wb;
    xb[0] += dx0 * fb;
    xb[1] += dx1 * fb;
    xb[2] += dx2 * fb;
}

static inline void stretch(float (*restrict x)[3], const ClothStretchEdge *e, const float *restrict w, float alpha,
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
    float inv_len;
    float denom = weight + alpha;
    float num = target - length - alpha * lam;
    if (sign != 0 && ((sign > 0 && lam * denom + num < 0.0F) || (sign < 0 && lam * denom + num > 0.0F))) {
        *lambda = 0.0F;
        inv_len = -lam / length;
    } else {
        inv_len = num / (denom * length);
        *lambda = lam + inv_len * length;
    }
    float fa = -inv_len * wa;
    xa[0] += dx0 * fa;
    xa[1] += dx1 * fa;
    xa[2] += dx2 * fa;
    float fb = inv_len * wb;
    xb[0] += dx0 * fb;
    xb[1] += dx1 * fb;
    xb[2] += dx2 * fb;
}

static inline void bend(float (*restrict x)[3], const ClothBendHinge *h, const float *restrict w, float alpha,
                        float *lambda) {
    const float wa = w[h->a], wb = w[h->b], wc = w[h->c], wd = w[h->d];
    if (wa + wb + wc + wd <= 0.0F) return;
    float *xa = x[h->a], *xb = x[h->b], *xc = x[h->c], *xd = x[h->d];
    const float e0 = xb[0] - xa[0], e1 = xb[1] - xa[1], e2 = xb[2] - xa[2];
    const float ac0 = xc[0] - xa[0], ac1 = xc[1] - xa[1], ac2 = xc[2] - xa[2];
    const float ad0 = xd[0] - xa[0], ad1 = xd[1] - xa[1], ad2 = xd[2] - xa[2];
    const float n1x = e1 * ac2 - e2 * ac1, n1y = e2 * ac0 - e0 * ac2, n1z = e0 * ac1 - e1 * ac0;
    const float n2x = ad1 * e2 - ad2 * e1, n2y = ad2 * e0 - ad0 * e2, n2z = ad0 * e1 - ad1 * e0;
    const float edge2 = e0 * e0 + e1 * e1 + e2 * e2;
    const float a2 = n1x * n1x + n1y * n1y + n1z * n1z;
    const float b2 = n2x * n2x + n2y * n2y + n2z * n2z;
    if (edge2 < 1e-12F || a2 < 1e-15F || b2 < 1e-15F) return;
    const float min_norm = 0.05F * edge2;
    const float min_norm2 = min_norm * min_norm;
    if (a2 < min_norm2 || b2 < min_norm2) return;
    const float length = sqrtf(edge2);
    const float inv_length = 1.0F / length;
    const float inv_edge2 = inv_length * inv_length;
    const float reg_norm = 0.15F * edge2;
    const float reg_norm2 = reg_norm * reg_norm;
    const float a2_reg = a2 > reg_norm2 ? a2 : reg_norm2;
    const float b2_reg = b2 > reg_norm2 ? b2 : reg_norm2;
    const float dot12 = n1x * n2x + n1y * n2y + n1z * n2z;
    const float cx = n1y * n2z - n1z * n2y, cy = n1z * n2x - n1x * n2z, cz = n1x * n2y - n1y * n2x;
    const float angle = fast_atan2f((e0 * cx + e1 * cy + e2 * cz) * inv_length, dot12);
    float error = angle - h->rest_angle;
    if (error > NT_PI) error -= 2.0F * NT_PI;
    if (error < -NT_PI) error += 2.0F * NT_PI;
    const float inv_ab = -length / (a2_reg * b2_reg);
    const float s2 = b2_reg * inv_ab, s3 = a2_reg * inv_ab;
    const float g22 = a2 * s2 * s2, g33 = b2 * s3 * s3, g23_2 = 2.0F * dot12 * s2 * s3;
    const float u = (ac0 * e0 + ac1 * e1 + ac2 * e2) * inv_edge2;
    const float v = (ad0 * e0 + ad1 * e1 + ad2 * e2) * inv_edge2;
    const float um1 = u - 1.0F, vm1 = v - 1.0F;
    const float weight = wa * (um1 * um1 * g22 + um1 * vm1 * g23_2 + vm1 * vm1 * g33) +
                         wb * (u * u * g22 + u * v * g23_2 + v * v * g33) + wc * g22 + wd * g33;
    if (weight <= 0.0F) return;
    const float alpha_e = alpha * h->rest_geom;
    const float lam = lambda ? *lambda : 0.0F;
    const float dl = (-error - alpha_e * lam) / (weight + alpha_e);
    if (lambda) *lambda = lam + dl;
    const float fa = dl * wa, fb = dl * wb, fc = dl * wc, fd = dl * wd;
    const float g2x = n1x * s2, g2y = n1y * s2, g2z = n1z * s2;
    const float g3x = n2x * s3, g3y = n2y * s3, g3z = n2z * s3;
    const float ka2 = um1 * fa, ka3 = vm1 * fa;
    xa[0] += g2x * ka2 + g3x * ka3; xa[1] += g2y * ka2 + g3y * ka3; xa[2] += g2z * ka2 + g3z * ka3;
    const float kb2 = -u * fb, kb3 = -v * fb;
    xb[0] += g2x * kb2 + g3x * kb3; xb[1] += g2y * kb2 + g3y * kb3; xb[2] += g2z * kb2 + g3z * kb3;
    xc[0] += g2x * fc; xc[1] += g2y * fc; xc[2] += g2z * fc;
    xd[0] += g3x * fd; xd[1] += g3y * fd; xd[2] += g3z * fd;
}

static inline bool point_in_box(const float p[3], const float bmin[3], const float bmax[3]) {
    return p[1] >= bmin[1] && p[1] <= bmax[1] && p[0] >= bmin[0] && p[0] <= bmax[0] && p[2] >= bmin[2] && p[2] <= bmax[2];
}

static inline bool box_overlaps(const float amin[3], const float amax[3], const float bmin[3], const float bmax[3]) {
    return amin[1] <= bmax[1] && amax[1] >= bmin[1] && amin[0] <= bmax[0] && amax[0] >= bmin[0] &&
           amin[2] <= bmax[2] && amax[2] >= bmin[2];
}

static void add_cone_geom(SubstepShapes *sub, const ClothSphere *sa, const ClothSphere *sb) {
    ConeGeom *g = &sub->cones[sub->cone_count++];
    g->a = sa;
    g->b = sb;
    g->ac[0] = sa->c[0]; g->ac[1] = sa->c[1]; g->ac[2] = sa->c[2];
    g->bc[0] = sb->c[0]; g->bc[1] = sb->c[1]; g->bc[2] = sb->c[2];
    g->ra_raw = sa->r;
    g->rb_raw = sb->r;
    g->dr = sa->r - sb->r;
    vec3 ba;
    glm_vec3_sub((float *)sb->c, (float *)sa->c, ba);
    float len2 = glm_vec3_norm2(ba);
    glm_vec3_copy(ba, g->axis);
    g->len2 = len2;
    g->inv_len2 = len2 > 1e-16F ? (1.0F / len2) : 0.0F;
    g->degenerate = len2 <= 1e-12F || g->dr * g->dr >= len2;
    if (!g->degenerate) {
        g->len = sqrtf(len2);
        g->inv_len = 1.0F / g->len;
        glm_vec3_scale(ba, g->inv_len, g->u);
        g->cone_a = sqrtf(fast_maxf(0.0F, len2 - g->dr * g->dr));
        g->inv_cone_a = g->cone_a > 1e-8F ? (1.0F / g->cone_a) : 0.0F;
        g->cos_slope = g->cone_a * g->inv_len;
        g->cos_slope2 = g->cos_slope * g->cos_slope;
        g->inv_cos_slope = g->cos_slope > 1e-6F ? (1.0F / g->cos_slope) : 1.0F;
        g->sin_slope = g->dr * g->inv_len;
    } else {
        g->len = g->inv_len = g->cone_a = g->inv_cone_a = g->sin_slope = 0.0F;
        g->cos_slope = 1.0F;
        g->cos_slope2 = 1.0F;
        g->inv_cos_slope = 1.0F;
        glm_vec3_zero(g->u);
    }
}

/* Precompute convex plane normalization and thickness-invariant cone terms once per substep. */
static void prepare_substep_shapes(const ClothShapes *sh, SubstepShapes *sub) {
    sub->cone_count = 0;
    sub->convex_count = 0;
    if (!sh) return;
    NT_ASSERT(sh->sphere_count >= 0 && sh->sphere_count <= CLOTH_SHAPES);
    NT_ASSERT(sh->cone_count >= 0 && sh->cone_count <= CLOTH_SHAPES);
    NT_ASSERT(sh->convex_count >= 0 && sh->convex_count <= CLOTH_CONVEXES);
    bool in_cone[CLOTH_SHAPES] = {0};
    for (int i = 0; i < sh->cone_count; ++i) {
        const ClothCone c = sh->cones[i];
        NT_ASSERT(c.a < sh->sphere_count && c.b < sh->sphere_count);
        in_cone[c.a] = in_cone[c.b] = true;
        add_cone_geom(sub, &sh->spheres[c.a], &sh->spheres[c.b]);
    }
    for (int i = 0; i < sh->sphere_count; ++i)
        if (!in_cone[i]) add_cone_geom(sub, &sh->spheres[i], &sh->spheres[i]);
    sub->convex_count = sh->convex_count;
    for (int i = 0; i < sub->convex_count; ++i) {
        const ClothConvex *c = &sh->convexes[i];
        NT_ASSERT(c->plane_count >= 1 && c->plane_count <= CLOTH_CONVEX_PLANES);
        sub->convex[i].plane_count = c->plane_count;
        for (int f = 0; f < c->plane_count; ++f) {
            float nlen = glm_vec3_norm((float *)c->planes[f]);
            NT_ASSERT(isfinite(nlen) && nlen >= 1e-8F && isfinite(c->planes[f][3]));
            glm_vec4_scale((float *)c->planes[f], 1.0F / nlen, sub->convex[i].planes[f]);
        }
    }
}

static inline int y_bin_of(const ShapeBroadphase *bp, float y) {
    float f = (y - bp->all_min[1]) * bp->y_inv_span;
    if (!(f > 0.0F)) return 0;
    if (f >= (float)(CLOTH_Y_BINS - 1)) return CLOTH_Y_BINS - 1;
    return (int)f;
}

static inline int xz_bin_of(float v, float lo, float inv_span) {
    float f = (v - lo) * inv_span;
    if (!(f > 0.0F)) return 0;
    if (f >= (float)(CLOTH_XZ_BINS - 1)) return CLOTH_XZ_BINS - 1;
    return (int)f;
}

static inline uint64_t point_bin_mask(const ShapeBroadphase *bp, const float p[3], int *yb_out) {
    int yb = y_bin_of(bp, p[1]);
    if (yb_out) *yb_out = yb;
    int xb = xz_bin_of(p[0], bp->all_min[0], bp->x_inv_span);
    int zb = xz_bin_of(p[2], bp->all_min[2], bp->z_inv_span);
    return bp->y_mask[yb] & bp->x_mask[xb] & bp->z_mask[zb];
}

/* Inflate precomputed cones by piece thickness, AABB-cull against the piece slab, and fill 16/8/8 bit-bins. */
static void build_broadphase(const SubstepShapes *sub, float thickness, const float mesh_min[3], const float mesh_max[3],
                             ShapeBroadphase *bp) {
    bp->count = 0;
    bp->min_face_edge2 = FLT_MAX;
    bp->use_y_bins = false;
    bp->y_inv_span = bp->x_inv_span = bp->z_inv_span = 0.0F;
    for (int k = 0; k < 3; ++k) {
        bp->all_min[k] = FLT_MAX;
        bp->all_max[k] = -FLT_MAX;
    }
    for (int i = 0; i < sub->cone_count; ++i) {
        const ConeGeom *g = &sub->cones[i];
        float ra = g->ra_raw + thickness, rb = g->rb_raw + thickness;
        float bmin[3], bmax[3];
        for (int k = 0; k < 3; ++k) {
            bmin[k] = fast_minf(g->ac[k] - ra, g->bc[k] - rb);
            bmax[k] = fast_maxf(g->ac[k] + ra, g->bc[k] + rb);
        }
        if (mesh_min && !box_overlaps(bmin, bmax, mesh_min, mesh_max)) continue;
        int idx = bp->count++;
        ShapeBox *b = &bp->boxes[idx];
        b->g = g;
        b->ra = ra;
        b->rb = rb;
        b->ra2 = ra * ra;
        b->rb2 = rb * rb;
        b->r_min = fast_minf(ra, rb);
        b->r_max = fast_maxf(ra, rb);
        b->r_max2 = b->r_max * b->r_max;
        float r_local_min = b->r_min;
        if (mesh_min && fabsf(g->dr) > 1e-6F) {
            float dy = g->axis[1];
            if (fabsf(dy) > 1e-4F) {
                float t0 = 0.0F, t1 = 1.0F;
                float r_pad = b->r_max;
                float ta = (mesh_min[1] - r_pad - g->ac[1]) / dy;
                float tb = (mesh_max[1] + r_pad - g->ac[1]) / dy;
                if (ta > tb) { float tmp = ta; ta = tb; tb = tmp; }
                t0 = fast_maxf(t0, ta);
                t1 = fast_minf(t1, tb);
                if (t0 <= t1) {
                    float r0 = ra - t0 * g->dr;
                    float r1 = ra - t1 * g->dr;
                    r_local_min = fast_minf(r0, r1);
                }
            }
        }
        /* Activate face collision once chord sag reaches half fabric thickness: l^2 > 4*r*t - t^2. */
        b->face_edge2 = fast_maxf(0.0F, 4.0F * r_local_min * thickness - thickness * thickness);
        bp->min_face_edge2 = fast_minf(bp->min_face_edge2, b->face_edge2);
        ShapeBounds *bd = &bp->bounds[idx];
        bd->face_edge2 = b->face_edge2;
        bd->pad = 0.0F;
        for (int k = 0; k < 3; ++k) {
            b->min[k] = bd->min[k] = bmin[k];
            b->max[k] = bd->max[k] = bmax[k];
            bp->all_min[k] = fast_minf(bp->all_min[k], bmin[k]);
            bp->all_max[k] = fast_maxf(bp->all_max[k], bmax[k]);
        }
    }
    if (bp->count > 0 && bp->count <= 64 && bp->all_max[1] > bp->all_min[1] + 1e-4F) {
        bp->use_y_bins = true;
        bp->y_inv_span = (float)CLOTH_Y_BINS / (bp->all_max[1] - bp->all_min[1]);
        bp->x_inv_span = bp->all_max[0] > bp->all_min[0] + 1e-4F
                             ? (float)CLOTH_XZ_BINS / (bp->all_max[0] - bp->all_min[0])
                             : 0.0F;
        bp->z_inv_span = bp->all_max[2] > bp->all_min[2] + 1e-4F
                             ? (float)CLOTH_XZ_BINS / (bp->all_max[2] - bp->all_min[2])
                             : 0.0F;
        memset(bp->y_mask, 0, sizeof bp->y_mask);
        memset(bp->x_mask, 0, sizeof bp->x_mask);
        memset(bp->z_mask, 0, sizeof bp->z_mask);
        for (int b = 0; b < CLOTH_Y_BINS; ++b) bp->y_min_edge2[b] = FLT_MAX;
        for (int bi = 0; bi < bp->count; ++bi) {
            int yb0 = y_bin_of(bp, bp->boxes[bi].min[1] - 1e-4F);
            int yb1 = y_bin_of(bp, bp->boxes[bi].max[1] + 1e-4F);
            int xb0 = xz_bin_of(bp->boxes[bi].min[0] - 1e-4F, bp->all_min[0], bp->x_inv_span);
            int xb1 = xz_bin_of(bp->boxes[bi].max[0] + 1e-4F, bp->all_min[0], bp->x_inv_span);
            int zb0 = xz_bin_of(bp->boxes[bi].min[2] - 1e-4F, bp->all_min[2], bp->z_inv_span);
            int zb1 = xz_bin_of(bp->boxes[bi].max[2] + 1e-4F, bp->all_min[2], bp->z_inv_span);
            uint64_t bit = 1ULL << (unsigned)bi;
            float fe2 = bp->boxes[bi].face_edge2;
            for (int b = yb0; b <= yb1; ++b) {
                bp->y_mask[b] |= bit;
                bp->y_min_edge2[b] = fast_minf(bp->y_min_edge2[b], fe2);
            }
            for (int b = xb0; b <= xb1; ++b) bp->x_mask[b] |= bit;
            for (int b = zb0; b <= zb1; ++b) bp->z_mask[b] |= bit;
        }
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

static float box_point_contact(const float p[3], const ShapeBox *bx, float normal[3], float *t_out) {
    const ConeGeom *g = bx->g;
    float depth = 0.0F, t = 0.0F;
    if (g->degenerate) {
        if (bx->ra >= bx->rb) {
            depth = box_sphere_contact(p, g->ac, bx->ra, normal);
        } else {
            t = 1.0F;
            depth = box_sphere_contact(p, g->bc, bx->rb, normal);
        }
    } else {
        float pa0 = p[0] - g->ac[0], pa1 = p[1] - g->ac[1], pa2 = p[2] - g->ac[2];
        float y = pa0 * g->u[0] + pa1 * g->u[1] + pa2 * g->u[2];
        if (y < -bx->ra || y > g->len + bx->rb) return 0.0F;
        float rhs = bx->ra - y * g->sin_slope;
        if (rhs <= 0.0F) return 0.0F;
        float w0 = pa0 - y * g->u[0], w1 = pa1 - y * g->u[1], w2 = pa2 - y * g->u[2];
        float w2_len = w0 * w0 + w1 * w1 + w2 * w2;
        if (w2_len >= bx->r_max2 || w2_len * g->cos_slope2 >= rhs * rhs) return 0.0F;
        float x = sqrtf(w2_len);
        float s = (-x * g->dr + y * g->cone_a) * g->inv_len;
        if (s <= 0.0F) {
            depth = box_sphere_contact(p, g->ac, bx->ra, normal);
        } else if (s >= g->cone_a) {
            t = 1.0F;
            depth = box_sphere_contact(p, g->bc, bx->rb, normal);
        } else {
            float signed_dist = x * g->cos_slope + y * g->sin_slope - bx->ra;
            if (signed_dist >= 0.0F) return 0.0F;
            t = fast_clampf(s * g->inv_cone_a, 0.0F, 1.0F);
            vec3 w_hat;
            if (x > 1e-7F) {
                float inv_x = 1.0F / x;
                w_hat[0] = w0 * inv_x;
                w_hat[1] = w1 * inv_x;
                w_hat[2] = w2 * inv_x;
            } else {
                vec3 ref = {fabsf(g->u[0]) > 0.9F ? 0.0F : 1.0F, fabsf(g->u[0]) > 0.9F ? 1.0F : 0.0F, 0.0F};
                glm_vec3_cross((float *)g->u, ref, w_hat);
                float wlen = glm_vec3_norm(w_hat);
                if (wlen > 1e-7F) glm_vec3_scale(w_hat, 1.0F / wlen, w_hat);
                else glm_vec3_copy((vec3){0.0F, 1.0F, 0.0F}, w_hat);
            }
            for (int k = 0; k < 3; ++k) normal[k] = g->cos_slope * w_hat[k] + g->sin_slope * g->u[k];
            depth = -signed_dist;
        }
    }
    *t_out = t;
    return depth > 0.0F ? depth : 0.0F;
}

static inline void shape_motion(const ShapeBox *bx, float t, float out[3]) {
    const ConeGeom *g = bx->g;
    for (int k = 0; k < 3; ++k) {
        float ma = g->a->c[k] - g->a->prev[k], mb = g->b->c[k] - g->b->prev[k];
        out[k] = ma + t * (mb - ma);
    }
}

static void resolve_contact(float x[3], const float x_prev[3], const float n[3], float depth, const float motion[3],
                            float mu) {
    glm_vec3_muladds((float *)n, depth, x);
    if (mu <= 0.0F) return;
    vec3 rel;
    for (int k = 0; k < 3; ++k) rel[k] = x[k] - x_prev[k] - motion[k];
    glm_vec3_muladds((float *)n, -glm_vec3_dot(rel, (float *)n), rel);
    float slip2 = glm_vec3_norm2(rel), limit = mu * depth;
    if (slip2 <= 1e-24F) return;
    if (slip2 <= limit * limit) { x[0] -= rel[0]; x[1] -= rel[1]; x[2] -= rel[2]; return; }
    glm_vec3_muladds(rel, -limit / sqrtf(slip2), x);
}

static inline float box_point_depth(const float p[3], const ShapeBox *bx) {
    const ConeGeom *g = bx->g;
    if (g->degenerate) {
        const float *c = bx->ra >= bx->rb ? g->ac : g->bc;
        float r = bx->ra >= bx->rb ? bx->ra : bx->rb;
        float dx = p[0] - c[0], dy = p[1] - c[1], dz = p[2] - c[2];
        float d2 = dx * dx + dy * dy + dz * dz;
        return d2 < r * r ? (r - sqrtf(d2)) : 0.0F;
    }
    float pa0 = p[0] - g->ac[0], pa1 = p[1] - g->ac[1], pa2 = p[2] - g->ac[2];
    float y = pa0 * g->u[0] + pa1 * g->u[1] + pa2 * g->u[2];
    if (y < -bx->ra || y > g->len + bx->rb) return 0.0F;
    float rhs = bx->ra - y * g->sin_slope;
    if (rhs <= 0.0F) return 0.0F;
    float w0 = pa0 - y * g->u[0], w1 = pa1 - y * g->u[1], w2 = pa2 - y * g->u[2];
    float w2_len = w0 * w0 + w1 * w1 + w2 * w2;
    if (w2_len >= bx->r_max2 || w2_len * g->cos_slope2 >= rhs * rhs) return 0.0F;
    float x = sqrtf(w2_len);
    float s = (-x * g->dr + y * g->cone_a) * g->inv_len;
    if (s <= 0.0F) {
        float d2 = pa0 * pa0 + pa1 * pa1 + pa2 * pa2;
        return d2 < bx->ra2 ? (bx->ra - sqrtf(d2)) : 0.0F;
    }
    if (s >= g->cone_a) {
        float pb0 = p[0] - g->bc[0], pb1 = p[1] - g->bc[1], pb2 = p[2] - g->bc[2];
        float d2 = pb0 * pb0 + pb1 * pb1 + pb2 * pb2;
        return d2 < bx->rb2 ? (bx->rb - sqrtf(d2)) : 0.0F;
    }
    float depth = rhs - x * g->cos_slope;
    return depth > 0.0F ? depth : 0.0F;
}

static inline void face_sample_point(const float p[3], float w0, float w1, float w2, const ShapeBox *bx,
                                     float *best_depth, float best_pt[3], float weights[3]) {
    if (!point_in_box(p, bx->min, bx->max)) return;
    float d = box_point_depth(p, bx);
    if (d > *best_depth) {
        *best_depth = d;
        best_pt[0] = p[0]; best_pt[1] = p[1]; best_pt[2] = p[2];
        weights[0] = w0; weights[1] = w1; weights[2] = w2;
    }
}

static inline void face_edge_sample(const float p[3], const float q[3], const float edge[3], float len2, int i,
                                    const ShapeBox *bx, float *best_depth, float best_pt[3], float weights[3]) {
    const ConeGeom *g = bx->g;
    if (fast_maxf(p[1], q[1]) < bx->min[1] || fast_minf(p[1], q[1]) > bx->max[1] ||
        fast_maxf(p[0], q[0]) < bx->min[0] || fast_minf(p[0], q[0]) > bx->max[0] ||
        fast_maxf(p[2], q[2]) < bx->min[2] || fast_minf(p[2], q[2]) > bx->max[2])
        return;
    float mx = 0.5F * (p[0] + q[0]) - g->ac[0];
    float my = 0.5F * (p[1] + q[1]) - g->ac[1];
    float mz = 0.5F * (p[2] + q[2]) - g->ac[2];
    float t_m = g->inv_len2 > 0.0F
                    ? fast_clampf((mx * g->axis[0] + my * g->axis[1] + mz * g->axis[2]) * g->inv_len2, 0.0F, 1.0F)
                    : 0.0F;
    float rx = mx - t_m * g->axis[0], ry = my - t_m * g->axis[1], rz = mz - t_m * g->axis[2];
    float mid_r2 = rx * rx + ry * ry + rz * rz;
    float rem = mid_r2 - bx->r_max2 - 0.25F * len2;
    if (rem > 0.0F && rem * rem >= bx->r_max2 * len2) return;
    float offset[3] = {p[0] - g->ac[0], p[1] - g->ac[1], p[2] - g->ac[2]};
    float cross = edge[0] * g->axis[0] + edge[1] * g->axis[1] + edge[2] * g->axis[2];
    float e = edge[0] * offset[0] + edge[1] * offset[1] + edge[2] * offset[2];
    float f = g->axis[0] * offset[0] + g->axis[1] * offset[1] + g->axis[2] * offset[2];
    float divisor = len2 * g->len2 - cross * cross;
    bool parallel_or_sphere = !(divisor > 1e-12F * len2 * g->len2);
    float u = parallel_or_sphere ? 0.0F : fast_clampf((cross * f - e * g->len2) / divisor, 0.0F, 1.0F);
    float v_raw = g->inv_len2 > 0.0F ? (cross * u + f) * g->inv_len2 : 0.0F;
    float v = fast_clampf(v_raw, 0.0F, 1.0F);
    if ((v != v_raw || parallel_or_sphere) && len2 > 1e-16F) u = fast_clampf((cross * v - e) / len2, 0.0F, 1.0F);
    float dx = offset[0] + u * edge[0] - v * g->axis[0];
    float dy = offset[1] + u * edge[1] - v * g->axis[1];
    float dz = offset[2] + u * edge[2] - v * g->axis[2];
    float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 >= bx->r_max2) return;
    float r_bound = fast_minf(bx->r_max, (bx->ra - v * g->dr) * g->inv_cos_slope);
    if (d2 < r_bound * r_bound) {
        float pt[3] = {p[0] + u * edge[0], p[1] + u * edge[1], p[2] + u * edge[2]};
        float bw[3] = {0.0F, 0.0F, 0.0F};
        bw[i] = 1.0F - u;
        bw[(i + 1) % 3] = u;
        face_sample_point(pt, bw[0], bw[1], bw[2], bx, best_depth, best_pt, weights);
    }
    if (fabsf(g->dr) > 1e-6F && fabsf(u - 0.5F) > 0.05F) {
        float r_mid_bound = fast_minf(bx->r_max, (bx->ra - t_m * g->dr) * g->inv_cos_slope);
        if (mid_r2 < r_mid_bound * r_mid_bound) {
            float mid[3] = {0.5F * (p[0] + q[0]), 0.5F * (p[1] + q[1]), 0.5F * (p[2] + q[2])};
            float bw[3] = {0.0F, 0.0F, 0.0F};
            bw[i] = 0.5F;
            bw[(i + 1) % 3] = 0.5F;
            face_sample_point(mid, bw[0], bw[1], bw[2], bx, best_depth, best_pt, weights);
        }
    }
}

static float box_face_contact(const float a[3], const float b[3], const float c[3], const float mid_f[3], float mid_r2,
                              float mid_t, const float ab[3], const float ac[3], const float elen2[3], const float n[3], float n2,
                              const ShapeBox *bx, float weights[3], float normal[3]) {
    const ConeGeom *g = bx->g;
    float offset[3] = {g->ac[0] - a[0], g->ac[1] - a[1], g->ac[2] - a[2]};
    float start = 0.0F, slope = 0.0F, end = 0.0F;
    if (n2 > 1e-18F) {
        start = n[0] * offset[0] + n[1] * offset[1] + n[2] * offset[2];
        slope = n[0] * g->axis[0] + n[1] * g->axis[1] + n[2] * g->axis[2];
        end = start + slope;
        if (start * end > 0.0F && start * start >= bx->ra2 * n2 && end * end >= bx->rb2 * n2) return 0.0F;
    }
    float best_depth = 0.0F;
    float best_pt[3] = {0.0F, 0.0F, 0.0F};
    float mid_bound = fast_minf(bx->r_max, (bx->ra - mid_t * g->dr) * g->inv_cos_slope);
    if (mid_r2 < mid_bound * mid_bound)
        face_sample_point(mid_f, 1.0F / 3.0F, 1.0F / 3.0F, 1.0F / 3.0F, bx, &best_depth, best_pt, weights);

    if (n2 > 1e-18F) {
        int n_times = 2;
        float times[3] = {0.0F, 1.0F, 0.0F};
        if (start * end < 0.0F && fabsf(slope) > 1e-12F) {
            times[2] = fast_clampf(-start / slope, 0.0F, 1.0F);
            n_times = 3;
        }
        for (int i = 0; i < n_times; ++i) {
            if (i == 0 && start * start >= bx->ra2 * n2) continue;
            if (i == 1 && end * end >= bx->rb2 * n2) continue;
            float at[3] = {offset[0] + times[i] * g->axis[0], offset[1] + times[i] * g->axis[1],
                           offset[2] + times[i] * g->axis[2]};
            float c1x = at[1] * ac[2] - at[2] * ac[1];
            float c1y = at[2] * ac[0] - at[0] * ac[2];
            float c1z = at[0] * ac[1] - at[1] * ac[0];
            float v_num = n[0] * c1x + n[1] * c1y + n[2] * c1z;
            if (v_num < 0.0F || v_num > n2) continue;
            float c2x = ab[1] * at[2] - ab[2] * at[1];
            float c2y = ab[2] * at[0] - ab[0] * at[2];
            float c2z = ab[0] * at[1] - ab[1] * at[0];
            float t_num = n[0] * c2x + n[1] * c2y + n[2] * c2z;
            if (t_num < 0.0F || v_num + t_num > n2) continue;
            float inv_n2 = 1.0F / n2;
            float v = v_num * inv_n2, t = t_num * inv_n2, u = 1.0F - v - t;
            float pt[3] = {u * a[0] + v * b[0] + t * c[0], u * a[1] + v * b[1] + t * c[1],
                           u * a[2] + v * b[2] + t * c[2]};
            face_sample_point(pt, u, v, t, bx, &best_depth, best_pt, weights);
        }
    }
    const float bc[3] = {c[0] - b[0], c[1] - b[1], c[2] - b[2]};
    const float ca[3] = {-ac[0], -ac[1], -ac[2]};
    face_edge_sample(a, b, ab, elen2[0], 0, bx, &best_depth, best_pt, weights);
    face_edge_sample(b, c, bc, elen2[1], 1, bx, &best_depth, best_pt, weights);
    face_edge_sample(c, a, ca, elen2[2], 2, bx, &best_depth, best_pt, weights);
    if (best_depth > 0.0F) {
        float t_unused;
        best_depth = box_point_contact(best_pt, bx, normal, &t_unused);
    }
    return best_depth;
}

static void project_vertex_pinch(float x[3], const ShapeBroadphase *bp, uint64_t skip_first) {
    for (int pass = 0; pass < 2; ++pass) {
        if (!point_in_box(x, bp->all_min, bp->all_max)) return;
        bool moved = false;
        if (bp->use_y_bins) {
            uint64_t visited = pass == 0 ? skip_first : 0;
            uint64_t m2 = point_bin_mask(bp, x, NULL) & ~visited;
            while (m2) {
                int bi = ctz64(m2);
                uint64_t bit = 1ULL << (unsigned)bi;
                m2 &= ~bit;
                visited |= bit;
                const ShapeBox *bx = &bp->boxes[bi];
                if (!point_in_box(x, bx->min, bx->max)) continue;
                vec3 normal;
                float t = 0.0F;
                float depth = box_point_contact(x, bx, normal, &t);
                if (depth > 0.0F) {
                    glm_vec3_muladds(normal, depth, x);
                    moved = true;
                    m2 |= point_bin_mask(bp, x, NULL) & ~visited;
                }
            }
        } else {
            for (int bi = 0; bi < bp->count; ++bi) {
                if (pass == 0 && bi < 64 && (skip_first & (1ULL << (unsigned)bi))) continue;
                const ShapeBox *bx = &bp->boxes[bi];
                if (!point_in_box(x, bx->min, bx->max)) continue;
                vec3 normal;
                float t = 0.0F;
                float depth = box_point_contact(x, bx, normal, &t);
                if (depth > 0.0F) {
                    glm_vec3_muladds(normal, depth, x);
                    moved = true;
                }
            }
        }
        if (!moved) return;
    }
}

static void project_shapes(ClothState *s, const ClothMesh *mesh, int kin, const float *w, const float x_prev[][3],
                           const ShapeBroadphase *bp, float mu, bool faces) {
    if (bp->count <= 0) return;
    if (bp->use_y_bins) {
        for (int i = kin; i < mesh->vertices; ++i) {
            if (w[i] == 0.0F || !point_in_box(s->x[i], bp->all_min, bp->all_max)) continue;
            uint64_t mask = point_bin_mask(bp, s->x[i], NULL);
            uint64_t visited = 0;
            int hits = 0;
            while (mask) {
                int bi = ctz64(mask);
                uint64_t bit = 1ULL << (unsigned)bi;
                mask &= ~bit;
                visited |= bit;
                const ShapeBounds *bd = &bp->bounds[bi];
                if (!point_in_box(s->x[i], bd->min, bd->max)) continue;
                const ShapeBox *bx = &bp->boxes[bi];
                vec3 normal, motion;
                float t = 0.0F;
                float depth = box_point_contact(s->x[i], bx, normal, &t);
                if (depth <= 0.0F) continue;
                ++hits;
                shape_motion(bx, t, motion);
                resolve_contact(s->x[i], x_prev[i], normal, depth, motion, mu);
                mask |= point_bin_mask(bp, s->x[i], NULL) & ~visited;
            }
            if (hits >= 2) project_vertex_pinch(s->x[i], bp, 0);
        }
    } else {
        for (int i = kin; i < mesh->vertices; ++i) {
            if (w[i] == 0.0F || !point_in_box(s->x[i], bp->all_min, bp->all_max)) continue;
            int hits = 0;
            for (int bi = 0; bi < bp->count; ++bi) {
                const ShapeBounds *bd = &bp->bounds[bi];
                if (!point_in_box(s->x[i], bd->min, bd->max)) continue;
                const ShapeBox *bx = &bp->boxes[bi];
                vec3 normal, motion;
                float t = 0.0F;
                float depth = box_point_contact(s->x[i], bx, normal, &t);
                if (depth <= 0.0F) continue;
                ++hits;
                shape_motion(bx, t, motion);
                resolve_contact(s->x[i], x_prev[i], normal, depth, motion, mu);
            }
            if (hits >= 2) project_vertex_pinch(s->x[i], bp, 0);
        }
    }
    if (!faces || mesh->faces <= 0) return;
    bool any_face_moved = false;
    uint64_t *face_cone = scratch.u.solve.face_cone;
    for (int fpass = 0; fpass < 2; ++fpass) {
        bool pass_moved = false;
        for (int f = 0; f < mesh->faces; ++f) {
            const ClothFace face = mesh->face[f];
            if (w[face.a] == 0.0F && w[face.b] == 0.0F && w[face.c] == 0.0F) continue;
            if (fpass > 0 && !(face_cone[face.a] | face_cone[face.b] | face_cone[face.c])) continue;
            const float *pa = s->x[face.a], *pb = s->x[face.b], *pc = s->x[face.c];
            float ab[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
            float ac[3] = {pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]};
            float bc0 = pc[0] - pb[0], bc1 = pc[1] - pb[1], bc2 = pc[2] - pb[2];
            float e0 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
            float e1 = bc0 * bc0 + bc1 * bc1 + bc2 * bc2;
            float e2 = ac[0] * ac[0] + ac[1] * ac[1] + ac[2] * ac[2];
            float max_e2 = fast_maxf(e0, fast_maxf(e1, e2));
            if (max_e2 <= bp->min_face_edge2) continue;
            float fmin[3], fmax[3];
            fmin[1] = fast_minf(pa[1], fast_minf(pb[1], pc[1]));
            fmax[1] = fast_maxf(pa[1], fast_maxf(pb[1], pc[1]));
            if (fmax[1] < bp->all_min[1] || fmin[1] > bp->all_max[1]) continue;
            fmin[0] = fast_minf(pa[0], fast_minf(pb[0], pc[0]));
            fmax[0] = fast_maxf(pa[0], fast_maxf(pb[0], pc[0]));
            if (fmax[0] < bp->all_min[0] || fmin[0] > bp->all_max[0]) continue;
            fmin[2] = fast_minf(pa[2], fast_minf(pb[2], pc[2]));
            fmax[2] = fast_maxf(pa[2], fast_maxf(pb[2], pc[2]));
            if (fmax[2] < bp->all_min[2] || fmin[2] > bp->all_max[2]) continue;
            uint64_t fmask = 0;
            if (bp->use_y_bins) {
                int yb0 = y_bin_of(bp, fmin[1]);
                int yb1 = y_bin_of(bp, fmax[1]);
                float bin_min_edge2;
                if (yb0 == yb1) {
                    fmask = bp->y_mask[yb0];
                    bin_min_edge2 = bp->y_min_edge2[yb0];
                } else {
                    bin_min_edge2 = FLT_MAX;
                    for (int b = yb0; b <= yb1; ++b) {
                        fmask |= bp->y_mask[b];
                        bin_min_edge2 = fast_minf(bin_min_edge2, bp->y_min_edge2[b]);
                    }
                }
                if (!fmask || max_e2 <= bin_min_edge2) continue;
                int xb0 = xz_bin_of(fmin[0], bp->all_min[0], bp->x_inv_span);
                int xb1 = xz_bin_of(fmax[0], bp->all_min[0], bp->x_inv_span);
                uint64_t xm = bp->x_mask[xb0] | bp->x_mask[xb1];
                for (int b = xb0 + 1; b < xb1; ++b) xm |= bp->x_mask[b];
                fmask &= xm;
                if (!fmask) continue;
                int zb0 = xz_bin_of(fmin[2], bp->all_min[2], bp->z_inv_span);
                int zb1 = xz_bin_of(fmax[2], bp->all_min[2], bp->z_inv_span);
                uint64_t zm = bp->z_mask[zb0] | bp->z_mask[zb1];
                for (int b = zb0 + 1; b < zb1; ++b) zm |= bp->z_mask[b];
                fmask &= zm;
                if (!fmask) continue;
            }
            float fn[3], mid_f[3];
            float fn2 = 0.0F;
            const int ids[] = {face.a, face.b, face.c};
            bool mid_dirty = true, fn_dirty = true, edges_dirty = false;
            int bi_iter = 0;
            while (bp->use_y_bins ? (fmask != 0) : (bi_iter < bp->count)) {
                int bi;
                if (bp->use_y_bins) {
                    bi = ctz64(fmask);
                    fmask &= fmask - 1;
                } else {
                    bi = bi_iter++;
                }
                const ShapeBounds *bd = &bp->bounds[bi];
                if (max_e2 <= bd->face_edge2 || !box_overlaps(fmin, fmax, bd->min, bd->max)) continue;
                const ShapeBox *bx = &bp->boxes[bi];
                const ConeGeom *g = bx->g;
                if (mid_dirty) {
                    mid_f[0] = (pa[0] + pb[0] + pc[0]) * (1.0F / 3.0F);
                    mid_f[1] = (pa[1] + pb[1] + pc[1]) * (1.0F / 3.0F);
                    mid_f[2] = (pa[2] + pb[2] + pc[2]) * (1.0F / 3.0F);
                    mid_dirty = false;
                }
                float ma0 = mid_f[0] - g->ac[0], ma1 = mid_f[1] - g->ac[1], ma2 = mid_f[2] - g->ac[2];
                float t_ax = g->inv_len2 > 0.0F
                                 ? fast_clampf((ma0 * g->axis[0] + ma1 * g->axis[1] + ma2 * g->axis[2]) * g->inv_len2, 0.0F, 1.0F)
                                 : 0.0F;
                float rx = ma0 - t_ax * g->axis[0], ry = ma1 - t_ax * g->axis[1], rz = ma2 - t_ax * g->axis[2];
                float r2 = rx * rx + ry * ry + rz * rz;
                if (r2 > 1e-12F) {
                    float da = (pa[0] - g->ac[0]) * rx + (pa[1] - g->ac[1]) * ry + (pa[2] - g->ac[2]) * rz;
                    float db = (pb[0] - g->ac[0]) * rx + (pb[1] - g->ac[1]) * ry + (pb[2] - g->ac[2]) * rz;
                    float dc = (pc[0] - g->ac[0]) * rx + (pc[1] - g->ac[1]) * ry + (pc[2] - g->ac[2]) * rz;
                    float d_min = fast_minf(da, fast_minf(db, dc));
                    if (d_min > 0.0F) {
                        float ax_r = g->axis[0] * rx + g->axis[1] * ry + g->axis[2] * rz;
                        float d_b = d_min - ax_r;
                        if (d_b > 0.0F && d_min * d_min >= bx->ra2 * r2 && d_b * d_b >= bx->rb2 * r2) continue;
                    }
                }
                if (edges_dirty) {
                    ab[0] = pb[0] - pa[0]; ab[1] = pb[1] - pa[1]; ab[2] = pb[2] - pa[2];
                    ac[0] = pc[0] - pa[0]; ac[1] = pc[1] - pa[1]; ac[2] = pc[2] - pa[2];
                    bc0 = pc[0] - pb[0]; bc1 = pc[1] - pb[1]; bc2 = pc[2] - pb[2];
                    e0 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
                    e1 = bc0 * bc0 + bc1 * bc1 + bc2 * bc2;
                    e2 = ac[0] * ac[0] + ac[1] * ac[1] + ac[2] * ac[2];
                    max_e2 = fast_maxf(e0, fast_maxf(e1, e2));
                    edges_dirty = false;
                }
                if (fn_dirty) {
                    fn[0] = ab[1] * ac[2] - ab[2] * ac[1];
                    fn[1] = ab[2] * ac[0] - ab[0] * ac[2];
                    fn[2] = ab[0] * ac[1] - ab[1] * ac[0];
                    fn2 = fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2];
                    fn_dirty = false;
                }
                vec3 bary, normal;
                const float elen2[3] = {e0, e1, e2};
                float depth = box_face_contact(pa, pb, pc, mid_f, r2, t_ax, ab, ac, elen2, fn, fn2, bx, bary, normal);
                if (depth <= 0.0F) continue;
                float weight = 0.0F, largest = 0.0F;
                for (int i = 0; i < 3; ++i) {
                    float bw = bary[i] * w[ids[i]];
                    weight += bary[i] * bw;
                    largest = fast_maxf(largest, bw);
                }
                if (weight < 1e-8F || largest < 1e-8F) continue;
                uint64_t bi_bit = bi < 64 ? (1ULL << (unsigned)bi) : 0;
                for (int iter = 0; iter < 3; ++iter) {
                    float raw = depth / weight;
                    float limit = (2.0F * depth) / largest;
                    float impulse = raw < limit ? raw : limit;
                    if (!any_face_moved) {
                        memset(face_cone, 0, (size_t)mesh->vertices * sizeof face_cone[0]);
                        any_face_moved = true;
                    }
                    pass_moved = true;
                    for (int i = 0; i < 3; ++i) {
                        if (w[ids[i]] <= 0.0F) continue;
                        glm_vec3_muladds(normal, impulse * bary[i] * w[ids[i]], s->x[ids[i]]);
                        face_cone[ids[i]] |= bi_bit;
                    }
                    mid_dirty = true;
                    fn_dirty = true;
                    edges_dirty = true;
                    fmin[0] = fast_minf(pa[0], fast_minf(pb[0], pc[0]));
                    fmax[0] = fast_maxf(pa[0], fast_maxf(pb[0], pc[0]));
                    fmin[1] = fast_minf(pa[1], fast_minf(pb[1], pc[1]));
                    fmax[1] = fast_maxf(pa[1], fast_maxf(pb[1], pc[1]));
                    fmin[2] = fast_minf(pa[2], fast_minf(pb[2], pc[2]));
                    fmax[2] = fast_maxf(pa[2], fast_maxf(pb[2], pc[2]));
                    if (raw <= limit || iter == 2) break;
                    mid_f[0] = (pa[0] + pb[0] + pc[0]) * (1.0F / 3.0F);
                    mid_f[1] = (pa[1] + pb[1] + pc[1]) * (1.0F / 3.0F);
                    mid_f[2] = (pa[2] + pb[2] + pc[2]) * (1.0F / 3.0F);
                    ab[0] = pb[0] - pa[0]; ab[1] = pb[1] - pa[1]; ab[2] = pb[2] - pa[2];
                    ac[0] = pc[0] - pa[0]; ac[1] = pc[1] - pa[1]; ac[2] = pc[2] - pa[2];
                    bc0 = pc[0] - pb[0]; bc1 = pc[1] - pb[1]; bc2 = pc[2] - pb[2];
                    e0 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
                    e1 = bc0 * bc0 + bc1 * bc1 + bc2 * bc2;
                    e2 = ac[0] * ac[0] + ac[1] * ac[1] + ac[2] * ac[2];
                    max_e2 = fast_maxf(e0, fast_maxf(e1, e2));
                    fn[0] = ab[1] * ac[2] - ab[2] * ac[1];
                    fn[1] = ab[2] * ac[0] - ab[0] * ac[2];
                    fn[2] = ab[0] * ac[1] - ab[1] * ac[0];
                    fn2 = fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2];
                    mid_dirty = false;
                    fn_dirty = false;
                    edges_dirty = false;
                    ma0 = mid_f[0] - g->ac[0]; ma1 = mid_f[1] - g->ac[1]; ma2 = mid_f[2] - g->ac[2];
                    t_ax = g->inv_len2 > 0.0F
                               ? fast_clampf((ma0 * g->axis[0] + ma1 * g->axis[1] + ma2 * g->axis[2]) * g->inv_len2, 0.0F, 1.0F)
                               : 0.0F;
                    rx = ma0 - t_ax * g->axis[0]; ry = ma1 - t_ax * g->axis[1]; rz = ma2 - t_ax * g->axis[2];
                    r2 = rx * rx + ry * ry + rz * rz;
                    const float elen2_r[3] = {e0, e1, e2};
                    depth = box_face_contact(pa, pb, pc, mid_f, r2, t_ax, ab, ac, elen2_r, fn, fn2, bx, bary, normal);
                    if (depth <= 1e-5F) break;
                    weight = 0.0F;
                    largest = 0.0F;
                    for (int i = 0; i < 3; ++i) {
                        float bw = bary[i] * w[ids[i]];
                        weight += bary[i] * bw;
                        largest = fast_maxf(largest, bw);
                    }
                    if (weight < 1e-8F || largest < 1e-8F) break;
                }
            }
        }
        if (!pass_moved) break;
        for (int i = kin; i < mesh->vertices; ++i)
            if (face_cone[i]) project_vertex_pinch(s->x[i], bp, face_cone[i]);
    }
}

static inline void move_point(const float (*move)[4], const float p[3], float out[3]) {
    if (!move) {
        glm_vec3_copy((float *)p, out);
        return;
    }
    for (int r = 0; r < 3; ++r) out[r] = move[r][0] * p[0] + move[r][1] * p[1] + move[r][2] * p[2] + move[r][3];
}

static void project_convexes(ClothState *s, const ClothMesh *mesh, int kin, const float *w, const float x_prev[][3],
                             const SubstepShapes *sub, const float (*move)[4], float thickness, float mu) {
    for (int c = 0; c < sub->convex_count; ++c) {
        const ConvexPlanes *cv = &sub->convex[c];
        for (int i = kin; i < mesh->vertices; ++i) {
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

/* Rationalized curvature backstop: k < 0 off, k == 0 plane, k > 0 sphere (1/R). Zero isinf, 1/R or miss sqrtf. */
static inline float backstop_depth(const float x[3], const ClothReference *ref, ClothBackstop bs, float push[3]) {
    if (!(bs.k >= 0.0F)) return 0.0F;
    const float *b = ref->b;
    float wx = x[0] - ref->x[0] - bs.d * b[0];
    float wy = x[1] - ref->x[1] - bs.d * b[1];
    float wz = x[2] - ref->x[2] - bs.d * b[2];
    float wb = wx * b[0] + wy * b[1] + wz * b[2];
    float w2 = wx * wx + wy * wy + wz * wz;
    float g = 2.0F * wb - bs.k * w2;
    if (!(g > 0.0F)) return 0.0F;
    float dx = bs.k * wx - b[0];
    float dy = bs.k * wy - b[1];
    float dz = bs.k * wz - b[2];
    float s = sqrtf(dx * dx + dy * dy + dz * dz);
    float depth = g / (1.0F + s);
    if (s > 1e-7F) {
        float scale = depth / s;
        push[0] = dx * scale;
        push[1] = dy * scale;
        push[2] = dz * scale;
    } else {
        push[0] = -b[0] * depth;
        push[1] = -b[1] * depth;
        push[2] = -b[2] * depth;
    }
    return depth;
}

/* Fused max-distance, tether and optional backstop projection; pins are kinematic so tether targets stay fixed. */
static void project_leash(ClothState *s, const ClothMesh *mesh, int kin, const float *w, const ClothReference *ref,
                          const float *r, const ClothBackstop *bs) {
    const ClothTether *tether = mesh->tether;
    for (int i = kin; i < mesh->vertices; ++i) {
        if (w[i] == 0.0F) continue;
        float *xi = s->x[i];
        float ox = xi[0] - ref[i].x[0], oy = xi[1] - ref[i].x[1], oz = xi[2] - ref[i].x[2];
        float d2 = ox * ox + oy * oy + oz * oz;
        if (d2 > r[i] * r[i]) {
            float scale = r[i] / sqrtf(d2) - 1.0F;
            xi[0] += ox * scale;
            xi[1] += oy * scale;
            xi[2] += oz * scale;
        }
        if (tether) {
            ClothTether t = tether[i];
            if (t.pin >= 0) {
                const float *xp = s->x[t.pin];
                float tx = xi[0] - xp[0], ty = xi[1] - xp[1], tz = xi[2] - xp[2];
                float td2 = tx * tx + ty * ty + tz * tz;
                if (td2 > t.max_length * t.max_length) {
                    float scale = t.max_length / sqrtf(td2);
                    xi[0] = xp[0] + tx * scale;
                    xi[1] = xp[1] + ty * scale;
                    xi[2] = xp[2] + tz * scale;
                }
            }
        }
        if (bs) {
            vec3 push;
            if (backstop_depth(xi, &ref[i], bs[i], push) > 0.0F) glm_vec3_add(xi, push, xi);
        }
    }
}

static void compute_vertex_normals(const ClothMesh *mesh, int kin, const float pos[][3], float out[][3]) {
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
    for (int i = kin; i < mesh->vertices; ++i) {
        float len = glm_vec3_norm(out[i]);
        if (len > 1e-8F) glm_vec3_scale(out[i], 1.0F / len, out[i]);
        else glm_vec3_zero(out[i]);
    }
}

static void cloth_step_prepared(ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, float dt,
                                const ClothFrame *frame, const ClothReference *ref, const float *max_distance,
                                const ClothBackstop *backstop, const SubstepShapes *sub, const float (*move)[4]) {
    NT_ASSERT(s && s->mesh == mesh && s->x && s->velocity && m && ref && isfinite(dt) && dt > 0.0F);
    const float *r = max_distance ? max_distance : mesh->max_distance;
    const ClothBackstop *bs = backstop ? backstop : mesh->backstop;
    float (*x_prev)[3] = scratch.u.solve.x_prev;
    const float *w = mesh->inv_area;
    int kin = mesh->kinematic_count;
    if (max_distance) {
        for (int i = 0; i < mesh->vertices; ++i) scratch.u.solve.w[i] = r[i] > 0.0F ? mesh->inv_area[i] : 0.0F;
        w = scratch.u.solve.w;
        kin = 0;
    }

    float inv_dt = 1.0F / dt;
    float drag_damp = m->drag > 0.0F ? (1.0F - expf(-m->drag * dt)) : 0.0F;
    float aero_damp = m->aero_drag > 0.0F ? (1.0F - expf(-m->aero_drag * dt)) : 0.0F;
    if (aero_damp > 0.0F) compute_vertex_normals(mesh, kin, (const float (*)[3])s->x, scratch.u.solve.v_normals);

    const bool has_frame_rot = frame && (frame->angular_vel[0] != 0.0F || frame->angular_vel[1] != 0.0F ||
                                         frame->angular_vel[2] != 0.0F || frame->angular_accel[0] != 0.0F ||
                                         frame->angular_accel[1] != 0.0F || frame->angular_accel[2] != 0.0F);
    for (int i = 0; i < kin; ++i) {
        glm_vec3_copy(s->x[i], x_prev[i]);
        glm_vec3_copy((float *)ref[i].x, s->x[i]);
    }
    for (int i = kin; i < mesh->vertices; ++i) {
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
            float vn = glm_vec3_dot(v_rel, scratch.u.solve.v_normals[i]);
            glm_vec3_muladds(scratch.u.solve.v_normals[i], -aero_damp * vn, s->velocity[i]);
        }
        glm_vec3_muladds(s->velocity[i], dt, s->x[i]);
    }

    float scale = m->density / (dt * dt);
    float weft_s = m->weft_stretch_scale > 0.0F ? m->weft_stretch_scale : 1.0F;
    float diag_s = m->diag_stretch_scale > 0.0F ? m->diag_stretch_scale : 1.0F;
    float weft_b = m->weft_bend_scale > 0.0F ? m->weft_bend_scale : 1.0F;
    const float stretch_alpha[3] = {m->stretch * scale, m->stretch * weft_s * scale, m->stretch * diag_s * scale};
    const float cl = m->compression_limit > 0.0F ? m->compression_limit : 0.0F;
    const float stretch_min[3] = {1.0F - cl, 1.0F - 0.5F * cl, 1.0F - cl};
    const float bend_alpha[2] = {m->bend * scale, m->bend * weft_b * scale};
    const int e_end[4] = {0, mesh->warp_edges, mesh->warp_edges + mesh->weft_edges, mesh->edges};
    const int h_end[3] = {0, mesh->warp_hinges, mesh->hinges};
    float *stretch_lambda = scratch.u.solve.stretch_lambda;
    float *bend_lambda = scratch.u.solve.bend_lambda;
    if (m->iterations > 1) {
        if (mesh->hinges > 0) memset(bend_lambda, 0, (size_t)mesh->hinges * sizeof(float));
        memset(stretch_lambda, 0, (size_t)mesh->edges * sizeof(float));
    }
    const float mu = m->friction;

    for (int pass = 0; pass < m->iterations; ++pass) {
        project_leash(s, mesh, kin, w, ref, r, NULL);
        if (mesh->hinges > 0) {
            const bool rev_h = (pass & 1) != 0;
            for (int grp = 0; grp < 2; ++grp) {
                const int g = rev_h ? (1 - grp) : grp;
                const int lo = h_end[g], hi = h_end[g + 1];
                const float ba = bend_alpha[g];
                if (!rev_h) {
                    for (int i = lo; i < hi; ++i)
                        bend(s->x, mesh->hinge + i, w, ba, m->iterations > 1 ? &bend_lambda[i] : NULL);
                } else {
                    for (int i = hi - 1; i >= lo; --i)
                        bend(s->x, mesh->hinge + i, w, ba, m->iterations > 1 ? &bend_lambda[i] : NULL);
                }
            }
        }
        for (int sp = 0; sp < 3; ++sp) {
            const bool rev = ((pass + sp) & 1) != 0;
            if (pass == 0 && sp == 0) {
                for (int grp = 0; grp < 3; ++grp) {
                    const int g = 2 - grp;
                    const int lo = e_end[g], hi = e_end[g + 1];
                    const float sa = stretch_alpha[g], sm = stretch_min[g];
                    for (int i = lo; i < hi; ++i)
                        stretch_first(s->x, mesh->edge + i, w, sa, sm, &stretch_lambda[i]);
                }
            } else {
                for (int grp = 0; grp < 3; ++grp) {
                    const int g = rev ? grp : (2 - grp);
                    const int lo = e_end[g], hi = e_end[g + 1];
                    const float sa = stretch_alpha[g], sm = stretch_min[g];
                    if (!rev) {
                        for (int i = lo; i < hi; ++i)
                            stretch(s->x, mesh->edge + i, w, sa, sm, &stretch_lambda[i]);
                    } else {
                        for (int i = hi - 1; i >= lo; --i)
                            stretch(s->x, mesh->edge + i, w, sa, sm, &stretch_lambda[i]);
                    }
                }
            }
        }
        project_leash(s, mesh, kin, w, ref, r, bs);
        project_convexes(s, mesh, kin, w, (const float (*)[3])x_prev, sub, move, m->thickness, mu);
        float mesh_min[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, mesh_max[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
        for (int i = 0; i < mesh->vertices; ++i) {
            for (int k = 0; k < 3; ++k) {
                mesh_min[k] = fast_minf(mesh_min[k], s->x[i][k]);
                mesh_max[k] = fast_maxf(mesh_max[k], s->x[i][k]);
            }
        }
        for (int k = 0; k < 3; ++k) {
            mesh_min[k] -= 0.05F;
            mesh_max[k] += 0.05F;
        }
        build_broadphase(sub, m->thickness, mesh_min, mesh_max, &scratch.u.solve.bp);
        bool last = pass == m->iterations - 1;
        project_shapes(s, mesh, kin, w, (const float (*)[3])x_prev, &scratch.u.solve.bp, mu, last);
    }

    s->frame_valid = true;
    for (int i = 0; i < mesh->vertices; ++i) {
        for (int k = 0; k < 3; ++k) s->velocity[i][k] = (s->x[i][k] - x_prev[i][k]) * inv_dt;
        if (!finite_point(s->x[i]) || !finite_point(s->velocity[i])) s->frame_valid = false;
    }
}

void cloth_step(ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, float dt, const ClothFrame *frame,
                const ClothReference *ref, const float *max_distance, const ClothBackstop *backstop,
                const ClothShapes *shapes) {
    prepare_substep_shapes(shapes, &scratch.sub);
    cloth_step_prepared(s, mesh, m, dt, frame, ref, max_distance, backstop, &scratch.sub,
                        shapes ? shapes->convex_move : NULL);
}

static void exit_shape_along(float p[3], const float dir[3], const ShapeBox *bx) {
    const ConeGeom *g = bx->g;
    for (int iteration = 0; iteration < 8; ++iteration) {
        vec3 normal, q, delta;
        float t = 0.0F;
        if (!point_in_box(p, bx->min, bx->max) || box_point_contact(p, bx, normal, &t) <= 0.0F) return;
        const float *exit_dir = glm_vec3_dot(normal, (float *)dir) > 0.2F ? dir : normal;
        glm_vec3_lerp((float *)g->ac, (float *)g->bc, t, q);
        glm_vec3_sub(p, q, delta);
        float radius = bx->ra + t * (bx->rb - bx->ra);
        float along = glm_vec3_dot(delta, (float *)exit_dir);
        float disc = along * along - (glm_vec3_norm2(delta) - radius * radius);
        float step = disc > 0.0F ? -along + sqrtf(disc) : 0.0F;
        glm_vec3_muladds((float *)exit_dir, fast_maxf(step, 0.0F) + 1e-5F, p);
    }
}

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

static void cloth_reset_prepared(ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, const ClothReference *ref,
                                 const float *max_distance, const SubstepShapes *sub) {
    NT_ASSERT(s && s->x && s->velocity && mesh && mesh->vertices >= 3 && mesh->vertices <= CLOTH_VERTICES && m && ref);
    const float *r = max_distance ? max_distance : mesh->max_distance;
    build_broadphase(sub, m->thickness, NULL, NULL, &scratch.u.solve.bp);
    for (int i = 0; i < mesh->vertices; ++i) {
        glm_vec3_copy((float *)ref[i].x, s->x[i]);
        glm_vec3_zero(s->velocity[i]);
        if (r[i] <= 0.0F) continue;
        vec3 outward;
        glm_vec3_negate_to((float *)ref[i].b, outward);
        for (int pass = 0; pass < 2; ++pass) {
            for (int c = 0; c < sub->convex_count; ++c) exit_convex_nearest(s->x[i], &sub->convex[c], m->thickness);
            for (int bi = 0; bi < scratch.u.solve.bp.count; ++bi) exit_shape_along(s->x[i], outward, &scratch.u.solve.bp.boxes[bi]);
        }
    }
    s->mesh = mesh;
    s->frame_valid = true;
}

void cloth_reset(ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, const ClothReference *ref,
                 const float *max_distance, const ClothBackstop *backstop, const ClothShapes *shapes) {
    (void)backstop;
    prepare_substep_shapes(shapes, &scratch.sub);
    cloth_reset_prepared(s, mesh, m, ref, max_distance, &scratch.sub);
}

static ClothMetrics cloth_measure_prepared(const ClothState *s, const ClothMesh *mesh, const ClothMaterial *m,
                                           const ClothReference *ref, const float *max_distance,
                                           const ClothBackstop *backstop, const SubstepShapes *sub) {
    NT_ASSERT(s && s->frame_valid && s->mesh == mesh && m && ref);
    const float *r = max_distance ? max_distance : mesh->max_distance;
    const ClothBackstop *bs = backstop ? backstop : mesh->backstop;
    ShapeBroadphase *bp = &scratch.u.solve.bp;
    build_broadphase(sub, m->thickness, NULL, NULL, bp);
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
        if (bs && r[i] > 0.0F)
            out.backstop_depth_m = fast_maxf(out.backstop_depth_m, backstop_depth(s->x[i], &ref[i], bs[i], push));
        float held = 0.0F;
        const bool x_in_all = r[i] > 0.0F && point_in_box(s->x[i], bp->all_min, bp->all_max);
        const bool ref_in_all = point_in_box(ref[i].x, bp->all_min, bp->all_max);
        if (x_in_all || ref_in_all) {
            if (bp->use_y_bins) {
                uint64_t mask = (x_in_all ? bp->y_mask[y_bin_of(bp, s->x[i][1])] : 0ULL) |
                                (ref_in_all ? bp->y_mask[y_bin_of(bp, ref[i].x[1])] : 0ULL);
                while (mask) {
                    int bi = ctz64(mask);
                    mask &= mask - 1;
                    vec3 normal;
                    float t;
                    const ShapeBox *bx = &bp->boxes[bi];
                    if (x_in_all && point_in_box(s->x[i], bx->min, bx->max))
                        out.penetration = fast_maxf(out.penetration, box_point_contact(s->x[i], bx, normal, &t));
                    if (ref_in_all && point_in_box(ref[i].x, bx->min, bx->max))
                        held = fast_maxf(held, box_point_contact(ref[i].x, bx, normal, &t));
                }
            } else {
                for (int bi = 0; bi < bp->count; ++bi) {
                    vec3 normal;
                    float t;
                    const ShapeBox *bx = &bp->boxes[bi];
                    if (x_in_all && point_in_box(s->x[i], bx->min, bx->max))
                        out.penetration = fast_maxf(out.penetration, box_point_contact(s->x[i], bx, normal, &t));
                    if (ref_in_all && point_in_box(ref[i].x, bx->min, bx->max))
                        held = fast_maxf(held, box_point_contact(ref[i].x, bx, normal, &t));
                }
            }
        }
        if (held > r[i]) {
            ++out.held_vertices;
            out.held_depth_m = fast_maxf(out.held_depth_m, held - r[i]);
        }
        for (int c = 0; c < sub->convex_count && r[i] > 0.0F; ++c) {
            float outside = -FLT_MAX;
            for (int f = 0; f < sub->convex[c].plane_count; ++f)
                outside = fast_maxf(outside, glm_vec3_dot((float *)sub->convex[c].planes[f], (float *)s->x[i]) + sub->convex[c].planes[f][3]);
            out.penetration = fast_maxf(out.penetration, m->thickness - outside);
        }
    }
    out.speed = sqrtf(max_speed2);
    float max_ratio2 = 1.0F;
    for (int i = 0; i < mesh->edges; ++i) {
        const ClothStretchEdge *e = mesh->edge + i;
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

ClothMetrics cloth_measure(const ClothState *s, const ClothMesh *mesh, const ClothMaterial *m, const ClothReference *ref,
                           const float *max_distance, const ClothBackstop *backstop, const ClothShapes *shapes) {
    prepare_substep_shapes(shapes, &scratch.sub);
    return cloth_measure_prepared(s, mesh, m, ref, max_distance, backstop, &scratch.sub);
}

// #endregion

// #region transfer

/* Minimal-angle rotation R_min(a -> b) applied to unit vector v orthogonal to unit a. */
static void transport_orthogonal(const float a[3], const float b[3], const float v[3], float out[3]) {
    float d = glm_vec3_dot((float *)a, (float *)b);
    if (d > -0.999999F) {
        float s = glm_vec3_dot((float *)b, (float *)v) / (1.0F + d);
        for (int k = 0; k < 3; ++k) out[k] = v[k] - s * (a[k] + b[k]);
        if (normalize3(out)) return;
    }
    for (int k = 0; k < 3; ++k) out[k] = -v[k];
    float proj = glm_vec3_dot(out, (float *)b);
    for (int k = 0; k < 3; ++k) out[k] -= proj * b[k];
    if (!normalize3(out)) {
        out[0] = -v[0]; out[1] = -v[1]; out[2] = -v[2];
    }
}

static bool transfer_normals(const ClothMesh *mesh, const float pos[][3], float out[][3]) {
    for (int i = 0; i < mesh->vertices; ++i) {
        if (!finite_point(pos[i])) return false;
        out[i][0] = out[i][1] = out[i][2] = 0.0F;
    }
    for (int f = 0; f < mesh->faces; ++f) {
        ClothFace face = mesh->face[f];
        NT_ASSERT(face.a < mesh->vertices && face.b < mesh->vertices && face.c < mesh->vertices);
        vec3 ab, ac, n;
        glm_vec3_sub((float *)pos[face.b], (float *)pos[face.a], ab);
        glm_vec3_sub((float *)pos[face.c], (float *)pos[face.a], ac);
        glm_vec3_cross(ab, ac, n);
        glm_vec3_add(out[face.a], n, out[face.a]);
        glm_vec3_add(out[face.b], n, out[face.b]);
        glm_vec3_add(out[face.c], n, out[face.c]);
    }
    return true;
}

bool cloth_vertex_quats_eval(const ClothMesh *mesh, const float posed[][3], nt_skeletal_mat34_t *out_palette) {
    NT_ASSERT(mesh && mesh->basis && posed && out_palette && mesh->vertices >= 3 && mesh->vertices <= CLOTH_VERTICES);
    float (*normals)[3] = scratch.u.xfer.normals;
    if (!transfer_normals(mesh, posed, normals)) return false;
    const ClothRestBasis *basis = mesh->basis;
    for (int i = 0; i < mesh->vertices; ++i) {
        int nb = basis[i].ref_neighbor;
        NT_ASSERT(nb >= 0 && nb < mesh->vertices);
        vec3 e = {posed[nb][0] - posed[i][0], posed[nb][1] - posed[i][1], posed[nb][2] - posed[i][2]};
        float e_len = length3(e);
        vec3 n = {normals[i][0], normals[i][1], normals[i][2]}, t, b;
        mat3 m_curr;
        bool built = false;
        if (normalize3(n)) {
            float proj = glm_vec3_dot(e, n);
            t[0] = e[0] - proj * n[0]; t[1] = e[1] - proj * n[1]; t[2] = e[2] - proj * n[2];
            float t_len = length3(t);
            if (t_len > 1e-6F * e_len && t_len > 1e-8F) {
                float inv = 1.0F / t_len;
                t[0] *= inv; t[1] *= inv; t[2] *= inv;
                glm_vec3_cross(n, t, b);
                if (normalize3(b)) {
                    glm_vec3_copy(t, m_curr[0]);
                    glm_vec3_copy(b, m_curr[1]);
                    glm_vec3_copy(n, m_curr[2]);
                    built = true;
                }
            }
        }
        versor q;
        if (built) {
            versor q_curr;
            glm_mat3_quat(m_curr, q_curr);
            glm_quat_mul(q_curr, (float *)basis[i].q0_inv, q);
        } else {
            /* Degenerate fold: recover rest basis columns [T0, B0, N0] from conj(q0_inv) for axis-invariant transport. */
            versor q0 = {-basis[i].q0_inv[0], -basis[i].q0_inv[1], -basis[i].q0_inv[2], basis[i].q0_inv[3]};
            mat3 r0;
            glm_quat_mat3(q0, r0);
            vec3 n_d = {normals[i][0], normals[i][1], normals[i][2]};
            if (!normalize3(n_d)) {
                if (e_len > 1e-8F) {
                    vec3 e_hat = {e[0] / e_len, e[1] / e_len, e[2] / e_len};
                    transport_orthogonal(r0[0], e_hat, r0[2], n_d);
                    glm_vec3_copy(e_hat, t);
                    glm_vec3_cross(n_d, t, b);
                    normalize3(b);
                    glm_vec3_copy(t, m_curr[0]);
                    glm_vec3_copy(b, m_curr[1]);
                    glm_vec3_copy(n_d, m_curr[2]);
                } else {
                    glm_mat3_copy(r0, m_curr);
                }
            } else {
                transport_orthogonal(r0[2], n_d, r0[0], t);
                glm_vec3_cross(n_d, t, b);
                normalize3(b);
                glm_vec3_copy(t, m_curr[0]);
                glm_vec3_copy(b, m_curr[1]);
                glm_vec3_copy(n_d, m_curr[2]);
            }
            versor q_curr;
            glm_mat3_quat(m_curr, q_curr);
            glm_quat_mul(q_curr, (float *)basis[i].q0_inv, q);
        }
        float len = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        if (isfinite(len) && len > 1e-8F) {
            float scale = (q[3] < 0.0F ? -1.0F : 1.0F) / len;
            for (int k = 0; k < 4; ++k) q[k] *= scale;
        } else {
            q[0] = q[1] = q[2] = 0.0F;
            q[3] = 1.0F;
        }
        float rec[GARMENT_RECORD_FLOATS];
        rec[GARMENT_REC_PCURR_OFF + 0] = posed[i][0];
        rec[GARMENT_REC_PCURR_OFF + 1] = posed[i][1];
        rec[GARMENT_REC_PCURR_OFF + 2] = posed[i][2];
        rec[GARMENT_REC_QX] = q[0];
        rec[GARMENT_REC_PREST_OFF + 0] = mesh->rest[i][0];
        rec[GARMENT_REC_PREST_OFF + 1] = mesh->rest[i][1];
        rec[GARMENT_REC_PREST_OFF + 2] = mesh->rest[i][2];
        rec[GARMENT_REC_QY] = q[1];
        rec[GARMENT_REC_QZ] = q[2];
        rec[GARMENT_REC_QW] = q[3];
        rec[10] = 0.0F;
        rec[11] = 0.0F;
        memcpy(&out_palette[i], rec, sizeof rec);
    }
    return true;
}

// #endregion

// #region kinematics

static inline void transform_point(const nt_skeletal_mat34_t *m, const float p[3], float out[3]) {
    for (int k = 0; k < 3; ++k) out[k] = m->r[k][0] * p[0] + m->r[k][1] * p[1] + m->r[k][2] * p[2] + m->r[k][3];
}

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

static bool invert_mat34(const nt_skeletal_mat34_t *m, nt_skeletal_mat34_t *out) {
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

static bool decompose_mat34(const nt_skeletal_mat34_t *m, nt_skeletal_trs_t *out) {
    mat3 rotation;
    for (int c = 0; c < 3; ++c) {
        float s = sqrtf(m->r[0][c] * m->r[0][c] + m->r[1][c] * m->r[1][c] + m->r[2][c] * m->r[2][c]);
        if (!isfinite(s) || s < 1e-8F) return false;
        out->s[c] = s;
        float inv_s = 1.0F / s;
        for (int r = 0; r < 3; ++r) rotation[c][r] = m->r[r][c] * inv_s;
    }
    if (glm_mat3_det(rotation) < 0.0F) {
        out->s[0] = -out->s[0];
        glm_vec3_negate(rotation[0]);
    }
    glm_mat3_quat(rotation, out->q);
    glm_quat_normalize(out->q);
    for (int k = 0; k < 3; ++k) {
        if (!isfinite(m->r[k][3])) return false;
        out->t[k] = m->r[k][3];
    }
    return true;
}

/* Parent-local transforms of the chain from model-space joints, caching each parent inverse once. */
static bool chain_locals(const GarmentActor *a, const nt_skeletal_mat34_t *pose, nt_skeletal_trs_t *out) {
    memset(scratch.u.kin.has_inv, 0, (size_t)a->chain_count * sizeof(bool));
    for (int i = 0; i < a->chain_count; ++i) {
        int j = a->chain[i];
        nt_skeletal_mat34_t local = pose[j];
        int pslot = a->chain_parent[i];
        if (pslot >= 0) {
            if (!scratch.u.kin.has_inv[pslot]) {
                if (!invert_mat34(&pose[a->chain[pslot]], &scratch.u.kin.inv_pose[pslot])) return false;
                scratch.u.kin.has_inv[pslot] = true;
            }
            nt_skeletal_mat34_mul(&scratch.u.kin.inv_pose[pslot], &pose[j], &local);
        }
        if (!decompose_mat34(&local, &out[i])) return false;
    }
    return true;
}

/* q and -q are one rotation; align hemispheres first since glm_quat_slerp near-equal fallback lerps inputs as given. */
static void quat_slerp(const float a[4], const float b[4], float u, float out[4]) {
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
        quat_slerp(p->q, c->q, u, trs.q);
        nt_skeletal_mat34_t local;
        nt_skeletal_mat34_from_trs(&trs, &local);
        int slot = a->chain_parent[i];
        if (slot < 0) scratch.model[i] = local;
        else nt_skeletal_mat34_mul(&scratch.model[slot], &local, &scratch.model[i]);
    }
}

static void skin_matrices(const GarmentActor *a) {
    const GarmentSet *set = a->set;
    for (int i = 0; i < set->bone_count; ++i)
        nt_skeletal_mat34_mul(&scratch.model[a->joint[i]], &set->inverse_binds[i], &scratch.skin[i]);
}

typedef struct {
    int count;
    int index[GARMENT_CORRECTIVES_MAX];
    float weight[GARMENT_CORRECTIVES_MAX];
} Blend;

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

#define DIRECTION_MIN 0.1F

static float rest_coefficient(const Blend *blend) {
    float c = 1.0F;
    for (int k = 0; k < blend->count; ++k) c -= blend->weight[k];
    return c < GARMENT_WEIGHT_SUM_TOLERANCE ? 0.0F : c;
}

static ClothBackstop blend_backstop(ClothBackstop rest, float rest_c, const Blend *blend,
                                    const GarmentCorrective *const *shape, float reach) {
    int counted = 0, on = 0;
    ClothBackstop only = rest;
    float d = 0.0F, k = 0.0F, sole = 0.0F;
    for (int c = -1; c < blend->count; ++c) {
        const float w = c < 0 ? rest_c : blend->weight[c];
        const ClothBackstop bs = c < 0 ? rest : shape[c]->backstop;
        if (w == 0.0F) continue;
        ++counted;
        only = bs;
        sole = w;
        if (bs.k < 0.0F) {
            d += w * reach;
            continue;
        }
        ++on;
        d += w * bs.d;
        k += w * bs.k;
    }
    if (counted == 1 && sole == 1.0F) return only;
    if (on == 0) return (ClothBackstop){only.d, -1.0F};
    return (ClothBackstop){fmaxf(d, 0.0F), fmaxf(k, 0.0F)};
}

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

static void direction_exp(const float rest[3], const float v[3], float out[3]) {
    const float angle = length3(v), along = angle > 0.0F ? sinf(angle) / angle : 1.0F, c = cosf(angle);
    for (int k = 0; k < 3; ++k) out[k] = c * rest[k] + along * v[k];
}

static bool evaluate_reference(const GarmentAsset *g, const Blend *blend, ClothReference *out,
                               ClothBackstop *backstop, bool *blended) {
    const int n = g->mesh->vertices;
    const int kin = g->mesh->kinematic_count;
    const float *reach = g->mesh->max_distance;
    const int shapes = g->corrective ? blend->count : 0;
    const float rest_c = rest_coefficient(blend);
    const bool sole_full = shapes == 1 && rest_c == 0.0F && blend->weight[0] == 1.0F;
    *blended = shapes > 0;
    /* Kinematic vertices never have corrective deltas or collide, so only skin their position x. */
    for (int i = 0; i < kin; ++i) {
        const GarmentSkin *v = &g->skin[i];
        float *x = out[i].x;
        const float *rest = g->mesh->rest[i];
        if (v->weight[0] == 1.0F) {
            transform_point(&scratch.skin[v->bone[0]], rest, x);
        } else {
            x[0] = x[1] = x[2] = 0.0F;
            for (int j = 0; j < 4; ++j) {
                const float wj = v->weight[j];
                if (wj == 0.0F) continue;
                float influenced[3];
                transform_point(&scratch.skin[v->bone[j]], rest, influenced);
                for (int k = 0; k < 3; ++k) x[k] += wj * influenced[k];
            }
        }
        out[i].b[0] = out[i].b[1] = 0.0F;
        out[i].b[2] = -1.0F;
        if (shapes > 0) backstop[i] = g->mesh->backstop[i];
    }
    for (int i = kin; i < n; ++i) {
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
                const bool unit = normalize3(axis);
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
            transform_point(m, rest, x);
            for (int k = 0; k < 3; ++k) b[k] = m->r[k][0] * d[0] + m->r[k][1] * d[1] + m->r[k][2] * d[2];
            if (!normalize3(b)) return false;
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
            transform_point(m, rest, influenced);
            for (int k = 0; k < 3; ++k) {
                x[k] += wj * influenced[k];
                b[k] += wj * (m->r[k][0] * d[0] + m->r[k][1] * d[1] + m->r[k][2] * d[2]);
            }
        }
        const float scale = shapes > 0 ? length3(d) : 1.0F;
        const float blend_length = length3(b);
        if (blend_length < DIRECTION_MIN * scale) {
            const float share = DIRECTION_MIN - blend_length / scale;
            const nt_skeletal_mat34_t *m = &scratch.skin[v->bone[heaviest]];
            float own[3];
            for (int k = 0; k < 3; ++k) {
                own[k] = m->r[k][0] * d[0] + m->r[k][1] * d[1] + m->r[k][2] * d[2];
                b[k] += share * own[k];
            }
            if (!(length3(b) > 0.0F)) memcpy(b, own, sizeof own);
            if (!normalize3(b)) return false;
        } else if (blend_length > 1e-8F && isfinite(blend_length)) {
            const float inv = 1.0F / blend_length;
            b[0] *= inv; b[1] *= inv; b[2] *= inv;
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
        transform_point(&scratch.model[a->joint[s->bone]], s->center, out[i].c);
        out[i].r = s->radius;
    }
}

static bool root_of(const float world[16], float q[4], float t[3]) {
    mat3 rotation;
    for (int c = 0; c < 3; ++c) {
        float axis[3] = {world[4 * c], world[4 * c + 1], world[4 * c + 2]};
        if (!normalize3(axis) || !isfinite(world[12 + c])) return false;
        glm_vec3_copy(axis, rotation[c]);
        t[c] = world[12 + c];
    }
    glm_mat3_quat(rotation, q);
    glm_quat_normalize(q);
    return true;
}

static void local_convexes(const GarmentActor *a, const GarmentInput *in, const float q[4], const float t[3]) {
    mat3 r, prev_r;
    glm_quat_mat3((float *)q, r);
    glm_quat_mat3((float *)a->sim_root_q, prev_r);
    for (int c = 0; c < in->convex_count; ++c) {
        const ClothConvex *source = &in->convexes[c];
        ClothConvex *local = &scratch.convexes[c];
        NT_ASSERT(source->plane_count >= 1 && source->plane_count <= CLOTH_CONVEX_PLANES);
        local->plane_count = source->plane_count;
        for (int f = 0; f < source->plane_count; ++f) {
            const float *n = source->planes[f];
            for (int k = 0; k < 3; ++k) local->planes[f][k] = glm_vec3_dot(r[k], (float *)n);
            local->planes[f][3] = glm_vec3_dot((float *)n, (float *)t) + n[3];
        }
    }
    vec3 offset;
    glm_vec3_sub((float *)a->sim_root_t, (float *)t, offset);
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) scratch.move[row][col] = glm_vec3_dot(r[row], prev_r[col]);
        scratch.move[row][3] = glm_vec3_dot(r[row], offset);
    }
}

// #endregion

// #region actor

typedef struct GarmentPiece {
    ClothState cloth;
    ClothReference *frame;
    float (*step)[3];
    ClothBackstop *frame_backstop;
    bool frame_blended;
} GarmentPiece;

static size_t align_up(size_t offset, size_t align) {
    return (offset + align - 1U) & ~(align - 1U);
}

void garment_actor_clear(GarmentActor *actor) {
    if (!actor) return;
    free(actor->arena);
    memset(actor, 0, sizeof *actor);
}

static int chain_slot(const GarmentActor *a, int joint) {
    for (int i = 0; i < a->chain_count; ++i)
        if (a->chain[i] == joint) return i;
    return -1;
}

static bool bind_actor(GarmentActor *a, const GarmentSet *set, const nt_skeletal_skeleton_t *skel) {
    garment_actor_clear(a);
    a->set = set;
    a->rig = skel->rig_compat_id.value;
    a->stats.id = set->id;
    a->stats.finite = true;
    NT_ASSERT(set->pieces && set->piece_count > 0 && set->piece_count <= GARMENT_PIECES_MAX);
    NT_ASSERT(set->corrective_count >= 0 && set->corrective_count <= GARMENT_CORRECTIVES_MAX);
    if (!skel->joint_id || !skel->parent) return false;

    int total_verts = 0;
    for (int p = 0; p < set->piece_count; ++p) total_verts += set->pieces[p].mesh->vertices;
    NT_ASSERT(total_verts > 0);

    /* Single flat arena per actor sized to actual total_verts. */
    size_t sz = 0;
    size_t off_pieces = sz; sz = align_up(sz + (size_t)set->piece_count * sizeof(GarmentPiece), 16);
    size_t off_x = sz; sz = align_up(sz + (size_t)total_verts * sizeof(float[3]), 16);
    size_t off_vel = sz; sz = align_up(sz + (size_t)total_verts * sizeof(float[3]), 16);
    size_t off_frame = sz; sz = align_up(sz + (size_t)total_verts * sizeof(ClothReference), 16);
    size_t off_step = sz; sz = align_up(sz + (size_t)total_verts * sizeof(float[3]), 16);
    size_t off_bs = sz; sz = align_up(sz + (size_t)total_verts * sizeof(ClothBackstop), 16);
    size_t off_palette = sz; sz = align_up(sz + (size_t)total_verts * sizeof(nt_skeletal_mat34_t), 16);

    uint8_t *buf = calloc(1, sz);
    if (!buf) {
        a->set = NULL;
        return false;
    }
    a->arena = buf;
    a->pieces = (GarmentPiece *)(buf + off_pieces);
    a->palette = (nt_skeletal_mat34_t *)(buf + off_palette);
    a->palette_count = total_verts;
    float (*all_x)[3] = (float (*)[3])(buf + off_x);
    float (*all_vel)[3] = (float (*)[3])(buf + off_vel);
    ClothReference *all_frame = (ClothReference *)(buf + off_frame);
    float (*all_step)[3] = (float (*)[3])(buf + off_step);
    ClothBackstop *all_bs = (ClothBackstop *)(buf + off_bs);
    for (int p = 0, voff = 0; p < set->piece_count; ++p) {
        GarmentPiece *gp = &a->pieces[p];
        gp->cloth.x = all_x + voff;
        gp->cloth.velocity = all_vel + voff;
        gp->frame = all_frame + voff;
        gp->step = all_step + voff;
        gp->frame_backstop = all_bs + voff;
        voff += set->pieces[p].mesh->vertices;
    }

    uint8_t *used = calloc(skel->joint_count, 1);
    if (!used) return false;
    for (int i = 0; i < set->bone_count; ++i) {
        uint32_t id = nt_hash32_str(set->bone_names[i]).value;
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
    a->stats.vertices = total_verts;
    a->stats.pieces = set->piece_count;
    a->stats.ready = a->stats.missing_bindings == 0;
    return a->stats.ready;
}

bool garment_actor_prepare(GarmentActor *a, const GarmentSet *set, const nt_skeletal_skeleton_t *skel) {
    if (!a || !set || !skel) return false;
    if (a->set != set || a->rig != skel->rig_compat_id.value) return bind_actor(a, set, skel);
    return a->stats.ready;
}

int garment_set_corrective(const GarmentSet *set, const char *name) {
    if (!set || !name) return -1;
    for (int k = 0; k < set->corrective_count; ++k)
        if (strcmp(set->corrective_names[k], name) == 0) return k;
    return -1;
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

static void record_measure(GarmentStats *stats, const ClothMetrics *mt) {
    stats->max_distance_excess_m = fmaxf(stats->max_distance_excess_m, mt->max_distance_excess_m);
    stats->backstop_depth_m = fmaxf(stats->backstop_depth_m, mt->backstop_depth_m);
    stats->held_depth_m = fmaxf(stats->held_depth_m, mt->held_depth_m);
    stats->penetration_m = fmaxf(stats->penetration_m, mt->penetration);
    stats->held_vertices += mt->held_vertices;
    stats->max_strain = fmaxf(stats->max_strain, mt->stretch);
    if (!mt->finite) stats->finite = false;
}

static bool simulate(GarmentActor *a, const GarmentSet *set, const nt_skeletal_skeleton_t *skel, const GarmentInput *in) {
    if (!set || !skel || !in || !in->pose || !in->world || !isfinite(in->dt) || in->dt < 0.0F ||
        in->convex_count < 0 || in->convex_count > CLOTH_CONVEXES || (in->convex_count && !in->convexes))
        return false;
    if (in->corrective_weight && !garment_corrective_weights_valid(set, in->corrective_weight)) return false;
    if (!garment_actor_prepare(a, set, skel)) return false;
    float root_q[4], root_t[3];
    if (!root_of(in->world, root_q, root_t) || !chain_locals(a, in->pose, scratch.current)) return false;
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
    stats->max_strain = stats->max_displacement_m = 0.0F;
    stats->max_distance_excess_m = stats->backstop_depth_m = stats->held_depth_m = stats->penetration_m = 0.0F;
    stats->held_vertices = 0;
    stats->finite = true;
    stats->palette_count = 0;
    ClothShapes shapes = {.spheres = scratch.spheres, .sphere_count = set->sphere_count, .cones = set->cones,
                          .cone_count = set->cone_count, .convexes = scratch.convexes, .convex_count = in->convex_count};

    interpolate_joints(a, in->pose, 1.0F);
    skin_matrices(a);
    pose_spheres(a, scratch.frame_spheres);
    const Blend at_frame = blend_at(a, weights, 1.0F);
    for (int p = 0; p < set->piece_count; ++p) {
        GarmentPiece *s = &a->pieces[p];
        if (!evaluate_reference(&set->pieces[p], &at_frame, s->frame, s->frame_backstop, &s->frame_blended))
            return false;
    }
    if (reset) {
        memcpy(a->spheres, scratch.frame_spheres, (size_t)set->sphere_count * sizeof a->spheres[0]);
        for (int i = 0; i < set->sphere_count; ++i) memcpy(a->spheres[i].prev, a->spheres[i].c, sizeof a->spheres[i].prev);
        memcpy(scratch.spheres, a->spheres, (size_t)set->sphere_count * sizeof scratch.spheres[0]);
        local_convexes(a, in, root_q, root_t);
        prepare_substep_shapes(&shapes, &scratch.sub);
        for (int p = 0; p < set->piece_count; ++p) {
            const GarmentAsset *g = &set->pieces[p];
            GarmentPiece *s = &a->pieces[p];
            const ClothBackstop *bs = s->frame_blended ? s->frame_backstop : NULL;
            cloth_reset_prepared(&s->cloth, g->mesh, &g->material, s->frame, NULL, &scratch.sub);
            for (int i = 0; i < g->mesh->vertices; ++i) memcpy(s->step[i], s->frame[i].x, sizeof s->step[i]);
            if (in->measure) {
                ClothMetrics mt = cloth_measure_prepared(&s->cloth, g->mesh, &g->material, s->frame, NULL, bs, &scratch.sub);
                record_measure(stats, &mt);
            }
        }
        steps = 0;
    }
    shapes.convex_move = (const float (*)[4])scratch.move;
    for (int k = 0; k < steps; ++k) {
        float u = clamped_dt > 1e-6F ? fminf(1.0F, ((float)(k + 1) * step - a->remainder) / clamped_dt) : 1.0F;
        const bool at_frame_pose = u >= 1.0F - 1e-6F;
        float q[4], t[3];
        if (at_frame_pose) {
            memcpy(q, root_q, sizeof q);
            memcpy(t, root_t, sizeof t);
        } else {
            quat_slerp(a->root_q, root_q, u, q);
            for (int i = 0; i < 3; ++i) t[i] = a->root_t[i] + u * (root_t[i] - a->root_t[i]);
        }
        local_convexes(a, in, q, t);
        if (at_frame_pose) {
            memcpy(scratch.spheres, scratch.frame_spheres, (size_t)set->sphere_count * sizeof scratch.spheres[0]);
        } else {
            interpolate_joints(a, in->pose, u);
            skin_matrices(a);
            pose_spheres(a, scratch.spheres);
        }
        for (int i = 0; i < set->sphere_count; ++i) memcpy(scratch.spheres[i].prev, a->spheres[i].c, sizeof scratch.spheres[i].prev);
        /* Prepare convexes and thickness-invariant cone geometry once per substep across all pieces. */
        prepare_substep_shapes(&shapes, &scratch.sub);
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
                if (!evaluate_reference(g, &at_step, scratch.ref, scratch.backstop, &blended)) return false;
                ref_use = scratch.ref;
                bs = blended ? scratch.backstop : NULL;
            }
            frame.linear_inertia = g->linear_inertia;
            frame.angular_inertia = g->angular_inertia;
            cloth_step_prepared(&s->cloth, g->mesh, &g->material, step, &frame, ref_use, NULL, bs, &scratch.sub,
                                shapes.convex_move);
            if (!s->cloth.frame_valid) {
                stats->finite = false;
                return false;
            }
            if (last_substep) {
                for (int i = 0; i < g->mesh->vertices; ++i) memcpy(s->step[i], ref_use[i].x, sizeof s->step[i]);
                if (in->measure) {
                    ClothMetrics mt = cloth_measure_prepared(&s->cloth, g->mesh, &g->material, ref_use, NULL, bs, &scratch.sub);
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
    stats->steps = (reset ? 0U : stats->steps) + (unsigned)steps;
    a->remainder = reset ? 0.0F : fmaxf(0.0F, elapsed - (float)steps * step);
    memcpy(a->origin, root_t, sizeof a->origin);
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
    int offset = 0;
    float max_d2 = 0.0F;
    const bool measure = in->measure;
    for (int p = 0; p < set->piece_count; ++p) {
        const ClothMesh *m = set->pieces[p].mesh;
        const GarmentPiece *piece = &a->pieces[p];
        for (int v = 0; v < m->vertices; ++v) {
            float d0 = piece->cloth.x[v][0] - piece->step[v][0];
            float d1 = piece->cloth.x[v][1] - piece->step[v][1];
            float d2 = piece->cloth.x[v][2] - piece->step[v][2];
            scratch.u.xfer.dressed[v][0] = d0 + piece->frame[v].x[0];
            scratch.u.xfer.dressed[v][1] = d1 + piece->frame[v].x[1];
            scratch.u.xfer.dressed[v][2] = d2 + piece->frame[v].x[2];
            if (measure) {
                float disp2 = d0 * d0 + d1 * d1 + d2 * d2;
                if (disp2 > max_d2) max_d2 = disp2;
            }
        }
        if (!cloth_vertex_quats_eval(m, (const float (*)[3])scratch.u.xfer.dressed, a->palette + offset)) return false;
        offset += m->vertices;
    }
    a->stats.palette_count = a->palette_count;
    if (measure) a->stats.max_displacement_m = sqrtf(max_d2);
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

// #endregion
