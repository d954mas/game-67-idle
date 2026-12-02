#define _CRT_SECURE_NO_WARNINGS
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "box3d/box3d.h"
#include "features/body_sync/body_sync_stand.h"
#include "features/coop_net/coop_session.h"
#include "stand_testing.h"
#include "stand_world.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static body_sync_scene_t scene;
static body_sync_scenario_t scenario;

/* The count is filled before it is read: in one call the order of arguments is unspecified. */
static const body_sync_scene_entry_t *scene_named(const char *name) {
    uint32_t count = 0;
    const body_sync_scene_entry_t *catalog = body_sync_scene_catalog(&count);
    return body_sync_scene_lookup(catalog, count, name);
}

static body_sync_stand_t *stand_for(const char *scene_name, uint32_t guests) {
    char text[256];
    snprintf(text, sizeof(text), "scenario build\nscene %s\nguests %u\nend 10t\nexpect no_stuck\n", scene_name, guests);
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    const body_sync_scene_entry_t *entry = scene_named(scene_name);
    TEST_ASSERT_NOT_NULL(entry);
    entry->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    return stand;
}

static void test_every_scene_builds_identically_on_every_endpoint(void) {
    uint32_t count = 0;
    const body_sync_scene_entry_t *catalog = body_sync_scene_catalog(&count);
    for (uint32_t i = 0; i < count; i++) {
        body_sync_stand_t *stand = stand_for(catalog[i].name, 3);
        TEST_ASSERT_EQUAL_UINT32(4, body_sync_stand_endpoint_count(stand));
        uint64_t first = body_sync_stand_world_hash(stand, 0);
        TEST_ASSERT_TRUE(first != 0);
        for (uint32_t e = 1; e < 4; e++) {
            TEST_ASSERT_EQUAL_UINT64_MESSAGE(first, body_sync_stand_world_hash(stand, e), catalog[i].name);
        }
        TEST_ASSERT_EQUAL_UINT32(body_sync_stand_body_count(stand, 0), body_sync_stand_body_count(stand, 3));
        body_sync_stand_destroy(stand);
    }
}

/* A prop's damping is built into every endpoint's world and seen by the world hash. */
static void test_damping_is_built_and_hashed(void) {
    body_sync_stand_t *plain = stand_for("two_chars_item", 1);
    uint64_t plain_hash = body_sync_stand_world_hash(plain, 0);
    body_sync_stand_destroy(plain);
    body_sync_error_t error;
    scene_named("two_chars_item")->build(&scene);
    scene.bodies[1].linear_damping = 0.1f;
    scene.bodies[1].angular_damping = 0.3f;
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *damped = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(damped, error.text);
    TEST_ASSERT_TRUE(body_sync_stand_world_hash(damped, 0) != plain_hash);
    TEST_ASSERT_EQUAL_UINT64(body_sync_stand_world_hash(damped, 0), body_sync_stand_world_hash(damped, 1));
    body_sync_stand_destroy(damped);
}

static void test_view_walks_one_endpoint(void) {
    body_sync_stand_t *stand = stand_for("two_chars_item", 1);
    body_sync_stand_tick(stand);
    uint32_t characters = 0, copies = 0, statics = 0;
    for (uint32_t e = 0; e < 2; e++) {
        for (uint32_t i = 0; i < body_sync_stand_body_count(stand, e); i++) {
            body_sync_body_view_t v;
            TEST_ASSERT_TRUE(body_sync_stand_body(stand, e, i, &v));
            TEST_ASSERT_TRUE(isfinite(v.position[0]) && isfinite(v.position[1]) && isfinite(v.position[2]));
            float norm = v.rotation[0] * v.rotation[0] + v.rotation[1] * v.rotation[1] + v.rotation[2] * v.rotation[2] + v.rotation[3] * v.rotation[3];
            TEST_ASSERT_TRUE(fabsf(norm - 1.0f) < 1e-3f);
            TEST_ASSERT_NOT_NULL(v.name);
            characters += (v.flags & BODY_SYNC_VIEW_CHARACTER) ? 1u : 0u;
            statics += (v.flags & BODY_SYNC_VIEW_STATIC) ? 1u : 0u;
            if ((v.flags & BODY_SYNC_VIEW_CHARACTER) && (v.flags & BODY_SYNC_VIEW_COPY)) {
                copies++;
                TEST_ASSERT_TRUE(v.player != e);
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT32(4, characters); /* two players drawn on two endpoints */
    TEST_ASSERT_EQUAL_UINT32(2, copies);     /* each endpoint draws the other's player as a copy */
    TEST_ASSERT_EQUAL_UINT32(2, statics);
    body_sync_body_view_t v;
    TEST_ASSERT_FALSE(body_sync_stand_body(stand, 0, 9999, &v));
    TEST_ASSERT_FALSE(body_sync_stand_body(stand, 7, 0, &v));
    body_sync_stand_destroy(stand);
}

static char *run_two_walk(size_t *size, const body_sync_report_t **report_out, body_sync_stand_t **keep) {
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_load(BODY_SYNC_SCENARIOS_DIR "/two_walk.scn", &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario, .series = true};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    body_sync_stand_write_json(stand, NULL, 0, size);
    char *json = malloc(*size + 1);
    TEST_ASSERT_TRUE(body_sync_stand_write_json(stand, json, *size + 1, size));
    if (report_out) {
        *report_out = report;
    }
    if (keep) {
        *keep = stand;
    } else {
        body_sync_stand_destroy(stand);
    }
    return json;
}

static void test_two_walk_runs_on_the_stub_and_writes_metrics(void) {
    size_t size = 0;
    const body_sync_report_t *report;
    body_sync_stand_t *stand;
    char *json = run_two_walk(&size, &report, &stand);
    TEST_ASSERT_TRUE(report->ticks > 60);
    TEST_ASSERT_EQUAL_UINT32(1, report->guest_count);
    const body_sync_guest_metrics_t *g = &report->guests[0];
    TEST_ASSERT_TRUE(isfinite(g->divergence_p95_m) && g->divergence_p95_m >= 0.0 && g->divergence_p95_m <= g->divergence_max_m + 1e-9);
    double down = 0.0;
    for (uint32_t k = 0; k < BODY_SYNC_KINDS_ALL; k++) {
        down += g->to_guest.mean_bytes_per_s[k];
    }
    TEST_ASSERT_TRUE(down > 0.0);
    for (uint32_t i = 0; i < report->check_count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(report->checks[i].passed, report->checks[i].detail);
    }
    TEST_ASSERT_TRUE(report->passed);
    TEST_ASSERT_TRUE(body_sync_stand_save_json(stand, "two_walk_in_process.json", NULL));
    FILE *file = fopen("two_walk_in_process.json", "rb");
    TEST_ASSERT_NOT_NULL(file);
    fseek(file, 0, SEEK_END);
    TEST_ASSERT_EQUAL_INT64((long)size, ftell(file));
    fclose(file);
    TEST_ASSERT_NOT_NULL(strstr(json, "\"schema\":\"body_sync.metrics.v2\""));
    body_sync_stand_destroy(stand);
    free(json);
}

static void test_one_seed_twice_in_one_process_gives_equal_metrics(void) {
    size_t a_size = 0, b_size = 0;
    char *a = run_two_walk(&a_size, NULL, NULL);
    char *b = run_two_walk(&b_size, NULL, NULL);
    TEST_ASSERT_EQUAL_size_t(a_size, b_size);
    TEST_ASSERT_EQUAL_MEMORY(a, b, a_size);
    free(a);
    free(b);
}

/* A character's facing and activity reach the other endpoint through the seam: the guest draws
   the host's player turned where it walked, and the host sees the guest's carry, throw and punch. */
static void test_facing_and_activity_travel_to_the_other_endpoint(void) {
    const char *text = "scenario facing\nscene two_chars_item\nguests 1\nsettle 1s\n"
                       "p0 walk -5 0\n"
                       "p1 walk box\np1 grab box\np1 wait 300ms\np1 throw 4 0.5 -3\np1 punch\n"
                       "expect no_stuck\n";
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named("two_chars_item")->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    uint32_t seen[2][2] = {{0, 0}, {0, 0}}; /* [endpoint][player]: a bit per activity */
    float turn[2][4] = {{0}};               /* p0's rotation on each endpoint at the end */
    bool more = true;
    for (uint32_t tick = 0; more && tick < 1200; tick++) {
        more = body_sync_stand_tick(stand);
        for (uint32_t e = 0; e < 2; e++) {
            for (uint32_t i = 0; i < body_sync_stand_body_count(stand, e); i++) {
                body_sync_body_view_t v;
                TEST_ASSERT_TRUE(body_sync_stand_body(stand, e, i, &v));
                if (!(v.flags & BODY_SYNC_VIEW_CHARACTER)) {
                    TEST_ASSERT_EQUAL_INT(BODY_SYNC_ACTIVITY_NONE, v.activity);
                    continue;
                }
                TEST_ASSERT_TRUE(v.activity >= BODY_SYNC_ACTIVITY_IDLE && v.activity <= BODY_SYNC_ACTIVITY_PUNCH);
                seen[e][v.player] |= 1u << v.activity;
                if (v.player == 0) {
                    memcpy(turn[e], v.rotation, sizeof(turn[e]));
                }
            }
        }
    }
    TEST_ASSERT_FALSE(more);
    TEST_ASSERT_TRUE(seen[1][0] & (1u << BODY_SYNC_ACTIVITY_WALK));
    TEST_ASSERT_TRUE(seen[1][0] & (1u << BODY_SYNC_ACTIVITY_IDLE));
    TEST_ASSERT_TRUE(seen[0][1] & (1u << BODY_SYNC_ACTIVITY_CARRY));
    TEST_ASSERT_TRUE(seen[0][1] & (1u << BODY_SYNC_ACTIVITY_THROW));
    TEST_ASSERT_TRUE(seen[0][1] & (1u << BODY_SYNC_ACTIVITY_PUNCH));
    /* p0 started facing +X and walked to -X: a yaw of -90 degrees, the same on both. */
    /* q and -q are one rotation (a smallest-three reader may return either): compare by the dot. */
    TEST_ASSERT_TRUE(fabsf(fabsf(turn[0][1]) - 0.7071f) < 0.02f && turn[0][1] * turn[0][3] < 0.0f);
    float dot = turn[0][0] * turn[1][0] + turn[0][1] * turn[1][1] + turn[0][2] * turn[1][2] + turn[0][3] * turn[1][3];
    TEST_ASSERT_TRUE(fabsf(dot) > 0.9995f);
    body_sync_stand_destroy(stand);
}

static void test_create_refuses_what_the_scene_lacks(void) {
    const char *texts[] = {
        "scenario x\nscene two_chars_item\np1 grab nothing_here\nexpect no_stuck\n",
        "scenario x\nscene stack10\nguests 1\np1 drop\nexpect no_stuck\n",
        "scenario x\nscene glass_door\np0 recall floor\nexpect no_stuck\n", /* a static body is never bound */
        "scenario x\nscene glass_door\np0 remove floor\nexpect no_stuck\n",
        "scenario x\nscene glass_door\np0 recall rock_a to 0 0.2 500\nexpect no_stuck\n", /* past the scene's bounds */
    };
    const char *scenes[] = {"two_chars_item", "two_chars_item", "glass_door", "glass_door", "glass_door"};
    for (int i = 0; i < 5; i++) {
        body_sync_error_t error;
        TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(texts[i], strlen(texts[i]), &scenario, &error), error.text);
        scene_named(scenes[i])->build(&scene);
        body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
        TEST_ASSERT_NULL(body_sync_stand_create(&config, &error));
        TEST_ASSERT_TRUE(error.text[0] != '\0');
    }
}

static bool plant_hold_fixed;        /* --plant-hold-fixed: the hold case must fail */
static bool plant_heavy_throw_light; /* --plant-heavy-throw-light: the heavy throw case must fail */

/* Whether any shape of `body` overlaps the character's capsule grown by `margin`. Measured in the
   body's frame by Box3D, not by the hold point's arithmetic. */
static bool overlaps_capsule(b3BodyId body, b3BodyId character, float margin) {
    b3ShapeId her;
    TEST_ASSERT_EQUAL_INT(1, b3Body_GetShapes(character, &her, 1));
    TEST_ASSERT_EQUAL_INT(b3_capsuleShape, b3Shape_GetType(her));
    b3Capsule cap = b3Shape_GetCapsule(her);
    b3Vec3 at = b3Body_GetPosition(body), centre = b3Body_GetPosition(character);
    b3Vec3 off = {centre.x - at.x, centre.y - at.y, centre.z - at.z};
    const b3Vec3 points[2] = {{off.x + cap.center1.x, off.y + cap.center1.y, off.z + cap.center1.z},
                              {off.x + cap.center2.x, off.y + cap.center2.y, off.z + cap.center2.z}};
    b3ShapeProxy proxy = {.points = points, .count = 2, .radius = cap.radius + margin};
    b3Transform frame = {.p = {0.0f, 0.0f, 0.0f}, .q = b3Body_GetRotation(body)};
    b3ShapeId shapes[4];
    int count = b3Body_GetShapes(body, shapes, 4);
    for (int i = 0; i < count; i++) {
        switch (b3Shape_GetType(shapes[i])) {
        case b3_sphereShape: {
            b3Sphere sphere = b3Shape_GetSphere(shapes[i]);
            if (b3OverlapSphere(&sphere, frame, &proxy)) {
                return true;
            }
            break;
        }
        case b3_capsuleShape: {
            b3Capsule capsule = b3Shape_GetCapsule(shapes[i]);
            if (b3OverlapCapsule(&capsule, frame, &proxy)) {
                return true;
            }
            break;
        }
        case b3_hullShape:
            if (b3OverlapHull(b3Shape_GetHull(shapes[i]), frame, &proxy)) {
                return true;
            }
            break;
        default:
            TEST_FAIL_MESSAGE("a held shape the check cannot measure");
        }
    }
    return false;
}

/* Every grabbable body of every catalog scene, held by every player at several facings, is clear
   of her capsule by a millimetre, the stand's rule (the game's heavy hold sits inside her
   capsule): a body let go never starts inside its holder. */
static void test_a_held_body_never_overlaps_its_holder(void) {
    uint32_t count = 0, held = 0, deep = 0;
    const body_sync_scene_entry_t *catalog = body_sync_scene_catalog(&count);
    const float yaws[] = {0.0f, 0.7f, 1.9f, 3.1f, -2.4f};
    static stand_world_t w;
    for (uint32_t i = 0; i < count; i++) {
        catalog[i].build(&scene);
        body_sync_error_t error;
        TEST_ASSERT_TRUE_MESSAGE(stand_world_build(&w, &scene, scene.player_count, &error), error.text);
        if (plant_hold_fixed) {
            stand_testing_plant_hold_forward(&w, 0.6f);
        }
        for (uint8_t p = 0; p < scene.player_count; p++) {
            for (uint32_t slot = 0; slot < scene.body_count; slot++) {
                const body_sync_body_desc_t *b = &scene.bodies[slot];
                if (!(b->flags & BODY_SYNC_BODY_GRABBABLE)) {
                    continue;
                }
                for (size_t k = 0; k < sizeof(yaws) / sizeof(yaws[0]); k++) {
                    stand_character_t c;
                    stand_character_init(&c, &w, p);
                    TEST_ASSERT_TRUE(c.present);
                    c.yaw = yaws[k];
                    stand_character_attach(&c, &w, stand_world_id(&w, slot));
                    stand_character_tick(&c, &w);
                    char what[96];
                    snprintf(what, sizeof(what), "%s: %s held by p%u at yaw %.1f", scene.name, b->name, (unsigned)p, (double)yaws[k]);
                    TEST_ASSERT_FALSE_MESSAGE(overlaps_capsule(w.slots[slot].body, w.slots[c.slot].body, 0.001f), what);
                    held++;
                    deep += (b->shape == BODY_SYNC_SHAPE_BOX ? b->size[2] : b->size[0]) >= scene.character.radius ? 1u : 0u;
                    stand_character_release(&c, &w, NULL);
                }
            }
        }
        stand_world_destroy(&w);
    }
    TEST_ASSERT_TRUE(held > 0);
    TEST_ASSERT_TRUE(deep > 0); /* a body at least as deep as her radius was among them */
}

/* p0 walks from -3 -1.5 to the cabinet, lifts it and throws it with `throw_line`. */
static body_sync_stand_t *heavy_throw_stand(const char *throw_line) {
    char text[512];
    snprintf(text, sizeof(text),
             "scenario heavy_throw\nscene cabinet_mug\nguests 1\nsettle 2s\n"
             "p0 walk cabinet\np0 grab cabinet as lift\np0 wait 300ms\n%s as throw\n"
             "expect result lift granted\nexpect result throw done\n",
             throw_line);
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named("cabinet_mug")->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    return stand;
}

/* A heavy throw leaves at the game's heavy speed on the floor plane, inside its range, with its
   lift; a light throw's would be about twice that. The point is to her side and behind her, so
   she turns first and the metre-wide cabinet leaves from her new facing, never through her. Read
   off the host's world after the release. */
static void test_a_heavy_throw_flies_at_the_games_heavy_speed(void) {
    body_sync_stand_t *stand = heavy_throw_stand("p0 throw -2 1 3");
    const body_sync_character_tuning_t *t = &scene.character;
    if (plant_heavy_throw_light) {
        stand_testing_plant_heavy_throw_light(stand);
    }
    stand_world_t *w = stand_testing_world(stand, 0);
    uint32_t cabinet = UINT32_MAX, her = scene.body_count;
    for (uint32_t slot = 0; slot < scene.body_count; slot++) {
        cabinet = strcmp(scene.bodies[slot].name, "cabinet") == 0 ? slot : cabinet;
    }
    TEST_ASSERT_TRUE(cabinet != UINT32_MAX);
    bool was_held = false, swept = false;
    uint32_t since = 0;
    float floor_speed = 0.0f, up = 0.0f;
    for (uint32_t tick = 0; tick < 1200 && since < 30 && body_sync_stand_tick(stand); tick++) {
        bool held_now = b3Body_GetType(w->slots[cabinet].body) == b3_kinematicBody;
        if (was_held && !held_now) {
            b3Vec3 v = b3Body_GetLinearVelocity(w->slots[cabinet].body);
            floor_speed = sqrtf(v.x * v.x + v.z * v.z);
            up = v.y + STAND_GRAVITY * STAND_DT; /* one step of gravity since the release */
            since = 1;
        } else if (since > 0) {
            since++;
        }
        swept = swept || (since > 0 && overlaps_capsule(w->slots[cabinet].body, w->slots[her].body, 0.0f));
        was_held = held_now;
    }
    TEST_ASSERT_TRUE_MESSAGE(since > 0, "the cabinet was never held and let go");
    char what[96];
    snprintf(what, sizeof(what), "heavy throw at %.2f m/s on the floor plane", (double)floor_speed);
    TEST_ASSERT_TRUE_MESSAGE(floor_speed >= t->heavy_throw_speed - 0.01f && floor_speed <= t->heavy_throw_speed_max + 0.01f, what);
    TEST_ASSERT_TRUE(up > 0.0f && up <= t->heavy_throw_lift + 0.01f);
    TEST_ASSERT_FALSE_MESSAGE(swept, "the thrown cabinet swept through her capsule");
    body_sync_stand_destroy(stand);
}

/* A heavy throw that names a speed outside the game's range fails, and so does its scene. */
static void test_a_heavy_throw_at_a_speed_outside_the_range_fails(void) {
    const char *lines[] = {"p0 throw -2 1 3 speed 9", "p0 throw -2 1 3 speed 4"};
    for (int i = 0; i < 2; i++) {
        body_sync_stand_t *stand = heavy_throw_stand(lines[i]);
        const body_sync_report_t *r = body_sync_stand_run(stand);
        TEST_ASSERT_FALSE_MESSAGE(r->passed, lines[i]);
        bool failed = false;
        for (uint32_t k = 0; k < r->action_count; k++) {
            failed = failed || (strcmp(r->actions[k].label, "throw") == 0 && r->actions[k].outcome == BODY_SYNC_OUTCOME_FAILED);
        }
        TEST_ASSERT_TRUE_MESSAGE(failed, lines[i]);
        body_sync_stand_destroy(stand);
    }
}

/* The heavy class is read from a grabbable body's mass, so a scene must state it. */
static void test_a_grabbable_body_without_its_mass_is_refused(void) {
    scene_named("cabinet_mug")->build(&scene);
    body_sync_error_t error;
    TEST_ASSERT_TRUE(body_sync_scene_validate(&scene, &error));
    scene.bodies[body_sync_scene_find_body(&scene, "mug")].mass = 0.0f;
    scene.bodies[body_sync_scene_find_body(&scene, "mug")].density = 500.0f;
    TEST_ASSERT_FALSE(body_sync_scene_validate(&scene, &error));
}

static uint64_t seam_sent(const body_sync_traffic_t *t) {
    uint64_t all = 0;
    for (int k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
        all += t->sent_bytes[k];
    }
    return all;
}

/* The overlay's numbers agree with each other: every body has one owner, the seam's bytes ride
   inside the session's, counters only grow, and the text names every field. */
static void test_net_stats_add_up_and_format_every_field(void) {
    body_sync_stand_t *stand = stand_for("two_chars_item", 3);
    for (int t = 0; t < 10; t++) {
        body_sync_stand_tick(stand);
    }
    static coop_session_stats_t before[4];
    static body_sync_stats_t seam_before[4];
    double t0[4];
    for (uint32_t e = 0; e < 4; e++) {
        TEST_ASSERT_TRUE(body_sync_stand_net_stats(stand, e, &before[e], &seam_before[e], &t0[e]));
    }
    body_sync_stand_destroy(stand);
    char text[4096];
    for (uint32_t e = 0; e < 4; e++) {
        const coop_session_stats_t *c = &before[e];
        const body_sync_census_t *census = &seam_before[e].census;
        uint32_t owned = 0;
        for (int seat = 0; seat < BODY_SYNC_SEATS_MAX; seat++) {
            owned += census->owned[seat];
        }
        TEST_ASSERT_EQUAL_UINT32(census->bound, owned);
        TEST_ASSERT_TRUE(census->bound > 0 && census->local <= census->bound);
        TEST_ASSERT_TRUE(census->jumps > 0 ? (double)census->jump_max_m <= census->jump_sum_m + 1e-6 : census->jump_sum_m == 0.0);
        for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
            TEST_ASSERT_EQUAL(e == 0 ? (seat >= 1 && seat <= 3) : seat == 0, c->path[seat]);
            if (!c->path[seat]) {
                continue;
            }
            TEST_ASSERT_TRUE(seam_before[e].path[seat]);
            uint64_t session_sent = c->seats[seat].sent_bytes[COOP_LANE_STATE] + c->seats[seat].sent_bytes[COOP_LANE_RECORDS];
            TEST_ASSERT_TRUE_MESSAGE(seam_sent(&seam_before[e].traffic[seat]) <= session_sent, "the seam's bytes ride inside the session's");
        }
        coop_session_stats_format(text, sizeof(text), c, NULL, 0.0);
        static const char *const coop_fields[] = {"net ", "rtt", "loss", "queue rel", "unrel", " up ", " down ", "state", "rec", "base", "packets sent", "recv", "stale"};
        for (size_t i = 0; i < sizeof(coop_fields) / sizeof(coop_fields[0]); i++) {
            TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, coop_fields[i]), coop_fields[i]);
        }
        body_sync_stats_format(text, sizeof(text), &seam_before[e], NULL, 0.0);
        static const char *const seam_fields[] = {"bodies", "local", "owned", " h ", "g1", "offset corrections (hidden)", "mean", "max", "seam out", "seam in", "hdr", "copy", "sim",
                                                  "held", "auth", "takes", "refused", "reclaims", "returns", "stale", "rejected", "bad", "deferred"};
        for (size_t i = 0; i < sizeof(seam_fields) / sizeof(seam_fields[0]); i++) {
            TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, seam_fields[i]), seam_fields[i]);
        }
        /* Compact: one line a path, then bodies and corrections. */
        uint32_t lines = 0;
        coop_session_stats_format_compact(text, sizeof(text), c, NULL, 0.0);
        for (const char *p = text; *p; p++) {
            lines += *p == '\n';
        }
        TEST_ASSERT_EQUAL_UINT32(e == 0 ? 3u : 1u, lines);
        static const char *const compact_fields[] = {" ms", "%", "dn ", " up ", " q "};
        for (size_t i = 0; i < sizeof(compact_fields) / sizeof(compact_fields[0]); i++) {
            TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, compact_fields[i]), compact_fields[i]);
        }
        TEST_ASSERT_NOT_NULL(strstr(text, e == 0 ? "g3 " : "h "));
        body_sync_stats_format_compact(text, sizeof(text), &seam_before[e], NULL, 0.0);
        static const char *const seam_compact[] = {"bodies", "local", " h ", " g1 ", " g3 ", "offset corrections (hidden)", "max"};
        for (size_t i = 0; i < sizeof(seam_compact) / sizeof(seam_compact[0]); i++) {
            TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, seam_compact[i]), seam_compact[i]);
        }
    }
}

/* A rate printed as " -1.0": a counter that went back read as traffic. */
static bool shows_negative(const char *text) {
    for (const char *p = strstr(text, " -"); p; p = strstr(p + 1, " -")) {
        if (p[2] >= '0' && p[2] <= '9') {
            return true;
        }
    }
    return false;
}

/* A seam replaced between two samples can pass the old correction count with a smaller sum: no
   negative mean. An interval that is not a positive finite number gives totals, and totals of
   kinds near the top of the counter never wrap. */
static void test_seam_stats_format_guards_its_arithmetic(void) {
    static body_sync_stats_t before, now;
    before.census.jumps = 1;
    before.census.jump_sum_m = 100.0;
    now.census.jumps = 2;
    now.census.jump_sum_m = 2.0;
    char text[2048];
    body_sync_stats_format(text, sizeof(text), &now, &before, 1.0);
    TEST_ASSERT_FALSE_MESSAGE(shows_negative(text), text);
    body_sync_stats_format_compact(text, sizeof(text), &now, &before, 1.0);
    TEST_ASSERT_FALSE_MESSAGE(shows_negative(text), text);
    now.path[1] = before.path[1] = true;
    now.traffic[1].sent_bytes[0] = 5000;
    body_sync_stats_format(text, sizeof(text), &now, &before, (double)INFINITY);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "KB/s"), text);
    now.traffic[1].sent_bytes[0] = UINT64_MAX;
    now.traffic[1].sent_bytes[1] = 1;
    body_sync_stats_format(text, sizeof(text), &now, NULL, 0.0);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(text, "seam out total 18446744073709551615 B"), text);
    /* A subnormal interval passes as positive and finite, yet a rate over it overflows. */
    now.traffic[1].sent_bytes[0] = 5000;
    now.traffic[1].sent_bytes[1] = 0;
    now.census.jump_sum_m = 200.0;
    body_sync_stats_format(text, sizeof(text), &now, &before, 1e-310);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "inf"), text);
    body_sync_stats_format_compact(text, sizeof(text), &now, &before, 1e-310);
    TEST_ASSERT_NULL_MESSAGE(strstr(text, "inf"), text);
}

/* Rates come from the change between two samples: never negative, and a counter that started
   over (a seat taken again) shows totals rather than a negative rate. */
static void test_net_stats_rates_never_go_negative(void) {
    body_sync_stand_t *stand = stand_for("two_chars_item", 1);
    static coop_session_stats_t a, b;
    static body_sync_stats_t sa, sb;
    double ta, tb;
    TEST_ASSERT_TRUE(body_sync_stand_net_stats(stand, 0, &a, &sa, &ta));
    for (int t = 0; t < 10; t++) {
        body_sync_stand_tick(stand);
    }
    TEST_ASSERT_TRUE(body_sync_stand_net_stats(stand, 0, &b, &sb, &tb));
    body_sync_stand_destroy(stand);
    TEST_ASSERT_TRUE(tb > ta);
    for (int lane = 0; lane < COOP_LANE_COUNT; lane++) {
        TEST_ASSERT_TRUE(b.seats[1].sent_bytes[lane] >= a.seats[1].sent_bytes[lane]);
    }
    char text[4096];
    coop_session_stats_format(text, sizeof(text), &b, &a, tb - ta);
    TEST_ASSERT_NOT_NULL(strstr(text, "KB/s"));
    TEST_ASSERT_FALSE(shows_negative(text));
    coop_session_stats_format(text, sizeof(text), &a, &b, tb - ta); /* counters that went back: totals */
    TEST_ASSERT_NOT_NULL(strstr(text, "total"));
    TEST_ASSERT_FALSE(shows_negative(text));
    coop_session_stats_format_compact(text, sizeof(text), &b, &a, tb - ta);
    TEST_ASSERT_NOT_NULL(strstr(text, "KB/s"));
    TEST_ASSERT_FALSE(shows_negative(text));
    coop_session_stats_format_compact(text, sizeof(text), &a, &b, tb - ta);
    TEST_ASSERT_NULL(strstr(text, "KB/s"));
    TEST_ASSERT_FALSE(shows_negative(text));
    body_sync_stats_format(text, sizeof(text), &sb, &sa, tb - ta);
    TEST_ASSERT_NOT_NULL(strstr(text, "KB/s"));
    TEST_ASSERT_FALSE(shows_negative(text));
    body_sync_stats_format_compact(text, sizeof(text), &sb, &sa, tb - ta);
    TEST_ASSERT_NOT_NULL(strstr(text, "/s"));
    TEST_ASSERT_FALSE(shows_negative(text));
    /* Truncation keeps the text terminated and reports what was written. */
    char small[16];
    uint32_t n = body_sync_stats_format(small, sizeof(small), &sb, &sa, tb - ta);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)strlen(small), n);
    TEST_ASSERT_TRUE(n < sizeof(small));
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        plant_hold_fixed = plant_hold_fixed || strcmp(argv[i], "--plant-hold-fixed") == 0;
        plant_heavy_throw_light = plant_heavy_throw_light || strcmp(argv[i], "--plant-heavy-throw-light") == 0;
    }
    UNITY_BEGIN();
    RUN_TEST(test_every_scene_builds_identically_on_every_endpoint);
    RUN_TEST(test_damping_is_built_and_hashed);
    RUN_TEST(test_view_walks_one_endpoint);
    RUN_TEST(test_two_walk_runs_on_the_stub_and_writes_metrics);
    RUN_TEST(test_one_seed_twice_in_one_process_gives_equal_metrics);
    RUN_TEST(test_facing_and_activity_travel_to_the_other_endpoint);
    RUN_TEST(test_create_refuses_what_the_scene_lacks);
    RUN_TEST(test_a_held_body_never_overlaps_its_holder);
    RUN_TEST(test_a_heavy_throw_flies_at_the_games_heavy_speed);
    RUN_TEST(test_a_heavy_throw_at_a_speed_outside_the_range_fails);
    RUN_TEST(test_a_grabbable_body_without_its_mass_is_refused);
    RUN_TEST(test_net_stats_add_up_and_format_every_field);
    RUN_TEST(test_net_stats_rates_never_go_negative);
    RUN_TEST(test_seam_stats_format_guards_its_arithmetic);
    return UNITY_END();
}
