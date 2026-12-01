#include "../include/garment/joint_chain.h"

#include <math.h>
#include <string.h>

/* The step integrates each particle as a damped spring around its animated position, in world
 * space and relative coordinates: inertia enters as the change of the anchor's velocity (body
 * travel and turn smoothed, clip motion as sampled), so nothing is differentiated twice. Then
 * colliders, link lengths and angle limits are enforced in that order. */

static const float G = 9.81F;
static const float JOINT_SPEED_MAX = 6.0F; /* m/s: a pose snap between clips is not a swing */
static const float ROOT_SMOOTH_S = 0.035F; /* per stage: physics steps reach the renderer unevenly */
static const float FRAME_MAX_S = 0.25F;
static const float CLIP_SMOOTH_S = 0.025F;
static const float PUSH_SPEED = 3.0F; /* m/s when the preset gives none: a thigh surface in a sprint */

#include "bone_chain_common.inc"

size_t lin_chains_size(void) { return sizeof(LinChains); }

int lin_chains_bind(LinChains *s, const LinChainPreset *preset, LinJointFind find, void *user,
                    const float (*rest)[12], int joint_count) {
    memset(s, 0, sizeof *s);
    if (!preset || !find || !rest || joint_count <= 0 || preset->chain_count < 0 || preset->chain_count > LIN_CHAIN_MAX ||
        preset->collider_count < 0 || preset->collider_count > LIN_COLLIDER_MAX) return 1;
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
    s->ready = 1;
    return missing;
}

void lin_chains_reset(LinChains *s) { s->primed = 0; }

/* Pushes x out of the capsule by at most `most` metres, so a contact presses the cloth away over a
 * few steps instead of teleporting it. */
static void push_out(float *x, const float *a, const float *b, float ra, float rb, float radius, float most) {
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
    const float depth = fminf(reach - d, most);
    add_scaled(x, n, depth);
}

typedef struct {
    float wr[9], wt[3];            /* world rotation and translation, this frame */
    float pw[9], pt[3];            /* previous frame */
    V3 tgt[LIN_CHAIN_MAX][LIN_CHAIN_LINKS + 1];  /* spring targets and limit baselines, model space, this frame */
    V3 anim[LIN_CHAIN_MAX][LIN_CHAIN_LINKS + 1]; /* animated targets, model space, this frame */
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

static void reseat(LinChains *s, const Frame *f, const float *world) {
    memset(s->r, 0, sizeof s->r);
    memset(s->r_prev, 0, sizeof s->r_prev);
    memset(s->u, 0, sizeof s->u);
    memset(s->root_velocity, 0, sizeof s->root_velocity);
    memset(s->yaw_rate, 0, sizeof s->yaw_rate);
    memset(s->anchor_world_v, 0, sizeof s->anchor_world_v);
    memset(s->anchor_local_v, 0, sizeof s->anchor_local_v);
    memcpy(s->prev_target, f->tgt, sizeof s->prev_target);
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
    V3 a[LIN_CHAIN_MAX][LIN_CHAIN_LINKS + 1]; /* spring targets and the limit baseline, world */
    const float ground = wt[1];
    const float push_step = (p->push_speed > 0 ? p->push_speed : PUSH_SPEED) * h * 0.5F;
    for (int c = 0; c < s->chain_count; c++) {
        const int n = s->links[c];
        if (n == 0) continue;
        const LinChainDef *d = &p->chain[c];
        for (int k = 0; k <= n; k++) {
            float m[3];
            for (int i = 0; i < 3; i++) m[i] = s->prev_target[c][k][i] + (f->tgt[c][k][i] - s->prev_target[c][k][i]) * s1;
            to_world(wr, wt, m, a[c][k]);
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
            for (int pass = 0; pass < 2; pass++) {
                for (int i = 0; i < p->collider_count && i < LIN_COLLIDER_MAX; i++) {
                    if (!(d->colliders & (1u << i)) || s->collider_joint[i][0] < 0) continue;
                    const LinColliderDef *cd = &p->collider[i];
                    push_out(xk, col[i][0], cd->joint_end ? col[i][1] : col[i][0], cd->radius[0],
                             cd->joint_end ? cd->radius[1] : cd->radius[0], radius, push_step);
                }
                if (p->ground && xk[1] < ground + radius) xk[1] = ground + radius;
                sub(xk, head, dir);
                if (!normalize(dir)) break;
                for (int i = 0; i < 3; i++) xk[i] = head[i] + dir[i] * s->length[c][k];
            }
            sub(xk, head, dir);
            if (!normalize(dir)) memcpy(dir, t, sizeof dir);
            const float along = dot(dir, t);
            float ao = atan2f(dot(dir, o), along), as = atan2f(dot(dir, sd), along);
            const float lo_out = d->limit[0] * reach, lo_in = d->limit[1] * reach, lo_side = d->limit[2] * reach;
            ao = clampf(ao, -lo_in, lo_out);
            as = clampf(as, -lo_side, lo_side);
            for (int i = 0; i < 3; i++) dir[i] = t[i] + tanf(ao) * o[i] + tanf(as) * sd[i];
            normalize(dir);
            for (int i = 0; i < 3; i++) xk[i] = head[i] + dir[i] * s->length[c][k];
            /* The floor wins over everything: a link may shorten for a step, never sink. */
            if (p->ground && xk[1] < ground + radius) xk[1] = ground + radius;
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
        targets(s, c, model, f.anim[c]);
        joint_rot(model[s->parent[c]], f.parent[c]);
        gravity_targets(s, c, f.wr, f.parent[c], f.anim[c], f.tgt[c]);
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
                /* The slide to the next step must not dip a link through the floor either. */
                const float floor_y = f.wt[1] + d->radius * scale_of(d->link_radius[k]);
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
}
