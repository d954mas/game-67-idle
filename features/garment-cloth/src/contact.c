#include "garment/contact.h"

#include "math/nt_math.h"

#include <math.h>
#include <string.h>

static void perp_unit(const float u[3], float out[3]) {
    vec3 ref = {1, 0, 0};
    if (fabsf(u[0]) > 0.9F) glm_vec3_copy((vec3){0, 1, 0}, ref);
    glm_vec3_cross((float *)u, ref, out);
    float len = glm_vec3_norm(out);
    if (len > 1e-7F) glm_vec3_scale(out, 1.0F / len, out);
    else glm_vec3_copy((vec3){0, 1, 0}, out);
}

static float sphere_contact(const float p[3], const float center[3], float radius, float normal[3]) {
    vec3 delta;
    glm_vec3_sub((float *)p, (float *)center, delta);
    float d2 = glm_vec3_norm2(delta);
    if (d2 >= radius * radius) return 0.0F;
    float d = sqrtf(d2);
    if (d > 1e-7F) glm_vec3_scale(delta, 1.0F / d, normal);
    else glm_vec3_copy((vec3){0, 1, 0}, normal);
    return radius - d;
}

float cloth_point_cone_contact(const float p[3], const ClothSphere *sa, const ClothSphere *sb, float margin,
                               float normal[3], float *t_out) {
    float ra = sa->r + margin;
    float rb = sb->r + margin;
    float r_max = fmaxf(ra, rb);
    for (int k = 0; k < 3; ++k) {
        float low = fminf(sa->c[k], sb->c[k]) - r_max;
        float high = fmaxf(sa->c[k], sb->c[k]) + r_max;
        if (p[k] < low || p[k] > high) return 0.0F;
    }

    vec3 ba, pa;
    glm_vec3_sub((float *)sb->c, (float *)sa->c, ba);
    float len2 = glm_vec3_norm2(ba);
    float dr = ra - rb;

    /* Degenerate length or one sphere fully contains the other: reduce to the dominating sphere. */
    if (len2 <= 1e-12F || dr * dr >= len2) {
        if (ra >= rb) {
            if (t_out) *t_out = 0.0F;
            return sphere_contact(p, sa->c, ra, normal);
        }
        if (t_out) *t_out = 1.0F;
        return sphere_contact(p, sb->c, rb, normal);
    }

    float len = sqrtf(len2);
    vec3 u;
    glm_vec3_scale(ba, 1.0F / len, u);
    glm_vec3_sub((float *)p, (float *)sa->c, pa);
    float y = glm_vec3_dot(pa, u);
    vec3 w;
    glm_vec3_copy(pa, w);
    glm_vec3_muladds(u, -y, w);
    float x = glm_vec3_norm(w);

    float a = sqrtf(fmaxf(0.0F, len2 - dr * dr));
    float s = (-x * dr + y * a) / len;
    if (s <= 0.0F) {
        if (t_out) *t_out = 0.0F;
        return sphere_contact(p, sa->c, ra, normal);
    }
    if (s >= a) {
        if (t_out) *t_out = 1.0F;
        return sphere_contact(p, sb->c, rb, normal);
    }

    float signed_dist = (x * a + y * dr) / len - ra;
    if (signed_dist >= 0.0F) return 0.0F;
    if (t_out) *t_out = glm_clamp(s / a, 0.0F, 1.0F);
    vec3 w_hat;
    if (x > 1e-7F) glm_vec3_scale(w, 1.0F / x, w_hat);
    else perp_unit(u, w_hat);
    float cos_slope = a / len, sin_slope = dr / len;
    for (int k = 0; k < 3; ++k) normal[k] = cos_slope * w_hat[k] + sin_slope * u[k];
    float nlen = glm_vec3_norm(normal);
    if (nlen > 1e-7F) glm_vec3_scale(normal, 1.0F / nlen, normal);
    else glm_vec3_copy((vec3){0, 1, 0}, normal);
    return -signed_dist;
}

static void sample_point(const float p[3], float w0, float w1, float w2, const ClothSphere *sa, const ClothSphere *sb,
                         float margin, float *best_depth, float weights[3], float normal[3]) {
    vec3 n;
    float d = cloth_point_cone_contact(p, sa, sb, margin, n, NULL);
    if (d > *best_depth) {
        *best_depth = d;
        weights[0] = w0;
        weights[1] = w1;
        weights[2] = w2;
        glm_vec3_copy(n, normal);
    }
}

static void edge_witness(const float p[3], const float q[3], int i, const float origin[3], const float axis[3],
                         float axis2, float r_max2, const ClothSphere *sa, const ClothSphere *sb, float margin,
                         float *best_depth, float weights[3], float normal[3]) {
    vec3 edge, offset, delta;
    glm_vec3_sub((float *)q, (float *)p, edge);
    glm_vec3_sub((float *)p, (float *)origin, offset);
    float len2 = glm_vec3_norm2(edge);
    float cross = glm_vec3_dot(edge, (float *)axis);
    float e = glm_vec3_dot(edge, offset), f = glm_vec3_dot((float *)axis, offset);
    float divisor = len2 * axis2 - cross * cross;
    float u = divisor > 1e-12F * len2 * axis2 ? glm_clamp((cross * f - e * axis2) / divisor, 0.0F, 1.0F) : 0.0F;
    float v = axis2 > 1e-16F ? glm_clamp((cross * u + f) / axis2, 0.0F, 1.0F) : 0.0F;
    u = len2 > 1e-16F ? glm_clamp((cross * v - e) / len2, 0.0F, 1.0F) : 0.0F;
    glm_vec3_copy(offset, delta);
    glm_vec3_muladds(edge, u, delta);
    glm_vec3_muladds((float *)axis, -v, delta);
    if (glm_vec3_norm2(delta) >= r_max2) return;
    float pt[3] = {p[0] + u * edge[0], p[1] + u * edge[1], p[2] + u * edge[2]};
    float bw[3] = {0.0F, 0.0F, 0.0F};
    bw[i] = 1.0F - u;
    bw[(i + 1) % 3] = u;
    sample_point(pt, bw[0], bw[1], bw[2], sa, sb, margin, best_depth, weights, normal);
}

float cloth_face_contact(const float a[3], const float b[3], const float c[3], const ClothSphere *sa,
                         const ClothSphere *sb, float margin, float weights[3], float normal[3]) {
    float ra = sa->r + margin;
    float rb = sb->r + margin;
    float r_max = fmaxf(ra, rb);
    float r_max2 = r_max * r_max;
    for (int k = 0; k < 3; ++k) {
        float low = fminf(sa->c[k], sb->c[k]) - r_max, high = fmaxf(sa->c[k], sb->c[k]) + r_max;
        if ((a[k] < low && b[k] < low && c[k] < low) || (a[k] > high && b[k] > high && c[k] > high)) return 0.0F;
    }

    /* Evaluate the exact round-cone SDF on vertices, edge midpoints, centroid, axis-plane projections, and
       edge-to-axis closest points so tapered cones and parallel axes report the true deepest penetration. */
    float best_depth = 0.0F;
    const float *verts[3] = {a, b, c};
    float centroid[3] = {(a[0] + b[0] + c[0]) * (1.0F / 3.0F), (a[1] + b[1] + c[1]) * (1.0F / 3.0F),
                         (a[2] + b[2] + c[2]) * (1.0F / 3.0F)};
    sample_point(centroid, 1.0F / 3.0F, 1.0F / 3.0F, 1.0F / 3.0F, sa, sb, margin, &best_depth, weights, normal);
    for (int i = 0; i < 3; ++i) {
        sample_point(verts[i], i == 0 ? 1.0F : 0.0F, i == 1 ? 1.0F : 0.0F, i == 2 ? 1.0F : 0.0F, sa, sb, margin,
                     &best_depth, weights, normal);
        const float *next = verts[(i + 1) % 3];
        float mid[3] = {0.5F * (verts[i][0] + next[0]), 0.5F * (verts[i][1] + next[1]),
                        0.5F * (verts[i][2] + next[2])};
        float bw[3] = {0.0F, 0.0F, 0.0F};
        bw[i] = 0.5F;
        bw[(i + 1) % 3] = 0.5F;
        sample_point(mid, bw[0], bw[1], bw[2], sa, sb, margin, &best_depth, weights, normal);
    }

    vec3 origin = {sa->c[0], sa->c[1], sa->c[2]}, axis, ab, ac, n;
    glm_vec3_sub((float *)sb->c, origin, axis);
    float axis2 = glm_vec3_norm2(axis);
    glm_vec3_sub((float *)b, (float *)a, ab);
    glm_vec3_sub((float *)c, (float *)a, ac);
    glm_vec3_cross(ab, ac, n);
    float n2 = glm_vec3_norm2(n);
    if (n2 > 1e-18F) {
        vec3 offset;
        glm_vec3_sub(origin, (float *)a, offset);
        float start = glm_vec3_dot(n, offset), slope = glm_vec3_dot(n, axis);
        float times[3] = {0.0F, 1.0F, fabsf(slope) > 1e-12F ? glm_clamp(-start / slope, 0.0F, 1.0F) : 0.0F};
        for (int i = 0; i < 3; ++i) {
            vec3 at, cross;
            glm_vec3_copy(offset, at);
            glm_vec3_muladds(axis, times[i], at);
            glm_vec3_cross(at, ac, cross);
            float v = glm_vec3_dot(n, cross) / n2;
            glm_vec3_cross(ab, at, cross);
            float t = glm_vec3_dot(n, cross) / n2;
            if (v < 0.0F || t < 0.0F || v + t > 1.0F) continue;
            float u = 1.0F - v - t;
            float pt[3] = {u * a[0] + v * b[0] + t * c[0], u * a[1] + v * b[1] + t * c[1],
                           u * a[2] + v * b[2] + t * c[2]};
            sample_point(pt, u, v, t, sa, sb, margin, &best_depth, weights, normal);
        }
    }
    for (int i = 0; i < 3; ++i)
        edge_witness(verts[i], verts[(i + 1) % 3], i, origin, axis, axis2, r_max2, sa, sb, margin, &best_depth, weights,
                     normal);
    return best_depth;
}
