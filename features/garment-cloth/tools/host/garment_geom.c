/* garment_geom: C11 double-precision geometry kernels for offline authoring, collider fitting, and verification
   (Van Oosterom-Strackee winding number, Ericson closest-point-on-triangle with a flat AABB BVH, closed-mesh reach and
   penetration queries, round-cone give-way, and Delaunay/Laplacian sheet quality improvement). */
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
    double best_cen_d2 = HUGE_VAL;
    int best_face = 0;
    double best_bary[3] = {1.0, 0.0, 0.0};
    while (top > 0) {
        const BvhNode *n = &bvh->nodes[stack[--top]];
        /* Relative tie margin ensures shared edges/vertices visit adjacent faces without swallowing closer triangles. */
        double tol = (best_d2 < HUGE_VAL) ? 1e-14 * best_d2 : 0.0;
        if (aabb_dist2(p, n->lo, n->hi) > best_d2 + tol) continue;
        if (n->count > 0) {
            for (int i = 0; i < n->count; ++i) {
                int fidx = bvh->order[n->left + i];
                const TriData *t = &bvh->tris[fidx];
                tol = (best_d2 < HUGE_VAL) ? 1e-14 * best_d2 : 0.0;
                if (aabb_dist2(p, t->lo, t->hi) > best_d2 + tol) continue;
                double bary[3];
                double d2 = closest_on_tri(p, t, bary);
                double dcx = t->cen[0] - p[0], dcy = t->cen[1] - p[1], dcz = t->cen[2] - p[2];
                double cen_d2 = dcx * dcx + dcy * dcy + dcz * dcz;
                bool better = false;
                if (d2 + tol < best_d2) {
                    better = true;
                } else if (fabs(d2 - best_d2) <= tol) {
                    if (cen_d2 < best_cen_d2 || (cen_d2 == best_cen_d2 && fidx < best_face)) better = true;
                }
                if (better) {
                    best_d2 = d2;
                    best_cen_d2 = cen_d2;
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
                if (dr <= best_d2 + tol) stack[top++] = n->right;
                if (dl <= best_d2 + tol) stack[top++] = n->left;
            } else {
                if (dl <= best_d2 + tol) stack[top++] = n->left;
                if (dr <= best_d2 + tol) stack[top++] = n->right;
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

static inline bool ray_hits_aabb_pos(const double p[3], const double inv_d[3], const double lo[3], const double hi[3]) {
    double tmin = 0.0;
    double tmax = HUGE_VAL;
    for (int k = 0; k < 3; ++k) {
        /* Pad slightly so rays grazing a box boundary still visit the triangle and trigger the exact fallback. */
        double t0 = (lo[k] - 1e-9 - p[k]) * inv_d[k];
        double t1 = (hi[k] + 1e-9 - p[k]) * inv_d[k];
        if (t0 > tmin) tmin = t0;
        if (t1 < tmax) tmax = t1;
    }
    return tmax >= tmin;
}

/* Oriented ray-crossing winding count on a proven closed, outward-facing mesh. Summing signed crossings (+1 exit,
   -1 entry) matches the exact integer generalized winding number even inside overlapping closed parts. Any grazing,
   near-parallel, or near-origin hit falls back to solid-angle winding_one. */
static bool bvh_point_inside_closed(const MeshBvh *bvh, const double p[3]) {
    if (bvh->n_tris <= 0) return false;
    if (!(p[0] >= bvh->lo[0] && p[0] <= bvh->hi[0] && p[1] >= bvh->lo[1] && p[1] <= bvh->hi[1] &&
          p[2] >= bvh->lo[2] && p[2] <= bvh->hi[2])) {
        return false;
    }
    /* Fixed unit direction with irrational positive components so axis-aligned edges are almost never grazed. */
    static const double d[3] = {0.5773426383970281, 0.6180258199660037, 0.5335911950504493};
    static const double inv_d[3] = {1.7320737010817185, 1.6180553775813485, 1.8740938840736830};
    int stack[64];
    int top = 0;
    stack[top++] = 0;
    int winding = 0;
    while (top > 0) {
        const BvhNode *n = &bvh->nodes[stack[--top]];
        if (!ray_hits_aabb_pos(p, inv_d, n->lo, n->hi)) continue;
        if (n->count > 0) {
            for (int i = 0; i < n->count; ++i) {
                const TriData *t = &bvh->tris[bvh->order[n->left + i]];
                if (!ray_hits_aabb_pos(p, inv_d, t->lo, t->hi)) continue;
                double e1x = t->b[0] - t->a[0], e1y = t->b[1] - t->a[1], e1z = t->b[2] - t->a[2];
                double e2x = t->c[0] - t->a[0], e2y = t->c[1] - t->a[1], e2z = t->c[2] - t->a[2];
                double hx = d[1] * e2z - d[2] * e2y;
                double hy = d[2] * e2x - d[0] * e2z;
                double hz = d[0] * e2y - d[1] * e2x;
                double det = e1x * hx + e1y * hy + e1z * hz;
                double nx = e1y * e2z - e1z * e2y;
                double ny = e1z * e2x - e1x * e2z;
                double nz = e1x * e2y - e1y * e2x;
                double nlen = sqrt(nx * nx + ny * ny + nz * nz);
                if (nlen <= 1e-18 || fabs(det) <= 1e-7 * nlen) {
                    return winding_one(p, bvh->tris, bvh->n_tris) > 0.5;
                }
                double inv_det = 1.0 / det;
                double sx = p[0] - t->a[0], sy = p[1] - t->a[1], sz = p[2] - t->a[2];
                double u = (sx * hx + sy * hy + sz * hz) * inv_det;
                const double eps = 1e-6;
                if (u < -eps || u > 1.0 + eps) continue;
                double qx = sy * e1z - sz * e1y;
                double qy = sz * e1x - sx * e1z;
                double qz = sx * e1y - sy * e1x;
                double v = (d[0] * qx + d[1] * qy + d[2] * qz) * inv_det;
                if (v < -eps || u + v > 1.0 + eps) continue;
                double ray_t = (e2x * qx + e2y * qy + e2z * qz) * inv_det;
                if (ray_t < -1e-7) continue;
                if (ray_t <= 1e-7 || u <= eps || v <= eps || u + v >= 1.0 - eps) {
                    return winding_one(p, bvh->tris, bvh->n_tris) > 0.5;
                }
                /* det = -dot(d, e1 x e2): det < 0 exits an outward surface (+1), det > 0 enters (-1). */
                winding += (det < 0.0) ? 1 : -1;
            }
        } else {
            stack[top++] = n->right;
            stack[top++] = n->left;
        }
    }
    return winding > 0;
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

/* Persistent BVH handle so repeated queries over one posed body build the tree once. */
GH_API MeshBvh *gh_bvh_create(const double *vertices, int n_verts, const int32_t *faces, int n_faces) {
    if (n_verts < 0 || n_faces <= 0 || !vertices || !faces) return NULL;
    MeshBvh *bvh = (MeshBvh *)calloc(1, sizeof *bvh);
    if (!bvh) return NULL;
    if (!bvh_init(bvh, vertices, n_verts, faces, n_faces)) {
        free(bvh);
        return NULL;
    }
    return bvh;
}

GH_API void gh_bvh_destroy(MeshBvh *bvh) {
    if (!bvh) return;
    bvh_free(bvh);
    free(bvh);
}

GH_API bool gh_bvh_closest_surface(const MeshBvh *bvh, const double *points, int n_points, int32_t *out_face,
                                   double *out_bary, double *out_dist) {
    if (!bvh || n_points < 0) return false;
    if (n_points == 0) return true;
    if (!points || !out_face || !out_bary || !out_dist) return false;
    for (int i = 0; i < n_points; ++i) {
        int face;
        double bary[3], dist;
        bvh_closest(bvh, points + (size_t)3 * (size_t)i, &face, bary, &dist);
        out_face[i] = (int32_t)face;
        out_bary[(size_t)3 * (size_t)i + 0] = bary[0];
        out_bary[(size_t)3 * (size_t)i + 1] = bary[1];
        out_bary[(size_t)3 * (size_t)i + 2] = bary[2];
        out_dist[i] = dist;
    }
    return true;
}

GH_API bool gh_bvh_reach_violation(const MeshBvh *bvh, const double *points, int n_points, const double *r,
                                   double thickness, double *out) {
    if (!bvh || n_points < 0) return false;
    if (n_points == 0) return true;
    if (!points || !r || !out) return false;
    for (int i = 0; i < n_points; ++i) {
        const double *p = points + (size_t)3 * (size_t)i;
        const double ri = r[i];
        const bool pin = (ri == 0.0);
        const bool outside_aabb = (p[0] < bvh->lo[0] || p[0] > bvh->hi[0] || p[1] < bvh->lo[1] ||
                                   p[1] > bvh->hi[1] || p[2] < bvh->lo[2] || p[2] > bvh->hi[2]);
        if (outside_aabb && !pin && ri >= thickness) {
            out[i] = 0.0;
            continue;
        }
        int face;
        double bary[3], dist;
        bvh_closest(bvh, p, &face, bary, &dist);
        if (!pin && ri >= thickness && dist <= ri - thickness) {
            out[i] = 0.0;
            continue;
        }
        bool inside = !outside_aabb && bvh_point_inside_closed(bvh, p);
        double sd = inside ? -dist : dist;
        out[i] = pin ? -sd : -(sd - thickness) - ri;
    }
    return true;
}

GH_API bool gh_bvh_body_penetration(const MeshBvh *bvh, const double *points, int n_points, double threshold,
                                    double *out) {
    if (!bvh || n_points < 0) return false;
    if (n_points == 0) return true;
    if (!points || !out) return false;
    for (int i = 0; i < n_points; ++i) {
        const double *p = points + (size_t)3 * (size_t)i;
        if (p[0] < bvh->lo[0] || p[0] > bvh->hi[0] || p[1] < bvh->lo[1] || p[1] > bvh->hi[1] ||
            p[2] < bvh->lo[2] || p[2] > bvh->hi[2]) {
            out[i] = 0.0;
            continue;
        }
        int face;
        double bary[3], dist;
        bvh_closest(bvh, p, &face, bary, &dist);
        if (dist <= threshold) {
            out[i] = 0.0;
            continue;
        }
        out[i] = bvh_point_inside_closed(bvh, p) ? dist : 0.0;
    }
    return true;
}

GH_API bool gh_bvh_inside_closed(const MeshBvh *bvh, const double *points, int n_points, uint8_t *out) {
    if (!bvh || n_points < 0) return false;
    if (n_points == 0) return true;
    if (!points || !out) return false;
    for (int i = 0; i < n_points; ++i) {
        out[i] = bvh_point_inside_closed(bvh, points + (size_t)3 * (size_t)i) ? 1u : 0u;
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
    bool ok = gh_bvh_closest_surface(&bvh, points, n_points, out_face, out_bary, out_dist);
    bvh_free(&bvh);
    return ok;
}

/* Reach violation against a closed body mesh: positive when a pin is inside the body or a free vertex's reference
   lies deeper than r - thickness. */
GH_API bool gh_reach_violation(const double *points, int n_points, const double *vertices, int n_verts,
                               const int32_t *faces, int n_faces, const double *r, double thickness, double *out) {
    if (n_points < 0 || n_verts < 0 || n_faces < 0) return false;
    if (n_points == 0) return true;
    if (!points || !r || !out) return false;
    if (n_faces == 0) {
        for (int i = 0; i < n_points; ++i) out[i] = 0.0;
        return true;
    }
    MeshBvh bvh;
    if (!bvh_init(&bvh, vertices, n_verts, faces, n_faces)) return false;
    bool ok = gh_bvh_reach_violation(&bvh, points, n_points, r, thickness, out);
    bvh_free(&bvh);
    return ok;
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
    bool ok = gh_bvh_body_penetration(&bvh, points, n_points, threshold, out);
    bvh_free(&bvh);
    return ok;
}

/* Exact inside-mesh mask for a proven closed, outward-facing mesh (1 inside, 0 outside). */
GH_API bool gh_inside_closed(const double *points, int n_points, const double *vertices, int n_verts,
                             const int32_t *faces, int n_faces, uint8_t *out) {
    if (n_points < 0 || n_verts < 0 || n_faces < 0) return false;
    if (n_points == 0) return true;
    if (!points || !out) return false;
    if (n_faces == 0) {
        memset(out, 0, (size_t)n_points);
        return true;
    }
    MeshBvh bvh;
    if (!bvh_init(&bvh, vertices, n_verts, faces, n_faces)) return false;
    bool ok = gh_bvh_inside_closed(&bvh, points, n_points, out);
    bvh_free(&bvh);
    return ok;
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

typedef struct {
    const double *pts;
    int *order;
    BvhNode *nodes;
    int n_pts;
    int n_nodes;
} PointBvh;

static int pbvh_build_node(PointBvh *pb, int start, int count, int depth) {
    int idx = pb->n_nodes++;
    BvhNode *n = &pb->nodes[idx];
    double lo[3] = {HUGE_VAL, HUGE_VAL, HUGE_VAL};
    double hi[3] = {-HUGE_VAL, -HUGE_VAL, -HUGE_VAL};
    for (int i = 0; i < count; ++i) {
        const double *p = pb->pts + (size_t)3 * (size_t)pb->order[start + i];
        for (int k = 0; k < 3; ++k) {
            if (p[k] < lo[k]) lo[k] = p[k];
            if (p[k] > hi[k]) hi[k] = p[k];
        }
    }
    memcpy(n->lo, lo, sizeof lo);
    memcpy(n->hi, hi, sizeof hi);
    if (count <= 8 || depth >= 28) {
        n->left = start;
        n->right = 0;
        n->count = count;
        return idx;
    }
    int axis = 0;
    double ext0 = hi[0] - lo[0], ext1 = hi[1] - lo[1], ext2 = hi[2] - lo[2];
    if (ext1 > ext0) { axis = 1; ext0 = ext1; }
    if (ext2 > ext0) { axis = 2; ext0 = ext2; }
    if (!(ext0 > 1e-12)) {
        n->left = start;
        n->right = 0;
        n->count = count;
        return idx;
    }
    double mid = 0.5 * (lo[axis] + hi[axis]);
    int l = start, r = start + count - 1;
    while (l <= r) {
        if (pb->pts[(size_t)3 * (size_t)pb->order[l] + (size_t)axis] < mid) {
            ++l;
        } else {
            int tmp = pb->order[l];
            pb->order[l] = pb->order[r];
            pb->order[r] = tmp;
            --r;
        }
    }
    int left_count = l - start;
    if (left_count <= 0 || left_count >= count) left_count = count / 2;
    n->count = 0;
    n->left = pbvh_build_node(pb, start, left_count, depth + 1);
    n->right = pbvh_build_node(pb, start + left_count, count - left_count, depth + 1);
    return idx;
}

static void pbvh_free(PointBvh *pb) {
    free(pb->order);
    free(pb->nodes);
    memset(pb, 0, sizeof *pb);
}

static bool pbvh_init(PointBvh *pb, const double *pts, int n_pts) {
    memset(pb, 0, sizeof *pb);
    pb->pts = pts;
    pb->n_pts = n_pts;
    if (n_pts <= 0) return true;
    pb->order = (int *)malloc((size_t)n_pts * sizeof(int));
    pb->nodes = (BvhNode *)malloc((size_t)2 * (size_t)n_pts * sizeof(BvhNode));
    if (!pb->order || !pb->nodes) {
        pbvh_free(pb);
        return false;
    }
    for (int i = 0; i < n_pts; ++i) pb->order[i] = i;
    pbvh_build_node(pb, 0, n_pts, 0);
    return true;
}

static int pbvh_nearest(const PointBvh *pb, const double q[3]) {
    int stack[64];
    int top = 0;
    stack[top++] = 0;
    double best_d2 = HUGE_VAL;
    int best_idx = 0;
    while (top > 0) {
        const BvhNode *n = &pb->nodes[stack[--top]];
        if (aabb_dist2(q, n->lo, n->hi) > best_d2) continue;
        if (n->count > 0) {
            for (int i = 0; i < n->count; ++i) {
                int idx = pb->order[n->left + i];
                const double *p = pb->pts + (size_t)3 * (size_t)idx;
                double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
                double d2 = dx * dx + dy * dy + dz * dz;
                if (d2 < best_d2 || (d2 == best_d2 && idx < best_idx)) {
                    best_d2 = d2;
                    best_idx = idx;
                }
            }
        } else {
            double dl = aabb_dist2(q, pb->nodes[n->left].lo, pb->nodes[n->left].hi);
            double dr = aabb_dist2(q, pb->nodes[n->right].lo, pb->nodes[n->right].hi);
            if (dl < dr) {
                if (dr <= best_d2) stack[top++] = n->right;
                if (dl <= best_d2) stack[top++] = n->left;
            } else {
                if (dl <= best_d2) stack[top++] = n->left;
                if (dr <= best_d2) stack[top++] = n->right;
            }
        }
    }
    return best_idx;
}

static inline double tri_min_angle_deg(const double *p0, const double *p1, const double *p2) {
    double e0x = p1[0] - p0[0], e0y = p1[1] - p0[1], e0z = p1[2] - p0[2];
    double e1x = p2[0] - p1[0], e1y = p2[1] - p1[1], e1z = p2[2] - p1[2];
    double e2x = p0[0] - p2[0], e2y = p0[1] - p2[1], e2z = p0[2] - p2[2];
    double l0 = sqrt(e0x * e0x + e0y * e0y + e0z * e0z);
    double l1 = sqrt(e1x * e1x + e1y * e1y + e1z * e1z);
    double l2 = sqrt(e2x * e2x + e2y * e2y + e2z * e2z);
    if (l0 < 1e-12 || l1 < 1e-12 || l2 < 1e-12) return 0.0;
    double c0 = -(e0x * e2x + e0y * e2y + e0z * e2z) / (l0 * l2);
    double c1 = -(e0x * e1x + e0y * e1y + e0z * e1z) / (l0 * l1);
    double c2 = -(e1x * e2x + e1y * e2y + e1z * e2z) / (l1 * l2);
    if (c0 < -1.0) c0 = -1.0; else if (c0 > 1.0) c0 = 1.0;
    if (c1 < -1.0) c1 = -1.0; else if (c1 > 1.0) c1 = 1.0;
    if (c2 < -1.0) c2 = -1.0; else if (c2 > 1.0) c2 = 1.0;
    double a0 = acos(c0), a1 = acos(c1), a2 = acos(c2);
    double mn = a0 < a1 ? a0 : a1;
    if (a2 < mn) mn = a2;
    return mn * (180.0 / M_PI);
}

static inline uint64_t pack_edge(int32_t u, int32_t v) {
    uint32_t lo = (uint32_t)(u < v ? u : v);
    uint32_t hi = (uint32_t)(u < v ? v : u);
    return ((uint64_t)lo << 32) | (uint64_t)hi;
}

static inline size_t hash_u64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return (size_t)k;
}

typedef struct {
    int32_t tri, a, b, opp;
} EdgeSide;

typedef struct {
    uint64_t key;
    int count;
    EdgeSide s[2];
} EdgeEntry;

static const uint64_t EDGE_EMPTY = UINT64_MAX;
static const uint64_t EDGE_TOMB = UINT64_MAX - 1;

static bool eset_has(const uint64_t *tbl, size_t mask, uint64_t key) {
    size_t idx = hash_u64(key) & mask;
    for (;;) {
        uint64_t k = tbl[idx];
        if (k == key) return true;
        if (k == EDGE_EMPTY) return false;
        idx = (idx + 1) & mask;
    }
}

static void eset_add(uint64_t *tbl, size_t mask, uint64_t key) {
    size_t idx = hash_u64(key) & mask;
    size_t first_tomb = SIZE_MAX;
    for (;;) {
        uint64_t k = tbl[idx];
        if (k == key) return;
        if (k == EDGE_EMPTY) {
            tbl[first_tomb != SIZE_MAX ? first_tomb : idx] = key;
            return;
        }
        if (k == EDGE_TOMB && first_tomb == SIZE_MAX) first_tomb = idx;
        idx = (idx + 1) & mask;
    }
}

static void eset_del(uint64_t *tbl, size_t mask, uint64_t key) {
    size_t idx = hash_u64(key) & mask;
    for (;;) {
        uint64_t k = tbl[idx];
        if (k == key) {
            tbl[idx] = EDGE_TOMB;
            return;
        }
        if (k == EDGE_EMPTY) return;
        idx = (idx + 1) & mask;
    }
}

/* Delaunay edge flips and tangential Laplacian smoothing for sim-sheet triangle quality. */
GH_API bool gh_improve_mesh_quality(double *pts, int n_verts, int32_t *tris, int n_tris, const double *src_pts,
                                    int n_src, int iterations, double min_crease_cos) {
    if (n_verts < 0 || n_tris < 0 || n_src < 0 || iterations < 0) return false;
    if (n_tris < 2 || iterations == 0) return true;
    if (!pts || !tris || (n_src > 0 && !src_pts)) return false;
    size_t n_indices = (size_t)3 * (size_t)n_tris;
    for (size_t i = 0; i < n_indices; ++i) {
        if (tris[i] < 0 || tris[i] >= n_verts) return false;
    }

    PointBvh pbvh;
    bool use_src = (src_pts != NULL && n_src >= 3);
    if (use_src && !pbvh_init(&pbvh, src_pts, n_src)) return false;

    size_t cap = 16;
    size_t need = (size_t)n_tris * 8u;
    while (cap < need) cap <<= 1;
    size_t mask = cap - 1;

    EdgeEntry *emap = (EdgeEntry *)malloc(cap * sizeof(EdgeEntry));
    size_t *eorder = (size_t *)malloc((size_t)3 * (size_t)n_tris * sizeof(size_t));
    uint64_t *eset = (uint64_t *)malloc(cap * sizeof(uint64_t));
    uint8_t *flipped = (uint8_t *)malloc((size_t)n_tris);
    int *inc_head = (int *)malloc(((size_t)n_verts + 1u) * sizeof(int));
    int *inc_cur = (int *)malloc((size_t)n_verts * sizeof(int));
    int32_t *inc_y = (int32_t *)malloc((size_t)3 * (size_t)n_tris * sizeof(int32_t));
    int32_t *inc_z = (int32_t *)malloc((size_t)3 * (size_t)n_tris * sizeof(int32_t));
    double *v_norm = (double *)malloc((size_t)3 * (size_t)n_verts * sizeof(double));
    int *b_deg = (int *)malloc((size_t)n_verts * sizeof(int));
    int32_t *b_nb0 = (int32_t *)malloc((size_t)n_verts * sizeof(int32_t));
    int32_t *b_nb1 = (int32_t *)malloc((size_t)n_verts * sizeof(int32_t));
    int *seen = (int *)malloc((size_t)n_verts * sizeof(int));
    int32_t *nb_buf = (int32_t *)malloc((size_t)n_verts * sizeof(int32_t));

    bool ok = (emap && eorder && eset && flipped && inc_head && inc_cur && inc_y && inc_z && v_norm && b_deg &&
               b_nb0 && b_nb1 && seen && nb_buf);
    if (!ok) {
        free(emap); free(eorder); free(eset); free(flipped); free(inc_head); free(inc_cur);
        free(inc_y); free(inc_z); free(v_norm); free(b_deg); free(b_nb0); free(b_nb1); free(seen); free(nb_buf);
        if (use_src) pbvh_free(&pbvh);
        return false;
    }

    for (int iter = 0; iter < iterations; ++iter) {
        /* 1. Quality-driven Delaunay edge flips on interior manifold edges in first-seen edge order. */
        for (size_t i = 0; i < cap; ++i) {
            emap[i].key = EDGE_EMPTY;
            eset[i] = EDGE_EMPTY;
        }
        size_t n_edges = 0;
        for (int ti = 0; ti < n_tris; ++ti) {
            int32_t ta = tris[(size_t)3 * (size_t)ti + 0];
            int32_t tb = tris[(size_t)3 * (size_t)ti + 1];
            int32_t tc = tris[(size_t)3 * (size_t)ti + 2];
            int32_t triples[3][3] = {{ta, tb, tc}, {tb, tc, ta}, {tc, ta, tb}};
            for (int k = 0; k < 3; ++k) {
                int32_t u = triples[k][0], v = triples[k][1], opp = triples[k][2];
                uint64_t key = pack_edge(u, v);
                size_t idx = hash_u64(key) & mask;
                for (;;) {
                    if (emap[idx].key == EDGE_EMPTY) {
                        emap[idx].key = key;
                        emap[idx].count = 1;
                        emap[idx].s[0].tri = ti;
                        emap[idx].s[0].a = u;
                        emap[idx].s[0].b = v;
                        emap[idx].s[0].opp = opp;
                        eorder[n_edges++] = idx;
                        eset_add(eset, mask, key);
                        break;
                    }
                    if (emap[idx].key == key) {
                        if (emap[idx].count < 2) {
                            emap[idx].s[1].tri = ti;
                            emap[idx].s[1].a = u;
                            emap[idx].s[1].b = v;
                            emap[idx].s[1].opp = opp;
                        }
                        emap[idx].count += 1;
                        break;
                    }
                    idx = (idx + 1) & mask;
                }
            }
        }

        memset(flipped, 0, (size_t)n_tris);
        for (size_t ei = 0; ei < n_edges; ++ei) {
            const EdgeEntry *e = &emap[eorder[ei]];
            if (e->count != 2) continue;
            int32_t t1 = e->s[0].tri, a1 = e->s[0].a, b1 = e->s[0].b, c = e->s[0].opp;
            int32_t t2 = e->s[1].tri, a2 = e->s[1].a, b2 = e->s[1].b, d = e->s[1].opp;
            if (flipped[t1] || flipped[t2] || c == d) continue;
            if (a1 != b2 || b1 != a2) continue;
            uint64_t new_key = pack_edge(c, d);
            if (eset_has(eset, mask, new_key)) continue;

            const double *pa1 = pts + (size_t)3 * (size_t)a1;
            const double *pb1 = pts + (size_t)3 * (size_t)b1;
            const double *pc = pts + (size_t)3 * (size_t)c;
            const double *pa2 = pts + (size_t)3 * (size_t)a2;
            const double *pb2 = pts + (size_t)3 * (size_t)b2;
            const double *pd = pts + (size_t)3 * (size_t)d;

            double e1x = pb1[0] - pa1[0], e1y = pb1[1] - pa1[1], e1z = pb1[2] - pa1[2];
            double f1x = pc[0] - pa1[0], f1y = pc[1] - pa1[1], f1z = pc[2] - pa1[2];
            double n1x = e1y * f1z - e1z * f1y, n1y = e1z * f1x - e1x * f1z, n1z = e1x * f1y - e1y * f1x;

            double e2x = pb2[0] - pa2[0], e2y = pb2[1] - pa2[1], e2z = pb2[2] - pa2[2];
            double f2x = pd[0] - pa2[0], f2y = pd[1] - pa2[1], f2z = pd[2] - pa2[2];
            double n2x = e2y * f2z - e2z * f2y, n2y = e2z * f2x - e2x * f2z, n2z = e2x * f2y - e2y * f2x;

            double l1 = sqrt(n1x * n1x + n1y * n1y + n1z * n1z);
            double l2 = sqrt(n2x * n2x + n2y * n2y + n2z * n2z);
            if (l1 < 1e-12 || l2 < 1e-12) continue;
            double u1x = n1x / l1, u1y = n1y / l1, u1z = n1z / l1;
            double u2x = n2x / l2, u2y = n2y / l2, u2z = n2z / l2;
            if (u1x * u2x + u1y * u2y + u1z * u2z < min_crease_cos) continue;

            double qa = tri_min_angle_deg(pa1, pb1, pc);
            double qb = tri_min_angle_deg(pa2, pb2, pd);
            double old_q = qa < qb ? qa : qb;

            double g1x = pd[0] - pa1[0], g1y = pd[1] - pa1[1], g1z = pd[2] - pa1[2];
            double nn1x = g1y * f1z - g1z * f1y, nn1y = g1z * f1x - g1x * f1z, nn1z = g1x * f1y - g1y * f1x;

            double g2x = pb1[0] - pd[0], g2y = pb1[1] - pd[1], g2z = pb1[2] - pd[2];
            double h2x = pc[0] - pd[0], h2y = pc[1] - pd[1], h2z = pc[2] - pd[2];
            double nn2x = g2y * h2z - g2z * h2y, nn2y = g2z * h2x - g2x * h2z, nn2z = g2x * h2y - g2y * h2x;

            double nl1 = sqrt(nn1x * nn1x + nn1y * nn1y + nn1z * nn1z);
            double nl2 = sqrt(nn2x * nn2x + nn2y * nn2y + nn2z * nn2z);
            if (nl1 < 1e-12 || nl2 < 1e-12) continue;

            double navgx = u1x + u2x, navgy = u1y + u2y, navgz = u1z + u2z;
            double navgl = sqrt(navgx * navgx + navgy * navgy + navgz * navgz);
            if (navgl < 1e-8) continue;
            navgx /= navgl; navgy /= navgl; navgz /= navgl;
            if ((nn1x * navgx + nn1y * navgy + nn1z * navgz) / nl1 < 0.35 ||
                (nn2x * navgx + nn2y * navgy + nn2z * navgz) / nl2 < 0.35) {
                continue;
            }
            double nqa = tri_min_angle_deg(pa1, pd, pc);
            double nqb = tri_min_angle_deg(pd, pb1, pc);
            double new_q = nqa < nqb ? nqa : nqb;
            if (new_q > old_q + 1.0) {
                tris[(size_t)3 * (size_t)t1 + 0] = a1;
                tris[(size_t)3 * (size_t)t1 + 1] = d;
                tris[(size_t)3 * (size_t)t1 + 2] = c;
                tris[(size_t)3 * (size_t)t2 + 0] = d;
                tris[(size_t)3 * (size_t)t2 + 1] = b1;
                tris[(size_t)3 * (size_t)t2 + 2] = c;
                eset_del(eset, mask, e->key);
                eset_add(eset, mask, new_key);
                flipped[t1] = 1;
                flipped[t2] = 1;
            }
        }

        /* 2. Tangential Laplacian smoothing on interior vertices and smooth boundary segments. */
        memset(inc_head, 0, ((size_t)n_verts + 1u) * sizeof(int));
        memset(v_norm, 0, (size_t)3 * (size_t)n_verts * sizeof(double));
        for (size_t i = 0; i < cap; ++i) emap[i].key = EDGE_EMPTY;
        n_edges = 0;

        for (int ti = 0; ti < n_tris; ++ti) {
            int32_t a = tris[(size_t)3 * (size_t)ti + 0];
            int32_t b = tris[(size_t)3 * (size_t)ti + 1];
            int32_t c = tris[(size_t)3 * (size_t)ti + 2];
            const double *pa = pts + (size_t)3 * (size_t)a;
            const double *pb = pts + (size_t)3 * (size_t)b;
            const double *pc = pts + (size_t)3 * (size_t)c;
            double abx = pb[0] - pa[0], aby = pb[1] - pa[1], abz = pb[2] - pa[2];
            double acx = pc[0] - pa[0], acy = pc[1] - pa[1], acz = pc[2] - pa[2];
            double fnx = aby * acz - abz * acy;
            double fny = abz * acx - abx * acz;
            double fnz = abx * acy - aby * acx;
            v_norm[(size_t)3 * (size_t)a + 0] += fnx;
            v_norm[(size_t)3 * (size_t)a + 1] += fny;
            v_norm[(size_t)3 * (size_t)a + 2] += fnz;
            v_norm[(size_t)3 * (size_t)b + 0] += fnx;
            v_norm[(size_t)3 * (size_t)b + 1] += fny;
            v_norm[(size_t)3 * (size_t)b + 2] += fnz;
            v_norm[(size_t)3 * (size_t)c + 0] += fnx;
            v_norm[(size_t)3 * (size_t)c + 1] += fny;
            v_norm[(size_t)3 * (size_t)c + 2] += fnz;
            inc_head[a + 1] += 1;
            inc_head[b + 1] += 1;
            inc_head[c + 1] += 1;

            int32_t pairs[3][2] = {{a, b}, {b, c}, {c, a}};
            for (int k = 0; k < 3; ++k) {
                uint64_t key = pack_edge(pairs[k][0], pairs[k][1]);
                size_t idx = hash_u64(key) & mask;
                for (;;) {
                    if (emap[idx].key == EDGE_EMPTY) {
                        emap[idx].key = key;
                        emap[idx].count = 1;
                        emap[idx].s[0].a = (int32_t)(key >> 32);
                        emap[idx].s[0].b = (int32_t)(key & 0xffffffffu);
                        eorder[n_edges++] = idx;
                        break;
                    }
                    if (emap[idx].key == key) {
                        emap[idx].count += 1;
                        break;
                    }
                    idx = (idx + 1) & mask;
                }
            }
        }

        for (int v = 0; v < n_verts; ++v) {
            inc_head[v + 1] += inc_head[v];
            inc_cur[v] = inc_head[v];
        }
        for (int ti = 0; ti < n_tris; ++ti) {
            int32_t a = tris[(size_t)3 * (size_t)ti + 0];
            int32_t b = tris[(size_t)3 * (size_t)ti + 1];
            int32_t c = tris[(size_t)3 * (size_t)ti + 2];
            int pos_a = inc_cur[a]++; inc_y[pos_a] = b; inc_z[pos_a] = c;
            int pos_b = inc_cur[b]++; inc_y[pos_b] = c; inc_z[pos_b] = a;
            int pos_c = inc_cur[c]++; inc_y[pos_c] = a; inc_z[pos_c] = b;
        }

        memset(b_deg, 0, (size_t)n_verts * sizeof(int));
        for (size_t ei = 0; ei < n_edges; ++ei) {
            const EdgeEntry *e = &emap[eorder[ei]];
            if (e->count != 1) continue;
            int32_t u = e->s[0].a, v = e->s[0].b;
            if (b_deg[u] == 0) b_nb0[u] = v;
            else if (b_deg[u] == 1) b_nb1[u] = v;
            b_deg[u] += 1;
            if (b_deg[v] == 0) b_nb0[v] = u;
            else if (b_deg[v] == 1) b_nb1[v] = u;
            b_deg[v] += 1;
        }

        for (int v = 0; v < n_verts; ++v) seen[v] = -1;
        for (int v = 0; v < n_verts; ++v) {
            int start = inc_head[v], end = inc_head[v + 1];
            if (start == end) continue;
            double *pv = pts + (size_t)3 * (size_t)v;
            double cand[3];
            if (b_deg[v] > 0) {
                if (b_deg[v] != 2) continue;
                const double *p0 = pts + (size_t)3 * (size_t)b_nb0[v];
                const double *p1 = pts + (size_t)3 * (size_t)b_nb1[v];
                double d1x = p0[0] - pv[0], d1y = p0[1] - pv[1], d1z = p0[2] - pv[2];
                double d2x = p1[0] - pv[0], d2y = p1[1] - pv[1], d2z = p1[2] - pv[2];
                double l1 = sqrt(d1x * d1x + d1y * d1y + d1z * d1z);
                double l2 = sqrt(d2x * d2x + d2y * d2y + d2z * d2z);
                if (l1 < 1e-8 || l2 < 1e-8 || (d1x * d2x + d1y * d2y + d1z * d2z) / (l1 * l2) > -0.92) continue;
                double cx = p1[0] - p0[0], cy = p1[1] - p0[1], cz = p1[2] - p0[2];
                double clen2 = cx * cx + cy * cy + cz * cz;
                if (clen2 < 1e-12) continue;
                double midx = 0.5 * (p0[0] + p1[0]), midy = 0.5 * (p0[1] + p1[1]), midz = 0.5 * (p0[2] + p1[2]);
                double tx = pv[0] + 0.35 * (midx - pv[0]);
                double ty = pv[1] + 0.35 * (midy - pv[1]);
                double tz = pv[2] + 0.35 * (midz - pv[2]);
                double tc = ((tx - p0[0]) * cx + (ty - p0[1]) * cy + (tz - p0[2]) * cz) / clen2;
                if (tc < 0.1) tc = 0.1; else if (tc > 0.9) tc = 0.9;
                cand[0] = p0[0] + tc * cx;
                cand[1] = p0[1] + tc * cy;
                cand[2] = p0[2] + tc * cz;
            } else {
                double vnx = v_norm[(size_t)3 * (size_t)v + 0];
                double vny = v_norm[(size_t)3 * (size_t)v + 1];
                double vnz = v_norm[(size_t)3 * (size_t)v + 2];
                double nlen = sqrt(vnx * vnx + vny * vny + vnz * vnz);
                if (nlen < 1e-12) continue;
                vnx /= nlen; vny /= nlen; vnz /= nlen;
                int n_nb = 0;
                for (int k = start; k < end; ++k) {
                    int32_t nb[2] = {inc_y[k], inc_z[k]};
                    for (int m = 0; m < 2; ++m) {
                        int32_t u = nb[m];
                        if (seen[u] != v) {
                            seen[u] = v;
                            /* Insertion-sort neighbors so summation matches Python set-of-ints ascending order. */
                            int pos = n_nb++;
                            while (pos > 0 && nb_buf[pos - 1] > u) {
                                nb_buf[pos] = nb_buf[pos - 1];
                                --pos;
                            }
                            nb_buf[pos] = u;
                        }
                    }
                }
                if (n_nb == 0) continue;
                double sx = 0.0, sy = 0.0, sz = 0.0;
                for (int k = 0; k < n_nb; ++k) {
                    const double *pu = pts + (size_t)3 * (size_t)nb_buf[k];
                    sx += pu[0]; sy += pu[1]; sz += pu[2];
                }
                double dispx = sx / (double)n_nb - pv[0];
                double dispy = sy / (double)n_nb - pv[1];
                double dispz = sz / (double)n_nb - pv[2];
                double dn = dispx * vnx + dispy * vny + dispz * vnz;
                cand[0] = pv[0] + 0.40 * (dispx - dn * vnx);
                cand[1] = pv[1] + 0.40 * (dispy - dn * vny);
                cand[2] = pv[2] + 0.40 * (dispz - dn * vnz);
                if (use_src) {
                    int nn = pbvh_nearest(&pbvh, cand);
                    const double *ps = src_pts + (size_t)3 * (size_t)nn;
                    double dsx = ps[0] - cand[0], dsy = ps[1] - cand[1], dsz = ps[2] - cand[2];
                    double dsn = dsx * vnx + dsy * vny + dsz * vnz;
                    cand[0] += dsn * vnx;
                    cand[1] += dsn * vny;
                    cand[2] += dsn * vnz;
                }
            }

            double old_min = 180.0;
            for (int k = start; k < end; ++k) {
                double a = tri_min_angle_deg(pv, pts + (size_t)3 * (size_t)inc_y[k], pts + (size_t)3 * (size_t)inc_z[k]);
                if (a < old_min) old_min = a;
            }
            bool move_ok = true;
            double new_min = 180.0;
            for (int k = start; k < end; ++k) {
                const double *py = pts + (size_t)3 * (size_t)inc_y[k];
                const double *pz = pts + (size_t)3 * (size_t)inc_z[k];
                double o1x = py[0] - pv[0], o1y = py[1] - pv[1], o1z = py[2] - pv[2];
                double o2x = pz[0] - pv[0], o2y = pz[1] - pv[1], o2z = pz[2] - pv[2];
                double ofx = o1y * o2z - o1z * o2y, ofy = o1z * o2x - o1x * o2z, ofz = o1x * o2y - o1y * o2x;

                double n1x = py[0] - cand[0], n1y = py[1] - cand[1], n1z = py[2] - cand[2];
                double n2x = pz[0] - cand[0], n2y = pz[1] - cand[1], n2z = pz[2] - cand[2];
                double nfx = n1y * n2z - n1z * n2y, nfy = n1z * n2x - n1x * n2z, nfz = n1x * n2y - n1y * n2x;

                double ol = sqrt(ofx * ofx + ofy * ofy + ofz * ofz);
                double nl = sqrt(nfx * nfx + nfy * nfy + nfz * nfz);
                if (nl < 1e-12 || (ol > 1e-12 && (ofx * nfx + ofy * nfy + ofz * nfz) < 0.5 * ol * nl)) {
                    move_ok = false;
                    break;
                }
                double a = tri_min_angle_deg(cand, py, pz);
                if (a < new_min) new_min = a;
            }
            if (move_ok && new_min > old_min + 0.1) {
                pv[0] = cand[0];
                pv[1] = cand[1];
                pv[2] = cand[2];
            }
        }
    }

    free(emap); free(eorder); free(eset); free(flipped); free(inc_head); free(inc_cur);
    free(inc_y); free(inc_z); free(v_norm); free(b_deg); free(b_nb0); free(b_nb1); free(seen); free(nb_buf);
    if (use_src) pbvh_free(&pbvh);
    return true;
}
