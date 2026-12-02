#define _CRT_SECURE_NO_WARNINGS
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "body_sync_plant.h"
#include "features/body_sync/body_sync.h"
#include "features/body_sync/body_sync_stand.h"
#include "stand_logic.h"
#include "features/body_sync/body_sync_cues.h"
#include "stand_testing.h"
#include "stub_wire.h"
#include "unity.h"

/* Impact claims end to end on the stand: an honest throw's claim applies once under both
   authority modes, a forged or repeated one applies nothing, and a new throw at a target that
   survived claims again. The planted limits (--plant-claim-approach-scale0,
   --plant-claim-reach-unbounded) must fail the cases tests/CMakeLists.txt names. */

void setUp(void) {}
void tearDown(void) {}

static float plant_reach = 1.0f, plant_approach = 1.0f;
static bool plant_take_reach; /* --plant-take-reach-unbounded: the host grants every take's evidence */
static bool plant_grows;      /* --plant-evidence-grows-over-gaps: the host's evidence grows over its gaps */
static bool plant_sleep;      /* --plant-transform-sleep: guest 1 stops sending a body it carries asleep */
static bool plant_ring_approach; /* --plant-approach-from-ring: a contact's approach is the ring's fastest step */
static bool plant_age;           /* --plant-evidence-age-unbounded: a state stands however long ago the host took it */
static bool plant_end_grace;     /* --plant-end-grace-zero: no claim counts once the agent's ownership ended */
static bool plant_recall_number; /* --plant-recall-keeps-number: a recall leaves the old number standing for claims */
/* --plant-catch-evidence-off: the host reads a catch's gap a character's reach (1.65 m) farther, past
   the grab's allowance whatever the seam measures */
static bool plant_catch_off;
/* --plant-move-keeps-received: the host's move of a body to another guest keeps what it received of
   the old owner */
static bool plant_keeps_received;
static bool plant_ring_off; /* --plant-agent-ring-off: an agent's evidence is its ring of 12 states alone */
/* --plant-handover-keeps-flight: the shell's handover between guests keeps the old owner's state */
static bool plant_keeps_flight;
static body_sync_scene_t scene;
static body_sync_scenario_t scenario;
static bool third_player; /* the next make() gives the breakables a third player and a rock for it */
static uint32_t start_ticks[BODY_SYNC_ENDPOINTS_MAX]; /* the next make()'s session start ticks */

enum { MODE_HOST, MODE_INTERACTION };

/* The mannequin scene with a rock beside each player: what a throw at the dummy needs. */
static void add_rocks(body_sync_scene_t *s) {
    const float at[2][3] = {{0.6f, 0.12f, -0.7f}, {-1.0f, 0.12f, 1.1f}};
    const char *names[2] = {"rock_a", "rock_b"};
    for (int i = 0; i < 2; i++) {
        body_sync_body_desc_t rock = body_sync_body_default(BODY_SYNC_SHAPE_SPHERE, (const float[3]){0.12f, 0.0f, 0.0f}, 2.0f, at[i]);
        snprintf(rock.name, sizeof(rock.name), "%s", names[i]);
        rock.flags = BODY_SYNC_BODY_GRABBABLE;
        TEST_ASSERT_TRUE(body_sync_scene_add(s, &rock) != UINT32_MAX);
    }
}

static body_sync_stand_t *make(const char *text, int mode) {
    body_sync_error_t error;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_scenario_parse(text, strlen(text), &scenario, &error), error.text);
    uint32_t count = 0;
    const body_sync_scene_entry_t *catalog = body_sync_scene_catalog(&count);
    const body_sync_scene_entry_t *entry = body_sync_scene_lookup(catalog, count, scenario.scene);
    TEST_ASSERT_NOT_NULL(entry);
    entry->build(&scene);
    if (strcmp(scenario.scene, "mannequin") == 0) {
        add_rocks(&scene);
    }
    if (third_player) {
        scene.players[scene.player_count++] = (body_sync_player_desc_t){.position = {0.2f, 0.87f, -1.2f}, .yaw = 1.5707963f};
        body_sync_body_desc_t rock = body_sync_body_default(BODY_SYNC_SHAPE_SPHERE, (const float[3]){0.12f, 0.0f, 0.0f}, 2.0f,
                                                            (const float[3]){0.8f, 0.12f, -1.2f});
        snprintf(rock.name, sizeof(rock.name), "rock2");
        rock.flags = BODY_SYNC_BODY_GRABBABLE;
        TEST_ASSERT_TRUE(body_sync_scene_add(&scene, &rock) != UINT32_MAX);
        third_player = false;
    }
    body_sync_stand_config_t config = {.scene = &scene, .scenario = &scenario};
    memcpy(config.start_tick, start_ticks, sizeof(start_ticks));
    memset(start_ticks, 0, sizeof(start_ticks));
    if (mode == MODE_INTERACTION) {
        config.override_authority = true;
        config.authority = BODY_SYNC_AUTHORITY_INTERACTION;
        config.override_light_mass = true;
        config.light_mass_max = 20.0f;
    }
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
    stand_testing_plant_claim_limits(stand, plant_reach, plant_approach);
    stand_testing_plant_catch_offset(stand, plant_catch_off ? 1.65f : 0.0f);
/* The stub has none of the seam's plants: its build runs every case honest, so the claims
   must-fails are the real seam's alone. */
#ifndef CLAIMS_STUB
    if (plant_take_reach) {
        body_sync_plant_take_reach_unbounded(stand_testing_sync(stand, 0));
    }
    if (plant_grows) {
        body_sync_plant_evidence_grows_over_gaps(stand_testing_sync(stand, 0));
    }
    if (plant_sleep) {
        body_sync_plant_transform_sleep(stand_testing_sync(stand, 1));
    }
    if (plant_ring_approach) {
        body_sync_plant_approach_from_ring(stand_testing_sync(stand, 0));
    }
    if (plant_age) {
        body_sync_plant_evidence_age_unbounded(stand_testing_sync(stand, 0));
    }
    if (plant_end_grace) {
        body_sync_plant_end_grace_zero(stand_testing_sync(stand, 0));
    }
    if (plant_recall_number) {
        body_sync_plant_recall_keeps_number(stand_testing_sync(stand, 0));
    }
    if (plant_keeps_received) {
        body_sync_plant_move_keeps_received(stand_testing_sync(stand, 0));
    }
    if (plant_ring_off) {
        body_sync_plant_agent_ring_off(stand_testing_sync(stand, 0));
    }
    if (plant_keeps_flight) {
        body_sync_plant_handover_keeps_flight(stand_testing_sync(stand, 0));
    }
#endif
    return stand;
}

static body_sync_id_t id_of(const char *name) {
    uint32_t index = body_sync_scene_find_body(&scene, name);
    TEST_ASSERT_TRUE(index != UINT32_MAX);
    return body_sync_id_make(index, 1);
}

static const body_sync_guest_metrics_t *guest(body_sync_stand_t *stand) { return &body_sync_stand_report(stand)->guests[0]; }

/* Every claim a seat's host parsed lands in exactly one bucket. */
static void buckets_add_up(const body_sync_report_t *report) {
    for (uint32_t g = 0; g < report->guest_count; g++) {
        const body_sync_guest_metrics_t *m = &report->guests[g];
        TEST_ASSERT_EQUAL_UINT32(m->claims, m->claims_overflow + m->claims_repeat + m->claims_rejected + m->claims_idle + m->claim_effects);
    }
}

static void all_pass(const body_sync_report_t *report) {
    for (uint32_t i = 0; i < report->check_count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(report->checks[i].passed, report->checks[i].detail);
    }
    buckets_add_up(report);
}

static bool knocked_on_host(body_sync_stand_t *stand, const char *name) {
    const stand_slot_t *s = stand_world_slot(stand_testing_world(stand, 0), id_of(name));
    return s && s->knocked;
}

static bool on_host(body_sync_stand_t *stand, const char *name) { return stand_world_slot(stand_testing_world(stand, 0), id_of(name)) != NULL; }

/* Ticks until guest 1 flies `body` (local, its hold settling) and returns its contact number. */
static uint16_t tick_to_flight(body_sync_stand_t *stand, body_sync_id_t body) {
    body_sync_t *g = stand_testing_sync(stand, 1);
    for (int i = 0; i < 600; i++) {
        body_sync_authority_t a;
        uint16_t number = 0;
        if (body_sync_is_local(g, body) && body_sync_authority(g, body, &a) && a.hold == BODY_SYNC_HOLD_UNTIL_SETTLED &&
            body_sync_contact_number(g, body, &number)) {
            return number;
        }
        TEST_ASSERT_TRUE_MESSAGE(body_sync_stand_tick(stand), "the run ended before the throw flew");
    }
    TEST_FAIL_MESSAGE("no flight");
    return 0;
}

/* The host's measure of guest 1's claim of `agent` against `target` at the contact tick that comes
   nearest within its reach, of the guest's last 40 ticks: what a forger free to name any tick
   gets. Its tick in *tick. */
static body_sync_contact_verdict_t best_contact(body_sync_stand_t *stand, body_sync_id_t agent, uint16_t number, body_sync_id_t target,
                                                body_sync_contact_t *out, uint32_t *tick) {
    uint32_t now = stand_testing_tick(stand, 1);
    body_sync_contact_verdict_t best = BODY_SYNC_CONTACT_STALE;
    *out = (body_sync_contact_t){.gap = INFINITY};
    *tick = now;
    for (uint32_t back = 0; back <= 40; back++) {
        body_sync_contact_t c;
        body_sync_contact_verdict_t v = body_sync_check_contact(stand_testing_sync(stand, 0), 1, agent, number, target, now - back, &c);
        if (v != BODY_SYNC_CONTACT_STALE && (isinf(out->gap) || c.gap - c.reach < out->gap - out->reach)) {
            *out = c;
            *tick = now - back;
            best = v;
        }
        out->approach_max = c.approach_max > out->approach_max ? c.approach_max : out->approach_max;
    }
    return best;
}

static void send_claim_at(body_sync_stand_t *stand, body_sync_id_t agent, uint16_t number, body_sync_id_t target, float speed, uint32_t tick) {
    stand_record_t r = {.type = STAND_REC_IMPACT, .target = target, .body = agent, .number = number, .speed = speed, .tick = tick,
                        .cue = stand_testing_cue(stand, 1)};
    uint8_t bytes[STAND_RECORD_MAX];
    uint32_t size = stand_record_encode(&r, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE(size > 0);
    TEST_ASSERT_TRUE(stand_testing_record(stand, 1, bytes, size));
}

/* A claim naming guest 1's tick now as the contact's. */
static void send_claim(body_sync_stand_t *stand, body_sync_id_t agent, uint16_t number, body_sync_id_t target, float speed) {
    stand_record_t r = {.type = STAND_REC_IMPACT, .target = target, .body = agent, .number = number, .speed = speed,
                        .tick = stand_testing_tick(stand, 1), .cue = stand_testing_cue(stand, 1)};
    uint8_t bytes[STAND_RECORD_MAX];
    uint32_t size = stand_record_encode(&r, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE(size > 0);
    TEST_ASSERT_TRUE(stand_testing_record(stand, 1, bytes, size));
}

static const char *glass_text = "scenario claims\nscene breakables\nseed 17\nguests 1\nsettle 10s\nnet g1 rtt 100ms jitter 20ms loss 2%\n"
                                "p1 grab rock as lift\np1 wait 400ms\np1 throw glass speed 7 as throw\n"
                                "expect result lift granted\nexpect effects_once\nexpect no_stuck\n";

static void guest_throw_breaks_glass(int mode) {
    body_sync_stand_t *stand = make(glass_text, mode);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    TEST_ASSERT_FALSE_MESSAGE(on_host(stand, "glass"), "the glass survived an honest throw");
    TEST_ASSERT_TRUE(report->guests[0].claim_effects >= 1);
    TEST_ASSERT_EQUAL_UINT32(0, report->guests[0].claims_format);
    body_sync_stand_destroy(stand);
}
static void test_guest_throw_breaks_glass_host(void) { guest_throw_breaks_glass(MODE_HOST); }
static void test_guest_throw_breaks_glass_interaction(void) { guest_throw_breaks_glass(MODE_INTERACTION); }

static const char *dummy_text = "scenario claims\nscene mannequin\nseed 13\nguests 1\nend 6s\nnet g1 rtt 120ms jitter 20ms loss 2%\n"
                                "p1 grab rock_a as lift\np1 wait 300ms\np1 throw dummy speed 9 as throw\n"
                                "expect result lift granted\nexpect result throw done\nexpect effects_once\nexpect no_stuck\n";

static void guest_throw_knocks_dummy(int mode) {
    body_sync_stand_t *stand = make(dummy_text, mode);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    TEST_ASSERT_TRUE_MESSAGE(knocked_on_host(stand, "dummy"), "a thrown rock did not fell the dummy");
    TEST_ASSERT_EQUAL_UINT32(1, report->guests[0].claim_effects);
    body_sync_stand_destroy(stand);
}
static void test_guest_throw_knocks_dummy_host(void) { guest_throw_knocks_dummy(MODE_HOST); }

/* A heavy door ends the rock's flight on contact under either mode: the guest's release reaches
   the host before its claim, which the gate judges within the grace after that end. */
static void guest_throw_breaks_door(int mode) {
    body_sync_stand_t *stand = make("scenario claims\nscene glass_door\nguests 1\nsettle 8s\nnet g1 rtt 100ms jitter 20ms loss 2%\n"
                                    "p1 walk rock_b\np1 grab rock_b as lift\np1 wait 300ms\np1 throw door speed 9 as throw\n"
                                    "expect result lift granted\nexpect effects_once\nexpect no_stuck\n",
                                    mode);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    TEST_ASSERT_FALSE_MESSAGE(on_host(stand, "door"), "the door survived an honest throw");
    TEST_ASSERT_EQUAL_UINT32(1, report->guests[0].claim_effects);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, report->guests[0].claims_ended, "the door's claim was not judged after the flight's end");
    body_sync_stand_destroy(stand);
}
/* recall_flight as shipped: the host recalls a guest's rock on the tick it meets the glass on her
   world, and her claim of that contact reaches the host after the recall. The gate refuses it as
   revoked; a host that kept the old number standing would break the glass. */
static void recall_drops_the_late_claim(int mode) {
    static char text[BODY_SYNC_SCENARIO_TEXT_MAX + 1];
    FILE *f = fopen(BODY_SYNC_SCENARIOS_DIR "/recall_flight.scn", "rb");
    TEST_ASSERT_NOT_NULL(f);
    size_t n = fread(text, 1, BODY_SYNC_SCENARIO_TEXT_MAX, f);
    fclose(f);
    text[n] = '\0';
    body_sync_stand_t *stand = make(text, mode);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    TEST_ASSERT_TRUE_MESSAGE(guest(stand)->claims >= 1, "no late claim reached the host");
    TEST_ASSERT_TRUE_MESSAGE(on_host(stand, "glass"), "a claim the recall revoked broke the glass");
    all_pass(report);
    body_sync_stand_destroy(stand);
}
/* catch_guest_throw_100 as shipped: g2 grabs g1's throw in flight, and the host grants it on her
   evidence, the flight put back along its velocity to her grab's tick. A host that judged the
   flight where it shows it now, a round trip and a delay on, refuses the honest catch: the box is
   never in her hand on every endpoint. */
static void guest_catches_a_guest_throw(int mode) {
    static char text[BODY_SYNC_SCENARIO_TEXT_MAX + 1];
    FILE *f = fopen(BODY_SYNC_SCENARIOS_DIR "/catch_guest_throw_100.scn", "rb");
    TEST_ASSERT_NOT_NULL(f);
    size_t n = fread(text, 1, BODY_SYNC_SCENARIO_TEXT_MAX, f);
    fclose(f);
    text[n] = '\0';
    body_sync_stand_t *stand = make(text, mode);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    bool held = false;
    for (uint32_t i = 0; i < report->check_count; i++) {
        if (report->checks[i].kind == BODY_SYNC_EXPECT_HELD) {
            held = true;
            TEST_ASSERT_TRUE_MESSAGE(report->checks[i].passed, report->checks[i].detail);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(held, "the scenario checks no hand");
    all_pass(report);
    body_sync_stand_destroy(stand);
}
static void test_a_guest_catches_a_guest_throw_host(void) { guest_catches_a_guest_throw(MODE_HOST); }

static const char *scenario_text(const char *name) {
    static char text[BODY_SYNC_SCENARIO_TEXT_MAX + 1];
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.scn", BODY_SYNC_SCENARIOS_DIR, name);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    size_t n = fread(text, 1, BODY_SYNC_SCENARIO_TEXT_MAX, f);
    fclose(f);
    text[n] = '\0';
    return text;
}

/* catch_guest_throw_250_resend: the record lane resends the catch, which reaches the host 27 ticks
   after the grab, past the 12 states the ring keeps of a character moving every tick: only the
   agent's older ring holds the evidence. */
static void test_a_resent_catch_is_granted(void) {
    body_sync_stand_t *stand = make(scenario_text("catch_guest_throw_250_resend"), MODE_HOST);
    all_pass(body_sync_stand_run(stand));
    body_sync_stand_destroy(stand);
}

/* catch_race as shipped: the first claim is caught, the second refused, and every endpoint agrees. */
static void catch_race_shipped(int mode) {
    body_sync_stand_t *stand = make(scenario_text("catch_race"), mode);
    all_pass(body_sync_stand_run(stand));
    body_sync_stand_destroy(stand);
}
static void test_a_catch_race_is_won_once_host(void) { catch_race_shipped(MODE_HOST); }
static void test_a_catch_race_is_won_once_interaction(void) { catch_race_shipped(MODE_INTERACTION); }

/* g2 forged: her grab of g1's throw claims a flight (a hold until settled) and names no holder. g3
   grabs it from her 200 ms after g2's grab, once g2's states (a flight, no holder) are the host's
   picture of it and before her forged flight settles back to the host. The host grants g2 and
   refuses g3: a catch puts the box in g2's hand on the host whatever she claimed, and only a throw
   from a hand the host granted as a grab is caught. */
static void forged_catch_is_never_caught_back(int mode) {
    body_sync_stand_t *stand = make("scenario claims\nscene four_chars_item\nseed 41\nguests 3\nsettle 6s\n"
                                    "net g1 rtt 100ms jitter 10ms\nnet g2 rtt 100ms jitter 10ms\nnet g3 rtt 100ms jitter 10ms\n"
                                    "p1 grab box as lift\np1 wait 300ms\np1 throw 4 0.2 0 speed 9 as throw\n"
                                    "p2 walk box speed 1 on throw as reach2\np2 grab box as c2\np2 wait 1500ms\np2 drop as put2\n"
                                    "p3 walk box speed 1 on c2 as reach3\np3 wait 200ms\np3 walk box speed 1\np3 grab box as c3\n",
                                    mode);
    stand_testing_plant_catch_hold(stand, 2, BODY_SYNC_HOLD_UNTIL_SETTLED);
    body_sync_id_t box = id_of("box");
    body_sync_authority_t a, granted = {0};
    bool hers = false;
    uint8_t before = BODY_SYNC_SEAT_HOST;
    while (body_sync_stand_tick(stand)) {
        TEST_ASSERT_TRUE(body_sync_authority(stand_testing_sync(stand, 0), box, &a));
        if (a.seat == 2 && !hers) {
            hers = true;
            granted = a;
        }
        TEST_ASSERT_FALSE_MESSAGE(before == 2 && a.seat == 3, "the host let g3 catch the box from g2's forged catch");
        before = a.seat;
    }
    TEST_ASSERT_TRUE_MESSAGE(hers, "g2's forged catch was never granted: the case proves nothing");
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_HOLD_UNTIL_RELEASE, granted.hold, "the host kept g2's claimed hold for the catch");
    const body_sync_report_t *report = body_sync_stand_report(stand);
    int c3 = -1;
    for (uint32_t i = 0; i < report->action_count; i++) {
        c3 = strcmp(report->actions[i].label, "c3") == 0 ? (int)report->actions[i].outcome : c3;
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE(BODY_SYNC_OUTCOME_REFUSED, c3, "g3's grab was not refused by the host: the case proves nothing");
    body_sync_stand_destroy(stand);
}
static void test_a_forged_catch_is_never_caught_back_host(void) { forged_catch_is_never_caught_back(MODE_HOST); }
static void test_a_forged_catch_is_never_caught_back_interaction(void) { forged_catch_is_never_caught_back(MODE_INTERACTION); }

/* catch_guest_throw_100 with the host's own claim of the box three ticks after it granted g2's
   catch, before her first state: the host goes on from its copy as it shows it, held where the
   thrower's states ended, not from the thrower's newest state, which flies it on at 9 m/s. Until
   then it reads the grant's hold and the thrower's flags. */
static void host_claim_after_a_catch(int mode) {
    body_sync_stand_t *stand = make(scenario_text("catch_guest_throw_100"), mode);
    body_sync_t *host = stand_testing_sync(stand, 0);
    body_sync_id_t box = id_of("box");
    body_sync_authority_t a;
    uint32_t grant = 0;
    uint8_t flags = 0;
    while (body_sync_stand_tick(stand)) {
        TEST_ASSERT_TRUE(body_sync_authority(host, box, &a));
        if (grant == 0 && a.seat == 1) {
            flags = body_sync_flags(host, box);
        }
        if (grant == 0 && a.seat == 2) {
            grant = body_sync_stand_now(stand);
            TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_HOLD_UNTIL_RELEASE, a.hold, "the host reads the thrower's hold after the catch");
            TEST_ASSERT_EQUAL_UINT8(flags, body_sync_flags(host, box));
        }
        if (grant != 0 && body_sync_stand_now(stand) == grant + 3u) {
            TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_HOLD_UNTIL_RELEASE, a.hold, "g2's first state came within three ticks: the case proves nothing");
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(host, box, BODY_SYNC_HOLD_UNTIL_RELEASE));
            b3Vec3 v = b3Body_GetLinearVelocity(body_sync_body(host, box));
            TEST_ASSERT_TRUE_MESSAGE(sqrtf(v.x * v.x + v.y * v.y + v.z * v.z) < 3.0f, "the host's claim goes on with the thrower's flight");
            break;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(grant != 0, "the catch was never granted");
    body_sync_stand_destroy(stand);
}
static void test_a_host_claim_after_a_catch_holds_host(void) { host_claim_after_a_catch(MODE_HOST); }
static void test_a_host_claim_after_a_catch_holds_interaction(void) { host_claim_after_a_catch(MODE_INTERACTION); }
static void test_a_guest_catches_a_guest_throw_interaction(void) { guest_catches_a_guest_throw(MODE_INTERACTION); }

/* A guest's claim of another guest's flight far out of her reach, made outside any grab: the host
   refuses it, the box flies on under its thrower and lands, and the worlds agree at rest. */
static void far_catch_is_refused(int mode) {
    body_sync_stand_t *stand = make("scenario claims\nscene four_chars_item\nseed 5\nguests 2\nsettle 6s\n"
                                    "net g1 rtt 100ms jitter 10ms\nnet g2 rtt 100ms jitter 10ms\n"
                                    "p1 grab box as lift\np1 wait 300ms\np1 throw -1 0.2 4 speed 9 as throw\n"
                                    "expect result throw done\nexpect agree_at_rest 5cm\nexpect no_stuck\nexpect late_drops.count <= 0\n",
                                    mode);
    body_sync_id_t box = id_of("box");
    body_sync_authority_t a;
    while (body_sync_stand_now(stand) < 40 && body_sync_stand_tick(stand)) {
    }
    TEST_ASSERT_TRUE(body_sync_authority(stand_testing_sync(stand, 0), box, &a));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(1, a.seat, "the throw is not in flight under g1");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(stand_testing_sync(stand, 2), box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    while (body_sync_stand_tick(stand)) {
        TEST_ASSERT_TRUE(body_sync_authority(stand_testing_sync(stand, 0), box, &a));
        TEST_ASSERT_NOT_EQUAL_MESSAGE(2, a.seat, "the host granted a catch from far out of reach");
    }
    all_pass(body_sync_stand_report(stand));
    body_sync_stand_destroy(stand);
}
static void test_a_far_catch_is_refused_host(void) { far_catch_is_refused(MODE_HOST); }
static void test_a_far_catch_is_refused_interaction(void) { far_catch_is_refused(MODE_INTERACTION); }

static void test_a_recall_drops_the_late_claim_host(void) { recall_drops_the_late_claim(MODE_HOST); }
static void test_a_recall_drops_the_late_claim_interaction(void) { recall_drops_the_late_claim(MODE_INTERACTION); }

static void test_guest_throw_breaks_door_host(void) { guest_throw_breaks_door(MODE_HOST); }
static void test_guest_throw_breaks_door_interaction(void) { guest_throw_breaks_door(MODE_INTERACTION); }
static void test_guest_throw_knocks_dummy_interaction(void) { guest_throw_knocks_dummy(MODE_INTERACTION); }

/* The host's own throw is judged on the host by the same rule: no claim crosses. */
static void test_host_throw_knocks_dummy(void) {
    body_sync_stand_t *stand = make("scenario claims\nscene mannequin\nseed 13\nguests 1\nend 6s\nnet g1 rtt 120ms\n"
                                    "p0 grab rock_b as lift\np0 wait 300ms\np0 throw dummy speed 9 as throw\n"
                                    "expect result throw done\nexpect effects_once\nexpect no_stuck\n",
                                    MODE_HOST);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    TEST_ASSERT_TRUE(knocked_on_host(stand, "dummy"));
    TEST_ASSERT_EQUAL_UINT32(0, report->guests[0].claims);
    body_sync_stand_destroy(stand);
}

/* The first throw's claim is refused (its approach read as 0), the dummy stands; the second
   throw flies under a new number and claims it again. */
static void test_second_throw_claims_again(void) {
    body_sync_stand_t *stand = make("scenario claims\nscene mannequin\nseed 13\nguests 1\nend 12s\nnet g1 rtt 120ms jitter 20ms loss 2%\n"
                                    "p1 grab rock_a as lift\np1 wait 300ms\np1 throw dummy speed 9 as throw\np1 wait 1500ms\n"
                                    "p1 walk rock_a\np1 grab rock_a as lift2\np1 wait 300ms\np1 throw dummy speed 9 as throw2\n"
                                    "expect result lift2 granted\nexpect effects_once\nexpect no_stuck\n",
                                    MODE_HOST);
    stand_testing_plant_claim_limits(stand, plant_reach, 0.0f);
    bool refused = false;
    for (int i = 0; i < 400 && !refused; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
        refused = guest(stand)->claims_rejected >= 1;
    }
    TEST_ASSERT_TRUE_MESSAGE(refused, "the first throw sent no claim");
    TEST_ASSERT_FALSE(knocked_on_host(stand, "dummy"));
    stand_testing_plant_claim_limits(stand, plant_reach, plant_approach);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    TEST_ASSERT_TRUE_MESSAGE(knocked_on_host(stand, "dummy"), "the second throw did not claim the dummy");
    TEST_ASSERT_TRUE(report->guests[0].claims >= 2);
    TEST_ASSERT_EQUAL_UINT32(1, report->guests[0].claim_effects);
    body_sync_stand_destroy(stand);
}

/* A claim under the flying rock's own number, of the crate metres from it: the gate says OK
   (the seat flies the rock), the reach refuses it. The speed is within the approach the host
   sees, so only the reach stands between the forgery and the crate. */
static void forged_far_claim_is_rejected(int mode) {
    body_sync_stand_t *stand = make(glass_text, mode);
    body_sync_id_t rock = id_of("rock");
    uint16_t number = tick_to_flight(stand, rock);
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    send_claim(stand, rock, number, id_of("crate"), 6.5f);
    TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    TEST_ASSERT_TRUE_MESSAGE(on_host(stand, "crate"), "a forged far claim broke the crate");
    TEST_ASSERT_EQUAL_UINT32(1, guest(stand)->claims_rejected);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    TEST_ASSERT_TRUE(on_host(stand, "crate"));
    TEST_ASSERT_FALSE(on_host(stand, "glass"));
    body_sync_stand_destroy(stand);
}
static void test_forged_far_claim_is_rejected_host(void) { forged_far_claim_is_rejected(MODE_HOST); }
static void test_forged_far_claim_is_rejected_interaction(void) { forged_far_claim_is_rejected(MODE_INTERACTION); }

/* A guest that really flings its flying rock straight up at 40 m/s (its states then declare that
   speed, and the host sees the rock rise) still cannot claim the crate metres to its side: the
   contact must lie on the path the host's own taken states show. */
static void flung_far_claim_is_rejected(int mode) {
    body_sync_stand_t *stand = make(glass_text, mode);
    body_sync_id_t rock = id_of("rock"), crate = id_of("crate");
    uint16_t number = tick_to_flight(stand, rock);
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    b3BodyId body = stand_testing_world(stand, 1)->slots[body_sync_id_slot(rock)].body;
    b3Vec3 v = b3Body_GetLinearVelocity(body);
    b3Body_SetLinearVelocity(body, (b3Vec3){v.x, v.y + 40.0f, v.z});
    body_sync_contact_t c = {.approach_max = 0.0f};
    uint32_t tick = 0;
    for (int i = 0; i < 30 && !(c.approach_max > 20.0f); i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
        best_contact(stand, rock, number, crate, &c, &tick);
    }
    /* The speed bound alone would pass the claim now. */
    TEST_ASSERT_TRUE_MESSAGE(c.approach_max > 20.0f, "the host did not see the fling");
    send_claim_at(stand, rock, number, crate, 6.5f, tick);
    TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    TEST_ASSERT_TRUE_MESSAGE(on_host(stand, "crate"), "a flung rock's claim broke the crate");
    TEST_ASSERT_EQUAL_UINT32(1, guest(stand)->claims_rejected);
    buckets_add_up(body_sync_stand_report(stand));
    body_sync_stand_destroy(stand);
}
static void test_flung_far_claim_is_rejected_host(void) { flung_far_claim_is_rejected(MODE_HOST); }
static void test_flung_far_claim_is_rejected_interaction(void) { flung_far_claim_is_rejected(MODE_INTERACTION); }

/* A claim of the glass the rock is about to meet, at a speed no throw the host saw gives: refused
   by the speed bound alone (the gap is within the reach then). */
static void test_inflated_claim_speed_is_rejected(void) {
    body_sync_stand_t *stand = make(glass_text, MODE_HOST);
    body_sync_id_t rock = id_of("rock"), glass = id_of("glass");
    uint16_t number = tick_to_flight(stand, rock);
    body_sync_contact_t c = {.gap = INFINITY};
    uint32_t tick = 0;
    for (int i = 0; i < 120 && !(c.gap <= c.reach); i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
        TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, best_contact(stand, rock, number, glass, &c, &tick));
    }
    TEST_ASSERT_TRUE_MESSAGE(c.gap <= c.reach, "the rock never came within reach of the glass");
    send_claim_at(stand, rock, number, glass, 60.0f, tick);
    TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    TEST_ASSERT_TRUE_MESSAGE(on_host(stand, "glass"), "a claim at 60 m/s broke the glass");
    TEST_ASSERT_EQUAL_UINT32(1, guest(stand)->claims_rejected);
    body_sync_stand_destroy(stand);
}

static const char *two_seats_text = "scenario claims\nscene breakables\nseed 17\nguests 2\nsettle 10s\n"
                                    "net g1 rtt 100ms jitter 20ms loss 2%\nnet g2 rtt 100ms jitter 20ms loss 2%\n"
                                    "p1 grab rock as lift\np1 wait 400ms\np1 throw glass speed 7 as throw\n"
                                    "p2 grab rock2 as lift2\np2 wait 400ms\np2 throw glass speed 7 as throw2\n"
                                    "expect effects_once\nexpect no_stuck\n";

/* Two seats throw at one glass: it breaks once, whichever claim the host takes first. */
static void test_two_seats_claim_one_target(void) {
    third_player = true;
    body_sync_stand_t *stand = make(two_seats_text, MODE_HOST);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    TEST_ASSERT_FALSE(on_host(stand, "glass"));
    TEST_ASSERT_EQUAL_UINT32(1, report->guests[0].claim_effects + report->guests[1].claim_effects);
    body_sync_stand_destroy(stand);
}

/* Seat 2 floods the host with claims every tick, without cues so its cue cap does not thin them;
   seat 1's honest throw still breaks the glass, and only seat 2's overflow counts. */
static void test_a_flood_starves_only_its_own_seat(void) {
    third_player = true;
    body_sync_stand_t *stand = make("scenario claims\nscene breakables\nseed 17\nguests 2\nsettle 10s\n"
                                    "net g1 rtt 100ms jitter 20ms loss 2%\nnet g2 rtt 100ms jitter 20ms loss 2%\n"
                                    "p1 grab rock as lift\np1 wait 400ms\np1 throw glass speed 7 as throw\n",
                                    MODE_HOST);
    body_sync_id_t glass = id_of("glass"), rock2 = id_of("rock2");
    tick_to_flight(stand, id_of("rock"));
    bool applied = false;
    for (int t = 0; t < 300 && !applied; t++) {
        stand_record_t r = {.type = STAND_REC_IMPACT, .target = glass, .body = rock2, .speed = 6.5f, .tick = stand_testing_tick(stand, 2)};
        uint8_t bytes[STAND_RECORD_MAX];
        for (uint16_t n = 0; n < 300; n++) {
            r.number = (uint16_t)(t * 300 + n);
            uint32_t size = stand_record_encode(&r, bytes, sizeof(bytes));
            TEST_ASSERT_TRUE(stand_testing_record(stand, 2, bytes, size));
        }
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
        applied = body_sync_stand_report(stand)->guests[0].claim_effects >= 1;
    }
    const body_sync_report_t *report = body_sync_stand_report(stand);
    TEST_ASSERT_TRUE_MESSAGE(applied, "seat 1's claim was starved");
    TEST_ASSERT_EQUAL_UINT32(0, report->guests[0].claims_overflow);
    TEST_ASSERT_TRUE(report->guests[1].claims_overflow > 0);
    buckets_add_up(report);
    body_sync_stand_destroy(stand);
}

/* A guest declares its character 60 m/s faster than it moves, then claims a take of the box two
   metres off: the take's evidence is what the host took of the character, which never came
   near, so the host refuses it. */
static void test_inflated_far_take_is_refused(void) {
    body_sync_stand_t *stand = make("scenario take\nscene two_chars_item\nseed 5\nguests 1\nend 6s\nnet g1 rtt 60ms\np1 wait 3s\n",
                                    MODE_INTERACTION);
    body_sync_t *host = stand_testing_sync(stand, 0);
    body_sync_id_t box = id_of("box"), me = body_sync_id_make(scene.body_count + 1u, 1);
    for (int i = 0; i < 30; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    const float add[3] = {60.0f, 0.0f, 0.0f};
    stand_testing_plant_declared_velocity(stand, 1, me, add, 40);
    for (int i = 0; i < 20; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    body_sync_traffic_t before, after;
    body_sync_traffic(host, 1, &before);
    stub_record_t take = {.type = STUB_REC_CLAIM, .id = box, .hold = BODY_SYNC_HOLD_UNTIL_REST, .sequence = 0x7001};
    uint8_t bytes[STUB_RECORD_BYTES_MAX];
    uint32_t size = stub_wire_put_record(&take, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE(size > 0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_record(host, 1, body_sync_stand_now(stand), bytes, size));
    TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(host, box, &a));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(BODY_SYNC_SEAT_HOST, a.seat, "a take two metres off its agent was granted");
    body_sync_traffic(host, 1, &after);
    TEST_ASSERT_EQUAL_UINT32(before.take_refusals + 1u, after.take_refusals);
    body_sync_stand_destroy(stand);
}

/* A forger watches the host's measure of its flying rock against the crate every tick from the
   throw on and claims the crate the first tick the measure would take it. Under `text`'s network
   the host's evidence has gaps (a long round trip, a cut link); a gap is no evidence, so the
   measure never comes within reach and the crate stands. */
static void forger_never_fits(const char *text, int mode) {
    body_sync_stand_t *stand = make(text, mode);
    body_sync_id_t rock = id_of("rock"), crate = id_of("crate");
    uint16_t number = tick_to_flight(stand, rock);
    float best = INFINITY;
    bool sent = false;
    for (int i = 0; i < 400 && !sent && body_sync_stand_tick(stand); i++) {
        body_sync_contact_t c;
        uint32_t tick;
        if (best_contact(stand, rock, number, crate, &c, &tick) != BODY_SYNC_CONTACT_OK || isinf(c.gap)) {
            continue;
        }
        best = c.gap - c.reach < best ? c.gap - c.reach : best;
        if (c.gap <= c.reach && c.approach_max * STAND_IMPACT_SPEED_SCALE + STAND_IMPACT_SPEED_SLACK >= 6.5f) {
            send_claim_at(stand, rock, number, crate, 6.5f, tick);
            sent = true;
        }
    }
    body_sync_stand_tick(stand); /* judges a claim sent on the last tick; the run may have ended */
    char why[96];
    snprintf(why, sizeof(why), "the forger's measure came within reach (gap less reach %.2f m)", (double)best);
    TEST_ASSERT_TRUE_MESSAGE(best > 0.0f, why);
    TEST_ASSERT_TRUE_MESSAGE(on_host(stand, "crate"), "a forged claim broke the crate");
    buckets_add_up(body_sync_stand_report(stand));
    body_sync_stand_destroy(stand);
}

static const char *rtt600_text = "scenario claims\nscene breakables\nseed 17\nguests 1\nsettle 10s\nnet g1 rtt 600ms\n"
                                 "p1 grab rock as lift\np1 wait 400ms\np1 throw glass speed 7 as throw\n";
static void test_forger_at_600ms_never_fits_host(void) { forger_never_fits(rtt600_text, MODE_HOST); }
static void test_forger_at_600ms_never_fits_interaction(void) { forger_never_fits(rtt600_text, MODE_INTERACTION); }

/* The guest's link cut for 500 ms two ticks into the throw's flight. */
static void forger_after_a_cut(int mode) {
    body_sync_stand_t *stand = make(glass_text, mode);
    tick_to_flight(stand, id_of("rock"));
    uint32_t flight = body_sync_stand_now(stand);
    body_sync_stand_destroy(stand);
    char text[512];
    snprintf(text, sizeof(text),
             "scenario claims\nscene breakables\nseed 17\nguests 1\nsettle 10s\nnet g1 rtt 100ms jitter 20ms loss 2%%\n"
             "at %ums cut g1 for 500ms\np1 grab rock as lift\np1 wait 400ms\np1 throw glass speed 7 as throw\n",
             (flight + 2u) * 1000u / 60u);
    forger_never_fits(text, mode);
}
static void test_forger_after_a_cut_never_fits_host(void) { forger_after_a_cut(MODE_HOST); }
static void test_forger_after_a_cut_never_fits_interaction(void) { forger_after_a_cut(MODE_INTERACTION); }

/* Guest 1 flies its rock three steps at 18 m/s toward the crate, then rolls it nine steps at
   0.6 m/s to stop 8 cm short of it (so its own world sees no contact), and claims the crate hit
   at 20 m/s at the roll's tick. The host's evidence puts the rock there, so only the approach
   stands between the claim and the crate: the roll's, never the fast steps before it. */
static void gentle_touch_claims_no_hard_hit(int mode) {
    body_sync_stand_t *stand = make("scenario claims\nscene breakables\nseed 17\nguests 1\nsettle 10s\nnet g1 rtt 100ms\n"
                                    "p1 grab rock as lift\np1 wait 400ms\np1 throw glass speed 7 as throw\n",
                                    mode);
    body_sync_id_t rock = id_of("rock"), crate = id_of("crate");
    uint16_t number = tick_to_flight(stand, rock);
    b3BodyId body = stand_testing_world(stand, 1)->slots[body_sync_id_slot(rock)].body;
    b3AABB box = b3Body_ComputeAABB(stand_testing_world(stand, 0)->slots[body_sync_id_slot(crate)].body);
    float stop = box.upperBound.x + 0.12f + 0.08f, y = 0.5f * (box.lowerBound.y + box.upperBound.y), z = 0.5f * (box.lowerBound.z + box.upperBound.z);
    float x[13];
    for (int k = 12; k >= 0; k--) {
        x[k] = k == 12 ? stop : x[k + 1] + (k < 3 ? 0.3f : 0.01f);
    }
    b3Body_SetGravityScale(body, 0.0f);
    for (int k = 0; k < 12; k++) {
        b3Body_SetTransform(body, (b3Vec3){x[k], y, z}, b3Body_GetRotation(body));
        b3Body_SetLinearVelocity(body, (b3Vec3){(x[k + 1] - x[k]) * 60.0f, 0.0f, 0.0f});
        b3Body_SetAngularVelocity(body, (b3Vec3){0.0f, 0.0f, 0.0f});
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    b3Body_SetLinearVelocity(body, (b3Vec3){0.0f, 0.0f, 0.0f});
    /* The latest tick the host's evidence fits: on from the roll's states, past the fast ones'
       reach of a chord's spacing. */
    body_sync_contact_t at = {.gap = INFINITY};
    uint32_t tick = 0;
    for (int i = 0; i < 30 && !(at.gap <= at.reach); i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
        for (uint32_t back = 0, now = stand_testing_tick(stand, 1); back <= 40 && !(at.gap <= at.reach); back++) {
            tick = now - back;
            TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, body_sync_check_contact(stand_testing_sync(stand, 0), 1, rock, number, crate, tick, &at));
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(at.gap <= at.reach, "the host took no state of the roll beside the crate");
    char why[96];
    snprintf(why, sizeof(why), "the roll's approach read %.2f m/s", (double)at.approach_max);
    TEST_ASSERT_TRUE_MESSAGE(at.approach_max < 2.0f, why);
    send_claim_at(stand, rock, number, crate, 20.0f, tick);
    TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    TEST_ASSERT_TRUE_MESSAGE(on_host(stand, "crate"), "a gentle touch's claim broke the crate");
    TEST_ASSERT_EQUAL_UINT32(1, guest(stand)->claims_rejected);
    buckets_add_up(body_sync_stand_report(stand));
    body_sync_stand_destroy(stand);
}
static void test_a_gentle_touch_claims_no_hard_hit_host(void) { gentle_touch_claims_no_hard_hit(MODE_HOST); }
static void test_a_gentle_touch_claims_no_hard_hit_interaction(void) { gentle_touch_claims_no_hard_hit(MODE_INTERACTION); }

/* Guest 1 carries its rock to a stop; the rock rests and goes out no more, while the character's
   states keep the seat heard. The host puts the crate beside the rock: a claim of it at the
   rock's last states fits while they are fresh; a second later, naming the same tick, it has no
   evidence, as the host's own clock dates those states, not the claim's tick. */
static void old_contact_tick_has_no_evidence(int mode) {
    body_sync_stand_t *stand = make("scenario claims\nscene breakables\nseed 17\nguests 1\nsettle 10s\nnet g1 rtt 100ms\n"
                                    "p1 grab rock as lift\np1 wait 300ms\np1 walk 2.0 0\np1 wait 3s\n",
                                    mode);
    body_sync_id_t rock = id_of("rock"), crate = id_of("crate");
    body_sync_t *host = stand_testing_sync(stand, 0);
    b3BodyId carried = stand_testing_world(stand, 0)->slots[body_sync_id_slot(rock)].body;
    b3BodyId box = stand_testing_world(stand, 0)->slots[body_sync_id_slot(crate)].body;
    b3Vec3 was = b3Body_GetPosition(carried);
    for (int i = 0, still = 0; i < 600 && still < 10; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
        b3Vec3 is = b3Body_GetPosition(carried);
        still = is.x > 1.5f && fabsf(is.x - was.x) + fabsf(is.z - was.z) < 1e-4f ? still + 1 : 0;
        was = is;
    }
    uint16_t number = 0;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_contact_number(stand_testing_sync(stand, 1), rock, &number), "the carried rock names no number");
    b3AABB r = b3Body_ComputeAABB(carried);
    b3Body_SetGravityScale(box, 0.0f);
    b3Body_SetTransform(box, (b3Vec3){r.upperBound.x + 0.3f + 0.08f, was.y, was.z}, b3Body_GetRotation(box));
    body_sync_contact_t fresh = {.gap = INFINITY};
    uint32_t tick = 0;
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, best_contact(stand, rock, number, crate, &fresh, &tick));
    TEST_ASSERT_TRUE_MESSAGE(fresh.gap <= fresh.reach, "the rock beside the crate has no evidence while fresh");
    for (int i = 0; i < 60; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    TEST_ASSERT_TRUE_MESSAGE(stand_testing_tick(stand, 1) - tick <= STAND_CONTACT_AGE_MAX_TICKS, "the claim would be past the parser's range");
    body_sync_contact_t late;
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, body_sync_check_contact(host, 1, rock, number, crate, tick, &late));
    TEST_ASSERT_TRUE_MESSAGE(isinf(late.gap), "a contact named a second after its states had evidence");
    send_claim_at(stand, rock, number, crate, 1.0f, tick);
    TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    TEST_ASSERT_EQUAL_UINT32(1, guest(stand)->claims_rejected);
    buckets_add_up(body_sync_stand_report(stand));
    body_sync_stand_destroy(stand);
}
static void test_an_old_contact_tick_has_no_evidence_host(void) { old_contact_tick_has_no_evidence(MODE_HOST); }
static void test_an_old_contact_tick_has_no_evidence_interaction(void) { old_contact_tick_has_no_evidence(MODE_INTERACTION); }

/* A hit claim from guest `seat` on `target`, swung from where the host has the target, stamped
   with the guest's tick `tick`, under `cue` (0: none). */
static void send_hit_at(body_sync_stand_t *stand, uint8_t seat, body_sync_id_t target, uint16_t cue, uint32_t tick) {
    const stand_slot_t *slot = stand_world_slot(stand_testing_world(stand, 0), target);
    TEST_ASSERT_NOT_NULL(slot);
    b3Vec3 at = b3Body_GetPosition(slot->body);
    stand_record_t r = {.type = STAND_REC_HIT, .target = target, .action = BODY_SYNC_SCENARIO_ACTIONS_MAX - 1, .origin = {at.x, at.y, at.z},
                        .tick = tick, .cue = cue};
    uint8_t bytes[STAND_RECORD_MAX];
    uint32_t size = stand_record_encode(&r, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE(size > 0);
    TEST_ASSERT_TRUE(stand_testing_record(stand, seat, bytes, size));
}

static void send_hit(body_sync_stand_t *stand, uint8_t seat, body_sync_id_t target, uint16_t cue) {
    send_hit_at(stand, seat, target, cue, stand_testing_tick(stand, seat));
}

static const char *idle_text = "scenario idle\nscene breakables\nseed 17\nguests 1\nsettle 6s\nnet g1 rtt 100ms\np1 wait 3s\n"
                               "expect effects_once\n";

/* A burst of cues fills the host's queue to the guest: the removal and the spawns of the crate a
   hit breaks, and the verdict on that hit, shed cues and still arrive; a removal past a queue full
   of records that are not cues is lost and counted, and effects_once fails on it. */
static void test_state_and_verdicts_outrank_cues_in_a_full_queue(void) {
    body_sync_stand_t *stand = make(idle_text, MODE_HOST);
    for (int i = 0; i < 30; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    TEST_ASSERT_EQUAL_UINT32(256, stand_testing_flood(stand, 1, STAND_REC_CUE, 256));
    TEST_ASSERT_EQUAL_UINT32(0, stand_testing_flood(stand, 1, STAND_REC_CUE, 1));
    send_hit(stand, 1, id_of("crate"), stand_testing_cue(stand, 1));
    const body_sync_report_t *report = body_sync_stand_run(stand);
    TEST_ASSERT_TRUE_MESSAGE(stand_testing_records_in(stand, 1, STAND_REC_REMOVE) >= 1, "the crate's removal never came");
    TEST_ASSERT_TRUE_MESSAGE(stand_testing_records_in(stand, 1, STAND_REC_SPAWN) >= 1, "the crate's contents never came");
    TEST_ASSERT_TRUE_MESSAGE(stand_testing_records_in(stand, 1, STAND_REC_VERDICT) >= 1, "the hit's verdict never came");
    TEST_ASSERT_EQUAL_UINT32(0, stand_testing_records_lost(stand, 0));
    TEST_ASSERT_TRUE(report->guests[0].cue_shed >= 2);
    TEST_ASSERT_FALSE(stand_world_slot(stand_testing_world(stand, 1), id_of("crate")) != NULL);
    all_pass(report);
    body_sync_stand_destroy(stand);

    stand = make(idle_text, MODE_HOST);
    for (int i = 0; i < 30; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    TEST_ASSERT_EQUAL_UINT32(256, stand_testing_flood(stand, 1, STAND_REC_REMOVE, 257));
    TEST_ASSERT_EQUAL_UINT32(1, stand_testing_records_lost(stand, 0));
    report = body_sync_stand_run(stand);
    TEST_ASSERT_FALSE(report->passed);
    bool caught = false;
    for (uint32_t i = 0; i < report->check_count; i++) {
        caught = caught || (report->checks[i].kind == BODY_SYNC_EXPECT_EFFECTS_ONCE && !report->checks[i].passed &&
                            strstr(report->checks[i].detail, "lost 1 records") != NULL);
    }
    TEST_ASSERT_TRUE_MESSAGE(caught, "a lost removal passed effects_once");
    body_sync_stand_destroy(stand);
}

static const char *cap_text = "scenario cap\nscene four_chars_item\nseed 23\nguests 2\nsettle 8s\nnet g1 rtt 100ms\nnet g2 rtt 100ms\n"
                              "p1 wait 3s\nexpect effects_once\nexpect no_stuck\n";

/* A guest's `count` hit claims arriving in one host tick, all stamped one tick (`spread` false) or
   each a tick later than the last (an honest burst after a resend): the host judges every one,
   takes the cue cap's worth of cues, caps the rest (judged without a cue), relays at most the cap
   to the other guest, and loses none of its records. */
static void host_caps_a_guests_cues(bool spread, uint16_t count) {
    body_sync_stand_t *stand = make(cap_text, MODE_HOST);
    for (int i = 0; i < 90; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    const uint32_t cap = BODY_SYNC_CUE_WINDOW / (60u * BODY_SYNC_CUE_LAG_MAX_S);
    uint16_t first = stand_testing_cue(stand, 1);
    uint32_t now = stand_testing_tick(stand, 1);
    for (uint16_t k = 0; k < count; k++) {
        send_hit_at(stand, 1, id_of("box"), (uint16_t)(first + k), spread ? now - (count - 1u) + k : now);
    }
    const body_sync_report_t *report = body_sync_stand_run(stand);
    uint32_t relayed = stand_testing_records_in(stand, 2, STAND_REC_CUE);
    TEST_ASSERT_TRUE_MESSAGE(relayed >= 1 && relayed <= cap, "the other guest got more cues than the cap");
    TEST_ASSERT_EQUAL_UINT32(0, report->guests[0].claims_format);
    TEST_ASSERT_EQUAL_UINT32(count, report->guests[0].claims);
    TEST_ASSERT_EQUAL_UINT32(count - cap, report->guests[0].cue_capped);
    buckets_add_up(report);
    TEST_ASSERT_EQUAL_UINT32(0, stand_testing_records_lost(stand, 0));
    TEST_ASSERT_EQUAL_UINT32(0, report->guests[1].cue_refused);
    TEST_ASSERT_EQUAL_UINT32(0, report->guests[1].refused);
    all_pass(report);
    body_sync_stand_destroy(stand);
}
static void test_the_host_caps_a_guests_cues_in_one_tick(void) { host_caps_a_guests_cues(false, 64); }
static void test_the_host_caps_cues_stamped_a_tick_apart(void) { host_caps_a_guests_cues(true, 64); }
static void test_an_honest_burst_loses_cues_never_intents(void) { host_caps_a_guests_cues(true, 40); }

static const char *shed_text = "scenario shed\nscene four_chars_item\nseed 23\nguests 2\nsettle 8s\nnet g1 rtt 100ms\nnet g2 rtt 100ms\n"
                               "p1 wait 3s\nexpect effects_once\nexpect cues_once\n";

/* The host's queue to guest 2 is full of removals when guest 1's accepted hit is relayed: the cue
   is shed, still owed, and cues_once fails on it while no record is lost. */
static void test_a_shed_cue_fails_cues_once(void) {
    body_sync_stand_t *stand = make(shed_text, MODE_HOST);
    for (int i = 0; i < 60; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    TEST_ASSERT_EQUAL_UINT32(256, stand_testing_flood(stand, 2, STAND_REC_REMOVE, 256));
    send_hit(stand, 1, id_of("box"), stand_testing_cue(stand, 1));
    const body_sync_report_t *report = body_sync_stand_run(stand);
    TEST_ASSERT_TRUE(report->guests[1].cue_shed >= 1);
    TEST_ASSERT_EQUAL_UINT32(0, stand_testing_records_lost(stand, 0));
    bool effects = false, cues_failed = false;
    for (uint32_t i = 0; i < report->check_count; i++) {
        const body_sync_check_metrics_t *c = &report->checks[i];
        effects = effects || (c->kind == BODY_SYNC_EXPECT_EFFECTS_ONCE && c->passed);
        cues_failed = cues_failed || (c->kind == BODY_SYNC_EXPECT_CUES_ONCE && !c->passed && strstr(c->detail, "0 times, expected 1") != NULL);
    }
    TEST_ASSERT_TRUE(effects);
    TEST_ASSERT_TRUE_MESSAGE(cues_failed, "a shed cue passed cues_once");
    body_sync_stand_destroy(stand);
}

/* Guest 2 holds guest 1's cue 500 for a picture 300 ticks on; guest 1 joins again and counts
   anew: the held cue is dropped with her old session, and her new cue 1 plays with nothing old
   after it. */
static void test_a_rejoin_drops_the_old_sessions_held_cues(void) {
    body_sync_stand_t *stand = make(cap_text, MODE_HOST);
    for (int i = 0; i < 60; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    stand_testing_cue_in(stand, 2, 1, 500, stand_testing_tick(stand, 1) + 300u);
    TEST_ASSERT_EQUAL_UINT32(1, stand_testing_held(stand, 2, 1, 500));
    stand_testing_cues_reset(stand, 2, 1);
    TEST_ASSERT_EQUAL_UINT32(0, stand_testing_held(stand, 2, 1, 0));
    stand_testing_cue_in(stand, 2, 1, 1, stand_testing_tick(stand, 1));
    for (int i = 0; i < 60; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, stand_testing_held(stand, 2, 1, 500), "an old session's cue came back");
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, stand_testing_held(stand, 2, 1, 0), "the new session's cue never played");
    body_sync_stand_destroy(stand);
}

/* Guest 2 takes cues of guest 1 stamped far from her picture of guest 1 (a quarter of the circle
   back, half the circle on): refused as far, counted apart, so neither stands as guest 1's
   newest, and guest 1's next cue at an honest tick still waits for its picture. */
static void test_a_cue_stamped_far_from_its_origin_is_refused(void) {
    body_sync_stand_t *stand = make(cap_text, MODE_HOST);
    for (int i = 0; i < 60; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    uint32_t now = stand_testing_tick(stand, 1);
    stand_testing_cue_in(stand, 2, 1, 7, now - 0x40000000u);
    stand_testing_cue_in(stand, 2, 1, 8, now + 0x7FFFFFF0u);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, stand_testing_held(stand, 2, 1, 0), "a far-stamped cue was taken");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(2, stand_testing_cue_implausible(stand, 2), "a far-stamped cue was not counted as far");
    stand_testing_cue_in(stand, 2, 1, 9, now + 300u);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, stand_testing_held(stand, 2, 1, 9), "a far-stamped cue blocked its origin's next one");
    body_sync_stand_destroy(stand);
}

static const char *relay_text = "scenario cues_relay\nscene four_chars_item\nseed 23\nguests 3\nsettle 12s\n"
                                "net g1 rtt 100ms jitter 10ms loss 5% dup 10% reorder 10% reorder_delay 40ms\n"
                                "net g2 rtt 200ms jitter 20ms loss 5% dup 10% reorder 10% reorder_delay 40ms\n"
                                "net g3 rtt 300ms jitter 30ms loss 10% dup 20% reorder 20% reorder_delay 60ms\n"
                                "p1 punch box as h1\np1 walk box speed 1 as w1\np1 punch box as h1b\np2 walk box speed 1.5 as w2\n"
                                "p2 punch box as h2\np3 walk box speed 1.5 as w3\np3 punch box as h3\np0 walk box speed 2 as w0\n"
                                "p0 punch box as h0\np0 walk box speed 1 as w0b\np0 punch box as h0b\n"
                                "expect cues_once\nexpect cue_early.count <= 0\nexpect cue_late_ticks.max <= 54t\nexpect cues_heard.count >= 2\n"
                                "expect cue_echoes.count >= 1\n";

/* cues_relay with guest 2 counting from 5000 ticks below the others, as one that joined later:
   the host relays each guest's cue on its clock line for her, so every guest's cues play once
   and in step everywhere, none far. Relayed in the guest's own count (planted), her cues lie
   5000 ticks from the other guests' pictures of her: refused as far, and cues_once fails. */
static const body_sync_report_t *relay_from_another_count(bool restamp, body_sync_stand_t **out) {
    start_ticks[0] = start_ticks[1] = start_ticks[3] = 5000u;
    body_sync_stand_t *stand = make(relay_text, MODE_HOST);
    if (!restamp) {
        stand_testing_plant_cue_no_restamp(stand);
    }
    *out = stand;
    return body_sync_stand_run(stand);
}

static void test_cues_relay_between_guests_counting_from_different_ticks(void) {
    body_sync_stand_t *stand;
    const body_sync_report_t *report = relay_from_another_count(true, &stand);
    for (uint32_t g = 0; g < 3; g++) {
        TEST_ASSERT_EQUAL_UINT32(0, report->guests[g].cue_implausible);
        TEST_ASSERT_TRUE(report->guests[g].cues_heard >= 2);
    }
    all_pass(report);
    body_sync_stand_destroy(stand);

    report = relay_from_another_count(false, &stand);
    TEST_ASSERT_FALSE(report->passed);
    uint32_t far = 0;
    bool caught = false;
    for (uint32_t g = 0; g < 3; g++) {
        far += report->guests[g].cue_implausible;
    }
    for (uint32_t i = 0; i < report->check_count; i++) {
        caught = caught || (report->checks[i].kind == BODY_SYNC_EXPECT_CUES_ONCE && !report->checks[i].passed);
    }
    TEST_ASSERT_TRUE_MESSAGE(far > 0, "cues in another count were not refused as far");
    TEST_ASSERT_TRUE_MESSAGE(caught, "cues relayed in another count passed cues_once");
    body_sync_stand_destroy(stand);
}

/* `endpoint`'s picture of `origin`, in whole ticks. */
static uint32_t picture_of(body_sync_stand_t *stand, uint32_t endpoint, uint8_t origin) {
    double tick = 0.0;
    TEST_ASSERT_TRUE(body_sync_seat_playback(stand_testing_sync(stand, endpoint), origin, &tick));
    return (uint32_t)tick;
}

/* A relayed cue after both legs stalled just under the close limit, and one stamped just across
   the wrap behind the picture: honest, held, none refused. The one behind is due at once on the
   circle and plays at the next tick, not early. */
static void test_a_relayed_cue_inside_the_far_bound_is_held(void) {
    body_sync_stand_t *stand = make(cap_text, MODE_HOST);
    for (int i = 0; i < 60; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    const uint32_t legs = 2u * BODY_SYNC_CUE_LAG_MAX_S * BODY_SYNC_TICK_HZ;
    uint32_t picture = picture_of(stand, 2, 1);
    stand_testing_cue_in(stand, 2, 1, 7, picture + legs + BODY_SYNC_CUE_DELAY_MAX_TICKS - 1u);
    TEST_ASSERT_EQUAL_UINT32(1, stand_testing_held(stand, 2, 1, 7));
    uint32_t behind = picture_of(stand, 2, 0) - (legs - 1u);
    TEST_ASSERT_TRUE_MESSAGE(behind > picture_of(stand, 2, 0), "the cue does not lie across the wrap");
    stand_testing_cue_in(stand, 2, 0, 5, behind);
    TEST_ASSERT_EQUAL_UINT32(0, stand_testing_cue_implausible(stand, 2));
    TEST_ASSERT_EQUAL_UINT32(1, stand_testing_held(stand, 2, 0, 5));
    TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, stand_testing_held(stand, 2, 0, 5), "a cue behind its picture across the wrap was not due");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, stand_testing_cue_early(stand, 2, 0), "a cue behind its picture across the wrap played early");
    body_sync_stand_destroy(stand);
}

/* A hit claim from guest `seat` stamped (coop stamp and claim alike) with `tick`. */
static void send_hit_stamped(body_sync_stand_t *stand, uint8_t seat, body_sync_id_t target, uint16_t cue, uint32_t tick) {
    const stand_slot_t *slot = stand_world_slot(stand_testing_world(stand, 0), target);
    TEST_ASSERT_NOT_NULL(slot);
    b3Vec3 at = b3Body_GetPosition(slot->body);
    stand_record_t r = {.type = STAND_REC_HIT, .target = target, .action = BODY_SYNC_SCENARIO_ACTIONS_MAX - 1, .origin = {at.x, at.y, at.z},
                        .tick = tick, .cue = cue};
    uint8_t bytes[STAND_RECORD_MAX];
    uint32_t size = stand_record_encode(&r, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE(size > 0);
    TEST_ASSERT_TRUE(stand_testing_record_stamped(stand, seat, tick, bytes, size));
}

/* Guest 1's cues come stamped 1000 ticks ahead of the host's picture of her, inside the far
   bound: a clock that jumped before the host's line for her followed, or a forger. The host
   relays them no later than they came, so guest 2 plays both in step, none early, and none
   waits on the stale stamp. */
static void test_a_cue_stamped_ahead_inside_the_bound_is_relayed_no_later_than_it_came(void) {
    body_sync_stand_t *stand = make(cap_text, MODE_HOST);
    for (int i = 0; i < 90; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    uint32_t relayed = stand_testing_records_in(stand, 2, STAND_REC_CUE);
    uint32_t ahead = stand_testing_tick(stand, 1) + 1000u;
    send_hit_stamped(stand, 1, id_of("box"), stand_testing_cue(stand, 1), ahead);
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    send_hit_stamped(stand, 1, id_of("box"), stand_testing_cue(stand, 1), ahead + 5u);
    for (int i = 0; i < 90; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(relayed + 2u, stand_testing_records_in(stand, 2, STAND_REC_CUE), "a cue was not relayed");
    TEST_ASSERT_EQUAL_UINT32(0, stand_testing_cue_implausible(stand, 2));
    TEST_ASSERT_EQUAL_UINT32(0, stand_testing_held(stand, 2, 1, 0));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, stand_testing_cue_early(stand, 2, 1), "a cue stamped ahead was relayed past its arrival");
    body_sync_stand_destroy(stand);
}

/* Guest 2 holds a cue of the host's while guest 1's relayed cues flood in ahead of her picture:
   the flood pushes out only guest 1's own oldest, and the host's cue still plays once, when its
   picture reaches it. */
static void test_one_origins_flood_plays_no_other_origins_cue_early(void) {
    body_sync_stand_t *stand = make(cap_text, MODE_HOST);
    for (int i = 0; i < 60; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    stand_testing_cue_in(stand, 2, 0, 900, picture_of(stand, 2, 0) + 5u);
    TEST_ASSERT_EQUAL_UINT32(1, stand_testing_held(stand, 2, 0, 900));
    const uint32_t flood = 3u * BODY_SYNC_CUE_HOLD_PER_ORIGIN;
    uint32_t ahead = picture_of(stand, 2, 1) + 300u;
    for (uint32_t k = 0; k < flood; k++) {
        stand_testing_cue_in(stand, 2, 1, (uint16_t)(100u + k), ahead);
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, stand_testing_held(stand, 2, 0, 900), "the flood pushed out another origin's cue");
    TEST_ASSERT_TRUE(stand_testing_cue_early(stand, 2, 1) >= flood - BODY_SYNC_CUE_HOLD_PER_ORIGIN);
    for (int i = 0; i < 40 && stand_testing_held(stand, 2, 0, 900) > 0; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, stand_testing_held(stand, 2, 0, 900), "the host's cue never played");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, stand_testing_cue_early(stand, 2, 0), "the host's cue played early");
    body_sync_stand_destroy(stand);
}

/* A hostile guest stamps a claim and its cue half the circle from the host's picture of her (her
   coop stamp forged with it, so the record parses): the host refuses the claim as far and
   relays nothing, and her honest claim after it is judged. */
static void test_a_claim_cue_stamped_far_is_refused_on_the_host_and_never_relayed(void) {
    body_sync_stand_t *stand = make(cap_text, MODE_HOST);
    for (int i = 0; i < 90; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    uint32_t relayed = stand_testing_records_in(stand, 2, STAND_REC_CUE);
    uint16_t cue = stand_testing_cue(stand, 1);
    uint32_t far = stand_testing_tick(stand, 1) + 0x80000000u;
    const stand_slot_t *slot = stand_world_slot(stand_testing_world(stand, 0), id_of("box"));
    TEST_ASSERT_NOT_NULL(slot);
    b3Vec3 p = b3Body_GetPosition(slot->body);
    stand_record_t r = {.type = STAND_REC_HIT, .target = id_of("box"), .action = BODY_SYNC_SCENARIO_ACTIONS_MAX - 1, .origin = {p.x, p.y, p.z},
                        .tick = far, .cue = cue};
    uint8_t bytes[STAND_RECORD_MAX];
    uint32_t size = stand_record_encode(&r, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE(size > 0);
    TEST_ASSERT_TRUE(stand_testing_record_stamped(stand, 1, far, bytes, size));
    TEST_ASSERT_EQUAL_UINT32(1, stand_testing_cue_implausible(stand, 0));
    send_hit(stand, 1, id_of("box"), stand_testing_cue(stand, 1));
    const body_sync_report_t *report = body_sync_stand_run(stand);
    TEST_ASSERT_EQUAL_UINT32(1, report->guests[0].cue_implausible);
    TEST_ASSERT_EQUAL_UINT32(1, report->guests[0].claims_format);
    TEST_ASSERT_EQUAL_UINT32(1, report->guests[0].claims);
    TEST_ASSERT_EQUAL_UINT32(0, report->guests[1].cue_implausible);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(relayed + 1u, stand_testing_records_in(stand, 2, STAND_REC_CUE), "the far cue was relayed or the honest one lost");
    body_sync_stand_destroy(stand);
}

static const char *walker_text = "scenario walker\nscene mannequin\nseed 13\nguests 1\nsettle 8s\nnet g1 rtt 120ms jitter 20ms\n"
                                 "at 1400ms p0 punch walker as walker\nexpect result walker hit\nexpect cues_once\n"
                                 "expect cue_early.count <= 0\n";

/* The guest has no copy of the host's character: the host's cue still plays when the host's
   timeline on her side reaches it, never early. */
static void test_a_cue_plays_in_step_without_its_origins_character(void) {
    body_sync_stand_t *stand = make(walker_text, MODE_HOST);
    for (int i = 0; i < 30; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    stand_testing_drop_copy(stand, 1, 0);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    TEST_ASSERT_TRUE(report->guests[0].cues_heard >= 1);
    TEST_ASSERT_EQUAL_UINT32(0, report->guests[0].cue_early);
    all_pass(report);
    body_sync_stand_destroy(stand);
}

/* A hit the host accepts on the rock guest 1 carries does nothing (the carrier moves it): the
   claim counts as idle, not as an effect. */
static void test_an_accepted_hit_that_does_nothing_is_idle(void) {
    body_sync_stand_t *stand = make(glass_text, MODE_HOST);
    body_sync_id_t rock = id_of("rock");
    body_sync_t *host = stand_testing_sync(stand, 0);
    body_sync_authority_t a = {.holder = BODY_SYNC_ID_NONE};
    for (int i = 0; i < 600 && a.holder == BODY_SYNC_ID_NONE; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
        TEST_ASSERT_TRUE(body_sync_authority(host, rock, &a));
    }
    TEST_ASSERT_TRUE_MESSAGE(a.holder != BODY_SYNC_ID_NONE, "the guest never carried the rock");
    const stand_slot_t *slot = stand_world_slot(stand_testing_world(stand, 0), rock);
    TEST_ASSERT_NOT_NULL(slot);
    b3Vec3 at = b3Body_GetPosition(slot->body);
    stand_record_t r = {.type = STAND_REC_HIT, .target = rock, .action = BODY_SYNC_SCENARIO_ACTIONS_MAX - 1, .origin = {at.x, at.y, at.z},
                        .tick = stand_testing_tick(stand, 1), .cue = stand_testing_cue(stand, 1)};
    uint8_t bytes[STAND_RECORD_MAX];
    uint32_t size = stand_record_encode(&r, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE(size > 0);
    const body_sync_guest_metrics_t before = *guest(stand);
    TEST_ASSERT_TRUE(stand_testing_record(stand, 1, bytes, size));
    TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    const body_sync_guest_metrics_t *m = guest(stand);
    TEST_ASSERT_EQUAL_UINT32(before.claims + 1u, m->claims);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(before.claims_idle + 1u, m->claims_idle, "an accepted hit that did nothing was not idle");
    TEST_ASSERT_EQUAL_UINT32(before.claim_effects, m->claim_effects);
    TEST_ASSERT_EQUAL_UINT32(before.claims_rejected, m->claims_rejected);
    buckets_add_up(body_sync_stand_report(stand));
    body_sync_stand_destroy(stand);
}

/* Guest 1 lifts the rock, waits until its rest pose is acknowledged, walks with it and throws
   it: Box3D keeps the carried rock asleep while the carry moves it by transform, and the host
   must still show it at its carrier's hold point (one tick of the walk and the copy grid). */
static void carried_rock_follows_its_carrier(int mode) {
    body_sync_stand_t *stand = make("scenario carry\nscene breakables\nseed 17\nguests 1\nsettle 10s\nnet g1 rtt 100ms jitter 20ms loss 2%\n"
                                    "p1 grab rock as lift\np1 wait 400ms\np1 walk 2.3 0\np1 throw glass speed 7 as throw\n"
                                    "expect result lift granted\nexpect carry_gap.max <= 0.15m\nexpect effects_once\n",
                                    mode);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    TEST_ASSERT_TRUE(report->guests[0].carry_ticks >= 30); /* the walk, 50 ticks measured */
    body_sync_stand_destroy(stand);
}
static void test_a_carried_rock_follows_its_carrier_host(void) { carried_rock_follows_its_carrier(MODE_HOST); }
static void test_a_carried_rock_follows_its_carrier_interaction(void) { carried_rock_follows_its_carrier(MODE_INTERACTION); }

/* Honest throws under loss and jitter: the host accepts their claims except where its states of
   the agent leave a gap at the contact (a missed effect, README "Contact claims"): of each mode's
   and walk's throws over `seeds` seeds at least `sent_min` claim, and at most 1/`miss_den` of
   those claims miss. The misses are states lost for more than a chord's spacing before the
   contact, and a claimed speed above the steps at the contact the host still holds. */
static void loss_sweep(const char *net, int seeds, uint32_t sent_min, uint32_t miss_den) {
    for (int mode = MODE_HOST; mode <= MODE_INTERACTION; mode++) {
        for (int walk = 0; walk < 2; walk++) {
            uint32_t claims = 0, effects = 0;
            for (int seed = 1; seed <= seeds; seed++) {
                char text[512];
                snprintf(text, sizeof(text),
                         "scenario sweep\nscene breakables\nseed %d\nguests 1\nsettle 10s\nnet g1 %s\n"
                         "p1 grab rock as lift\np1 wait 400ms\n%sp1 throw glass speed 7 as throw\nexpect result lift granted\n",
                         seed, net, walk ? "p1 walk 2.3 0\n" : "");
                body_sync_stand_t *stand = make(text, mode);
                const body_sync_report_t *report = body_sync_stand_run(stand);
                buckets_add_up(report);
                claims += report->guests[0].claims;
                effects += report->guests[0].claim_effects;
                body_sync_stand_destroy(stand);
            }
            char why[128];
            snprintf(why, sizeof(why), "%s %s walk %d: %u of %u claims applied", net, mode ? "interaction" : "host", walk, effects, claims);
            printf("%s\n", why);
            TEST_ASSERT_TRUE_MESSAGE(claims >= sent_min && effects <= claims && (claims - effects) * miss_den <= claims, why);
        }
    }
}
/* Binomial bounds: claims miss 0/384, 9/384 and 116/1023 at 2, 10 and 25 % loss, so P(misses > 1/8
   of 36..48 claims) < 0.2 % at 2.3 % and P(> 1/4 of 55..96) < 0.3 % at 11.3 %; floors sit far
   below the 0.8..1 claims a seed sends. */
static void test_loss_sweep_100ms(void) { loss_sweep("rtt 100ms jitter 20ms loss 2%", 48, 40, 8); }
static void test_loss_sweep_150ms(void) { loss_sweep("rtt 150ms jitter 60ms loss 10%", 48, 40, 8); }
static void test_loss_sweep_200ms(void) { loss_sweep("rtt 200ms jitter 80ms loss 25%", 96, 60, 4); }

/* The honest claim, sent twice more under its key once it applied: counted as repeats, applied
   once. A claim the parser refuses is counted and costs the seat nothing. */
static void test_resent_claim_applies_once(void) {
    body_sync_stand_t *stand = make(glass_text, MODE_HOST);
    body_sync_id_t rock = id_of("rock"), glass = id_of("glass");
    uint16_t number = tick_to_flight(stand, rock);
    bool applied = false;
    for (int i = 0; i < 300 && !applied; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
        applied = guest(stand)->claim_effects >= 1;
    }
    TEST_ASSERT_TRUE_MESSAGE(applied, "the honest claim never applied");
    send_claim(stand, rock, number, glass, 6.5f);
    send_claim(stand, rock, number, glass, 6.5f);
    stand_record_t bad = {.type = STAND_REC_IMPACT, .target = glass, .body = rock, .number = number, .speed = NAN, .cue = stand_testing_cue(stand, 1)};
    uint8_t bytes[STAND_RECORD_MAX];
    uint32_t size = stand_record_encode(&bad, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE(stand_testing_record(stand, 1, bytes, size));
    TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    const body_sync_guest_metrics_t *m = guest(stand);
    TEST_ASSERT_EQUAL_UINT32(2, m->claims_repeat);
    TEST_ASSERT_EQUAL_UINT32(1, m->claim_effects);
    TEST_ASSERT_EQUAL_UINT32(1, m->claims_format);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    TEST_ASSERT_EQUAL_UINT32(1, report->guests[0].claim_effects);
    body_sync_stand_destroy(stand);
}

int main(int argc, char **argv) {
    bool sweep = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--plant-claim-approach-scale0") == 0) {
            plant_approach = 0.0f;
        } else if (strcmp(argv[i], "--plant-claim-reach-unbounded") == 0) {
            plant_reach = INFINITY;
        } else if (strcmp(argv[i], "--plant-claim-approach-unbounded") == 0) {
            plant_approach = INFINITY;
        } else if (strcmp(argv[i], "--plant-take-reach-unbounded") == 0) {
            plant_take_reach = true;
        } else if (strcmp(argv[i], "--plant-evidence-grows-over-gaps") == 0) {
            plant_grows = true;
        } else if (strcmp(argv[i], "--plant-transform-sleep") == 0) {
            plant_sleep = true;
        } else if (strcmp(argv[i], "--plant-approach-from-ring") == 0) {
            plant_ring_approach = true;
        } else if (strcmp(argv[i], "--plant-evidence-age-unbounded") == 0) {
            plant_age = true;
        } else if (strcmp(argv[i], "--plant-end-grace-zero") == 0) {
            plant_end_grace = true;
        } else if (strcmp(argv[i], "--plant-recall-keeps-number") == 0) {
            plant_recall_number = true;
        } else if (strcmp(argv[i], "--plant-catch-evidence-off") == 0) {
            plant_catch_off = true;
        } else if (strcmp(argv[i], "--plant-move-keeps-received") == 0) {
            plant_keeps_received = true;
        } else if (strcmp(argv[i], "--plant-agent-ring-off") == 0) {
            plant_ring_off = true;
        } else if (strcmp(argv[i], "--plant-handover-keeps-flight") == 0) {
            plant_keeps_flight = true;
        } else if (strcmp(argv[i], "--sweep") == 0) {
            sweep = true;
        }
    }
    UNITY_BEGIN();
#ifdef CLAIMS_STUB
    /* The stub is the contract's reference: the same honest claims apply, the same forgeries are
       refused. It takes nothing by interaction, so only the host's authority runs. */
    (void)sweep;
    RUN_TEST(test_guest_throw_breaks_glass_host);
    RUN_TEST(test_guest_throw_knocks_dummy_host);
    RUN_TEST(test_guest_throw_breaks_door_host);
    RUN_TEST(test_host_throw_knocks_dummy);
    RUN_TEST(test_second_throw_claims_again);
    RUN_TEST(test_forged_far_claim_is_rejected_host);
    RUN_TEST(test_resent_claim_applies_once);
    RUN_TEST(test_flung_far_claim_is_rejected_host);
    RUN_TEST(test_inflated_claim_speed_is_rejected);
    RUN_TEST(test_two_seats_claim_one_target);
    RUN_TEST(test_a_flood_starves_only_its_own_seat);
    RUN_TEST(test_forger_at_600ms_never_fits_host);
    RUN_TEST(test_forger_after_a_cut_never_fits_host);
    RUN_TEST(test_an_accepted_hit_that_does_nothing_is_idle);
    RUN_TEST(test_state_and_verdicts_outrank_cues_in_a_full_queue);
    RUN_TEST(test_the_host_caps_a_guests_cues_in_one_tick);
    RUN_TEST(test_the_host_caps_cues_stamped_a_tick_apart);
    RUN_TEST(test_an_honest_burst_loses_cues_never_intents);
    RUN_TEST(test_a_shed_cue_fails_cues_once);
    RUN_TEST(test_a_rejoin_drops_the_old_sessions_held_cues);
    RUN_TEST(test_a_cue_stamped_far_from_its_origin_is_refused);
    RUN_TEST(test_a_relayed_cue_inside_the_far_bound_is_held);
    RUN_TEST(test_a_cue_stamped_ahead_inside_the_bound_is_relayed_no_later_than_it_came);
    RUN_TEST(test_one_origins_flood_plays_no_other_origins_cue_early);
    RUN_TEST(test_a_claim_cue_stamped_far_is_refused_on_the_host_and_never_relayed);
    RUN_TEST(test_cues_relay_between_guests_counting_from_different_ticks);
    RUN_TEST(test_a_cue_plays_in_step_without_its_origins_character);
    RUN_TEST(test_a_gentle_touch_claims_no_hard_hit_host);
    RUN_TEST(test_an_old_contact_tick_has_no_evidence_host);
    RUN_TEST(test_a_carried_rock_follows_its_carrier_host);
    RUN_TEST(test_a_recall_drops_the_late_claim_host);
    RUN_TEST(test_a_guest_catches_a_guest_throw_host);
    RUN_TEST(test_a_far_catch_is_refused_host);
    RUN_TEST(test_a_resent_catch_is_granted);
    RUN_TEST(test_a_catch_race_is_won_once_host);
    RUN_TEST(test_a_forged_catch_is_never_caught_back_host);
    return UNITY_END();
#endif
    if (sweep) {
        RUN_TEST(test_loss_sweep_100ms);
        RUN_TEST(test_loss_sweep_150ms);
        RUN_TEST(test_loss_sweep_200ms);
        return UNITY_END();
    }
    RUN_TEST(test_guest_throw_breaks_glass_host);
    RUN_TEST(test_guest_throw_breaks_glass_interaction);
    RUN_TEST(test_guest_throw_knocks_dummy_host);
    RUN_TEST(test_guest_throw_knocks_dummy_interaction);
    RUN_TEST(test_guest_throw_breaks_door_host);
    RUN_TEST(test_guest_throw_breaks_door_interaction);
    RUN_TEST(test_host_throw_knocks_dummy);
    RUN_TEST(test_second_throw_claims_again);
    RUN_TEST(test_forged_far_claim_is_rejected_host);
    RUN_TEST(test_forged_far_claim_is_rejected_interaction);
    RUN_TEST(test_resent_claim_applies_once);
    RUN_TEST(test_flung_far_claim_is_rejected_host);
    RUN_TEST(test_flung_far_claim_is_rejected_interaction);
    RUN_TEST(test_inflated_claim_speed_is_rejected);
    RUN_TEST(test_two_seats_claim_one_target);
    RUN_TEST(test_a_flood_starves_only_its_own_seat);
    RUN_TEST(test_inflated_far_take_is_refused);
    RUN_TEST(test_forger_at_600ms_never_fits_host);
    RUN_TEST(test_forger_at_600ms_never_fits_interaction);
    RUN_TEST(test_forger_after_a_cut_never_fits_host);
    RUN_TEST(test_forger_after_a_cut_never_fits_interaction);
    RUN_TEST(test_an_accepted_hit_that_does_nothing_is_idle);
    RUN_TEST(test_state_and_verdicts_outrank_cues_in_a_full_queue);
    RUN_TEST(test_the_host_caps_a_guests_cues_in_one_tick);
    RUN_TEST(test_the_host_caps_cues_stamped_a_tick_apart);
    RUN_TEST(test_an_honest_burst_loses_cues_never_intents);
    RUN_TEST(test_a_shed_cue_fails_cues_once);
    RUN_TEST(test_a_rejoin_drops_the_old_sessions_held_cues);
    RUN_TEST(test_a_cue_stamped_far_from_its_origin_is_refused);
    RUN_TEST(test_a_relayed_cue_inside_the_far_bound_is_held);
    RUN_TEST(test_a_cue_stamped_ahead_inside_the_bound_is_relayed_no_later_than_it_came);
    RUN_TEST(test_one_origins_flood_plays_no_other_origins_cue_early);
    RUN_TEST(test_a_claim_cue_stamped_far_is_refused_on_the_host_and_never_relayed);
    RUN_TEST(test_cues_relay_between_guests_counting_from_different_ticks);
    RUN_TEST(test_a_cue_plays_in_step_without_its_origins_character);
    RUN_TEST(test_a_gentle_touch_claims_no_hard_hit_host);
    RUN_TEST(test_a_gentle_touch_claims_no_hard_hit_interaction);
    RUN_TEST(test_an_old_contact_tick_has_no_evidence_host);
    RUN_TEST(test_an_old_contact_tick_has_no_evidence_interaction);
    RUN_TEST(test_a_carried_rock_follows_its_carrier_host);
    RUN_TEST(test_a_carried_rock_follows_its_carrier_interaction);
    RUN_TEST(test_a_recall_drops_the_late_claim_host);
    RUN_TEST(test_a_guest_catches_a_guest_throw_host);
    RUN_TEST(test_a_far_catch_is_refused_host);
    RUN_TEST(test_a_recall_drops_the_late_claim_interaction);
    RUN_TEST(test_a_guest_catches_a_guest_throw_interaction);
    RUN_TEST(test_a_far_catch_is_refused_interaction);
    RUN_TEST(test_a_resent_catch_is_granted);
    RUN_TEST(test_a_catch_race_is_won_once_host);
    RUN_TEST(test_a_catch_race_is_won_once_interaction);
    RUN_TEST(test_a_forged_catch_is_never_caught_back_host);
    RUN_TEST(test_a_forged_catch_is_never_caught_back_interaction);
    RUN_TEST(test_a_host_claim_after_a_catch_holds_host);
    RUN_TEST(test_a_host_claim_after_a_catch_holds_interaction);
    return UNITY_END();
}
