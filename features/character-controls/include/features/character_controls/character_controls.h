#ifndef CHARACTER_CONTROLS_H
#define CHARACTER_CONTROLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    float x, z, strength;
} character_planar_input_t;

typedef struct {
    float yaw, pitch;
} character_look_t;

typedef struct {
    uint32_t id;
    float x, y, dx, dy;
    bool down, pressed, released, over_ui;
} character_contact_t;

typedef struct {
    float stick_right, stick_top, stick_radius, dead_zone;
} character_touch_layout_t;

typedef struct {
    bool stick_active, look_active;
    uint32_t stick_id, look_id;
    float origin_x, origin_y, knob_x, knob_y;
    float move_right, move_forward, look_dx, look_dy;
} character_touch_t;

typedef struct {
    float right, forward;
    uint32_t pressed, held;
} character_input_t;

character_input_t character_merge_input(character_input_t first, character_input_t second);
character_planar_input_t character_planar_from_camera(float right, float forward, float yaw);
character_look_t character_look_delta(float dx, float dy, float yaw_gain, float pitch_gain, int sensitivity_pct);
void character_touch_step(character_touch_t *state, const character_contact_t *contacts, size_t count,
                          character_touch_layout_t layout);

#endif
