#include "garment/bone_chain.h"
#include "unity.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *names[] = {"link0", "link1", "link2", "link3", "link4", "link5", "hips"};
static float rest[7][12];
static LinChainPreset preset;
static LinChains state;
static const float identity[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};

void setUp(void) {
    memset(rest, 0, sizeof rest);
    for (int j = 0; j < 7; j++) rest[j][0] = rest[j][5] = rest[j][10] = 1;
    for (int j = 0; j < 6; j++) rest[j][3] = 0.2F * (float)j, rest[j][7] = -(float)j;
    memset(&preset, 0, sizeof preset);
    preset.chain_count = 1;
    preset.step_hz = 120;
    preset.max_steps = 4;
    preset.teleport_distance = 2;
    preset.teleport_angle = 1;
    preset.chain[0] = (LinChainDef){
        .name = "skirt", .parent = "hips", .joint = {"link0", "link1", "link2", "link3", "link4", "link5"},
        .tail = {1.2F, -6, 0}, .out = {0, 0, 1}, .frequency = {3, 3}, .damping = {1, 1}, .limit = {3, 3, 3}, .blend = 1,
    };
}

void tearDown(void) {}

static int find_joint(void *user, const char *name) {
    (void)user;
    for (int i = 0; i < 7; i++) if (strcmp(names[i], name) == 0) return i;
    return -1;
}

static void pitch_x(float m[12]) {
    memset(m, 0, sizeof(float) * 12);
    m[0] = 1;
    m[6] = -1;
    m[9] = 1;
}

static void pitched_pose(float pose[7][12]) {
    memcpy(pose, rest, sizeof rest);
    for (int j = 0; j < 7; j++) pitch_x(pose[j]);
    for (int j = 0; j < 6; j++) pose[j][3] = 0.2F * (float)j, pose[j][11] = -(float)j;
}

static void step(const float (*pose)[12], const float world[16]) {
    memset(&state, 0, sizeof state);
    TEST_ASSERT_EQUAL_INT(0, lin_chains_bind(&state, &preset, find_joint, NULL, rest, 7));
    lin_chains_step(&state, world, pose, 7, 1.0F / 60.0F, NULL);
}

static void assert_within(float expected, float actual, float tolerance) {
    if (!(fabsf(actual - expected) < tolerance))
        fprintf(stderr, "expected=%g actual=%g tolerance=%g\n", (double)expected, (double)actual, (double)tolerance);
    TEST_ASSERT_TRUE(fabsf(actual - expected) < tolerance);
}

static void assert_rest_pose(void) {
    float posed[7][12];
    memcpy(posed, rest, sizeof posed);
    lin_chains_pose(&state, posed, 7);
    for (int j = 0; j < 6; j++)
        for (int i = 0; i < 12; i++) assert_within(rest[j][i], posed[j][i], 0.00001F);
}

static void test_default_gravity_frame_preserves_animated_pose(void) {
    step(rest, identity);
    TEST_ASSERT_EQUAL_INT(6, state.links[0]);
    assert_rest_pose();
}

static void test_gravity_frame_preserves_flared_rest_pose(void) {
    for (int k = 0; k < LIN_CHAIN_LINKS; k++) preset.chain[0].gravity_frame[k] = 1;
    step(rest, identity);
    assert_rest_pose();
}

static void test_pitched_torso_counter_rotates_the_hem_without_collapsing_flare(void) {
    preset.chain[0].gravity_frame[2] = preset.chain[0].gravity_frame[3] = 1;
    float pose[7][12];
    pitched_pose(pose);
    step(pose, identity);
    const float *head = state.out_model[0][3];
    assert_within(0.6F, head[3], 0.0001F);
    assert_within(-1, head[7], 0.0001F);
    assert_within(-2, head[11], 0.0001F);
}

static void test_world_yaw_keeps_the_hem_world_vertical(void) {
    preset.chain[0].gravity_frame[2] = preset.chain[0].gravity_frame[3] = 1;
    float pose[7][12];
    pitched_pose(pose);
    const float yaw[16] = {0,0,-1,0, 0,1,0,0, 1,0,0,0, 0,0,0,1};
    step(pose, yaw);
    const float *before = state.out_model[0][2], *after = state.out_model[0][3];
    const float local[3] = {after[3] - before[3], after[7] - before[7], after[11] - before[11]};
    const float world[3] = {
        yaw[0] * local[0] + yaw[4] * local[1] + yaw[8] * local[2],
        yaw[1] * local[0] + yaw[5] * local[1] + yaw[9] * local[2],
        yaw[2] * local[0] + yaw[6] * local[1] + yaw[10] * local[2],
    };
    assert_within(0, world[0], 0.0001F);
    assert_within(-1, world[1], 0.0001F);
    assert_within(-0.2F, world[2], 0.0001F);
}

static void test_six_link_output_is_finite(void) {
    for (int k = 0; k < LIN_CHAIN_LINKS; k++) preset.chain[0].gravity_frame[k] = 1;
    float pose[7][12];
    pitched_pose(pose);
    step(pose, identity);
    for (int k = 0; k < LIN_CHAIN_LINKS; k++)
        for (int i = 0; i < 12; i++) TEST_ASSERT_TRUE(isfinite(state.out_model[0][k][i]));
}

static void test_floor_clamp_compresses_the_output_axis(void) {
    for (int k = 1; k < LIN_CHAIN_LINKS; k++) preset.chain[0].joint[k] = NULL;
    rest[0][7] = 0.5F;
    preset.chain[0].tail[0] = 0.6F;
    preset.chain[0].tail[1] = -0.3F;
    preset.ground = 1;
    step(rest, identity);
    const float *o = state.out_model[0][0], *tail = state.tail_local[0];
    float tip[3], constrained[3], span[3];
    for (int i = 0; i < 3; i++) {
        tip[i] = o[i * 4 + 3] + o[i * 4] * tail[0] + o[i * 4 + 1] * tail[1] + o[i * 4 + 2] * tail[2];
        constrained[i] = preset.chain[0].tail[i] + state.out_offset[0][0][i];
        span[i] = constrained[i] - o[i * 4 + 3];
        assert_within(constrained[i], tip[i], 0.0001F);
    }
    TEST_ASSERT_TRUE(constrained[1] >= -0.0001F);
    TEST_ASSERT_TRUE(sqrtf(span[0] * span[0] + span[1] * span[1] + span[2] * span[2]) < state.length[0][0]);
    assert_within(0, o[3], 0.0001F);
    assert_within(0.5F, o[7], 0.0001F);
    for (int i = 0; i < 12; i++) TEST_ASSERT_TRUE(isfinite(o[i]));
}

static void test_floor_clamp_keeps_a_reachable_link_length(void) {
    for (int k = 1; k < LIN_CHAIN_LINKS; k++) preset.chain[0].joint[k] = NULL;
    rest[0][7] = -0.5F;
    preset.chain[0].tail[0] = 0.6F;
    preset.chain[0].tail[1] = -0.3F;
    preset.ground = 1;
    step(rest, identity);
    const float *o = state.out_model[0][0], *tail = state.tail_local[0];
    float tip[3], span[3];
    for (int i = 0; i < 3; i++) {
        tip[i] = o[i * 4 + 3] + o[i * 4] * tail[0] + o[i * 4 + 1] * tail[1] + o[i * 4 + 2] * tail[2];
        span[i] = tip[i] - o[i * 4 + 3];
    }
    TEST_ASSERT_TRUE(tip[1] >= -0.0001F);
    assert_within(state.length[0][0], sqrtf(span[0] * span[0] + span[1] * span[1] + span[2] * span[2]), 0.0001F);
    assert_within(-0.5F, o[7], 0.0001F);
}

static void test_unreachable_floor_clamp_stretches_the_affine_axis_to_its_tip(void) {
    for (int k = 1; k < LIN_CHAIN_LINKS; k++) preset.chain[0].joint[k] = NULL;
    rest[0][7] = -1;
    preset.chain[0].tail[0] = 0.6F;
    preset.chain[0].tail[1] = -0.3F;
    preset.ground = 1;
    step(rest, identity);
    const float *o = state.out_model[0][0], *tail = state.tail_local[0];
    float tip[3], constrained[3];
    for (int i = 0; i < 3; i++) {
        tip[i] = o[i * 4 + 3] + o[i * 4] * tail[0] + o[i * 4 + 1] * tail[1] + o[i * 4 + 2] * tail[2];
        constrained[i] = preset.chain[0].tail[i] + state.out_offset[0][0][i];
        assert_within(constrained[i], tip[i], 0.0001F);
    }
    TEST_ASSERT_TRUE(tip[1] >= -0.0001F);
    assert_within(-1, o[7], 0.0001F);
}

#if !GARMENT_CHAIN_SURFACE
static void test_compact_target_rejects_surface_contacts(void) {
    static const LinSurfaceSample sample = {0};
    static const LinSurfaceDef surface = {.samples = &sample};
    preset.surface = &surface;
    TEST_ASSERT_NOT_EQUAL(0, lin_chains_bind(&state, &preset, find_joint, NULL, rest, 7));
    TEST_ASSERT_FALSE(state.ready);
}
#endif

int main(void) {
    UNITY_BEGIN();
#if !GARMENT_CHAIN_SURFACE
    RUN_TEST(test_compact_target_rejects_surface_contacts);
#endif
    RUN_TEST(test_default_gravity_frame_preserves_animated_pose);
    RUN_TEST(test_gravity_frame_preserves_flared_rest_pose);
    RUN_TEST(test_pitched_torso_counter_rotates_the_hem_without_collapsing_flare);
    RUN_TEST(test_world_yaw_keeps_the_hem_world_vertical);
    RUN_TEST(test_six_link_output_is_finite);
    RUN_TEST(test_floor_clamp_compresses_the_output_axis);
    RUN_TEST(test_floor_clamp_keeps_a_reachable_link_length);
    RUN_TEST(test_unreachable_floor_clamp_stretches_the_affine_axis_to_its_tip);
    return UNITY_END();
}
