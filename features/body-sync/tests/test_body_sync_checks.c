#define _CRT_SECURE_NO_WARNINGS
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "features/body_sync/body_sync_stand.h"
#include "body_sync_plant.h"
#include "stand_testing.h"
#include "unity.h"

/* Each check must fail on a defect planted after a clean run, or it may pass on nothing. */

void setUp(void) {}
void tearDown(void) {}

static body_sync_scene_t scene;
static body_sync_scenario_t scenario;

static const body_sync_scene_entry_t *scene_named(const char *name) {
    uint32_t count = 0;
    const body_sync_scene_entry_t *catalog = body_sync_scene_catalog(&count);
    return body_sync_scene_lookup(catalog, count, name);
}

static body_sync_stand_t *run(const char *text) {
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    for (uint32_t i = 0; i < report->check_count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(report->checks[i].passed, report->checks[i].detail);
    }
    return stand;
}

/* The check on `line` fails after planting, and its detail says `why`. */
static void fails(body_sync_stand_t *stand, uint32_t line, const char *why) {
    const body_sync_report_t *report = body_sync_stand_report(stand);
    for (uint32_t i = 0; i < report->check_count; i++) {
        if (report->checks[i].line == line) {
            TEST_ASSERT_FALSE_MESSAGE(report->checks[i].passed, why);
            TEST_ASSERT_NOT_NULL_MESSAGE(strstr(report->checks[i].detail, why), report->checks[i].detail);
            TEST_ASSERT_FALSE(report->passed);
            return;
        }
    }
    TEST_FAIL_MESSAGE("no check on that line");
}

/* return_rest.scn derives its return_jump bound; a return that draws the host's picture or the
   thrower's 10 cm off, ten times it, fails there, by the plant and at most the bound more. */
static body_sync_stand_t *run_return(uint32_t endpoint, float metres) {
    char path[512];
    snprintf(path, sizeof(path), "%s/return_rest.scn", BODY_SYNC_SCENARIOS_DIR);
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_load(path, &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    if (metres > 0.0f) {
        stand_testing_plant_return_place(stand, endpoint, metres);
    }
    body_sync_stand_run(stand);
    return stand;
}

static uint32_t metric_line(body_sync_stand_t *stand, const char *name) {
    const body_sync_report_t *r = body_sync_stand_report(stand);
    for (uint32_t i = 0; i < r->check_count; i++) {
        if (strcmp(r->checks[i].detail, name) == 0) {
            return r->checks[i].line;
        }
    }
    TEST_FAIL_MESSAGE("no such metric check");
    return 0;
}

/* A shipped scenario run as it is, or with every endpoint's render offsets planted never to close. */
static body_sync_stand_t *run_offset_holds(const char *name, bool holds) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.scn", BODY_SYNC_SCENARIOS_DIR, name);
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_load(path, &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    for (uint32_t e = 0; holds && e <= scenario.guests; e++) {
        body_sync_plant_offset_holds(stand_testing_sync(stand, e));
    }
    body_sync_stand_run(stand);
    return stand;
}

/* A shipped cue scenario with `plants` applied before it runs. */
typedef enum cue_plant {
    CUE_PLANT_ECHO = 1u << 0,      /* every endpoint plays its own cue again when the host's copy comes */
    CUE_PLANT_DEDUP_OFF = 1u << 1, /* every endpoint plays copies and older cues its window saw */
    CUE_PLANT_REPLAY = 1u << 2,    /* the host and the slowest guest take each cue record twice, late */
} cue_plant_t;

static body_sync_stand_t *run_cues(const char *name, uint32_t plants) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.scn", BODY_SYNC_SCENARIOS_DIR, name);
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_load(path, &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    if (plants & CUE_PLANT_ECHO) {
        stand_testing_plant_cue_echo(stand);
    }
    if (plants & CUE_PLANT_DEDUP_OFF) {
        stand_testing_plant_cue_dedup_off(stand);
    }
    if (plants & CUE_PLANT_REPLAY) {
        stand_testing_plant_cue_replay(stand, 0);
        stand_testing_plant_cue_replay(stand, scenario.guests);
    }
    body_sync_stand_run(stand);
    return stand;
}

static uint32_t cues_line(body_sync_stand_t *stand) {
    const body_sync_report_t *r = body_sync_stand_report(stand);
    for (uint32_t i = 0; i < r->check_count; i++) {
        if (r->checks[i].kind == BODY_SYNC_EXPECT_CUES_ONCE) {
            return r->checks[i].line;
        }
    }
    TEST_FAIL_MESSAGE("no cues_once check");
    return 0;
}

static const char *cue_scenarios[] = {"cues_relay", "cues_refused"};

/* An endpoint that plays its own cue again when the host's copy comes back fails cues_once. */
static void test_cues_once_fails_on_an_own_cue_played_again(void) {
    for (size_t k = 0; k < sizeof(cue_scenarios) / sizeof(cue_scenarios[0]); k++) {
        body_sync_stand_t *clean = run_cues(cue_scenarios[k], 0);
        TEST_ASSERT_TRUE_MESSAGE(body_sync_stand_report(clean)->passed, cue_scenarios[k]);
        uint32_t line = cues_line(clean);
        body_sync_stand_destroy(clean);
        body_sync_stand_t *echo = run_cues(cue_scenarios[k], CUE_PLANT_ECHO);
        fails(echo, line, "2 times, expected 1");
        body_sync_stand_destroy(echo);
    }
}

/* Copies a run's guests dropped (their own cues back and copies of others'), and the host's
   repeated claims. */
static void dropped_copies(const body_sync_report_t *r, uint32_t *guests, uint32_t *host) {
    *guests = *host = 0;
    for (uint32_t g = 0; g < r->guest_count; g++) {
        *guests += r->guests[g].cue_seen + r->guests[g].cue_echoes;
        *host += r->guests[g].claims_repeat;
    }
}

/* A path that hands every cue record a second time behind the next, on the host (a punch's claim)
   and on a guest (the host's copy): the window drops each copy, so cues_once holds while more
   copies were dropped than in a clean run; with the window off the same path plays a guest's copy
   of another's cue twice and fails it (cues_relay: in cues_refused the guest's only copies are her
   own, and the host's rule refuses the punch's repeat on a fallen dummy). */
static void test_cues_once_fails_on_dedup_off_under_a_doubling_path(void) {
    for (size_t k = 0; k < sizeof(cue_scenarios) / sizeof(cue_scenarios[0]); k++) {
        uint32_t clean_guests, clean_host, guests, host;
        body_sync_stand_t *clean = run_cues(cue_scenarios[k], 0);
        dropped_copies(body_sync_stand_report(clean), &clean_guests, &clean_host);
        body_sync_stand_destroy(clean);
        body_sync_stand_t *doubled = run_cues(cue_scenarios[k], CUE_PLANT_REPLAY);
        const body_sync_report_t *r = body_sync_stand_report(doubled);
        TEST_ASSERT_TRUE_MESSAGE(r->passed, cue_scenarios[k]);
        dropped_copies(r, &guests, &host);
        TEST_ASSERT_TRUE_MESSAGE(guests > clean_guests, "no guest dropped a copy of a cue");
        TEST_ASSERT_TRUE_MESSAGE(host > clean_host, "the host judged no copy of a claim as a repeat");
        uint32_t line = cues_line(doubled);
        body_sync_stand_destroy(doubled);
        if (k == 0) {
            body_sync_stand_t *off = run_cues(cue_scenarios[k], CUE_PLANT_REPLAY | CUE_PLANT_DEDUP_OFF);
            fails(off, line, "2 times, expected 1");
            body_sync_stand_destroy(off);
        }
    }
}

/* The catch-up that does not end: throw_catch and catch_guest_throw_250 hold their derived
   catchup_ticks bound as shipped, and fail it once no offset ever closes. */
static void test_catchup_fails_on_an_offset_that_never_closes(void) {
    const char *names[] = {"throw_catch", "catch_guest_throw_250"};
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
        body_sync_stand_t *clean = run_offset_holds(names[k], false);
        TEST_ASSERT_TRUE_MESSAGE(body_sync_stand_report(clean)->passed, names[k]);
        uint32_t line = metric_line(clean, "catchup_ticks.max");
        body_sync_stand_destroy(clean);
        body_sync_stand_t *held = run_offset_holds(names[k], true);
        fails(held, line, "catchup_ticks.max");
        body_sync_stand_destroy(held);
    }
}

static void test_return_jump_fails_on_a_return_placed_off(void) {
    const double bound = 0.01, planted = 0.10;
    body_sync_stand_t *clean = run_return(0, 0.0f);
    const body_sync_report_t *c = body_sync_stand_report(clean);
    TEST_ASSERT_TRUE(c->passed);
    TEST_ASSERT_TRUE_MESSAGE(c->guests[0].return_jumps >= 2, "the host's and the thrower's pictures were not both handed back");
    TEST_ASSERT_TRUE(c->guests[0].return_jump_max_m <= bound);
    uint32_t line = metric_line(clean, "return_jump.max");
    for (uint32_t endpoint = 0; endpoint < 2; endpoint++) {
        body_sync_stand_t *off = run_return(endpoint, (float)planted);
        fails(off, line, "return_jump.max");
        const body_sync_guest_metrics_t *g = &body_sync_stand_report(off)->guests[0];
        double seen = endpoint == 0 ? g->return_jump_host_m : g->return_jump_own_m;
        TEST_ASSERT_TRUE_MESSAGE(seen >= planted - bound && seen <= planted + bound, "the planted picture's jump is not the plant");
        body_sync_stand_destroy(off);
    }
    body_sync_stand_destroy(clean);
}

static const char *walk_text = "scenario planted\nscene two_chars_item\nguests 1\nnet g1 rtt 60ms\np1 walk -2 -1\n"
                               "expect agree_at_rest 5cm 5deg\nexpect no_stuck\nexpect effects_once\n";

static uint32_t free_slot(stand_world_t *w) { return stand_world_free_slot(w); }

static void test_agree_fails_on_a_body_only_a_guest_has(void) {
    body_sync_stand_t *stand = run(walk_text);
    stand_world_t *g = stand_testing_world(stand, 1);
    uint32_t slot = free_slot(g);
    const float at[3] = {3.0f, 0.2f, 3.0f}, turn[4] = {0, 0, 0, 1}, still[3] = {0, 0, 0};
    TEST_ASSERT_TRUE(stand_world_spawn(g, body_sync_id_make(slot, 1), &scene.bodies[1], at, turn, still, still));
    fails(stand, 6, "only g1 has");
    body_sync_stand_destroy(stand);
}

static void test_agree_fails_on_a_body_a_guest_lacks(void) {
    body_sync_stand_t *stand = run(walk_text);
    stand_world_t *g = stand_testing_world(stand, 1);
    body_sync_id_t box = stand_world_id(g, 1);
    body_sync_unbind(stand_testing_sync(stand, 1), box);
    stand_world_remove(g, box);
    fails(stand, 6, "g1 lacks");
    body_sync_stand_destroy(stand);
}

static void test_agree_fails_on_a_moved_copy(void) {
    body_sync_stand_t *stand = run(walk_text);
    stand_world_t *g = stand_testing_world(stand, 1);
    b3Body_SetTransform(g->slots[1].body, (b3Vec3){0.0f, 0.2f, 1.6f}, b3Quat_identity);
    fails(stand, 6, "off by");
    body_sync_stand_destroy(stand);
}

static void test_no_stuck_fails_on_a_kinematic_body_nobody_holds(void) {
    body_sync_stand_t *stand = run(walk_text);
    b3Body_SetType(stand_testing_world(stand, 0)->slots[1].body, b3_kinematicBody);
    fails(stand, 7, "kinematic with no holder");
    body_sync_stand_destroy(stand);
}

static void test_no_stuck_fails_on_a_body_left_pinned(void) {
    body_sync_stand_t *stand = run(walk_text);
    b3BodyId body = stand_testing_world(stand, 0)->slots[1].body;
    b3Body_SetMotionLocks(body, (b3MotionLocks){true, true, true, true, true, true});
    b3Body_SetMassData(body, (b3MassData){.mass = 0.0f, .center = b3Body_GetLocalCenter(body), .inertia = b3Mat3_zero});
    fails(stand, 7, "still pinned");
    body_sync_stand_destroy(stand);
}

static void test_no_stuck_fails_on_a_holder_that_holds_nothing(void) {
    body_sync_stand_t *stand = run(walk_text);
    stand_world_t *h = stand_testing_world(stand, 0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(stand_testing_sync(stand, 0), stand_world_id(h, 1), stand_world_id(h, 2)));
    fails(stand, 7, "names a holder that does not hold it");
    body_sync_stand_destroy(stand);
}

static void test_no_stuck_fails_on_a_body_under_a_seat_that_left(void) {
    body_sync_stand_t *stand = run("scenario planted\nscene two_chars_item\nguests 1\np1 walk box\np1 grab box as g\n"
                                   "expect result g granted\nexpect no_stuck\n");
    stand_testing_mark_left(stand, 1);
    fails(stand, 7, "under a seat that has left");
    body_sync_stand_destroy(stand);
}

/* A guest that shows one knockdown twice (the knocked bit drops and rises again) fails, as the
   host would. */
static void test_effects_fail_on_a_knock_shown_twice_on_a_guest(void) {
    const char *text = "scenario planted\nscene mannequin\nguests 1\nend 6s\np0 walk 1 0\np0 punch dummy as hit\nexpect effects_once\n";
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    stand_world_t *h = stand_testing_world(stand, 0);
    body_sync_t *sync = stand_testing_sync(stand, 0);
    body_sync_id_t dummy = stand_world_id(h, 1);
    uint32_t knocked_at = 0;
    while (body_sync_stand_tick(stand)) {
        uint32_t now = body_sync_stand_now(stand);
        if (!knocked_at && h->slots[1].knocked) {
            knocked_at = now;
        }
        if (knocked_at && now == knocked_at + 60) {
            body_sync_set_flags(sync, dummy, 0);
        }
        if (knocked_at && now == knocked_at + 80) {
            body_sync_set_flags(sync, dummy, 1);
        }
    }
    TEST_ASSERT_TRUE(knocked_at > 0);
    fails(stand, 7, "shown 2 times");
    body_sync_stand_destroy(stand);
}

/* A character's flag bits are its owner's: a guest toggling bit 0 on its own character is no
   knockdown, so effects_once does not count it. */
static void test_effects_ignore_a_characters_own_flag_bits(void) {
    const char *text = "scenario planted\nscene two_chars_item\nguests 1\nend 4s\np1 walk -2 -1\nexpect effects_once\n";
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    body_sync_t *sync = stand_testing_sync(stand, 1);
    body_sync_id_t me = stand_world_id(stand_testing_world(stand, 1), scene.body_count + 1u);
    while (body_sync_stand_tick(stand)) {
        uint32_t now = body_sync_stand_now(stand);
        if (now % 20u == 0) {
            body_sync_set_flags(sync, me, (uint8_t)(body_sync_flags(sync, me) ^ 1u));
        }
    }
    const body_sync_report_t *report = body_sync_stand_report(stand);
    TEST_ASSERT_EQUAL_UINT32(1, report->check_count);
    TEST_ASSERT_TRUE_MESSAGE(report->checks[0].passed, report->checks[0].detail);
    body_sync_stand_destroy(stand);
}

/* A record a session took arrives once: one taken twice fails, and nothing out of place is taken. */
static void test_effects_fail_on_a_record_taken_twice(void) {
    body_sync_stand_t *stand = run("scenario planted\nscene two_chars_item\nguests 1\np1 send 600B as s\np0 send 4B as t\n"
                                   "expect result s done\nexpect result t done\nexpect effects_once\n");
    uint8_t bytes[600];
    uint32_t size = stand_testing_blob(stand, 0, 1, bytes, sizeof(bytes));
    TEST_ASSERT_EQUAL_UINT32(600, size);
    TEST_ASSERT_TRUE(stand_testing_blob_in(stand, 0, 1, bytes, size));
    fails(stand, 8, "took the record of action 0 2 times");
    body_sync_stand_destroy(stand);
}

static void test_a_record_out_of_place_is_refused(void) {
    body_sync_stand_t *stand = run("scenario planted\nscene two_chars_item\nguests 1\np1 send 600B as s\np0 send 4B as t\np1 walk 1 1\n"
                                   "expect effects_once\n");
    uint8_t bytes[600], bad[600];
    uint32_t size = stand_testing_blob(stand, 0, 1, bytes, sizeof(bytes));
    memcpy(bad, bytes, size);
    bad[300] ^= 1u;
    TEST_ASSERT_FALSE(stand_testing_blob_in(stand, 0, 1, bad, size));       /* a byte changed */
    TEST_ASSERT_FALSE(stand_testing_blob_in(stand, 0, 1, bytes, size - 1)); /* short */
    TEST_ASSERT_FALSE(stand_testing_blob_in(stand, 0, 2, bytes, size));     /* another seat's */
    TEST_ASSERT_FALSE(stand_testing_blob_in(stand, 1, 0, bytes, size));     /* the guest's own, from the host */
    TEST_ASSERT_FALSE(stand_testing_blob_in(stand, 0, 1, bytes, 3));
    memcpy(bad, bytes, size);
    bad[1] = 2; /* action 2 is a walk */
    TEST_ASSERT_FALSE(stand_testing_blob_in(stand, 0, 1, bad, size));
    bad[1] = 200; /* no such action */
    TEST_ASSERT_FALSE(stand_testing_blob_in(stand, 0, 1, bad, size));
    uint32_t t = stand_testing_blob(stand, 1, 0, bytes, sizeof(bytes));
    TEST_ASSERT_FALSE(stand_testing_blob_in(stand, 0, 1, bytes, t)); /* the host's own, from a guest */
    TEST_ASSERT_TRUE(body_sync_stand_report(stand)->passed);
    body_sync_stand_destroy(stand);
}

/* The host's table is untrusted on a late joiner: any field out of place refuses it whole, for that
   field's reason, and bytes flipped at random are refused or taken, never a crash. Each try is
   made on a joiner with nothing bound, as a real one is, so the table's own check is what speaks. */
static void refused_for(body_sync_stand_t *stand, const uint8_t *bytes, uint32_t size, const char *reason, const char *what) {
    TEST_ASSERT_TRUE(stand_testing_fresh_joiner(stand, 1));
    TEST_ASSERT_FALSE_MESSAGE(stand_testing_table_in(stand, 1, bytes, size), what);
    const char *why = stand_testing_table_why(stand, 1);
    char message[256];
    snprintf(message, sizeof(message), "%s: refused for \"%s\"", what, why);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(why, reason), message);
}

static void test_a_table_out_of_place_is_refused(void) {
    body_sync_stand_t *stand = run("scenario planted\nscene pile60\nguests 1\np1 walk 1 1\nexpect no_stuck\n");
    static uint8_t table[BODY_SYNC_TABLE_MAX], bad[sizeof(table)];
    uint32_t size = stand_testing_table(stand, table, sizeof(table));
    TEST_ASSERT_TRUE(size > BODY_SYNC_TABLE_HEADER_BYTES + BODY_SYNC_TABLE_ENTRY_BYTES);
    TEST_ASSERT_TRUE(stand_testing_fresh_joiner(stand, 1));
    TEST_ASSERT_TRUE_MESSAGE(stand_testing_table_in(stand, 1, table, size), stand_testing_table_why(stand, 1));
    TEST_ASSERT_FALSE_MESSAGE(stand_testing_table_in(stand, 1, table, size), "a seam with bodies bound took a table");
    /* The second body's (body_sync_table.h): id, seat, number, hold, holder, flags, motion,
       source, then 13 floats. */
    const uint32_t entry = BODY_SYNC_TABLE_HEADER_BYTES + BODY_SYNC_TABLE_ENTRY_BYTES, floats = entry + 15;
    struct {
        uint32_t at;
        uint8_t value;
        const char *reason;
    } cases[] = {
        {0, 9, "a version other than this one"},
        {1, 0xFF, "count"},
        {entry + 1, 0x7F, "a slot past the joiner's world"},
        {entry + 2, 0, "an id of generation 0"},
        {entry + 4, 9, "a seat past the session's"},
        {entry + 7, 3, "a hold past until rest"},
        {entry + 8, 0x7F, "holder"},
        {entry + 12, 0x10, "flags past the flag bits"},
        {entry + 13, 2, "motion bits past the base"},
        {entry + 14, 200, "template"},
        {floats + 3, 0x4F, "a position past the bounds"},
        {floats + 3, 0xFF, "a position not a number"},
        {floats + 15, 0x40, "a rotation not a unit"},
        {floats + 31, 0x7F, "a speed past its limit"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        memcpy(bad, table, size);
        bad[cases[i].at] = cases[i].value;
        refused_for(stand, bad, size, cases[i].reason, cases[i].reason);
    }
    memcpy(bad, table, size);
    memcpy(bad + entry, table + 3, 4);
    refused_for(stand, bad, size, "a body named twice", "a body named twice");
    refused_for(stand, table, size - 1, "a size other than the count's", "short by a byte");
    refused_for(stand, table, 2, "a size short of the header", "two bytes");
    TEST_ASSERT_FALSE(stand_testing_table_in(stand, 0, table, size)); /* the host takes none */
    uint32_t seed = 12345u;
    for (int round = 0; round < 200; round++) {
        memcpy(bad, table, size);
        for (int k = 0; k < 4; k++) {
            seed = seed * 1664525u + 1013904223u;
            bad[(seed >> 8) % size] ^= (uint8_t)(1u << ((seed >> 4) & 7u));
        }
        TEST_ASSERT_TRUE(stand_testing_fresh_joiner(stand, 1));
        (void)stand_testing_table_in(stand, 1, bad, size);
    }
    body_sync_stand_destroy(stand);
}

/* A move that keeps the type the last owner sent instead of the hold's: the host takes a carry back
   and it hangs kinematic with nobody holding it, which the check at every move of authority sees. */
static void test_no_stuck_fails_on_a_move_that_adopts_the_received_type(void) {
    const char *text = "scenario planted\nscene two_chars_item\nguests 1\nnet g1 rtt 60ms\np1 walk box\np1 grab box as g\n"
                       "at 3s p0 recall box\nexpect result g granted\nexpect no_stuck\n";
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    body_sync_plant_adopt_received_type(stand_testing_sync(stand, 0));
    body_sync_stand_run(stand);
    fails(stand, 9, "kinematic with no holder and a dynamic base after a move of authority");
    body_sync_stand_destroy(stand);
}

/* A claim timeout the scenario does not expect fails no_stuck even once its guest has left and
   joined again: the check counts every session's timeouts, as it counts every session's grabs. */
static void test_no_stuck_counts_a_timeout_from_before_a_rejoin(void) {
    const char *text = "scenario planted\nscene two_chars_item\nguests 1\nsettle 8s\nnet g1 rtt 100ms\np1 walk box\np1 grab box as grab\n"
                       "at 3s deaf g1 for 10s\nat 4s p1 throw 2 0.5 -1 speed 4 as throw\nat 7s p1 walk box\np1 grab box as deaf_grab\n"
                       "at 15s leave g1\nat 17s join g1\nexpect result grab granted\nexpect no_stuck\n";
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    body_sync_stand_run(stand);
    fails(stand, 15, "claims unanswered past the limit");
    body_sync_stand_destroy(stand);
}

/* seat_join_held.scn run as it is, or with the host's table naming every body free. */
static body_sync_stand_t *run_join_held(bool drops_hold) {
    char path[512];
    snprintf(path, sizeof(path), "%s/seat_join_held.scn", BODY_SYNC_SCENARIOS_DIR);
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_load(path, &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    if (drops_hold) {
        body_sync_plant_table_drops_hold(stand_testing_sync(stand, 0));
    }
    body_sync_stand_run(stand);
    return stand;
}

/* A joiner given the box in a hand as a free body lets it fall in the second it waits for its
   holder's states: join_drift.max sees the fall, which the honest run never shows. */
static void test_join_drift_fails_on_a_table_that_drops_the_hold(void) {
    body_sync_stand_t *clean = run_join_held(false);
    const body_sync_report_t *r = body_sync_stand_report(clean);
    for (uint32_t i = 0; i < r->check_count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(r->checks[i].passed, r->checks[i].detail);
    }
    uint32_t line = metric_line(clean, "join_drift.max");
    TEST_ASSERT_TRUE(r->guests[1].join_ticks >= 30); /* the cut holds every state of the box back */
    body_sync_stand_destroy(clean);
    body_sync_stand_t *planted = run_join_held(true);
    const body_sync_report_t *p = body_sync_stand_report(planted);
    fails(planted, line, "join_drift.max");
    char text[96];
    snprintf(text, sizeof(text), "the box bound free did not fall: %.3f m over %u ticks", p->guests[1].join_drift_max_m, p->guests[1].join_ticks);
    TEST_ASSERT_TRUE_MESSAGE(p->guests[1].join_drift_max_m > 0.2, text);
    body_sync_stand_destroy(planted);
}

/* Records a full queue lost are the run's evidence, not one session's: a guest that loses some,
   leaves and joins again still fails effects_once. */
static void test_effects_fail_on_losses_before_a_rejoin(void) {
    const char *text = "scenario planted\nscene two_chars_item\nguests 1\np1 walk -2 -1\nat 2s leave g1\nat 3s join g1\n"
                       "at 5s p1 walk 1 1\nexpect effects_once\n";
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    for (int i = 0; i < 30; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    TEST_ASSERT_TRUE(stand_testing_flood_to_host(stand, 1, 1000) < 1000);
    uint32_t lost = stand_testing_records_lost(stand, 1);
    TEST_ASSERT_TRUE(lost > 0);
    body_sync_stand_run(stand);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(lost, stand_testing_records_lost(stand, 1), "the rejoin forgot the records lost");
    fails(stand, 8, "a guest lost");
    body_sync_stand_destroy(stand);
}

static void test_effects_fail_on_a_knock_applied_twice(void) {
    body_sync_stand_t *stand = run("scenario planted\nscene mannequin\nguests 1\np0 walk 1 0\np0 punch dummy as hit\n"
                                   "expect result hit hit\nexpect effects_once\n");
    stand_world_t *h = stand_testing_world(stand, 0);
    TEST_ASSERT_TRUE(stand_testing_effect(stand, STAND_EFFECT_KNOCK, stand_world_id(h, 1)));
    fails(stand, 7, "knocked 2 times by 2 effects");
    body_sync_stand_destroy(stand);
}

static const char *break_text = "scenario planted\nscene breakables\nguests 1\nnet g1 rtt 60ms\np0 punch crate as hit\n"
                                "expect result hit hit\nexpect effects_once\n";

static void test_effects_fail_on_a_broken_body_back_on_a_guest(void) {
    body_sync_stand_t *stand = run(break_text);
    stand_world_t *g = stand_testing_world(stand, 1);
    body_sync_id_t crate = body_sync_id_make(2, 1);
    TEST_ASSERT_NULL(stand_world_slot(g, crate));
    const float at[3] = {-2.0f, 0.3f, 1.5f}, turn[4] = {0, 0, 0, 1}, still[3] = {0, 0, 0};
    g->base = 0; /* plant the crate back into its scene slot */
    TEST_ASSERT_TRUE(stand_world_spawn(g, crate, &scene.bodies[2], at, turn, still, still));
    fails(stand, 7, "still there");
    body_sync_stand_destroy(stand);
}

static void test_effects_fail_on_a_spawn_missing_on_a_guest(void) {
    body_sync_stand_t *stand = run(break_text);
    stand_world_t *g = stand_testing_world(stand, 1);
    uint32_t slot = g->base;
    while (slot < STAND_BODIES_MAX && !g->slots[slot].live) {
        slot++;
    }
    TEST_ASSERT_TRUE(slot < STAND_BODIES_MAX);
    body_sync_id_t id = stand_world_id(g, slot);
    body_sync_unbind(stand_testing_sync(stand, 1), id);
    stand_world_remove(g, id);
    fails(stand, 7, "not there exactly once");
    body_sync_stand_destroy(stand);
}

/* The glass breaks on the host by the guest's claim, but the guest never removes it. */
static void test_effect_fails_on_a_break_a_guest_never_shows(void) {
    const char *text = "scenario planted\nscene glass_door\nguests 1\nsettle 6s\nnet g1 rtt 100ms jitter 20ms loss 2%\n"
                       "p1 grab rock_a as lift\np1 wait 300ms\np1 throw glass speed 7 as throw\nexpect effect glass\n";
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    stand_testing_plant_keep_broken(stand, 1);
    body_sync_stand_run(stand);
    fails(stand, 9, "g1: glass not gone");
    body_sync_stand_destroy(stand);
}

static void test_effects_fail_on_a_break_that_lost_its_spawns(void) {
    body_sync_stand_t *stand = run("scenario planted\nscene breakables\nguests 1\np0 wait 10t\nexpect effects_once\n");
    stand_world_t *h = stand_testing_world(stand, 0);
    const float turn[4] = {0, 0, 0, 1}, still[3] = {0, 0, 0};
    for (uint32_t slot = stand_world_free_slot(h); slot != UINT32_MAX; slot = stand_world_free_slot(h)) {
        const float at[3] = {10.0f + (float)(slot % 20), 0.5f, (float)(slot / 20) - 25.0f};
        TEST_ASSERT_TRUE(stand_world_spawn(h, body_sync_id_make(slot, 1), &scene.templates[0], at, turn, still, still));
    }
    TEST_ASSERT_TRUE(stand_testing_effect(stand, STAND_EFFECT_BREAK, body_sync_id_make(2, 1)));
    fails(stand, 5, "lost");
    body_sync_stand_destroy(stand);
}

/* The hash sees every part it names: the transform, velocities, type, locks and filter. */
static void test_the_world_hash_sees_what_it_names(void) {
    scene_named("floor_wall")->build(&scene);
    stand_world_t *a = malloc(sizeof(*a)), *b = malloc(sizeof(*b));
    body_sync_error_t error;
    for (int change = 0; change < 6; change++) {
        TEST_ASSERT_TRUE(stand_world_build(a, &scene, 2, &error));
        TEST_ASSERT_TRUE(stand_world_build(b, &scene, 2, &error));
        /* Both awake first, so a change is seen by its own part of the hash, not the awake bit. */
        stand_world_wake_all(a);
        stand_world_wake_all(b);
        TEST_ASSERT_EQUAL_UINT64(stand_world_hash(a), stand_world_hash(b));
        b3BodyId crate = b->slots[2].body;
        switch (change) {
        case 0:
            b3Body_SetTransform(crate, (b3Vec3){1.0f, 0.2f, 0.001f}, b3Quat_identity);
            break;
        case 1:
            b3Body_SetLinearVelocity(crate, (b3Vec3){0.0f, 0.0f, 0.01f});
            break;
        case 2:
            b3Body_SetAngularVelocity(crate, (b3Vec3){0.0f, 0.01f, 0.0f});
            break;
        case 3:
            b3Body_SetType(crate, b3_kinematicBody);
            break;
        case 4:
            b3Body_SetMotionLocks(crate, (b3MotionLocks){.angularX = true});
            break;
        case 5:
            stand_world_set_held(b, 2, true, 0);
            break;
        }
        char message[64];
        snprintf(message, sizeof(message), "change %d left the hash equal", change);
        TEST_ASSERT_TRUE_MESSAGE(stand_world_hash(a) != stand_world_hash(b), message);
        stand_world_destroy(a);
        stand_world_destroy(b);
    }
    TEST_ASSERT_TRUE(stand_world_build(a, &scene, 2, &error));
    scene_named("stack10")->build(&scene);
    TEST_ASSERT_TRUE(stand_world_build(b, &scene, 2, &error));
    TEST_ASSERT_TRUE(stand_world_hash(a) != stand_world_hash(b));
    stand_world_destroy(a);
    stand_world_destroy(b);
    free(a);
    free(b);
}

/* The lag-aligned gap sees a sync that shows its owner a tick early and a guest that draws its own
   bodies off what it sends: each planted from the start of a run whose bound holds without it. */
static body_sync_stand_t *run_planted(const char *text, uint32_t shift, float drift) {
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    stand_testing_plant_shift(stand, shift);
    stand_testing_plant_drift(stand, drift);
    body_sync_stand_run(stand);
    return stand;
}


static uint32_t aligned_line(body_sync_stand_t *stand) {
    const body_sync_report_t *r = body_sync_stand_report(stand);
    return r->checks[r->check_count - 1].line;
}

/* Walking characters, played as copies both ways. The host's corrected copy of a walking guest
   trails its target by up to a tick of the walk (3.6 m/s: 6 cm); the bound adds a quarter. */
static const char *walk_aligned_text = "scenario planted\nscene two_chars_item\nseed 7\nguests 1\nsettle 3s\nnet g1 rtt 100ms jitter 10ms loss 2%\n"
                                       "p0 walk 2 1\np0 wait 500ms\np0 walk -2 0\np1 walk -2 -1 speed 2.5\np1 walk 2 0\n"
                                       "expect aligned_gap.max <= 7.5cm\n";
/* A pile the guest owns by interaction, which the host shows: measured p95 6.6 cm clean, 13.1 cm
   with the guest drawing its bodies 10 cm off. */
static const char *pile_aligned_text = "scenario planted\nscene pile60\nseed 52\nguests 1\nend 8s\nlight_mass 20kg\nauthority interaction\n"
                                       "net g1 rtt 100ms jitter 20ms loss 2%\np1 grab ball\np1 wait 300ms\np1 throw pile31 speed 12\n"
                                       "expect aligned_gap.p95 <= 10cm\n";

static void test_aligned_gap_fails_on_states_shown_a_tick_early(void) {
    body_sync_stand_t *clean = run_planted(walk_aligned_text, 0, 0.0f);
    body_sync_stand_t *shifted = run_planted(walk_aligned_text, 1, 0.0f);
    TEST_ASSERT_TRUE(body_sync_stand_report(clean)->passed);
    fails(shifted, aligned_line(shifted), "aligned_gap.max");
    body_sync_stand_destroy(clean);
    body_sync_stand_destroy(shifted);
}

static void test_aligned_gap_fails_on_a_guest_drawing_its_bodies_off_what_it_sends(void) {
    body_sync_stand_t *clean = run_planted(pile_aligned_text, 0, 0.0f);
    body_sync_stand_t *drifted = run_planted(pile_aligned_text, 0, 0.1f);
    TEST_ASSERT_TRUE(body_sync_stand_report(clean)->passed);
    /* The pile is the host's and the guest predicts it: its pulled copies are in the gap too, or a
       prediction that strays once its pause is over is measured by nothing. */
    TEST_ASSERT_TRUE_MESSAGE(body_sync_stand_report(clean)->guests[0].aligned_predicted_samples > 0u, "no predicted copy was measured");
    fails(drifted, aligned_line(drifted), "aligned_gap.p95");
    body_sync_stand_destroy(clean);
    body_sync_stand_destroy(drifted);
}

/* A predicted copy in its pause is the guest's own answer to its touch, drawn ahead of the tick it
   plays: the lead leaves aligned_gap as it was and shows in prediction_gap. The pile is the host's,
   so the guest predicts it, and the ball's hit pauses copies at rest. The plant moves no body, so
   the gap equals the clean run's to the bit. An 18 m lead puts a sample past 9 m: the unplanted
   copy lies within 8.5 m of the host's picture (the soft snap's 1 m and a tick of travel at the
   seam's 100 m/s, its offset of that placement again, and the host's own offset of at most 3.1 m,
   README "Metrics"), and the clean run stays under 9 m. */
static const char *host_pile_text = "scenario planted\nscene pile60\nseed 52\nguests 1\nend 6s\nlight_mass 20kg\nauthority host\n"
                                    "net g1 rtt 100ms jitter 20ms loss 2%\np1 grab ball\np1 wait 300ms\np1 throw pile31 speed 12\n";

static void test_a_paused_predictions_lead_stays_out_of_aligned_gap(void) {
    body_sync_stand_t *clean = run_planted(host_pile_text, 0, 0.0f);
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(host_pile_text, strlen(host_pile_text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *led = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(led, error.text);
    stand_testing_plant_lead(led, 18.0f);
    body_sync_stand_run(led);
    const body_sync_guest_metrics_t *c = &body_sync_stand_report(clean)->guests[0], *l = &body_sync_stand_report(led)->guests[0];
    TEST_ASSERT_TRUE_MESSAGE(c->aligned_samples > 0, "no aligned sample: the case is not met");
    TEST_ASSERT_TRUE_MESSAGE(c->aligned_gap_max_m == l->aligned_gap_max_m && c->aligned_gap_p95_m == l->aligned_gap_p95_m, "a paused prediction's lead raised aligned_gap");
    TEST_ASSERT_TRUE_MESSAGE(l->prediction_gap_max_m > 9.0, "a paused prediction's lead from rest is missing from prediction_gap");
    TEST_ASSERT_TRUE_MESSAGE(c->prediction_gap_max_m < 9.0, "the clean run already reads the lead");
    body_sync_stand_destroy(clean);
    body_sync_stand_destroy(led);
}

/* A move of a body the guest simulates that its own step did not make, and a copy knocked off
   its rest once the world rested: each planted at the end of a tick of a run whose bound holds
   without it. */
static body_sync_stand_t *run_jolted(const char *text, uint32_t tick, float metres, bool local) {
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    stand_testing_plant_jolt(stand, tick, metres, local);
    body_sync_stand_run(stand);
    return stand;
}

static const char *owned_pile_text = "scenario planted\nscene pile60\nseed 52\nguests 1\nend 6s\nlight_mass 20kg\nauthority interaction\n"
                                     "net g1 rtt 100ms jitter 20ms loss 2%\np1 grab ball\np1 wait 300ms\np1 throw pile31 speed 12\n"
                                     "expect local_correction.max <= 1cm\n";
static const char *resting_pile_text = "scenario planted\nscene pile60\nseed 52\nguests 1\nend 6s\nlight_mass 20kg\n"
                                       "net g1 rtt 100ms jitter 20ms loss 2%\np1 wait 100ms\nexpect rest_breaks.count <= 0\n";

static void test_local_correction_fails_on_a_seam_move_of_a_local_body(void) {
    body_sync_stand_t *clean = run_jolted(owned_pile_text, 0, 0.0f, true);
    body_sync_stand_t *jolted = run_jolted(owned_pile_text, 60, 0.05f, true);
    TEST_ASSERT_TRUE(body_sync_stand_report(clean)->passed);
    fails(jolted, aligned_line(jolted), "local_correction.max");
    body_sync_stand_destroy(clean);
    body_sync_stand_destroy(jolted);
}

/* A render offset the seam sets on a body the guest simulates, with no physics move, moves what the
   guest draws as a placement would: local_correction counts it, and a turn of the offset alone
   counts in local_turn (0.05 rad, 2.9 degrees, against the scene's 0.25). */
static const char *owned_pile_turn_text = "scenario planted\nscene pile60\nseed 52\nguests 1\nend 6s\nlight_mass 20kg\nauthority interaction\n"
                                          "net g1 rtt 100ms jitter 20ms loss 2%\np1 grab ball\np1 wait 300ms\np1 throw pile31 speed 12\n"
                                          "expect local_turn.max <= 0.25deg\n";
static body_sync_stand_t *run_offset(const char *text, uint32_t tick, float metres, float radians) {
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    stand_testing_plant_offset(stand, tick, metres, radians);
    body_sync_stand_run(stand);
    return stand;
}

static void test_local_correction_fails_on_an_offset_set_on_a_local_body(void) {
    body_sync_stand_t *moved = run_offset(owned_pile_text, 60, 0.05f, 0.0f);
    fails(moved, aligned_line(moved), "local_correction.max");
    body_sync_stand_destroy(moved);
}

static void test_local_turn_fails_on_a_turn_of_a_local_body(void) {
    body_sync_stand_t *clean = run_offset(owned_pile_turn_text, 0, 0.0f, 0.0f);
    body_sync_stand_t *turned = run_offset(owned_pile_turn_text, 60, 0.0f, 0.05f);
    TEST_ASSERT_TRUE(body_sync_stand_report(clean)->passed);
    fails(turned, aligned_line(turned), "local_turn.max");
    body_sync_stand_destroy(clean);
    body_sync_stand_destroy(turned);
}

static void test_rest_breaks_fails_on_a_copy_knocked_after_rest(void) {
    body_sync_stand_t *clean = run_jolted(resting_pile_text, 0, 0.0f, false);
    body_sync_stand_t *jolted = run_jolted(resting_pile_text, 240, 0.05f, false);
    TEST_ASSERT_TRUE(body_sync_stand_report(clean)->passed);
    fails(jolted, aligned_line(jolted), "rest_breaks.count");
    body_sync_stand_destroy(clean);
    body_sync_stand_destroy(jolted);
}

/* A held copy of a pile kept awake by the heroine standing in it, churned back and forth by 4 mm
   every other tick: each return is under one tick's snap (a step of the copy grid closed at
   once), but kept up it is motion, and the driven body's rest window must see it. One such
   return alone is the grid's step and rests. */
static const char *standing_pile_text = "scenario planted\nscene pile60\nseed 53\nguests 1\nend 14s\nlight_mass 20kg\n"
                                        "net g1 rtt 100ms jitter 20ms loss 2%\np1 walk 0.5 0\np1 walk 3.6 0 speed 2.5\nexpect rest_breaks.count <= 0\n";
static void test_rest_breaks_fails_on_a_held_copy_churned_in_steps(void) {
    body_sync_error_t error;
    body_sync_stand_t *runs[2];
    for (int k = 0; k < 2; k++) {
        TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(standing_pile_text, strlen(standing_pile_text), &scenario, &error), error.text);
        scene_named(scenario.scene)->build(&scene);
        body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
        runs[k] = body_sync_stand_create(&config, &error);
        TEST_ASSERT_NOT_NULL_MESSAGE(runs[k], error.text);
        stand_testing_plant_jitter(runs[k], 700, 0.004f, 2, k == 0 ? 1u : 30u);
        body_sync_stand_run(runs[k]);
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_stand_report(runs[0])->passed, "one step's return broke the rest");
    fails(runs[1], aligned_line(runs[1]), "rest_breaks.count");
    body_sync_stand_destroy(runs[0]);
    body_sync_stand_destroy(runs[1]);
}

/* The heroine stands in the pile, so the host's boxes touching her never sleep: the rest measures
   must still watch their copies. A copy of one of those moved 1 mm once is inside half a step of
   where it rested (1.7 mm), so the rest hold keeps it there: a held move, which rest_jitter sees. */
static const char *awake_pile_text = "scenario planted\nscene pile60\nseed 53\nguests 1\nend 14s\nlight_mass 20kg\n"
                                     "net g1 rtt 100ms jitter 20ms loss 2%\np1 walk 0.5 0\np1 walk 3.6 0 speed 2.5\n"
                                     "expect agree_at_rest 1cm 2deg\nexpect rest_wakes.count <= 0\nexpect rest_jitter.max <= 0m\n";
static const char *creep_pile_text = "scenario planted\nscene pile60\nseed 53\nguests 1\nend 14s\nlight_mass 20kg\n"
                                     "net g1 rtt 100ms jitter 20ms loss 2%\np1 walk 0.5 0\np1 walk 3.6 0 speed 2.5\nexpect rest_breaks.count <= 0\n";
#define CREEP_M 0.00075f /* a tick: 45 mm/s */
static void test_rest_jitter_fails_on_a_copy_of_an_awake_still_host_body(void) {
    body_sync_error_t error;
    body_sync_stand_t *runs[2];
    for (int k = 0; k < 2; k++) {
        TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(awake_pile_text, strlen(awake_pile_text), &scenario, &error), error.text);
        scene_named(scenario.scene)->build(&scene);
        body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
        runs[k] = body_sync_stand_create(&config, &error);
        TEST_ASSERT_NOT_NULL_MESSAGE(runs[k], error.text);
        if (k == 1) {
            stand_testing_plant_jitter(runs[k], 700, 0.001f, 2, 1u); /* the jitter's copy: one on an awake owner */
        }
        body_sync_stand_run(runs[k]);
    }
    const body_sync_report_t *clean = body_sync_stand_report(runs[0]), *jittered = body_sync_stand_report(runs[1]);
    for (uint32_t i = 0; i < clean->check_count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(clean->checks[i].passed, clean->checks[i].detail);
    }
    TEST_ASSERT_TRUE(clean->guests[0].rest_ticks > 0);
    const body_sync_check_metrics_t *jitter = &jittered->checks[jittered->check_count - 1];
    TEST_ASSERT_FALSE_MESSAGE(jitter->passed, "a held move of an awake owner's copy went unseen");
    /* The planted 1 mm, measured: above half of it, below the half step that bounds a held move. */
    TEST_ASSERT_TRUE_MESSAGE(isfinite(jitter->value) && jitter->value > 0.0005 && jitter->value < 0.0017, jitter->detail);
    body_sync_stand_destroy(runs[0]);
    body_sync_stand_destroy(runs[1]);
}

/* The heroine stands in the pile, so the host's boxes against her never sleep. 45 mm/s is the
   creep band: past the seam's creep bound (a step in 8 ticks, 27 mm/s), under the run's rest
   speed (50 mm/s), and the moves are outside physics, so the crept body's speed reads as rest. */
static body_sync_stand_t *run_creep(uint32_t ticks, bool copy) {
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(creep_pile_text, strlen(creep_pile_text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    stand_testing_plant_creep(stand, 700, CREEP_M, ticks, copy);
    body_sync_stand_run(stand);
    return stand;
}

/* One of the awake host boxes creeps: the seam takes its copy out of the rest hold and pulls it
   after, and the rest that ends is the host's physics, whose own path at the copy's playback
   moved: a host wake, never her break. */
static void test_a_creeping_host_body_ends_the_rest_as_a_host_wake(void) {
    body_sync_stand_t *clean = run_creep(0, false), *crept = run_creep(120, false);
    const body_sync_guest_metrics_t *c = &body_sync_stand_report(clean)->guests[0], *p = &body_sync_stand_report(crept)->guests[0];
    TEST_ASSERT_TRUE_MESSAGE(body_sync_stand_report(clean)->passed, "the clean run broke its rest");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(c->rest_breaks, p->rest_breaks, "a creeping host body's copy counted as her break");
    TEST_ASSERT_TRUE_MESSAGE(p->host_wakes > c->host_wakes, "the creeping host body never ended a rest");
    body_sync_stand_destroy(clean);
    body_sync_stand_destroy(crept);
}

/* As run_creep, the host body turning about its centre instead (stand_testing_plant_turn). */
static body_sync_stand_t *run_turn(float radians, uint32_t ticks) {
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(creep_pile_text, strlen(creep_pile_text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    stand_testing_plant_turn(stand, 700, radians, ticks);
    body_sync_stand_run(stand);
    return stand;
}

/* One of the awake host boxes turns, 0.008 rad a tick: three times the seam's creep bound in turn
   (a rotation step, 0.0195 rad, in 8 ticks) and past half that step of its copy within 2 ticks,
   while its position stays within the half step. The seam follows it a step of the hold, the
   record's rounded position with it, then lets the copy out: the host's motion, so the rest
   ends as a host wake, never her break, and none of the copy's moves is jitter. */
static void test_a_turning_host_body_ends_the_rest_as_a_host_wake(void) {
    body_sync_stand_t *clean = run_creep(0, false), *turned = run_turn(0.008f, 120);
    const body_sync_guest_metrics_t *c = &body_sync_stand_report(clean)->guests[0], *p = &body_sync_stand_report(turned)->guests[0];
    TEST_ASSERT_TRUE_MESSAGE(body_sync_stand_report(clean)->passed, "the clean run broke its rest");
    TEST_ASSERT_TRUE(p->rest_ticks > 0);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(c->rest_breaks, p->rest_breaks, "a turning host body's copy counted as her break");
    TEST_ASSERT_TRUE_MESSAGE(p->host_wakes > c->host_wakes, "the turning host body never ended a rest");
    TEST_ASSERT_TRUE_MESSAGE(p->rest_jitter_max_m <= c->rest_jitter_max_m, "a turning host body's copy counted as rest jitter");
    body_sync_stand_destroy(clean);
    body_sync_stand_destroy(turned);
}

/* Her copy of an awake, still host box creeps instead, slow and drawn where it is: only its
   distance to the host body tells it from a rest. Past the 1 cm a resting copy keeps to its host
   body (RESPONSE_M, 13 ticks of the creep) the rest ends, her doing: rest_breaks sees it. */
static void test_rest_breaks_fails_on_a_still_copy_crept_off_its_host_body(void) {
    body_sync_stand_t *crept = run_creep(120, true);
    fails(crept, aligned_line(crept), "rest_breaks.count");
    body_sync_stand_destroy(crept);
}

/* The layer pauses a prediction's pull at most (W + 60) / 2 of any W ticks (README, pause_window):
   a copy recorded paused for a whole window of 120 ticks passes the 90-tick bound. */
static const char *paused_pile_text = "scenario planted\nscene pile60\nseed 52\nguests 1\nend 6s\nlight_mass 20kg\n"
                                      "net g1 rtt 100ms jitter 20ms loss 2%\np1 wait 100ms\nexpect pause_window.max <= 90t\n";
static void test_pause_window_fails_on_a_pause_held_past_the_cap(void) {
    body_sync_error_t error;
    body_sync_stand_t *runs[2];
    for (int k = 0; k < 2; k++) {
        TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(paused_pile_text, strlen(paused_pile_text), &scenario, &error), error.text);
        scene_named(scenario.scene)->build(&scene);
        body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
        runs[k] = body_sync_stand_create(&config, &error);
        TEST_ASSERT_NOT_NULL_MESSAGE(runs[k], error.text);
        stand_testing_plant_pause(runs[k], 120, k == 0 ? 0u : 120u);
        body_sync_stand_run(runs[k]);
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_stand_report(runs[0])->passed, body_sync_stand_report(runs[0])->checks[0].detail);
    fails(runs[1], aligned_line(runs[1]), "pause_window.max");
    body_sync_stand_destroy(runs[0]);
    body_sync_stand_destroy(runs[1]);
}

/* A guest walks through the pile, its boxes the host's copies under the second layer; her copy of
   a box in her path held kinematic is a stall the sync added (the local reference pushes it
   aside), and the pace check must see it. */
static const char *pace_text = "scenario planted\nscene pile60\nseed 53\nguests 1\nsettle 5s\nlight_mass 20kg\n"
                               "net g1 rtt 100ms jitter 20ms loss 2%\np1 walk 0.5 0\np1 walk 3.6 0 speed 2.5 as run\nexpect pace run\n";
static void test_pace_fails_on_a_copy_held_in_the_walkers_path(void) {
    body_sync_error_t error;
    body_sync_stand_t *runs[2];
    for (int k = 0; k < 2; k++) {
        TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(pace_text, strlen(pace_text), &scenario, &error), error.text);
        scene_named(scenario.scene)->build(&scene);
        body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
        runs[k] = body_sync_stand_create(&config, &error);
        TEST_ASSERT_NOT_NULL_MESSAGE(runs[k], error.text);
        /* The pile's near face, two boxes high across her path: pile0..3 and pile20..23. */
        for (int b = 0; k == 1 && b < 8; b++) {
            char name[16];
            snprintf(name, sizeof(name), "pile%d", b < 4 ? b : 16 + b);
            stand_testing_plant_wall(runs[k], 1, name);
        }
        body_sync_stand_run(runs[k]);
    }
    const body_sync_report_t *clean = body_sync_stand_report(runs[0]);
    TEST_ASSERT_TRUE_MESSAGE(clean->passed, clean->checks[0].detail);
    fails(runs[1], aligned_line(runs[1]), "behind the reference");
    body_sync_stand_destroy(runs[0]);
    body_sync_stand_destroy(runs[1]);
}

/* The host runs (4 m/s from x -2) to x 5.6, 0.15 m beyond what the wall at 5.75 lets her
   capsule (0.3 m) reach, so on time she arrives within the 0.2 m of a walk. She meets the crate
   (x 4.5..5.3) about 1.6 s into the walk, at 2.6 s; the guest's 4 kg ball, thrown at 2.2 s over
   1.8 m at 11.5 m/s, strikes it on the host at 2.45 s and has it out of her lane (its near edge
   past z -0.3) by 2.6 s, as she arrives. The cut holds the throw back on the host
   until after 3.0 s: she pins the crate to the wall and stops its depth short, 0.6 m or so, which
   no time lag absorbs. The lag (two one-way paths of 60 ms, 15 ticks of playback delay and the
   cut's 60) spans the throw's delay, so a reference with the guest late keeps her pace; the
   on-time reference alone fails her. */
static const char *late_throw_text = "scenario planted\nscene wall_plank\nseed 7\nguests 1\nsettle 5s\nnet g1 rtt 100ms jitter 10ms loss 2%\n"
                                     "at 2000ms cut g1 for 1s\np1 grab ball\nat 2200ms p1 throw 4.8 0.4 0.4 speed 11.5\n"
                                     "at 1000ms p0 walk 5.6 0 speed 4 as run\nexpect pace run\n";
static void test_pace_holds_a_walk_to_the_others_played_late(void) {
    body_sync_error_t error;
    body_sync_stand_t *runs[2];
    for (int k = 0; k < 2; k++) {
        TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(late_throw_text, strlen(late_throw_text), &scenario, &error), error.text);
        scene_named(scenario.scene)->build(&scene);
        body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
        runs[k] = body_sync_stand_create(&config, &error);
        TEST_ASSERT_NOT_NULL_MESSAGE(runs[k], error.text);
        if (k == 1) {
            stand_testing_plant_pace_on_time(runs[k]);
        }
        body_sync_stand_run(runs[k]);
    }
    const body_sync_report_t *clean = body_sync_stand_report(runs[0]);
    TEST_ASSERT_TRUE_MESSAGE(clean->passed, clean->checks[0].detail);
    fails(runs[1], aligned_line(runs[1]), "behind the reference");
    body_sync_stand_destroy(runs[0]);
    body_sync_stand_destroy(runs[1]);
}

/* mug_table under HOST with its loss share (one digit) and seed, the link cut for 400 ms from
   `cut_ms` when given, the host's seam planted first when `plant` is. Its `expect moved ... solo`
   checks are the ones read. */
static body_sync_stand_t *mug_table(uint32_t rtt, const char *loss, uint64_t seed, uint32_t cut_ms, void (*plant)(body_sync_t *)) {
    char path[512], text[8192], cut[64];
    snprintf(path, sizeof(path), "%s/mug_table_%u.scn", BODY_SYNC_SCENARIOS_DIR, (unsigned)rtt);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    char *at = strstr(text, " loss 1%");
    TEST_ASSERT_NOT_NULL(at);
    at[6] = loss[0];
    if (cut_ms) {
        char *eol = strchr(at, '\n');
        TEST_ASSERT_NOT_NULL(eol);
        int k = snprintf(cut, sizeof(cut), "at %ums cut g1 for 400ms\n", (unsigned)cut_ms);
        memmove(eol + 1 + k, eol + 1, strlen(eol + 1) + 1);
        memcpy(eol + 1, cut, (size_t)k);
    }
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario, .override_seed = true, .seed = seed};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    if (plant) {
        plant(stand_testing_sync(stand, 0));
    }
    body_sync_stand_run(stand);
    return stand;
}

/* How many of the run's `moved ... solo` checks failed, and the worst one's detail. */
static uint32_t solo_failures(body_sync_stand_t *stand, char *worst, size_t size) {
    const body_sync_report_t *r = body_sync_stand_report(stand);
    uint32_t failed = 0;
    double over = -1.0;
    for (uint32_t i = 0; i < r->check_count; i++) {
        const body_sync_check_metrics_t *c = &r->checks[i];
        if (strstr(c->detail, "m solo") && !c->passed) {
            failed++;
            if (c->value - c->limit > over) {
                over = c->value - c->limit;
                snprintf(worst, size, "%s", c->detail);
            }
        }
    }
    return failed;
}

/* The host's copy of a guest's mug may push a table no harder than the mug does solo. With no loss
   and the link cut for 400 ms from 750 ms, the first mug (thrown at 0.3 s, at its table about
   0.75 s) meets the table on the host before the host hears its release: its copy goes on with
   no state after its newest through the cut and catches its clock up after it. Each rule's undoing
   fails there: the copy driven on by that state's velocity (waiting_drive), taken back from it
   (resume_newest), or caught up past the owner's speed (flight_catch_up); so does copy_catch_up,
   a host that plays every flight at the newest state. Over seeds 1-12 at both round trips every
   undoing fails at every pair but flight_catch_up at one (seed 12, 250 ms); the clean run passes
   at all. Seed 24 passes as shipped and at 5 % loss, where a lost send of the release did the
   same as the cut. */
static void test_moved_solo_holds_the_host_to_the_throw_and_fails_on_a_harder_push(void) {
    char worst[256] = "";
    body_sync_stand_t *s = mug_table(100, "1", 24, 0, NULL);
    TEST_ASSERT_TRUE_MESSAGE(body_sync_stand_report(s)->passed, "the shipped throw failed at seed 24");
    body_sync_stand_destroy(s);
    s = mug_table(100, "5", 24, 0, NULL);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, solo_failures(s, worst, sizeof(worst)), worst);
    body_sync_stand_destroy(s);
    void (*plants[])(body_sync_t *) = {body_sync_plant_waiting_drive, body_sync_plant_resume_newest, body_sync_plant_flight_catch_up,
                                       body_sync_plant_copy_catch_up};
    for (uint32_t rtt = 100; rtt <= 250; rtt += 150) {
        s = mug_table(rtt, "0", 7, 750, NULL);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, solo_failures(s, worst, sizeof(worst)), worst);
        body_sync_stand_destroy(s);
        for (size_t k = 0; k < sizeof(plants) / sizeof(plants[0]); k++) {
            s = mug_table(rtt, "0", 7, 750, plants[k]);
            TEST_ASSERT_TRUE_MESSAGE(solo_failures(s, worst, sizeof(worst)) > 0, "a planted harder push passed");
            TEST_ASSERT_FALSE(body_sync_stand_report(s)->passed);
            body_sync_stand_destroy(s);
        }
    }
}

/* The table's travel when a mug in `state` (position, velocity, rotation x y z w, spin) strikes
   it from `phase` of a tick earlier along its path and `oy`, `oz` off it, on a world of the scene
   alone: the solo hit at phase 0, offset 0. */
static float table_travel_from(uint32_t table, const float state[13], float phase, float oy, float oz) {
    static stand_world_t w;
    memset(&w, 0, sizeof(w));
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(stand_world_build(&w, &scene, 2, &error), error.text);
    float h = STAND_DT * phase;
    b3Vec3 p = {state[0] - state[3] * h, state[1] - state[4] * h - 0.5f * STAND_GRAVITY * h * h + oy, state[2] - state[5] * h + oz};
    b3Vec3 v = {state[3], state[4] + STAND_GRAVITY * h, state[5]};
    float wx = state[10], wy = state[11], wz = state[12];
    b3Quat q = {{state[6], state[7], state[8]}, state[9]};
    /* back by the spin over h: q - h/2 (0, w) q */
    b3Quat back = {{q.v.x - 0.5f * h * (wx * q.s + wy * q.v.z - wz * q.v.y), q.v.y - 0.5f * h * (wy * q.s + wz * q.v.x - wx * q.v.z),
                    q.v.z - 0.5f * h * (wz * q.s + wx * q.v.y - wy * q.v.x)},
                   q.s + 0.5f * h * (wx * q.v.x + wy * q.v.y + wz * q.v.z)};
    float n = sqrtf(back.v.x * back.v.x + back.v.y * back.v.y + back.v.z * back.v.z + back.s * back.s);
    back = (b3Quat){{back.v.x / n, back.v.y / n, back.v.z / n}, back.s / n};
    uint32_t mug = table + 1u;
    b3Body_SetTransform(w.slots[mug].body, p, back);
    b3Body_SetLinearVelocity(w.slots[mug].body, v);
    b3Body_SetAngularVelocity(w.slots[mug].body, (b3Vec3){wx, wy, wz});
    b3Vec3 from = b3Body_GetPosition(w.slots[table].body);
    for (int k = 0; k < 240; k++) {
        stand_world_step(&w);
    }
    b3Vec3 to = b3Body_GetPosition(w.slots[table].body);
    stand_world_destroy(&w);
    return sqrtf((to.x - from.x) * (to.x - from.x) + (to.y - from.y) * (to.y - from.y) + (to.z - from.z) * (to.z - from.z));
}

/* The HOST margins of mug_table are derived, and this re-derives them from the scene and the
   throws as they are. The owner's mugs are read on the guest's world the tick before each first
   meets its table (its copy of the table there does not move, but the flight up to it is the
   solo one). Two terms:
   - the velocity grid: the host's copy strikes no faster than the owner's speed as played, which
     the 1/32 m/s grid leaves up to sqrt(3)/64 m/s over it, and the slide grows with the square
     of the speed: 2 x (sqrt(3)/64) / v of the largest slide a mug of that speed can give the
     table, (m v / (m + M))^2 / (2 mu g);
   - the hit's phase: the copy plays its owner's clock at fractional ticks, so it meets the table
     anywhere within a tick of where the owner did, a little off its path; Box3D's answer to the
     same hit over that tick (21 phases) and 1 cm off it (the jitter sweep's largest offset was
     7.5 mm) may pass the solo slide, by most on the turning hit.
   Each table's HOST margin in every mug_table scene covers the two. */
static void test_mug_table_host_margins_cover_the_hits_phase_and_the_grid(void) {
    char path[512], text[8192];
    snprintf(path, sizeof(path), "%s/mug_table_100.scn", BODY_SYNC_SCENARIOS_DIR);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
    size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    static const char *tables[3] = {"table_a", "table_b", "table_c"};
    float last[3][13], strike[3][13];
    bool seen[3] = {false, false, false}, struck[3] = {false, false, false};
    while (body_sync_stand_tick(stand)) {
        stand_world_t *w = stand_testing_world(stand, 1);
        for (int t = 0; t < 3; t++) {
            uint32_t mug = body_sync_scene_find_body(&scene, tables[t]) + 1u;
            b3Vec3 p = b3Body_GetPosition(w->slots[mug].body), v = b3Body_GetLinearVelocity(w->slots[mug].body),
                   s = b3Body_GetAngularVelocity(w->slots[mug].body);
            b3Quat q = b3Body_GetRotation(w->slots[mug].body);
            float now[13] = {p.x, p.y, p.z, v.x, v.y, v.z, q.v.x, q.v.y, q.v.z, q.s, s.x, s.y, s.z};
            /* A flight towards its table (+x, faster than a lean) whose step lost most of that. */
            if (seen[t] && !struck[t] && last[t][3] > 1.0f && v.x < 0.5f * last[t][3]) {
                struck[t] = true;
                memcpy(strike[t], last[t], sizeof(strike[t]));
            }
            memcpy(last[t], now, sizeof(now));
            seen[t] = true;
        }
    }
    body_sync_stand_destroy(stand);
    const body_sync_body_desc_t *floor = &scene.bodies[body_sync_scene_find_body(&scene, "floor")];
    double need[3];
    for (int t = 0; t < 3; t++) {
        TEST_ASSERT_TRUE_MESSAGE(struck[t], "a mug never met its table on the guest's world");
        uint32_t table = body_sync_scene_find_body(&scene, tables[t]);
        const body_sync_body_desc_t *td = &scene.bodies[table], *md = &scene.bodies[table + 1u];
        float speed = sqrtf(strike[t][3] * strike[t][3] + strike[t][4] * strike[t][4] + strike[t][5] * strike[t][5]);
        float mu = sqrtf(td->friction * floor->friction), u = md->mass * speed / (md->mass + td->mass);
        float grid = 2.0f * (sqrtf(3.0f) / 64.0f) / speed * u * u / (2.0f * mu * STAND_GRAVITY);
        float solo = table_travel_from(table, strike[t], 0.0f, 0.0f, 0.0f), worst = solo;
        for (int k = 0; k < 21 * 9; k++) {
            float d = table_travel_from(table, strike[t], (float)(k % 21) / 20.0f, 0.01f * (float)((k / 21) % 3 - 1), 0.01f * (float)(k / 63 - 1));
            worst = d > worst ? d : worst;
        }
        need[t] = (double)(grid + worst - solo);
    }
    static const char *scenes[] = {"mug_table_100", "mug_table_250", "mug_table_jitter"};
    for (size_t k = 0; k < sizeof(scenes) / sizeof(scenes[0]); k++) {
        snprintf(path, sizeof(path), "%s/%s.scn", BODY_SYNC_SCENARIOS_DIR, scenes[k]);
        TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_load(path, &scenario, &error), error.text);
        for (int t = 0; t < 3; t++) {
            double margin = -1.0;
            for (uint32_t i = 0; i < scenario.expect_count; i++) {
                const body_sync_expect_t *x = &scenario.expects[i];
                margin = x->kind == BODY_SYNC_EXPECT_MOVED && x->solo && !x->at_least && strcmp(x->body, tables[t]) == 0 ? x->limit : margin;
            }
            char what[200];
            snprintf(what, sizeof(what), "%s %s: margin %.2f mm under the derived %.2f mm", scenes[k], tables[t], margin * 1000.0, need[t] * 1000.0);
            TEST_ASSERT_TRUE_MESSAGE(margin >= need[t], what);
        }
    }
}

/* A guest's own action whose input waited a tick before it acted fails own_ticks by exactly that
   tick; the same scene unplanted reads 0. The walks and the throw are the cases a move threshold
   alone would pass late: a walk turned 32 degrees off a 3.6 m/s run (6 cm a tick, 5 cm of it along
   the new heading, past half a 2.5 m/s step), and a throw at 6 m/s along a 3.6 m/s carry (18
   degrees up: 5.7 cm of the carry along it, past half its 10 cm step). */
static const char *own_grab_text = "scenario planted\nscene dummy_wall\nguests 1\nnet g1 rtt 100ms jitter 20ms loss 2%\n"
                                   "p1 grab rock_a as lift\nexpect result lift granted\nexpect own_ticks.max <= 0t\n";
static const char *own_punch_text = "scenario planted\nscene mannequin\nguests 1\nnet g1 rtt 120ms jitter 20ms loss 2%\n"
                                    "p1 punch dummy as hit\nexpect result hit hit\nexpect own_ticks.max <= 0t\n";
static const char *own_walk_text = "scenario planted\nscene dummy_wall\nguests 1\nnet g1 rtt 100ms jitter 20ms loss 2%\n"
                                   "p1 walk 0 -4 as go\nexpect result go done\nexpect own_ticks.max <= 0t\n";
static const char *own_turn_text = "scenario planted\nscene dummy_wall\nguests 1\nnet g1 rtt 100ms jitter 20ms loss 2%\n"
                                   "p1 walk 0 -4 speed 3.6 as run\nat 500ms p1 walk 2 -5 speed 2.5 as turn\nexpect result turn done\n"
                                   "expect own_ticks.max <= 0t\n";
static const char *own_throw_text = "scenario planted\nscene dummy_wall\nguests 1\nnet g1 rtt 100ms jitter 20ms loss 2%\n"
                                    "p1 grab rock_a as lift\np1 wait 300ms\np1 throw wall speed 9 as toss\nexpect result toss done\n"
                                    "expect own_ticks.max <= 0t\n";
static const char *own_carry_throw_text = "scenario planted\nscene dummy_wall\nguests 1\nnet g1 rtt 100ms jitter 20ms loss 2%\n"
                                          "p1 grab rock_a as lift\np1 walk 0 -4 speed 3.6 as carry\nat 500ms p1 throw 0 0.5 -4.5 speed 6 as toss\n"
                                          "expect result toss done\nexpect own_ticks.max <= 0t\n";

static body_sync_stand_t *run_late(const char *text, uint32_t action, uint32_t ticks) {
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    if (ticks > 0) {
        stand_testing_plant_own_late(stand, action, ticks);
    }
    body_sync_stand_run(stand);
    return stand;
}

static const body_sync_check_metrics_t *own_check(body_sync_stand_t *stand) {
    const body_sync_report_t *r = body_sync_stand_report(stand);
    for (uint32_t i = 0; i < r->check_count; i++) {
        if (r->checks[i].kind == BODY_SYNC_EXPECT_METRIC_AT_MOST && strncmp(r->checks[i].detail, "own_ticks.max", 13) == 0) {
            return &r->checks[i];
        }
    }
    TEST_FAIL_MESSAGE("no own_ticks check");
    return NULL;
}

static void own_late_fails(const char *text, uint32_t action, const char *why) {
    body_sync_stand_t *clean = run_late(text, action, 0);
    body_sync_stand_t *late = run_late(text, action, 1);
    const body_sync_report_t *r = body_sync_stand_report(clean);
    for (uint32_t i = 0; i < r->check_count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(r->checks[i].passed, r->checks[i].detail);
    }
    TEST_ASSERT_TRUE(own_check(clean)->value == 0.0);
    const body_sync_check_metrics_t *c = own_check(late);
    fails(late, c->line, why);
    TEST_ASSERT_TRUE_MESSAGE(c->value == 1.0, c->detail);
    body_sync_stand_destroy(clean);
    body_sync_stand_destroy(late);
}

static void test_own_ticks_fails_on_a_guests_grab_acting_a_tick_late(void) { own_late_fails(own_grab_text, 0, "own_ticks.max: lift on line 5"); }

static void test_own_ticks_fails_on_a_guests_punch_acting_a_tick_late(void) { own_late_fails(own_punch_text, 0, "own_ticks.max: hit on line 5"); }

static void test_own_ticks_fails_on_a_guests_walk_acting_a_tick_late(void) { own_late_fails(own_walk_text, 0, "own_ticks.max: go on line 5"); }

static void test_own_ticks_fails_on_a_walk_turning_off_a_run_a_tick_late(void) { own_late_fails(own_turn_text, 1, "own_ticks.max: turn on line 6"); }

static void test_own_ticks_fails_on_a_guests_throw_acting_a_tick_late(void) { own_late_fails(own_throw_text, 2, "own_ticks.max: toss on line 7"); }

static void test_own_ticks_fails_on_a_throw_along_a_carry_a_tick_late(void) { own_late_fails(own_carry_throw_text, 2, "own_ticks.max: toss on line 7"); }

/* --mug-table runs the mug_table cases alone: twenty stand runs, a slow test of their own. */
/* A shipped scenario at 200 ms, with every endpoint's shove latch on characters planted back. */
static body_sync_stand_t *run_shipped_at_200ms(const char *name, bool latch_kept) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.scn", BODY_SYNC_SCENARIOS_DIR, name);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    static char text[8192];
    size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    char *rtt = strstr(text, "rtt 100ms");
    TEST_ASSERT_NOT_NULL_MESSAGE(rtt, "the scenario names no 100 ms round trip");
    rtt[4] = '2';
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, n, &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    for (uint32_t e = 0; latch_kept && e <= scenario.guests; e++) {
        body_sync_plant_shove_kept_on_agents(stand_testing_sync(stand, e));
    }
    body_sync_stand_run(stand);
    return stand;
}

/* Her walk out of the pile is her own action at once whatever shove the resting copies gave her
   character: a latch that outlived its step held the walk out for ticks (own_ticks). */
static void test_own_ticks_fails_on_a_shove_kept_on_her_character(void) {
    body_sync_stand_t *clean = run_shipped_at_200ms("layer_leave", false);
    const body_sync_report_t *r = body_sync_stand_report(clean);
    for (uint32_t i = 0; i < r->check_count; i++) {
        if (r->checks[i].kind == BODY_SYNC_EXPECT_METRIC_AT_MOST && strncmp(r->checks[i].detail, "own_ticks.max", 13) == 0) {
            TEST_ASSERT_TRUE_MESSAGE(r->checks[i].passed, r->checks[i].detail);
        }
    }
    body_sync_stand_destroy(clean);
    body_sync_stand_t *kept = run_shipped_at_200ms("layer_leave", true);
    const body_sync_report_t *k = body_sync_stand_report(kept);
    bool seen = false;
    for (uint32_t i = 0; i < k->check_count; i++) {
        if (k->checks[i].kind == BODY_SYNC_EXPECT_METRIC_AT_MOST && strncmp(k->checks[i].detail, "own_ticks.max", 13) == 0) {
            seen = true;
            TEST_ASSERT_FALSE_MESSAGE(k->checks[i].passed, "own_ticks passed with the shove kept on her character: the check cannot see the defect");
        }
    }
    body_sync_stand_destroy(kept);
    TEST_ASSERT_TRUE_MESSAGE(seen, "no own_ticks check");
}

/* seat_rejoin_pile.scn as it is, with the host not keeping a departed guest's seat, or with it
   leaving that seat's bodies under it. */
static body_sync_stand_t *run_seat_rejoin_pile(bool seats_dropped, bool keeps_bodies, bool seat_freed, bool freezes_bodies) {
    char path[512];
    snprintf(path, sizeof(path), "%s/seat_rejoin_pile.scn", BODY_SYNC_SCENARIOS_DIR);
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_load(path, &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario, .plant_seats_dropped = seats_dropped,
                                         .plant_seat_freed_at_end = seat_freed};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    if (keeps_bodies) {
        body_sync_plant_seat_left_keeps_bodies(stand_testing_sync(stand, 0));
    }
    if (freezes_bodies) {
        stand_testing_plant_orphans_frozen(stand);
    }
    body_sync_stand_run(stand);
    return stand;
}

static uint32_t check_line_of(body_sync_stand_t *stand, body_sync_expect_kind_t kind) {
    const body_sync_report_t *r = body_sync_stand_report(stand);
    for (uint32_t i = 0; i < r->check_count; i++) {
        if (r->checks[i].kind == kind) {
            return r->checks[i].line;
        }
    }
    TEST_FAIL_MESSAGE("no such check");
    return 0;
}

static void test_seat_kept_fails_on_a_host_that_frees_a_gone_guests_seat(void) {
    body_sync_stand_t *clean = run_seat_rejoin_pile(false, false, false, false);
    const body_sync_report_t *r = body_sync_stand_report(clean);
    for (uint32_t i = 0; i < r->check_count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(r->checks[i].passed, r->checks[i].detail);
    }
    uint32_t line = check_line_of(clean, BODY_SYNC_EXPECT_SEAT_KEPT);
    body_sync_stand_destroy(clean);
    body_sync_stand_t *planted = run_seat_rejoin_pile(true, false, false, false);
    fails(planted, line, "seat not kept at its end");
    body_sync_stand_destroy(planted);
}

/* The seat is reported kept but freed at once: g2 sits in it, and the returning g1 is seated elsewhere. */
static void test_seat_kept_fails_on_a_returner_seated_elsewhere(void) {
    body_sync_stand_t *clean = run_seat_rejoin_pile(false, false, false, false);
    uint32_t line = check_line_of(clean, BODY_SYNC_EXPECT_SEAT_KEPT);
    body_sync_stand_destroy(clean);
    body_sync_stand_t *planted = run_seat_rejoin_pile(false, false, true, false);
    fails(planted, line, "was seated in her seat 1");
    body_sync_stand_destroy(planted);
}

/* The host takes a gone seat's bodies over but leaves them frozen where her last state put them:
   ownership passes, and only the resume check can tell. */
static void test_orphans_taken_fails_on_bodies_taken_over_and_left_frozen(void) {
    body_sync_stand_t *clean = run_seat_rejoin_pile(false, false, false, false);
    uint32_t line = check_line_of(clean, BODY_SYNC_EXPECT_ORPHANS_TAKEN);
    body_sync_stand_destroy(clean);
    body_sync_stand_t *planted = run_seat_rejoin_pile(false, false, false, true);
    fails(planted, line, "0 resumed on the host");
    body_sync_stand_destroy(planted);
}

static void test_orphans_taken_fails_on_a_host_that_leaves_a_gone_guests_bodies_hers(void) {
    body_sync_stand_t *clean = run_seat_rejoin_pile(false, false, false, false);
    uint32_t line = check_line_of(clean, BODY_SYNC_EXPECT_ORPHANS_TAKEN);
    const body_sync_report_t *r = body_sync_stand_report(clean);
    for (uint32_t i = 0; i < r->check_count; i++) {
        if (r->checks[i].line == line) {
            TEST_ASSERT_NOT_NULL_MESSAGE(strstr(r->checks[i].detail, "in flight at her cut (ball_s)"), r->checks[i].detail); /* the thrown ball among them */
        }
    }
    body_sync_stand_destroy(clean);
    body_sync_stand_t *planted = run_seat_rejoin_pile(false, true, false, false);
    fails(planted, line, "ticks still hers after it");
    body_sync_stand_destroy(planted);
}

static body_sync_stand_t *run_named(const char *name, bool pace_off) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.scn", BODY_SYNC_SCENARIOS_DIR, name);
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_load(path, &scenario, &error), error.text);
    scene_named(scenario.scene)->build(&scene);
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario, .plant_pace_off = pace_off};
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    body_sync_stand_run(stand);
    return stand;
}

/* rate_host_limited.scn with no endpoint pacing: the host tries every tick into the narrow
   channel, and the check that its tries slowed must say so. */
static void test_send_tries_fails_on_a_host_that_does_not_pace(void) {
    body_sync_stand_t *clean = run_named("rate_host_limited", false);
    const body_sync_report_t *r = body_sync_stand_report(clean);
    for (uint32_t i = 0; i < r->check_count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(r->checks[i].passed, r->checks[i].detail);
    }
    uint32_t line = metric_line(clean, "send_tries.min");
    body_sync_stand_destroy(clean);
    body_sync_stand_t *planted = run_named("rate_host_limited", true);
    fails(planted, line, "send_tries.min");
    body_sync_stand_destroy(planted);
}

/* flood_guest.scn plays as ever, and the host's session did drop the flood. */
static void test_a_flooding_guest_is_capped_by_the_host(void) {
    body_sync_stand_t *stand = run_named("flood_guest", false);
    const body_sync_report_t *r = body_sync_stand_report(stand);
    for (uint32_t i = 0; i < r->check_count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(r->checks[i].passed, r->checks[i].detail);
    }
    TEST_ASSERT_TRUE_MESSAGE(r->guest_count >= 1 && r->guests[0].state_flooded > 0, "the host's session dropped nothing of the flood");
    body_sync_stand_destroy(stand);
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--pace") == 0) {
        UNITY_BEGIN();
        RUN_TEST(test_send_tries_fails_on_a_host_that_does_not_pace);
        RUN_TEST(test_a_flooding_guest_is_capped_by_the_host);
        return UNITY_END();
    }
    if (argc > 1 && strcmp(argv[1], "--seat-rejoin") == 0) {
        UNITY_BEGIN();
        RUN_TEST(test_seat_kept_fails_on_a_host_that_frees_a_gone_guests_seat);
        RUN_TEST(test_seat_kept_fails_on_a_returner_seated_elsewhere);
        RUN_TEST(test_orphans_taken_fails_on_a_host_that_leaves_a_gone_guests_bodies_hers);
        RUN_TEST(test_orphans_taken_fails_on_bodies_taken_over_and_left_frozen);
        return UNITY_END();
    }
    if (argc > 1 && strcmp(argv[1], "--own-ticks") == 0) {
        UNITY_BEGIN();
        RUN_TEST(test_own_ticks_fails_on_a_shove_kept_on_her_character);
        return UNITY_END();
    }
    if (argc > 1 && strcmp(argv[1], "--mug-table") == 0) {
        UNITY_BEGIN();
        RUN_TEST(test_moved_solo_holds_the_host_to_the_throw_and_fails_on_a_harder_push);
        RUN_TEST(test_mug_table_host_margins_cover_the_hits_phase_and_the_grid);
        return UNITY_END();
    }
    UNITY_BEGIN();
    RUN_TEST(test_pace_fails_on_a_copy_held_in_the_walkers_path);
    RUN_TEST(test_pace_holds_a_walk_to_the_others_played_late);
    RUN_TEST(test_local_correction_fails_on_a_seam_move_of_a_local_body);
    RUN_TEST(test_local_correction_fails_on_an_offset_set_on_a_local_body);
    RUN_TEST(test_local_turn_fails_on_a_turn_of_a_local_body);
    RUN_TEST(test_own_ticks_fails_on_a_guests_grab_acting_a_tick_late);
    RUN_TEST(test_own_ticks_fails_on_a_guests_punch_acting_a_tick_late);
    RUN_TEST(test_own_ticks_fails_on_a_guests_walk_acting_a_tick_late);
    RUN_TEST(test_own_ticks_fails_on_a_walk_turning_off_a_run_a_tick_late);
    RUN_TEST(test_own_ticks_fails_on_a_guests_throw_acting_a_tick_late);
    RUN_TEST(test_own_ticks_fails_on_a_throw_along_a_carry_a_tick_late);
    RUN_TEST(test_rest_breaks_fails_on_a_copy_knocked_after_rest);
    RUN_TEST(test_rest_breaks_fails_on_a_held_copy_churned_in_steps);
    RUN_TEST(test_rest_jitter_fails_on_a_copy_of_an_awake_still_host_body);
    RUN_TEST(test_a_creeping_host_body_ends_the_rest_as_a_host_wake);
    RUN_TEST(test_a_turning_host_body_ends_the_rest_as_a_host_wake);
    RUN_TEST(test_rest_breaks_fails_on_a_still_copy_crept_off_its_host_body);
    RUN_TEST(test_pause_window_fails_on_a_pause_held_past_the_cap);
    RUN_TEST(test_aligned_gap_fails_on_states_shown_a_tick_early);
    RUN_TEST(test_aligned_gap_fails_on_a_guest_drawing_its_bodies_off_what_it_sends);
    RUN_TEST(test_a_paused_predictions_lead_stays_out_of_aligned_gap);
    RUN_TEST(test_effects_fail_on_a_record_taken_twice);
    RUN_TEST(test_a_record_out_of_place_is_refused);
    RUN_TEST(test_a_table_out_of_place_is_refused);
    RUN_TEST(test_agree_fails_on_a_body_only_a_guest_has);
    RUN_TEST(test_agree_fails_on_a_body_a_guest_lacks);
    RUN_TEST(test_agree_fails_on_a_moved_copy);
    RUN_TEST(test_no_stuck_fails_on_a_kinematic_body_nobody_holds);
    RUN_TEST(test_no_stuck_fails_on_a_holder_that_holds_nothing);
    RUN_TEST(test_no_stuck_fails_on_a_body_left_pinned);
    RUN_TEST(test_no_stuck_fails_on_a_body_under_a_seat_that_left);
    RUN_TEST(test_no_stuck_fails_on_a_move_that_adopts_the_received_type);
    RUN_TEST(test_no_stuck_counts_a_timeout_from_before_a_rejoin);
    RUN_TEST(test_join_drift_fails_on_a_table_that_drops_the_hold);
    RUN_TEST(test_effects_fail_on_a_knock_shown_twice_on_a_guest);
    RUN_TEST(test_effects_ignore_a_characters_own_flag_bits);
    RUN_TEST(test_effects_fail_on_a_knock_applied_twice);
    RUN_TEST(test_effects_fail_on_losses_before_a_rejoin);
    RUN_TEST(test_effects_fail_on_a_broken_body_back_on_a_guest);
    RUN_TEST(test_effects_fail_on_a_spawn_missing_on_a_guest);
    RUN_TEST(test_effects_fail_on_a_break_that_lost_its_spawns);
    RUN_TEST(test_effect_fails_on_a_break_a_guest_never_shows);
    RUN_TEST(test_the_world_hash_sees_what_it_names);
    RUN_TEST(test_return_jump_fails_on_a_return_placed_off);
    RUN_TEST(test_catchup_fails_on_an_offset_that_never_closes);
    RUN_TEST(test_cues_once_fails_on_an_own_cue_played_again);
    RUN_TEST(test_cues_once_fails_on_dedup_off_under_a_doubling_path);
    return UNITY_END();
}
