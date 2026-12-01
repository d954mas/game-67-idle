/* Share of max_offset a seated lap panel may be pushed off the thigh it lies on. */
static const float SEATED_LAP_PUSH = 0.3F;

typedef struct {
    float a[3], ab[3], inv_length2, radius_a, radius_delta, bound_min[3], bound_max[3];
    int active, inside;
} SurfaceCollider;

/* Affine skinning and tangent deformation do not depend on the contact offsets. */
static void surface_base_point(const LinChains *s, int n, const float (*model)[12], float *point, float *normal) {
    const LinSurfaceSample *sample = &s->preset->surface->samples[n];
    float tangent[2][3] = {{0}};
    memset(point, 0, sizeof(float) * 3);
    for (int w = 0; w < 4; w++) {
        if (!(sample->weight[w] > 0)) continue;
        const int c = s->surface_chain[n][w], k = s->surface_link[n][w];
        const float *m = c >= 0 ? s->out_model[c][k] : model[s->surface_joint[n][w]];
        for (int axis = 0; axis < 3; axis++) {
            const float *row = m + axis * 4;
            point[axis] += sample->weight[w] * (dot(row, s->surface_local[n][w]) + row[3]);
            for (int t = 0; t < 2; t++) tangent[t][axis] += sample->weight[w] * dot(row, s->surface_tangent[n][t][w]);
        }
    }
    cross(tangent[0], tangent[1], normal);
    normalize(normal);
}

static void surface_offset_point(const LinChains *s, int n, const float base[3],
                                 const float offset[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3], float *point) {
    const LinSurfaceSample *sample = &s->preset->surface->samples[n];
    memcpy(point, base, sizeof(float) * 3);
    for (int w = 0; w < 4; w++) {
        const int c = s->surface_chain[n][w], k = s->surface_link[n][w];
        if (c < 0 || !(sample->weight[w] > 0)) continue;
        add_scaled(point, offset[c][k], sample->weight[w]);
    }
}

static int bound_surface_offset(const LinChains *s, const float blend[LIN_CHAIN_MAX],
                                float offset[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3], int c, int k) {
    const LinSurfaceDef *surface = s->preset->surface;
    float before[3];
    memcpy(before, offset[c][k], sizeof before);
    if (k == 0 || blend[c] <= 0) {
        memset(offset[c][k], 0, sizeof offset[c][k]);
        return before[0] != 0 || before[1] != 0 || before[2] != 0;
    }
    float *value = offset[c][k];
    const float length = len(value), limit = surface->max_offset * blend[c];
    if (length > limit) for (int axis = 0; axis < 3; axis++) value[axis] *= limit / length;
    float relative[3];
    sub(value, offset[c][k-1], relative);
    const float distance = len(relative), stretch = surface->max_stretch * s->length[c][k-1] * blend[c];
    if (distance > stretch)
        for (int axis = 0; axis < 3; axis++) value[axis] = offset[c][k-1][axis] + relative[axis] * stretch / distance;
    return value[0] != before[0] || value[1] != before[1] || value[2] != before[2];
}

static int bound_surface_panels(const LinChains *s, const float blend[LIN_CHAIN_MAX],
                                float offset[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3]) {
    /* Adjacent cage columns share panels, so contact translations must remain coherent across them. */
    int changed = 0;
    for (int pass = 0; pass < 4; pass++) {
        for (int i = 0; i < s->preset->neighbour_count && i < LIN_NEIGHBOUR_MAX; i++) {
            const LinNeighbourDef *edge = &s->preset->neighbour[i];
            const int a = edge->a, b = edge->b;
            if (a < 0 || b < 0 || a >= s->chain_count || b >= s->chain_count) continue;
            const float mobility = blend[a] + blend[b];
            if (mobility <= 0) continue;
            for (int k = 1; k < s->links[a] && k < s->links[b]; k++) {
                float span[3], delta[3];
                for (int axis = 0; axis < 3; axis++)
                    span[axis] = s->out_model[a][k][axis*4+3] - s->out_model[b][k][axis*4+3];
                sub(offset[a][k], offset[b][k], delta);
                const float distance = len(delta);
                const float limit = fminf(.5F, s->preset->surface->max_stretch) * len(span);
                if (distance <= limit || distance < 1e-6F) continue;
                const float correction = (distance - limit) / (distance * mobility);
                add_scaled(offset[a][k], delta, -correction * blend[a]);
                add_scaled(offset[b][k], delta, correction * blend[b]);
                changed = 1;
            }
        }
        for (int c = 0; c < s->chain_count; c++)
            for (int k = 0; k < s->links[c]; k++) changed |= bound_surface_offset(s, blend, offset, c, k);
    }
    return changed;
}

/* The relative radial path crossed the tapered capsule from its authored side. */
static int surface_swept_side_crossed(const LinChains *s, int n, int i, const SurfaceCollider *col,
                                      const float delta[3], float radius) {
    if (!s->surface_previous_valid) return 0;
    const float *a = s->surface_previous_collider[i][0], *b = s->surface_previous_collider[i][1];
    float ab[3], ap[3], previous_delta[3];
    sub(b, a, ab);
    sub(s->surface_previous_point[n], a, ap);
    const float length2 = dot(ab, ab);
    const float previous_t = length2 > 1e-9F ? clampf(dot(ap, ab) / length2, 0, 1) : 0;
    for (int axis = 0; axis < 3; axis++) previous_delta[axis] = ap[axis] - previous_t * ab[axis];
    if (dot(previous_delta, s->surface_previous_normal[n]) <= 0) return 0;
    const float previous_radius = col->radius_a + col->radius_delta * previous_t;
    float step[3];
    sub(delta, previous_delta, step);
    const float radius_step = radius - previous_radius;
    const float linear = dot(previous_delta, step) - previous_radius * radius_step;
    const float quadratic = dot(step, step) - radius_step * radius_step;
    const float start = dot(previous_delta, previous_delta) - previous_radius * previous_radius;
    const float end = dot(delta, delta) - radius * radius;
    float minimum = fminf(start, end);
    if (quadratic > 1e-12F) {
        const float u = clampf(-linear / quadratic, 0, 1);
        const float middle = start + 2 * linear * u + quadratic * u * u;
        if (middle < minimum) minimum = middle;
    }
    return minimum <= 0;
}

static float surface_contact(const LinChains *s, const Frame *f, const SurfaceCollider *colliders, int n,
                             const float *point, const float *normal, float *push) {
    const LinSurfaceDef *surface = s->preset->surface;
    const LinSurfaceSample *sample = &surface->samples[n];
    float worst = 0;
    int inside_contact = 0;
    memset(push, 0, sizeof(float) * 3);
    for (int i = 0; i < LIN_COLLIDER_MAX; i++) {
        const SurfaceCollider *col = &colliders[i];
        if (!(sample->colliders & (1u << i)) || !col->active) continue;
        if (inside_contact && !col->inside) continue;
        const float padding = col->inside ? surface->max_offset : 0;
        if (point[0] < col->bound_min[0]-padding || point[0] > col->bound_max[0]+padding || point[1] < col->bound_min[1]-padding ||
            point[1] > col->bound_max[1]+padding || point[2] < col->bound_min[2]-padding || point[2] > col->bound_max[2]+padding) continue;
        float ap[3], delta[3];
        sub(point, col->a, ap);
        const float t = col->inv_length2 > 0 ? clampf(dot(ap, col->ab) * col->inv_length2, 0, 1) : 0;
        for (int axis = 0; axis < 3; axis++) delta[axis] = ap[axis] - t * col->ab[axis];
        const float reach = col->radius_a + col->radius_delta * t;
        const float d2 = dot(delta, delta);
        const float side = dot(delta, normal), tangent2 = fmaxf(0, d2-side*side);
        const int wrong_side = col->inside && side < 0 && tangent2 < reach*reach;
        const int overlap = d2 < reach * reach;
        const int swept = wrong_side && !overlap && surface_swept_side_crossed(s, n, i, col, delta, reach);
        if (!overlap && !swept) continue;
        const float distance = sqrtf(d2);
        const float depth = wrong_side ? -side + sqrtf(reach*reach-tangent2) : reach-distance;
        /* External hand contacts cannot take precedence over a trapped body surface. */
        if (col->inside && !inside_contact) { worst = 0; inside_contact = 1; }
        if (depth <= worst) continue;
        worst = depth;
        if (wrong_side) memcpy(delta, normal, sizeof delta);
        else if (distance > 1e-6F) for (int axis = 0; axis < 3; axis++) delta[axis] /= distance;
        else memcpy(delta, normal, sizeof delta);
        /* A hand outside the garment may slide it along the body, never drive it in: nothing but the inside colliders
         * stands for the body under the cloth, and where they fall short the hand pushed the gown through her hip. */
        if (!col->inside && dot(delta, normal) < 0) add_scaled(delta, normal, -dot(delta, normal));
        for (int axis = 0; axis < 3; axis++) push[axis] = delta[axis] * depth;
    }
    if (s->preset->ground) {
        const float floor = (s->ground_set ? s->ground_y : f->wt[1]) + surface->margin;
        const float y = f->wr[3]*point[0] + f->wr[4]*point[1] + f->wr[5]*point[2] + f->wt[1];
        if (floor-y > worst) {
            const float up[3] = {0, floor-y, 0};
            mul_t(f->wr, up, push);
            worst = floor-y;
        }
    }
    return worst;
}

/* -1 means the animated base itself is invalid; zero means only its contact offsets failed. */
static int surface_triangle_status(const LinChains *s, int t, const float base[LIN_SURFACE_MAX][3],
                                   const float normals[LIN_SURFACE_MAX][3],
                                   const float offset[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3]) {
    const unsigned short *vertices = s->preset->surface->triangles[t].sample;
    float expected[3], ab[3], ac[3], area[3], point[3][3];
    for (int axis = 0; axis < 3; axis++)
        expected[axis] = normals[vertices[0]][axis] + normals[vertices[1]][axis] + normals[vertices[2]][axis];
    if (!normalize(expected)) return -1;
    sub(base[vertices[1]], base[vertices[0]], ab);
    sub(base[vertices[2]], base[vertices[0]], ac);
    cross(ab, ac, area);
    const float base_area = dot(area, expected);
    if (!isfinite(base_area) || base_area <= 1e-9F) return -1;
    for (int v = 0; v < 3; v++) surface_offset_point(s, vertices[v], base[vertices[v]], offset, point[v]);
    sub(point[1], point[0], ab);
    sub(point[2], point[0], ac);
    cross(ab, ac, area);
    const float final_area = dot(area, expected);
    return isfinite(final_area) && final_area >= s->surface_bind_area[t] * .01F;
}

static int surface_invalid_count(const LinChains *s, const float base[LIN_SURFACE_MAX][3],
                                 const float normals[LIN_SURFACE_MAX][3],
                                 const float offset[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3], int *base_invalid) {
    int invalid = 0;
    *base_invalid = 0;
    for (int t = 0; t < s->preset->surface->triangle_count; t++) {
        const int status = surface_triangle_status(s, t, base, normals, offset);
        if (status < 0) *base_invalid = 1;
        invalid += status != 1;
    }
    return invalid;
}

static void surface_backtrack_topology(LinChains *s, const float base[LIN_SURFACE_MAX][3],
                                       const float normals[LIN_SURFACE_MAX][3],
                                       float offset[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3]) {
    int base_invalid = 0;
    int invalid = surface_invalid_count(s, base, normals, offset, &base_invalid);
    if (!base_invalid) {
        for (int pass = 0; invalid > 0 && pass < 8; pass++) {
            for (int c = 0; c < s->chain_count; c++)
                for (int k = 0; k < s->links[c]; k++)
                    for (int axis = 0; axis < 3; axis++) offset[c][k][axis] *= .5F;
            invalid = surface_invalid_count(s, base, normals, offset, &base_invalid);
        }
    }
    s->surface_invalid = invalid;
}

static int preserve_surface_orientation(const LinChains *s, const float blend[LIN_CHAIN_MAX],
                                        const float base[LIN_SURFACE_MAX][3],
                                        const float normals[LIN_SURFACE_MAX][3],
                                        float offset[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3]) {
    const LinSurfaceDef *surface = s->preset->surface;
    int changed = 0;
    for (int t = 0; t < surface->triangle_count; t++) {
        const unsigned short *vertices = surface->triangles[t].sample;
        float point[3][3], ab[3], ac[3], normal[3], area[3];
        const float reference = s->surface_bind_area[t] * .01F;
        if (!(reference > 0)) continue;
        for (int axis = 0; axis < 3; axis++)
            normal[axis] = normals[vertices[0]][axis] + normals[vertices[1]][axis] + normals[vertices[2]][axis];
        if (!normalize(normal)) continue;
        for (int v = 0; v < 3; v++) surface_offset_point(s, vertices[v], base[vertices[v]], offset, point[v]);
        sub(point[1], point[0], ab);
        sub(point[2], point[0], ac);
        cross(ab, ac, area);
        const float gap = reference - dot(area, normal);
        if (gap <= 0) continue;
        int chains[12], links[12], count = 0;
        float gradient[12][3] = {{0}};
        for (int v = 0; v < 3; v++) {
            float edge[3], direction[3];
            sub(point[(v+1)%3], point[(v+2)%3], edge);
            cross(edge, normal, direction);
            const int n = vertices[v];
            const LinSurfaceSample *sample = &surface->samples[n];
            for (int w = 0; w < 4; w++) {
                const int c = s->surface_chain[n][w], k = s->surface_link[n][w];
                if (c < 0 || k <= 0 || sample->weight[w] <= 0 || blend[c] <= 0) continue;
                int index = 0;
                while (index < count && (chains[index] != c || links[index] != k)) index++;
                if (index == count) { chains[count] = c; links[count++] = k; }
                add_scaled(gradient[index], direction, sample->weight[w]);
            }
        }
        float denominator = 0;
        for (int i = 0; i < count; i++) denominator += dot(gradient[i], gradient[i]) * blend[chains[i]];
        if (denominator < 1e-12F) continue;
        for (int i = 0; i < count; i++)
            add_scaled(offset[chains[i]][links[i]], gradient[i], gap * blend[chains[i]] / denominator);
        changed = 1;
    }
    return changed;
}

static void solve_surface(LinChains *s, const Frame *f, const float (*model)[12], float dt, const float *groups) {
    memset(&s->surface_stats, 0, sizeof s->surface_stats);
    s->surface_invalid = 0;
    if (s->surface_count == 0) return;
    const LinSurfaceDef *surface = s->preset->surface;
    float offset[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3] = {{{0}}}, blend[LIN_CHAIN_MAX] = {0};
    int lap[LIN_CHAIN_MAX] = {0};
    float (*base)[3] = s->surface_scratch.base;
    float (*normal)[3] = s->surface_scratch.normal;
    float *denominator = s->surface_scratch.denominator;
    SurfaceCollider colliders[LIN_COLLIDER_MAX] = {{0}};
    const float decay = expf(-fmaxf(0, dt) * surface->release);
    for (int c = 0; c < s->chain_count; c++) {
        const LinChainDef *chain = &s->preset->chain[c];
        const float scale = groups && chain->group >= 0 && chain->group < LIN_CHAIN_GROUPS ? groups[chain->group] : 1;
        blend[c] = clampf(chain->blend * scale, 0, 1);
        /* Seated, the follow lays a panel on the lap. The cushion side of the gown sits deeper in the thigh capsules
         * than any push resolves, and pushes fed into the springs stack frame after frame until the lap stands off as
         * a board: a lap panel takes a short push that only covers the thigh, and keeps it out of its springs. */
        lap[c] = s->seat_set && chain->follow_skin && s->follow_ramp[c] > 0;
        if (lap[c]) blend[c] *= 1 - (1 - SEATED_LAP_PUSH) * s->follow_ramp[c];
        for (int k = 0; k < s->links[c]; k++) {
            mul(f->parent[c], s->surface_offset[c][k], offset[c][k]);
            for (int axis = 0; axis < 3; axis++) offset[c][k][axis] *= decay;
            bound_surface_offset(s, blend, offset, c, k);
        }
    }
    for (int i = 0; i < s->preset->collider_count && i < LIN_COLLIDER_MAX; i++) {
        if (s->collider_joint[i][0] < 0) continue;
        const LinColliderDef *definition = &s->preset->collider[i];
        SurfaceCollider *cached = &colliders[i];
        cached->active = 1;
        cached->inside = definition->surface_inside;
        memcpy(cached->a, f->col[i][0], sizeof cached->a);
        sub(f->col[i][1], cached->a, cached->ab);
        const float length2 = dot(cached->ab, cached->ab);
        cached->inv_length2 = length2 > 1e-9F ? 1 / length2 : 0;
        const float ra = definition->surface_radius[0] > 0 ? definition->surface_radius[0] : definition->radius[0];
        const float rb = definition->surface_radius[1] > 0 ? definition->surface_radius[1] : definition->radius[1];
        cached->radius_a = ra + surface->margin;
        cached->radius_delta = rb - ra;
        const float extent = fmaxf(ra, rb) + surface->margin;
        for (int axis = 0; axis < 3; axis++) {
            cached->bound_min[axis] = fminf(f->col[i][0][axis], f->col[i][1][axis]) - extent;
            cached->bound_max[axis] = fmaxf(f->col[i][0][axis], f->col[i][1][axis]) + extent;
        }
    }
    for (int n = 0; n < s->surface_count; n++) {
        surface_base_point(s, n, model, base[n], normal[n]);
        denominator[n] = 0;
        const LinSurfaceSample *sample = &surface->samples[n];
        for (int w = 0; w < 4; w++) {
            const int c = s->surface_chain[n][w], k = s->surface_link[n][w];
            if (c >= 0 && k > 0) denominator[n] += sample->weight[w] * sample->weight[w] * blend[c];
        }
    }
    const int iterations = surface->iterations > 0 && surface->iterations < 65 ? surface->iterations : 12;
    for (int pass = 0; pass < iterations; pass++) {
        float worst = 0;
        float change[LIN_CHAIN_MAX][LIN_CHAIN_LINKS][3] = {{{0}}};
        float count[LIN_CHAIN_MAX][LIN_CHAIN_LINKS] = {{0}};
        for (int n = 0; n < s->surface_count; n++) {
            const LinSurfaceSample *sample = &surface->samples[n];
            if (denominator[n] < 1e-6F) continue;
            float point[3], push[3];
            surface_offset_point(s, n, base[n], offset, point);
            const float depth = surface_contact(s, f, colliders, n, point, normal[n], push);
            worst = fmaxf(worst, depth);
            if (depth < 0.0005F) continue;
            for (int w = 0; w < 4; w++) {
                const int c = s->surface_chain[n][w], k = s->surface_link[n][w];
                if (c < 0 || k <= 0) continue;
                const float share = sample->weight[w] * blend[c] / denominator[n];
                if (share <= 0) continue;
                add_scaled(change[c][k], push, share);
                count[c][k] += 1;
            }
        }
        for (int c = 0; c < s->chain_count; c++)
            for (int k = 0; k < s->links[c]; k++) {
                if (count[c][k] > 0) add_scaled(offset[c][k], change[c][k], 1 / count[c][k]);
                bound_surface_offset(s, blend, offset, c, k);
            }
        bound_surface_panels(s, blend, offset);
        preserve_surface_orientation(s, blend, base, normal, offset);
        if (worst < 0.0005F) break;
    }
    for (int pass = 0; pass < 8; pass++) {
        const int oriented = preserve_surface_orientation(s, blend, base, normal, offset);
        const int bounded = bound_surface_panels(s, blend, offset);
        if (!oriented && !bounded) break;
    }
    surface_backtrack_topology(s, base, normal, offset);
    s->surface_stats.samples = s->surface_count;
    for (int n = 0; n < s->surface_count; n++) {
        float point[3], push[3];
        surface_offset_point(s, n, base[n], offset, point);
        const float depth = surface_contact(s, f, colliders, n, point, normal[n], push);
        s->surface_stats.penetration = fmaxf(s->surface_stats.penetration, depth);
        s->surface_stats.unresolved += depth > 0.002F;
    }
    for (int c = 0; c < s->chain_count; c++)
        for (int k = 0; k < s->links[c]; k++) {
            const float size = len(offset[c][k]);
            s->surface_stats.offset = fmaxf(s->surface_stats.offset, size);
            s->surface_stats.saturated += size >= surface->max_offset * .999F;
            if (k > 0) {
                float relative[3];
                sub(offset[c][k], offset[c][k-1], relative);
                s->surface_stats.stretch = fmaxf(s->surface_stats.stretch, len(relative) / s->length[c][k-1]);
            }
            for (int axis = 0; axis < 3; axis++) s->out_model[c][k][axis*4+3] += offset[c][k][axis];
            mul_t(f->parent[c], offset[c][k], s->surface_offset[c][k]);
        }
    if (surface->feedback > 0) {
        for (int c = 0; c < s->chain_count; c++) {
            if (blend[c] < 1e-4F || lap[c]) continue;
            for (int k = 0; k < s->links[c]; k++) {
                const int next = k + 1 < s->links[c] ? k + 1 : k;
                float delta[3];
                mul(f->wr, offset[c][next], delta);
                for (int axis = 0; axis < 3; axis++) {
                    delta[axis] *= surface->feedback / blend[c];
                    s->r[c][k][axis] += delta[axis];
                    s->r_prev[c][k][axis] = s->r[c][k][axis];
                }
                const float distance2 = dot(delta, delta);
                if (distance2 > 1e-12F) add_scaled(s->u[c][k], delta, -fminf(0, dot(s->u[c][k], delta)) / distance2);
                for (int axis = 0; axis < 3; axis++) s->surface_offset[c][k][axis] *= 1 - surface->feedback;
            }
        }
    }
    for (int n = 0; n < s->surface_count; n++) {
        surface_offset_point(s, n, base[n], offset, s->surface_previous_point[n]);
        memcpy(s->surface_previous_normal[n], normal[n], sizeof s->surface_previous_normal[n]);
    }
    memcpy(s->surface_previous_collider, f->col, sizeof s->surface_previous_collider);
    s->surface_previous_valid = 1;
}
