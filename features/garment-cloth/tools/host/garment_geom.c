/* garment_geom: C11 geometry kernels for the offline authoring and collider-fit tools (tools/garment/{body,colliders}.py).
   Exact double-precision equivalents of the Python reference formulas (Van Oosterom-Strackee winding number,
   Ericson closest-point-on-triangle with a flat AABB BVH, G4 reach_violation, and round-cone _give_way). */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define GH_API __declspec(dllexport)
#else
#define GH_API __attribute__((visibility("default")))
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct {
    double a[3], b[3], c[3];
    double lo[3], hi[3];
    double cen[3];
} TriData;

typedef struct {
    double lo[3], hi[3];
    int left;   /* child node index when count == 0, or start index into order[] when count > 0 */
    int right;  /* right child node index when count == 0 */
    int count;  /* > 0 for leaf */
} BvhNode;

typedef struct {
    TriData *tris;
    int *order;
    BvhNode *nodes;
    int n_tris;
    int n_nodes;
    double lo[3], hi[3];
} MeshBvh;

static bool tri_bounds(const double *v, int n_verts, const int32_t *f, int n_faces, TriData *tris, double lo[3],
                       double hi[3]) {
    lo[0] = lo[1] = lo[2] = HUGE_VAL;
    hi[0] = hi[1] = hi[2] = -HUGE_VAL;
    for (int i = 0; i < n_faces; ++i) {
        int32_t ia = f[(size_t)3 * (size_t)i + 0];
        int32_t ib = f[(size_t)3 * (size_t)i + 1];
        int32_t ic = f[(size_t)3 * (size_t)i + 2];
        if (ia < 0 || ia >= n_verts || ib < 0 || ib >= n_verts || ic < 0 || ic >= n_verts) return false;
        const double *pa = v + (size_t)3 * (size_t)ia;
        const double *pb = v + (size_t)3 * (size_t)ib;
        const double *pc = v + (size_t)3 * (size_t)ic;
        TriData *t = &tris[i];
        for (int k = 0; k < 3; ++k) {
            t->a[k] = pa[k];
            t->b[k] = pb[k];
            t->c[k] = pc[k];
            double mn = pa[k] < pb[k] ? pa[k] : pb[k];
            if (pc[k] < mn) mn = pc[k];
            double mx = pa[k] > pb[k] ? pa[k] : pb[k];
            if (pc[k] > mx) mx = pc[k];
            t->lo[k] = mn;
            t->hi[k] = mx;
            t->cen[k] = (pa[k] + pb[k] + pc[k]) * (1.0 / 3.0);
            if (mn < lo[k]) lo[k] = mn;
            if (mx > hi[k]) hi[k] = mx;
        }
    }
    return true;
}

static int bvh_build_node(MeshBvh *bvh, int start, int count, int depth) {
    int idx = bvh->n_nodes++;
    BvhNode *n = &bvh->nodes[idx];
    double lo[3] = {HUGE_VAL, HUGE_VAL, HUGE_VAL};
    double hi[3] = {-HUGE_VAL, -HUGE_VAL, -HUGE_VAL};
    double clo[3] = {HUGE_VAL, HUGE_VAL, HUGE_VAL};
    double chi[3] = {-HUGE_VAL, -HUGE_VAL, -HUGE_VAL};
    for (int i = 0; i < count; ++i) {
        const TriData *t = &bvh->tris[bvh->order[start + i]];
        for (int k = 0; k < 3; ++k) {
            if (t->lo[k] < lo[k]) lo[k] = t->lo[k];
            if (t->hi[k] > hi[k]) hi[k] = t->hi[k];
            if (t->cen[k] < clo[k]) clo[k] = t->cen[k];
            if (t->cen[k] > chi[k]) chi[k] = t->cen[k];
        }
    }
    memcpy(n->lo, lo, sizeof lo);
    memcpy(n->hi, hi, sizeof hi);
    if (count <= 4 || depth >= 28) {
        n->left = start;
        n->right = 0;
        n->count = count;
        return idx;
    }
    int axis = 0;
    double ext0 = chi[0] - clo[0], ext1 = chi[1] - clo[1], ext2 = chi[2] - clo[2];
    if (ext1 > ext0) { axis = 1; ext0 = ext1; }
    if (ext2 > ext0) { axis = 2; ext0 = ext2; }
    if (!(ext0 > 1e-12)) {
        n->left = start;
        n->right = 0;
        n->count = count;
        return idx;
    }
    double mid = 0.5 * (clo[axis] + chi[axis]);
    int l = start, r = start + count - 1;
    while (l <= r) {
        if (bvh->tris[bvh->order[l]].cen[axis] < mid) {
            ++l;
        } else {
            int tmp = bvh->order[l];
            bvh->order[l] = bvh->order[r];
            bvh->order[r] = tmp;
            --r;
        }
    }
    int left_count = l - start;
    if (left_count <= 0 || left_count >= count) left_count = count / 2;
    n->count = 0;
    n->left = bvh_build_node(bvh, start, left_count, depth + 1);
    n->right = bvh_build_node(bvh, start + left_count, count - left_count, depth + 1);
    return idx;
}

static void bvh_free(MeshBvh *bvh) {
    free(bvh->tris);
    free(bvh->order);
    free(bvh->nodes);
    memset(bvh, 0, sizeof *bvh);
}

static bool bvh_init(MeshBvh *bvh, const double *verts, int n_verts, const int32_t *faces, int n_faces) {
    memset(bvh, 0, sizeof *bvh);
    bvh->lo[0] = bvh->lo[1] = bvh->lo[2] = HUGE_VAL;
    bvh->hi[0] = bvh->hi[1] = bvh->hi[2] = -HUGE_VAL;
    if (n_verts < 0 || n_faces < 0) return false;
    bvh->n_tris = n_faces;
    if (n_faces == 0) return true;
    if (!verts || !faces || n_verts == 0) return false;
    bvh->tris = (TriData *)malloc((size_t)n_faces * sizeof(TriData));
    bvh->order = (int *)malloc((size_t)n_faces * sizeof(int));
    bvh->nodes = (BvhNode *)malloc((size_t)2 * (size_t)n_faces * sizeof(BvhNode));
    if (!bvh->tris || !bvh->order || !bvh->nodes) {
        bvh_free(bvh);
        return false;
    }
    if (!tri_bounds(verts, n_verts, faces, n_faces, bvh->tris, bvh->lo, bvh->hi)) {
        bvh_free(bvh);
        return false;
    }
    for (int i = 0; i < n_faces; ++i) bvh->order[i] = i;
    bvh_build_node(bvh, 0, n_faces, 0);
    return true;
}

static inline double aabb_dist2(const double p[3], const double lo[3], const double hi[3]) {
    double d2 = 0.0;
    for (int k = 0; k < 3; ++k) {
        double v = p[k];
        if (v < lo[k]) {
            double d = lo[k] - v;
            d2 += d * d;
        } else if (v > hi[k]) {
            double d = v - hi[k];
            d2 += d * d;
        }
    }
    return d2;
}

static inline double seg_closest(const double p[3], const double a[3], const double b[3], double *out_t) {
    double ab0 = b[0] - a[0], ab1 = b[1] - a[1], ab2 = b[2] - a[2];
    double ap0 = p[0] - a[0], ap1 = p[1] - a[1], ap2 = p[2] - a[2];
    double len2 = ab0 * ab0 + ab1 * ab1 + ab2 * ab2;
    double t = len2 > 0.0 ? (ap0 * ab0 + ap1 * ab1 + ap2 * ab2) / len2 : 0.0;
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    *out_t = t;
    double q0 = a[0] + t * ab0 - p[0];
    double q1 = a[1] + t * ab1 - p[1];
    double q2 = a[2] + t * ab2 - p[2];
    return q0 * q0 + q1 * q1 + q2 * q2;
}

/* Ericson's closest point on triangle abc to p; tests all three vertices before edges and falls back to exact
   segment projection on degenerate (zero-area or collinear) triangles so NaN/inf cannot occur. */
static inline double closest_on_tri(const double p[3], const TriData *t, double bary[3]) {
    const double *a = t->a, *b = t->b, *c = t->c;
    double ab0 = b[0] - a[0], ab1 = b[1] - a[1], ab2 = b[2] - a[2];
    double ac0 = c[0] - a[0], ac1 = c[1] - a[1], ac2 = c[2] - a[2];
    double ap0 = p[0] - a[0], ap1 = p[1] - a[1], ap2 = p[2] - a[2];
    double d1 = ab0 * ap0 + ab1 * ap1 + ab2 * ap2;
    double d2 = ac0 * ap0 + ac1 * ap1 + ac2 * ap2;
    double bp0 = p[0] - b[0], bp1 = p[1] - b[1], bp2 = p[2] - b[2];
    double d3 = ab0 * bp0 + ab1 * bp1 + ab2 * bp2;
    double d4 = ac0 * bp0 + ac1 * bp1 + ac2 * bp2;
    double cp0 = p[0] - c[0], cp1 = p[1] - c[1], cp2 = p[2] - c[2];
    double d5 = ab0 * cp0 + ab1 * cp1 + ab2 * cp2;
    double d6 = ac0 * cp0 + ac1 * cp1 + ac2 * cp2;
    double u, v, w;
    if (d1 <= 0.0 && d2 <= 0.0) {
        u = 1.0; v = 0.0; w = 0.0;
    } else if (d3 >= 0.0 && d4 <= d3) {
        u = 0.0; v = 1.0; w = 0.0;
    } else if (d6 >= 0.0 && d5 <= d6) {
        u = 0.0; v = 0.0; w = 1.0;
    } else {
        double vc = d1 * d4 - d3 * d2;
        double vb = d5 * d2 - d1 * d6;
        double va = d3 * d6 - d5 * d4;
        if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0 && (d1 - d3) > 0.0) {
            double s = d1 / (d1 - d3);
            u = 1.0 - s; v = s; w = 0.0;
        } else if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0 && (d2 - d6) > 0.0) {
            double s = d2 / (d2 - d6);
            u = 1.0 - s; v = 0.0; w = s;
        } else if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0 && ((d4 - d3) + (d5 - d6)) > 0.0) {
            double s = (d4 - d3) / ((d4 - d3) + (d5 - d6));
            u = 0.0; v = 1.0 - s; w = s;
        } else if ((va + vb + vc) > 0.0) {
            double denom = 1.0 / (va + vb + vc);
            v = vb * denom;
            w = vc * denom;
            u = 1.0 - v - w;
        } else {
            double s_ab, s_ac, s_bc;
            double d_ab = seg_closest(p, a, b, &s_ab);
            double d_ac = seg_closest(p, a, c, &s_ac);
            double d_bc = seg_closest(p, b, c, &s_bc);
            if (d_ab <= d_ac && d_ab <= d_bc) {
                bary[0] = 1.0 - s_ab; bary[1] = s_ab; bary[2] = 0.0;
                return d_ab;
            } else if (d_ac <= d_bc) {
                bary[0] = 1.0 - s_ac; bary[1] = 0.0; bary[2] = s_ac;
                return d_ac;
            } else {
                bary[0] = 0.0; bary[1] = 1.0 - s_bc; bary[2] = s_bc;
                return d_bc;
            }
        }
    }
    double q0 = u * a[0] + v * b[0] + w * c[0] - p[0];
    double q1 = u * a[1] + v * b[1] + w * c[1] - p[1];
    double q2 = u * a[2] + v * b[2] + w * c[2] - p[2];
    bary[0] = u;
    bary[1] = v;
    bary[2] = w;
    return q0 * q0 + q1 * q1 + q2 * q2;
}

static void bvh_closest(const MeshBvh *bvh, const double p[3], int *out_face, double out_bary[3], double *out_dist) {
    if (bvh->n_tris <= 0) {
        *out_face = 0;
        out_bary[0] = out_bary[1] = out_bary[2] = 0.0;
        *out_dist = HUGE_VAL;
        return;
    }
    int stack[64];
    int top = 0;
    stack[top++] = 0;
    double best_d2 = HUGE_VAL;
    int best_face = 0;
    double best_bary[3] = {1.0, 0.0, 0.0};
    while (top > 0) {
        const BvhNode *n = &bvh->nodes[stack[--top]];
        if (aabb_dist2(p, n->lo, n->hi) >= best_d2) continue;
        if (n->count > 0) {
            for (int i = 0; i < n->count; ++i) {
                int fidx = bvh->order[n->left + i];
                const TriData *t = &bvh->tris[fidx];
                if (aabb_dist2(p, t->lo, t->hi) >= best_d2) continue;
                double bary[3];
                double d2 = closest_on_tri(p, t, bary);
                if (d2 < best_d2) {
                    best_d2 = d2;
                    best_face = fidx;
                    best_bary[0] = bary[0];
                    best_bary[1] = bary[1];
                    best_bary[2] = bary[2];
                }
            }
        } else {
            double dl = aabb_dist2(p, bvh->nodes[n->left].lo, bvh->nodes[n->left].hi);
            double dr = aabb_dist2(p, bvh->nodes[n->right].lo, bvh->nodes[n->right].hi);
            if (dl < dr) {
                if (dr < best_d2) stack[top++] = n->right;
                if (dl < best_d2) stack[top++] = n->left;
            } else {
                if (dl < best_d2) stack[top++] = n->left;
                if (dr < best_d2) stack[top++] = n->right;
            }
        }
    }
    *out_face = best_face;
    out_bary[0] = best_bary[0];
    out_bary[1] = best_bary[1];
    out_bary[2] = best_bary[2];
    *out_dist = sqrt(best_d2);
}

static double winding_one(const double p[3], const TriData *tris, int n_tris) {
    const double px = p[0], py = p[1], pz = p[2];
    double sum = 0.0;
    for (int i = 0; i < n_tris; ++i) {
        const TriData *t = &tris[i];
        double ax = t->a[0] - px, ay = t->a[1] - py, az = t->a[2] - pz;
        double bx = t->b[0] - px, by = t->b[1] - py, bz = t->b[2] - pz;
        double cx = t->c[0] - px, cy = t->c[1] - py, cz = t->c[2] - pz;
        double la = sqrt(ax * ax + ay * ay + az * az);
        double lb = sqrt(bx * bx + by * by + bz * bz);
        double lc = sqrt(cx * cx + cy * cy + cz * cz);
        double bcx = by * cz - bz * cy;
        double bcy = bz * cx - bx * cz;
        double bcz = bx * cy - by * cx;
        double det = ax * bcx + ay * bcy + az * bcz;
        double ab = ax * bx + ay * by + az * bz;
        double bc = bx * cx + by * cy + bz * cz;
        double ca = cx * ax + cy * ay + cz * az;
        double den = la * lb * lc + ab * lc + bc * la + ca * lb;
        sum += atan2(det, den);
    }
    return sum / (2.0 * M_PI);
}

GH_API bool gh_winding(const double *points, int n_points, const double *triangles, int n_tris, double *out) {
    if (n_points < 0 || n_tris < 0) return false;
    if (n_points == 0) return true;
    if (!points || !out || (n_tris > 0 && !triangles)) return false;
    for (int i = 0; i < n_points; ++i) {
        const double px = points[(size_t)3 * (size_t)i + 0];
        const double py = points[(size_t)3 * (size_t)i + 1];
        const double pz = points[(size_t)3 * (size_t)i + 2];
        double sum = 0.0;
        for (int f = 0; f < n_tris; ++f) {
            const double *t = triangles + (size_t)9 * (size_t)f;
            double ax = t[0] - px, ay = t[1] - py, az = t[2] - pz;
            double bx = t[3] - px, by = t[4] - py, bz = t[5] - pz;
            double cx = t[6] - px, cy = t[7] - py, cz = t[8] - pz;
            double la = sqrt(ax * ax + ay * ay + az * az);
            double lb = sqrt(bx * bx + by * by + bz * bz);
            double lc = sqrt(cx * cx + cy * cy + cz * cz);
            double bcx = by * cz - bz * cy;
            double bcy = bz * cx - bx * cz;
            double bcz = bx * cy - by * cx;
            double det = ax * bcx + ay * bcy + az * bcz;
            double ab = ax * bx + ay * by + az * bz;
            double bc = bx * cx + by * cy + bz * cz;
            double ca = cx * ax + cy * ay + cz * az;
            double den = la * lb * lc + ab * lc + bc * la + ca * lb;
            sum += atan2(det, den);
        }
        out[i] = sum / (2.0 * M_PI);
    }
    return true;
}

GH_API bool gh_closest_surface(const double *points, int n_points, const double *vertices, int n_verts,
                               const int32_t *faces, int n_faces, int32_t *out_face, double *out_bary,
                               double *out_dist) {
    if (n_points < 0 || n_verts < 0 || n_faces < 0) return false;
    if (n_points == 0) return true;
    if (!points || !out_face || !out_bary || !out_dist) return false;
    MeshBvh bvh;
    if (!bvh_init(&bvh, vertices, n_verts, faces, n_faces)) return false;
    for (int i = 0; i < n_points; ++i) {
        int face;
        double bary[3], dist;
        bvh_closest(&bvh, points + (size_t)3 * (size_t)i, &face, bary, &dist);
        out_face[i] = (int32_t)face;
        out_bary[(size_t)3 * (size_t)i + 0] = bary[0];
        out_bary[(size_t)3 * (size_t)i + 1] = bary[1];
        out_bary[(size_t)3 * (size_t)i + 2] = bary[2];
        out_dist[i] = dist;
    }
    bvh_free(&bvh);
    return true;
}

/* Exact G4 reach_violation for one frame: matches body.py reach_violation on all positive violations (max(v, 0)),
   returning 0.0 on pruned passing points. When closed is true the mesh is a proven closed body, so points outside
   its AABB have winding == 0 identically. */
GH_API bool gh_reach_violation(const double *points, int n_points, const double *vertices, int n_verts,
                               const int32_t *faces, int n_faces, const double *r, double thickness,
                               const uint8_t *rim_faces, bool closed, double *out) {
    if (n_points < 0 || n_verts < 0 || n_faces < 0) return false;
    if (n_points == 0) return true;
    if (!points || !r || !out) return false;
    if (n_faces == 0) {
        for (int i = 0; i < n_points; ++i) out[i] = 0.0;
        return true;
    }
    MeshBvh bvh;
    if (!bvh_init(&bvh, vertices, n_verts, faces, n_faces)) return false;
    for (int i = 0; i < n_points; ++i) {
        const double *p = points + (size_t)3 * (size_t)i;
        const double ri = r[i];
        const bool pin = (ri == 0.0);
        const bool outside_aabb = closed && (p[0] < bvh.lo[0] || p[0] > bvh.hi[0] || p[1] < bvh.lo[1] ||
                                             p[1] > bvh.hi[1] || p[2] < bvh.lo[2] || p[2] > bvh.hi[2]);
        /* A free vertex with r >= thickness outside a closed body cannot fail G4 (sd >= 0 => violation <= 0). */
        if (outside_aabb && !pin && ri >= thickness) {
            out[i] = 0.0;
            continue;
        }
        int face;
        double bary[3], dist;
        bvh_closest(&bvh, p, &face, bary, &dist);
        if (!pin && ri >= thickness && dist <= ri - thickness) {
            out[i] = 0.0;
            continue;
        }
        bool inside = false;
        if (!outside_aabb) inside = winding_one(p, bvh.tris, bvh.n_tris) > 0.5;
        double sd = inside ? -dist : dist;
        double v = pin ? -sd : -(sd - thickness) - ri;
        if (rim_faces && rim_faces[face]) v = 0.0;
        out[i] = v;
    }
    bvh_free(&bvh);
    return true;
}

/* Penetration depth inside a closed body mesh: returns max(0, -sd) when deeper than `threshold`, else 0.0.
   Points outside the body AABB or within `threshold` of the surface skip winding evaluation losslessly. */
GH_API bool gh_body_penetration(const double *points, int n_points, const double *vertices, int n_verts,
                                const int32_t *faces, int n_faces, double threshold, double *out) {
    if (n_points < 0 || n_verts < 0 || n_faces < 0) return false;
    if (n_points == 0) return true;
    if (!points || !out) return false;
    if (n_faces == 0) {
        for (int i = 0; i < n_points; ++i) out[i] = 0.0;
        return true;
    }
    MeshBvh bvh;
    if (!bvh_init(&bvh, vertices, n_verts, faces, n_faces)) return false;
    for (int i = 0; i < n_points; ++i) {
        const double *p = points + (size_t)3 * (size_t)i;
        if (p[0] < bvh.lo[0] || p[0] > bvh.hi[0] || p[1] < bvh.lo[1] || p[1] > bvh.hi[1] ||
            p[2] < bvh.lo[2] || p[2] > bvh.hi[2]) {
            out[i] = 0.0;
            continue;
        }
        int face;
        double bary[3], dist;
        bvh_closest(&bvh, p, &face, bary, &dist);
        if (dist <= threshold) {
            out[i] = 0.0;
            continue;
        }
        out[i] = winding_one(p, bvh.tris, bvh.n_tris) > 0.5 ? dist : 0.0;
    }
    bvh_free(&bvh);
    return true;
}

static inline double profile_dist(double y, double x, double length, double ra, double rb) {
    double da = hypot(x, y) - ra;
    double db = hypot(x, y - length) - rb;
    double len2 = length * length;
    double dr = ra - rb;
    if (!(length > 0.0 && len2 > 1e-12 && dr * dr < len2)) return ra >= rb ? da : db;
    double side = sqrt(len2 - dr * dr > 0.0 ? len2 - dr * dr : 0.0);
    double s = (-x * dr + y * side) / length;
    if (s <= 0.0) return da;
    if (s >= side) return db;
    return (x * side + y * dr) / length - ra;
}

static bool sample_fails(const double *y, const double *x, const double *m, int n, double a0, double l0, double ra,
                         double rb) {
    for (int i = 0; i < n; ++i) {
        if (profile_dist(y[i] - a0, x[i], l0, ra, rb) + m[i] < 0.0) return true;
    }
    return false;
}

/* Exact C equivalent of colliders.py _give_way search over CUTS x CUTS x STEPS bisection. */
GH_API bool gh_give_way(const double *y_near, const double *x_near, const double *m_near, int n_near,
                        const double *y_skin, const double *x_skin, const double *area_skin, int n_skin,
                        double length, double cone_ra, double cone_rb, const double *cuts, int n_cuts, int steps,
                        double out_params[4]) {
    if (n_near < 0 || n_skin < 0 || n_cuts <= 0 || steps < 0 || !cuts || !out_params) return false;
    if (n_near > 0 && (!y_near || !x_near || !m_near)) return false;
    if (n_skin > 0 && (!y_skin || !x_skin || !area_skin)) return false;
    bool found = false;
    double best_out = HUGE_VAL, best_cut = HUGE_VAL, best_neg_vol = HUGE_VAL;
    double best_ca = 0.0, best_cb = 0.0, best_ra = 0.0, best_rb = 0.0;
    const double dr_cone = cone_rb - cone_ra;
    for (int ia = 0; ia < n_cuts; ++ia) {
        double ca = cuts[ia];
        for (int ib = 0; ib < n_cuts; ++ib) {
            double cb = cuts[ib];
            double a0 = ca * length;
            double l0 = (1.0 - ca - cb) * length;
            double part_ra = cone_ra + ca * dr_cone;
            double part_rb = cone_rb - cb * dr_cone;
            if (sample_fails(y_near, x_near, m_near, n_near, a0, l0, 0.0, 0.0)) continue;
            for (int is = 0; is <= steps; ++is) {
                double ra = steps > 0 ? part_ra * ((double)is / (double)steps) : 0.0;
                if (sample_fails(y_near, x_near, m_near, n_near, a0, l0, ra, 0.0)) break;
                double lo = 0.0, hi = part_rb;
                if (sample_fails(y_near, x_near, m_near, n_near, a0, l0, ra, hi)) {
                    for (int it = 0; it < 30; ++it) {
                        double mid = 0.5 * (lo + hi);
                        if (!sample_fails(y_near, x_near, m_near, n_near, a0, l0, ra, mid))
                            lo = mid;
                        else
                            hi = mid;
                    }
                } else {
                    lo = hi;
                }
                double outside = 0.0;
                for (int s = 0; s < n_skin; ++s) {
                    double d = profile_dist(y_skin[s] - a0, x_skin[s], l0, ra, lo);
                    if (d > 0.0) outside += area_skin[s] * d;
                }
                double cut_sum = ca + cb;
                double neg_vol = -(ra * ra + ra * lo + lo * lo);
                if (!found || outside < best_out ||
                    (outside == best_out && (cut_sum < best_cut || (cut_sum == best_cut && neg_vol < best_neg_vol)))) {
                    found = true;
                    best_out = outside;
                    best_cut = cut_sum;
                    best_neg_vol = neg_vol;
                    best_ca = ca;
                    best_cb = cb;
                    best_ra = ra;
                    best_rb = lo;
                }
            }
        }
    }
    if (found) {
        out_params[0] = best_ca;
        out_params[1] = best_cb;
        out_params[2] = best_ra;
        out_params[3] = best_rb;
    }
    return found;
}
