#pragma once

#include "common/skin.glsl"
#include "garment/record_layout.h"

layout(location = NT_LOC_UV1) in highp vec4 a_garment;
layout(location = GARMENT_PALETTE_LOC) in highp vec4 a_garment_palette;

void garment_vertex_record(int vert, out vec3 p_curr, out vec3 p_rest, out vec4 quat) {
    int width = textureSize(u_skin_matrices, 0).x;
    int texel = int(a_garment_palette.x) + GARMENT_RECORD_TEXELS * (vert - 1);
    ivec2 origin = ivec2(texel % width, int(a_garment_palette.y) - 1 + texel / width);
    vec4 r0 = texelFetch(u_skin_matrices, origin, 0);
    vec4 r1 = texelFetch(u_skin_matrices, ivec2(origin.x + 1, origin.y), 0);
    vec4 r2 = texelFetch(u_skin_matrices, ivec2(origin.x + 2, origin.y), 0);
    p_curr = r0.xyz;
    p_rest = r1.xyz;
    quat = vec4(r0.w, r1.w, r2.x, r2.y);
}

mat3 garment_quat_mat3(vec4 q) {
    float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    return mat3(
        vec3(1.0 - 2.0 * (yy + zz), 2.0 * (xy + wz), 2.0 * (xz - wy)),
        vec3(2.0 * (xy - wz), 1.0 - 2.0 * (xx + zz), 2.0 * (yz + wx)),
        vec3(2.0 * (xz + wy), 2.0 * (yz - wx), 1.0 - 2.0 * (xx + yy))
    );
}

/* Non-degenerate 3-vertex barycentric position + hemisphere-aligned unit-quaternion transfer. */
mat4x3 garment_deform(out bool garment) {
    int count = int(a_garment_palette.z);
    if (a_garment_palette.y <= 0.0 || count <= 0) {
        garment = false;
        return nt_skin_blended_matrix();
    }
    uvec4 g = uvec4(a_garment + 0.5);
    uint lo = g.x | (g.y << 16u);
    uint hi = g.z | (g.w << 16u);
    if ((hi & GARMENT_BIND_VMODE_BIT) == 0u) {
        garment = false;
        return nt_skin_blended_matrix();
    }
    int v0 = int((lo >> GARMENT_BIND_V0_SHIFT) & GARMENT_BIND_ID_MASK);
    int v1 = int((lo >> GARMENT_BIND_V1_SHIFT) & GARMENT_BIND_ID_MASK);
    int v2 = int((hi >> GARMENT_BIND_V2_SHIFT) & GARMENT_BIND_ID_MASK);
    float w0 = float((lo >> GARMENT_BIND_W0_SHIFT) & GARMENT_BIND_WEIGHT_MASK);
    float w1 = float((hi >> GARMENT_BIND_W1_SHIFT) & GARMENT_BIND_WEIGHT_MASK);
    float w2 = float((hi >> GARMENT_BIND_W2_SHIFT) & GARMENT_BIND_WEIGHT_MASK);
    bool ok0 = v0 > 0 && v0 <= count && w0 > 0.0;
    bool ok1 = v1 > 0 && v1 <= count && w1 > 0.0;
    bool ok2 = v2 > 0 && v2 <= count && w2 > 0.0;
    garment = ok0 || ok1 || ok2;
    if (!garment) return nt_skin_blended_matrix();
    vec3 pc_sum = vec3(0.0), pr_sum = vec3(0.0);
    vec4 q_sum = vec4(0.0), q_ref = vec4(0.0);
    bool has_ref = false;
    float used = 0.0;
    if (ok0) {
        vec3 pc, pr; vec4 q;
        garment_vertex_record(v0, pc, pr, q);
        q_ref = q; has_ref = true;
        pc_sum += w0 * pc; pr_sum += w0 * pr; q_sum += w0 * q; used += w0;
    }
    if (ok1) {
        vec3 pc, pr; vec4 q;
        garment_vertex_record(v1, pc, pr, q);
        if (!has_ref) { q_ref = q; has_ref = true; }
        float s = dot(q_ref, q) < 0.0 ? -1.0 : 1.0;
        pc_sum += w1 * pc; pr_sum += w1 * pr; q_sum += (w1 * s) * q; used += w1;
    }
    if (ok2) {
        vec3 pc, pr; vec4 q;
        garment_vertex_record(v2, pc, pr, q);
        if (!has_ref) { q_ref = q; has_ref = true; }
        float s = dot(q_ref, q) < 0.0 ? -1.0 : 1.0;
        pc_sum += w2 * pc; pr_sum += w2 * pr; q_sum += (w2 * s) * q; used += w2;
    }
    float inv_u = 1.0 / max(used, 1e-6);
    vec3 pc_blend = pc_sum * inv_u;
    vec3 pr_blend = pr_sum * inv_u;
    float q2 = dot(q_sum, q_sum);
    vec4 qb = q2 > 1e-12 ? (q_sum * inversesqrt(q2)) : vec4(0.0, 0.0, 0.0, 1.0);
    mat3 R = garment_quat_mat3(qb);
    mat4x3 cloth_mat = mat4x3(R[0], R[1], R[2], pc_blend - R * pr_blend);
    float wmax = float(GARMENT_BIND_WEIGHT_MAX);
    float rest = max(0.0, wmax - used);
    if (rest > 0.0) return cloth_mat * (used / wmax) + nt_skin_blended_matrix() * (rest / wmax);
    return cloth_mat;
}

vec3 garment_normal(mat4x3 deform, mat3 world, vec3 normal, bool garment) {
    if (!garment) return nt_skin_transform_normal(deform, world, normal);
    mat3 m = world * nt_skin_linear(deform);
    mat3 cofactor = mat3(cross(m[1], m[2]), cross(m[2], m[0]), cross(m[0], m[1]));
    return nt_skin_safe_normalize(cofactor * normal, nt_skin_transform_normal(deform, world, normal));
}

mat4x3 actor_deformation(out bool garment) {
    return garment_deform(garment);
}

vec3 actor_normal(mat4x3 deform, mat3 world, vec3 normal, bool garment) {
    return garment_normal(deform, world, normal, garment);
}
