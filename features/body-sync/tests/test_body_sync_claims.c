#define _CRT_SECURE_NO_WARNINGS
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "features/body_sync/body_sync.h"
#include "features/body_sync/body_sync_stand.h"
#include "stand_logic.h"
#include "features/body_sync/body_sync_cues.h"
#include "stand_testing.h"
#include "unity.h"

/* Impact claims end to end on the stand: an honest throw's claim applies once, a forged or
   repeated one applies nothing. */

void setUp(void) {}
void tearDown(void) {}

static body_sync_scene_t scene;
static body_sync_scenario_t scenario;
static bool third_player; /* the next make() gives the breakables a third player and a rock for it */
static uint32_t start_ticks[BODY_SYNC_ENDPOINTS_MAX]; /* the next make()'s session start ticks */

enum { MODE_HOST };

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
    body_sync_stand_t *stand = body_sync_stand_create(&config, &error);
    TEST_ASSERT_NOT_NULL_MESSAGE(stand, error.text);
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

/* The scenario's own checks, for a case that breaks an invariant on purpose. */
static void own_checks_pass(const body_sync_report_t *report) {
    for (uint32_t i = 0; i < report->check_count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(report->checks[i].kind >= BODY_SYNC_EXPECT_FINITE || report->checks[i].passed, report->checks[i].detail);
    }
}

/* Every check but at_rest, for a run on the mannequin scene: its walker patrols for ever, so the
   run ends hard and has no rest to judge. */
static void all_pass_but_rest(const body_sync_report_t *report) {
    for (uint32_t i = 0; i < report->check_count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(report->checks[i].kind == BODY_SYNC_EXPECT_AT_REST || report->checks[i].passed, report->checks[i].detail);
    }
    buckets_add_up(report);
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
            body_sync_contact_epoch(g, body, &number)) {
            return number;
        }
        TEST_ASSERT_TRUE_MESSAGE(body_sync_stand_tick(stand), "the run ended before the throw flew");
    }
    TEST_FAIL_MESSAGE("no flight");
    return 0;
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
                                "expect result lift granted\n";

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

static const char *dummy_text = "scenario claims\nscene mannequin\nseed 13\nguests 1\nend 6s\nnet g1 rtt 120ms jitter 20ms loss 2%\n"
                                "p1 grab rock_a as lift\np1 wait 300ms\np1 throw dummy speed 9 as throw\n"
                                "expect result lift granted\nexpect result throw done\n";

static void guest_throw_knocks_dummy(int mode) {
    body_sync_stand_t *stand = make(dummy_text, mode);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass_but_rest(report);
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
                                    "expect result lift granted\n",
                                    mode);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    TEST_ASSERT_FALSE_MESSAGE(on_host(stand, "door"), "the door survived an honest throw");
    TEST_ASSERT_EQUAL_UINT32(1, report->guests[0].claim_effects);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, report->guests[0].claims_ended, "the door's claim was not judged after the flight's end");
    body_sync_stand_destroy(stand);
}
/* recall_flight as shipped: the host recalls a guest's rock on the tick it meets the glass on her
   world, and her report of that contact reaches the host after the recall, inside the old owner's
   grace: the hit she saw counts. */
static void recall_counts_the_contact_in_grace(int mode) {
    static char text[BODY_SYNC_SCENARIO_TEXT_MAX + 1];
    FILE *f = fopen(BODY_SYNC_SCENARIOS_DIR "/recall_flight.scn", "rb");
    TEST_ASSERT_NOT_NULL(f);
    size_t n = fread(text, 1, BODY_SYNC_SCENARIO_TEXT_MAX, f);
    fclose(f);
    text[n] = '\0';
    body_sync_stand_t *stand = make(text, mode);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    TEST_ASSERT_TRUE_MESSAGE(guest(stand)->claims >= 1, "no late claim reached the host");
    TEST_ASSERT_FALSE_MESSAGE(on_host(stand, "glass"), "a contact inside the grace was refused");
    all_pass(report);
    body_sync_stand_destroy(stand);
}
/* catch_guest_throw_100 as shipped: g2 grabs g1's throw in flight, and the host grants it when the
   flight's path over her round trip and a playback delay passes within her reach. A host that
   judged the flight only where it shows it now refuses the honest catch. */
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

/* catch_guest_throw_250_resend: a lost packet delays the catch's claim, which reaches the host
   well after the grab; the flight's path over her lag still passes her reach. */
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

/* A guest's claim of another guest's flight far out of her reach, made outside any grab: the host
   refuses it, the box flies on under its thrower and lands, and the worlds agree at rest. */
static void far_catch_is_refused(int mode) {
    body_sync_stand_t *stand = make("scenario claims\nscene four_chars_item\nseed 5\nguests 2\nsettle 6s\n"
                                    "net g1 rtt 100ms jitter 10ms\nnet g2 rtt 100ms jitter 10ms\n"
                                    "p1 grab box as lift\np1 wait 300ms\np1 throw -1 0.2 4 speed 9 as throw\n"
                                    "expect result throw done\n",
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

/* A refused claim of a carried box renumbers its carrier's ownership; her throw is still a throw
   in flight to the host, so another guest's catch of it is granted. */
static void test_a_throw_after_a_refused_claim_is_caught(void) {
    body_sync_stand_t *stand = make("scenario claims\nscene four_chars_item\nseed 1\nguests 3\nsettle 6s\n"
                                    "net g1 rtt 100ms jitter 10ms\nnet g2 rtt 100ms jitter 10ms\nnet g3 rtt 100ms jitter 10ms\n"
                                    "p1 grab box as lift\np1 wait 600ms\np1 throw 4 0.2 0 speed 9 as throw\n"
                                    "p3 walk box speed 1 on throw as reach3\np3 grab box as c3\np3 wait 1500ms\np3 drop as put3\n"
                                    "expect result lift granted\nexpect result c3 granted\n",
                                    MODE_HOST);
    body_sync_id_t box = id_of("box");
    body_sync_authority_t a;
    /* Guest 2 has heard the grant, so her claim is past it, not crossed by it. */
    while (body_sync_stand_tick(stand) && !(body_sync_authority(stand_testing_sync(stand, 2), box, &a) && a.seat == 1)) {
    }
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(1, a.seat, "the lift was never granted");
    TEST_ASSERT_TRUE(body_sync_authority(stand_testing_sync(stand, 0), box, &a));
    uint16_t carried = a.number;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(stand_testing_sync(stand, 2), box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    for (int i = 0; i < 30 && body_sync_stand_tick(stand); i++) {
    }
    TEST_ASSERT_TRUE(body_sync_authority(stand_testing_sync(stand, 0), box, &a));
    { char why[96]; snprintf(why, sizeof(why), "the claim of the carried box was not refused (seat %u epoch %u, was %u): the case is not met", a.seat, a.number, carried);
    TEST_ASSERT_TRUE_MESSAGE(a.seat == 1 && a.number != carried, why); }
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    body_sync_stand_destroy(stand);
}

static void test_a_recall_counts_the_contact_in_grace_host(void) { recall_counts_the_contact_in_grace(MODE_HOST); }

static void test_guest_throw_breaks_door_host(void) { guest_throw_breaks_door(MODE_HOST); }

/* The host's own throw is judged on the host by the same rule: no claim crosses. */
static void test_host_throw_knocks_dummy(void) {
    body_sync_stand_t *stand = make("scenario claims\nscene mannequin\nseed 13\nguests 1\nend 6s\nnet g1 rtt 120ms\n"
                                    "p0 grab rock_b as lift\np0 wait 300ms\np0 throw dummy speed 9 as throw\n"
                                    "expect result throw done\n",
                                    MODE_HOST);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass_but_rest(report);
    TEST_ASSERT_TRUE(knocked_on_host(stand, "dummy"));
    TEST_ASSERT_EQUAL_UINT32(0, report->guests[0].claims);
    body_sync_stand_destroy(stand);
}

/* A report under an epoch the seat never held is rejected; under the flight's own epoch the host
   takes it: the seam judges ownership, not geometry. */
static void claim_under_an_epoch_never_held_is_rejected(int mode) {
    body_sync_stand_t *stand = make(glass_text, mode);
    body_sync_id_t rock = id_of("rock");
    uint16_t number = tick_to_flight(stand, rock);
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    send_claim(stand, rock, (uint16_t)(number + 7u), id_of("crate"), 6.5f);
    TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    TEST_ASSERT_TRUE_MESSAGE(on_host(stand, "crate"), "a report under a foreign epoch broke the crate");
    TEST_ASSERT_EQUAL_UINT32(1, guest(stand)->claims_rejected);
    send_claim(stand, rock, number, id_of("crate"), 6.5f);
    TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    TEST_ASSERT_FALSE_MESSAGE(on_host(stand, "crate"), "a report under the flight's own epoch was refused");
    buckets_add_up(body_sync_stand_report(stand));
    body_sync_stand_destroy(stand);
}
static void test_a_claim_under_an_epoch_never_held_is_rejected_host(void) { claim_under_an_epoch_never_held_is_rejected(MODE_HOST); }

static const char *two_seats_text = "scenario claims\nscene breakables\nseed 17\nguests 2\nsettle 10s\n"
                                    "net g1 rtt 100ms jitter 20ms loss 2%\nnet g2 rtt 100ms jitter 20ms loss 2%\n"
                                    "p1 grab rock as lift\np1 wait 400ms\np1 throw glass speed 7 as throw\n"
                                    "p2 grab rock2 as lift2\np2 wait 400ms\np2 throw glass speed 7 as throw2\n"
                                    "";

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
                               "";

/* A burst of cues fills the host's queue to the guest: the removal and the spawns of the crate a
   hit breaks (the adapter's own, never counted against it) and the verdict on that hit, which
   sheds a cue, still arrive; a verdict past a queue full of records that are not cues is lost and
   counted, and effects_once fails on it. */
static void test_state_and_verdicts_outrank_cues_in_a_full_queue(void) {
    body_sync_stand_t *stand = make(idle_text, MODE_HOST);
    for (int i = 0; i < 30; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    TEST_ASSERT_EQUAL_UINT32(256, stand_testing_flood(stand, 1, STAND_REC_CUE, 256));
    TEST_ASSERT_EQUAL_UINT32(0, stand_testing_flood(stand, 1, STAND_REC_CUE, 1));
    send_hit(stand, 1, id_of("crate"), stand_testing_cue(stand, 1));
    const body_sync_report_t *report = body_sync_stand_run(stand);
    TEST_ASSERT_TRUE_MESSAGE(stand_testing_records_in(stand, 1, BODY_SYNC_STAND_KIND_REMOVE) >= 1, "the crate's removal never came");
    TEST_ASSERT_TRUE_MESSAGE(stand_testing_records_in(stand, 1, BODY_SYNC_STAND_KIND_SPAWN) >= 1, "the crate's contents never came");
    TEST_ASSERT_TRUE_MESSAGE(stand_testing_records_in(stand, 1, BODY_SYNC_STAND_KIND_VERDICT) >= 1, "the hit's verdict never came");
    TEST_ASSERT_EQUAL_UINT32(0, stand_testing_records_lost(stand, 0));
    TEST_ASSERT_TRUE(report->guests[0].cue_shed >= 1);
    TEST_ASSERT_FALSE(stand_world_slot(stand_testing_world(stand, 1), id_of("crate")) != NULL);
    all_pass(report);
    body_sync_stand_destroy(stand);

    stand = make(idle_text, MODE_HOST);
    for (int i = 0; i < 30; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    TEST_ASSERT_EQUAL_UINT32(256, stand_testing_flood(stand, 1, STAND_REC_VERDICT, 257));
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
                              "p1 wait 3s\n";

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
    uint32_t relayed = stand_testing_records_in(stand, 2, BODY_SYNC_STAND_KIND_CUE);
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
                               "p1 wait 3s\nexpect cues_once\n";

/* The host's queue to guest 2 is full of verdicts when guest 1's accepted hit is relayed: the cue
   is shed, still owed, and cues_once fails on it while no record is lost. */
static void test_a_shed_cue_fails_cues_once(void) {
    body_sync_stand_t *stand = make(shed_text, MODE_HOST);
    for (int i = 0; i < 60; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    TEST_ASSERT_EQUAL_UINT32(256, stand_testing_flood(stand, 2, STAND_REC_VERDICT, 256));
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
   and in step everywhere, none far. */
static const body_sync_report_t *relay_from_another_count(body_sync_stand_t **out) {
    start_ticks[0] = start_ticks[1] = start_ticks[3] = 5000u;
    body_sync_stand_t *stand = make(relay_text, MODE_HOST);
    *out = stand;
    return body_sync_stand_run(stand);
}

static void test_cues_relay_between_guests_counting_from_different_ticks(void) {
    body_sync_stand_t *stand;
    const body_sync_report_t *report = relay_from_another_count(&stand);
    for (uint32_t g = 0; g < 3; g++) {
        TEST_ASSERT_EQUAL_UINT32(0, report->guests[g].cue_implausible);
        TEST_ASSERT_TRUE(report->guests[g].cues_heard >= 2);
    }
    all_pass(report);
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
    uint32_t relayed = stand_testing_records_in(stand, 2, BODY_SYNC_STAND_KIND_CUE);
    uint32_t ahead = stand_testing_tick(stand, 1) + 1000u;
    send_hit_stamped(stand, 1, id_of("box"), stand_testing_cue(stand, 1), ahead);
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    send_hit_stamped(stand, 1, id_of("box"), stand_testing_cue(stand, 1), ahead + 5u);
    for (int i = 0; i < 90; i++) {
        TEST_ASSERT_TRUE(body_sync_stand_tick(stand));
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(relayed + 2u, stand_testing_records_in(stand, 2, BODY_SYNC_STAND_KIND_CUE), "a cue was not relayed");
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
    uint32_t relayed = stand_testing_records_in(stand, 2, BODY_SYNC_STAND_KIND_CUE);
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
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(relayed + 1u, stand_testing_records_in(stand, 2, BODY_SYNC_STAND_KIND_CUE), "the far cue was relayed or the honest one lost");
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
    own_checks_pass(report); /* the dropped copy breaks at_rest, as it should */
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
                                    "expect result lift granted\nexpect carry_gap.max <= 0.15m\n",
                                    mode);
    const body_sync_report_t *report = body_sync_stand_run(stand);
    all_pass(report);
    TEST_ASSERT_TRUE(report->guests[0].carry_ticks >= 30); /* the walk, 50 ticks measured */
    body_sync_stand_destroy(stand);
}
static void test_a_carried_rock_follows_its_carrier_host(void) { carried_rock_follows_its_carrier(MODE_HOST); }

/* Honest throws under loss and jitter: of each walk's throws over `seeds` seeds at least
   `sent_min` report a contact, and at most 1/`miss_den` of those reports miss (0: none). */
static void loss_sweep(const char *net, int seeds, uint32_t sent_min, uint32_t miss_den) {
    for (int mode = MODE_HOST; mode <= MODE_HOST; mode++) {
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
            snprintf(why, sizeof(why), "%s %s walk %d: %u of %u claims applied", net, "host", walk, effects, claims);
            printf("%s\n", why);
            uint32_t missed = claims - effects;
            TEST_ASSERT_TRUE_MESSAGE(claims >= sent_min && effects <= claims && (miss_den == 0 ? missed == 0 : missed * miss_den <= claims), why);
        }
    }
}
/* The gate judges the epoch alone and its grace outlasts two resends of a report, so every honest
   report applies at 2 % and 10 % loss. At 25 % a report lost three times or more (1.6 %) can land
   past the 1 s grace: P(misses > 1/16 of 60..96) < 0.5 %. Floors sit far below the 0.8..1 claims a
   seed sends. */
static void test_loss_sweep_100ms(void) { loss_sweep("rtt 100ms jitter 20ms loss 2%", 48, 40, 0); }
static void test_loss_sweep_150ms(void) { loss_sweep("rtt 150ms jitter 60ms loss 10%", 48, 40, 0); }
static void test_loss_sweep_200ms(void) { loss_sweep("rtt 200ms jitter 80ms loss 25%", 96, 60, 16); }

/* The honest claim, sent twice more once it applied: the glass it broke is gone, so it applies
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
    TEST_ASSERT_EQUAL_UINT32(2, m->claims_repeat + m->claims_rejected + m->claims_idle);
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
        sweep = sweep || strcmp(argv[i], "--sweep") == 0;
    }
    UNITY_BEGIN();
    if (sweep) {
        RUN_TEST(test_loss_sweep_100ms);
        RUN_TEST(test_loss_sweep_150ms);
        RUN_TEST(test_loss_sweep_200ms);
        return UNITY_END();
    }
    RUN_TEST(test_guest_throw_breaks_glass_host);
    RUN_TEST(test_guest_throw_knocks_dummy_host);
    RUN_TEST(test_guest_throw_breaks_door_host);
    RUN_TEST(test_host_throw_knocks_dummy);
    RUN_TEST(test_a_claim_under_an_epoch_never_held_is_rejected_host);
    RUN_TEST(test_resent_claim_applies_once);
    RUN_TEST(test_two_seats_claim_one_target);
    RUN_TEST(test_a_flood_starves_only_its_own_seat);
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
    RUN_TEST(test_a_carried_rock_follows_its_carrier_host);
    RUN_TEST(test_a_recall_counts_the_contact_in_grace_host);
    RUN_TEST(test_a_guest_catches_a_guest_throw_host);
    RUN_TEST(test_a_far_catch_is_refused_host);
    RUN_TEST(test_a_throw_after_a_refused_claim_is_caught);
    RUN_TEST(test_a_resent_catch_is_granted);
    RUN_TEST(test_a_catch_race_is_won_once_host);
    RUN_TEST(test_a_host_claim_after_a_catch_holds_host);
    return UNITY_END();
}
