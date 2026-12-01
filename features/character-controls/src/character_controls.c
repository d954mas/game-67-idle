#include "features/character_controls/character_controls.h"

#include <math.h>

character_input_t character_merge_input(character_input_t first, character_input_t second) {
    return (character_input_t){
        .right = first.right + second.right, .forward = first.forward + second.forward,
        .pressed = first.pressed | second.pressed, .held = first.held | second.held,
    };
}

character_planar_input_t character_planar_from_camera(float right, float forward, float yaw) {
    const float cosine = cosf(yaw);
    const float sine = sinf(yaw);
    const float length = sqrtf(right * right + forward * forward);
    const float scale = 1.0F / fmaxf(1.0F, length);
    return (character_planar_input_t){
        .x = (cosine * right - sine * forward) * scale,
        .z = (-sine * right - cosine * forward) * scale,
        .strength = fminf(length, 1.0F),
    };
}

character_look_t character_look_delta(float dx, float dy, float yaw_gain, float pitch_gain, int sensitivity_pct) {
    const float scale = (float)sensitivity_pct / 100.0F;
    return (character_look_t){.yaw = -dx * yaw_gain * scale, .pitch = dy * pitch_gain * scale};
}

void character_touch_step(character_touch_t *state, const character_contact_t *contacts, size_t count,
                          character_touch_layout_t layout) {
    const character_contact_t *stick = NULL;
    const character_contact_t *look = NULL;
    state->look_dx = 0.0F;
    state->look_dy = 0.0F;
    for (size_t i = 0; i < count; ++i) {
        const character_contact_t *p = &contacts[i];
        if (p->pressed) { continue; }
        if (state->stick_active && p->id == state->stick_id && p->down) { stick = p; }
        if (state->look_active && p->id == state->look_id && (p->down || p->released)) {
            /* A release may carry displacement from the last motion event. */
            state->look_dx = p->dx;
            state->look_dy = p->dy;
            if (p->down) { look = p; }
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const character_contact_t *p = &contacts[i];
        if (!p->pressed || !p->down || p->over_ui) { continue; }
        if (p->x < layout.stick_right && p->y > layout.stick_top) {
            if (!stick) {
                stick = p;
                state->stick_id = p->id;
                state->origin_x = p->x;
                state->origin_y = p->y;
            }
        } else if (!look) {
            look = p;
            state->look_id = p->id;
        }
    }
    state->stick_active = stick != NULL;
    state->look_active = look != NULL;
    const float dx = stick ? stick->x - state->origin_x : 0.0F;
    const float dy = stick ? stick->y - state->origin_y : 0.0F;
    const float length = sqrtf(dx * dx + dy * dy);
    const float scale = layout.stick_radius / fmaxf(layout.stick_radius, length);
    state->knob_x = dx * scale;
    state->knob_y = dy * scale;
    state->move_right = length > layout.dead_zone ? state->knob_x / layout.stick_radius : 0.0F;
    state->move_forward = length > layout.dead_zone ? -state->knob_y / layout.stick_radius : 0.0F;
}
