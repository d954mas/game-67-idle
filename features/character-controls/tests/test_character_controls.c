#include "features/character_controls/character_controls.h"

#include <math.h>
#include <stdio.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "line %d: %s\n", __LINE__, #test); return 1; } } while (0)

int main(void) {
    const character_input_t keys = {.right = 1, .pressed = 1, .held = 4};
    const character_input_t pad = {.right = -1, .forward = 0.5F, .pressed = 3, .held = 2};
    const character_input_t combined = character_merge_input(keys, pad);
    CHECK(combined.right == 0 && combined.forward == 0.5F && combined.pressed == 3 && combined.held == 6);
    const character_planar_input_t rotated = character_planar_from_camera(combined.right, combined.forward, 1.5707963F);
    CHECK(fabsf(rotated.x + 0.5F) < 0.0001F && fabsf(rotated.z) < 0.0001F && rotated.strength == 0.5F);
    const character_planar_input_t diagonal = character_planar_from_camera(1, 1, 0);
    CHECK(fabsf(hypotf(diagonal.x, diagonal.z) - 1.0F) < 0.0001F);

    const character_look_t full = character_look_delta(8, 12, 0.25F, 0.5F, 150);
    const character_look_t half = character_look_delta(4, 6, 0.25F, 0.5F, 150);
    CHECK(full.yaw == half.yaw * 2 && full.pitch == half.pitch * 2);
    CHECK(full.yaw == -3 && full.pitch == 9);

    const character_touch_layout_t layout = {.stick_right = 120, .stick_top = 20, .stick_radius = 40, .dead_zone = 4};
    character_touch_t state = {0};
    character_contact_t contacts[] = {
        {.id = 13, .x = 10, .y = 70, .pressed = true, .down = true, .over_ui = true},
        {.id = 42, .x = 100, .y = 70, .pressed = true, .down = true},
        {.id = 14, .x = 200, .y = 60, .pressed = true, .down = true},
    };
    character_touch_step(&state, contacts, 3, layout);
    CHECK(state.stick_id == 42 && state.look_id == 14 && state.move_right == 0);
    contacts[1] = (character_contact_t){.id = 14, .x = 90, .y = 60, .down = true, .over_ui = true, .dx = -110};
    contacts[2] = (character_contact_t){.id = 42, .x = 102, .y = 70, .down = true};
    character_touch_step(&state, contacts + 1, 2, layout);
    CHECK(state.move_right == 0 && state.look_dx == -110);
    contacts[1].down = false;
    contacts[1].released = true;
    contacts[1].dx = 3;
    contacts[2].x = 250;
    character_touch_step(&state, contacts + 1, 2, layout);
    CHECK(fabsf(state.move_right - 1.0F) < 0.0001F && state.look_dx == 3 && !state.look_active);
    character_touch_step(&state, NULL, 0, layout);
    CHECK(!state.stick_active && state.look_dx == 0 && state.move_right == 0);
    return 0;
}
