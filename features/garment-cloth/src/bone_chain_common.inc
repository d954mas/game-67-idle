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

void lin_chains_pose(const LinChains *s, float (*model)[12], int joint_count) {
    for (int c = 0; c < s->chain_count; c++)
        for (int k = 0; k < s->links[c]; k++)
            if (s->joint[c][k] < joint_count) memcpy(model[s->joint[c][k]], s->out_model[c][k], sizeof s->out_model[c][k]);
}

int lin_chains_offsets(const LinChains *s, int *joint, float (*offset)[3], int max) {
    int n = 0;
    for (int c = 0; c < s->chain_count; c++)
        for (int k = 0; k < s->links[c] && n < max; k++, n++) {
            joint[n] = s->joint[c][k];
            memcpy(offset[n], s->out_offset[c][k], sizeof offset[n]);
        }
    return n;
}
