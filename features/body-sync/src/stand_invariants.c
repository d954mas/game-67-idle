#include "stand_invariants.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "stand_logic.h"

void stand_inv_init(stand_inv_t *inv) { memset(inv, 0, sizeof(*inv)); }

bool stand_inv_passed(const stand_inv_t *inv, stand_inv_kind_t kind) { return kind < STAND_INV_COUNT && inv->verdict[kind].offences == 0; }

const char *stand_inv_name(stand_inv_kind_t kind) {
    static const char *names[] = {"finite", "one_owner", "at_rest", "not_frozen", "rare", "effects_once"};
    return (unsigned)kind < STAND_INV_COUNT ? names[kind] : "none";
}

static void offend(stand_inv_t *inv, stand_inv_kind_t kind, const char *text) {
    stand_inv_verdict_t *v = &inv->verdict[kind];
    if (v->offences++ == 0) {
        snprintf(v->first, sizeof(v->first), "%s", text);
    }
}

void stand_inv_reset(stand_inv_t *inv, stand_inv_kind_t kind) {
    if (kind < STAND_INV_COUNT) {
        memset(&inv->verdict[kind], 0, sizeof(inv->verdict[kind]));
    }
}

void stand_inv_offend(stand_inv_t *inv, stand_inv_kind_t kind, const char *text) {
    if (kind < STAND_INV_COUNT) {
        offend(inv, kind, text);
    }
}

static void note_worst(stand_inv_t *inv, stand_inv_kind_t kind, double value) {
    stand_inv_verdict_t *v = &inv->verdict[kind];
    v->worst = value > v->worst ? value : v->worst;
}

static bool in_range(uint32_t endpoint, uint32_t slot) { return endpoint < STAND_INV_ENDPOINTS && slot < STAND_INV_BODIES; }

void stand_inv_finite(stand_inv_t *inv, uint32_t tick, uint32_t endpoint, uint32_t slot, const float position[3], const float rotation[4]) {
    bool finite = true;
    for (int i = 0; i < 4; i++) {
        finite = finite && (i == 3 || isfinite(position[i])) && isfinite(rotation[i]);
    }
    if (!finite) {
        char text[STAND_INV_TEXT];
        snprintf(text, sizeof(text), "endpoint %u slot %u not a number at tick %u", endpoint, slot, tick);
        offend(inv, STAND_INV_FINITE, text);
    }
}

void stand_inv_one_owner(stand_inv_t *inv, uint32_t slot, uint32_t local, bool names_agree) {
    uint32_t owners = 0;
    for (uint32_t bits = local; bits; bits &= bits - 1u) {
        owners++;
    }
    note_worst(inv, STAND_INV_ONE_OWNER, (double)owners);
    char text[STAND_INV_TEXT];
    if (owners != 1) {
        snprintf(text, sizeof(text), "slot %u simulated on %u endpoints", slot, owners);
        offend(inv, STAND_INV_ONE_OWNER, text);
    } else if (!names_agree) {
        snprintf(text, sizeof(text), "slot %u: the endpoints name different owners", slot);
        offend(inv, STAND_INV_ONE_OWNER, text);
    }
}

void stand_inv_at_rest(stand_inv_t *inv, uint32_t endpoint, uint32_t slot, const float owner_position[3], const float owner_rotation[4],
                       const float copy_position[3], const float copy_rotation[4]) {
    double d = (double)stand_distance3(owner_position, copy_position), turn = (double)stand_quat_angle_deg(owner_rotation, copy_rotation);
    note_worst(inv, STAND_INV_AT_REST, d);
    /* NaN fails: a pose that is no number is no rest. */
    char text[STAND_INV_TEXT];
    if (!(d <= (double)STAND_INV_REST_M)) {
        snprintf(text, sizeof(text), "endpoint %u slot %u off by %.3g m", endpoint, slot, d);
        offend(inv, STAND_INV_AT_REST, text);
    } else if (!(turn <= (double)STAND_INV_REST_DEG)) {
        snprintf(text, sizeof(text), "endpoint %u slot %u turned %.3g deg", endpoint, slot, turn);
        offend(inv, STAND_INV_AT_REST, text);
    }
}

void stand_inv_frozen_tick(stand_inv_t *inv, uint32_t tick, uint32_t endpoint, uint32_t slot, float owner_moved_m, float copy_moved_m,
                           bool excused) {
    if (!in_range(endpoint, slot)) {
        return;
    }
    uint32_t *still = &inv->still[endpoint][slot];
    *still = !excused && owner_moved_m > STAND_INV_MOVING_M && !(copy_moved_m >= STAND_INV_STILL_M) ? *still + 1u : 0u;
    note_worst(inv, STAND_INV_NOT_FROZEN, (double)*still);
    if (*still == STAND_INV_FROZEN_TICKS) {
        char text[STAND_INV_TEXT];
        snprintf(text, sizeof(text), "endpoint %u slot %u frozen while its owner moves, tick %u", endpoint, slot, tick);
        offend(inv, STAND_INV_NOT_FROZEN, text);
    }
}

void stand_inv_rare_tick(stand_inv_t *inv, uint32_t tick, uint32_t endpoint, uint32_t slot, bool agrees, bool excused, uint32_t window_ticks) {
    if (!in_range(endpoint, slot)) {
        return;
    }
    uint32_t *off = &inv->disagree[endpoint][slot];
    *off = excused || agrees ? 0u : *off + 1u;
    note_worst(inv, STAND_INV_RARE, (double)*off);
    if (*off == window_ticks + 1u) {
        char text[STAND_INV_TEXT];
        snprintf(text, sizeof(text), "endpoint %u slot %u rare block apart for %u ticks, tick %u", endpoint, slot, window_ticks + 1u, tick);
        offend(inv, STAND_INV_RARE, text);
    }
}

void stand_inv_effect(stand_inv_t *inv, const char *what, uint32_t due, uint32_t applied) {
    note_worst(inv, STAND_INV_EFFECTS_ONCE, (double)applied);
    if (applied != due) {
        char text[STAND_INV_TEXT];
        snprintf(text, sizeof(text), "%s applied %u times, due %u", what, applied, due);
        offend(inv, STAND_INV_EFFECTS_ONCE, text);
    }
}

void stand_inv_motion_tick(stand_inv_t *inv, uint32_t tick, uint32_t slot, const stand_inv_view_t *views, uint32_t count) {
    uint32_t owner = count, owners = 0;
    for (uint32_t e = 0; e < count; e++) {
        if (views[e].present && views[e].local) {
            owner = e;
            owners++;
        }
    }
    for (uint32_t e = 0; e < count; e++) {
        if (!views[e].present) {
            continue;
        }
        bool judged = owners == 1 && e != owner;
        float owner_moved = judged ? views[owner].sim_moved_m : 0.0f;
        stand_inv_frozen_tick(inv, tick, e, slot, owner_moved, views[e].drawn_moved_m, !judged || views[e].impaired || views[owner].impaired);
    }
}

bool stand_inv_rare_same(const stand_inv_rare_t *h, const stand_inv_rare_t *c) {
    if (!h->bound || !c->bound) {
        return h->bound == c->bound;
    }
    if (h->seat != c->seat || h->hold != c->hold || h->holder != c->holder || h->base_kinematic != c->base_kinematic || h->flags != c->flags ||
        h->data_size != c->data_size || (h->locks_known && c->locks_known && h->locks != c->locks)) {
        return false;
    }
    uint32_t size = h->data_size < sizeof(h->data) ? h->data_size : (uint32_t)sizeof(h->data);
    return memcmp(h->data, c->data, size) == 0;
}
