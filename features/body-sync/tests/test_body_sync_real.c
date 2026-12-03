#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "features/body_sync/body_sync.h"
#include "body_sync_plant.h"
#include "stub_wire.h"
#include "sync_codec.h"
#include "box3d/constants.h"
#include "sync_policy.h"
#include "sync_playback.h"
#include "sync_soft.h"
#include "unity.h"

/* The real seam with Box3D on three endpoints, every state packet's fate answered at once.
   Authority is the shared part the stub's suite covers; these are what the real shell adds:
   records with rare groups, rest poses, the host's check of a guest's declared number,
   take-overs from the receiver, and untrusted bytes through apply, step and collect. */

enum { BODIES = 40, SEATS = 3, GUEST = 1, OTHER = 2 };

typedef struct side {
    b3WorldId world;
    b3BodyId bodies[BODIES];
    body_sync_t *sync;
    uint8_t seat;
    uint32_t numbers[SEATS];
} side_t;

static side_t host, guest, other;
static uint8_t packet[1500];
static uint32_t tick_no = 100;
static int box3d_asserts;
static float max_speed = 100.0f; /* a test may rebuild the sides with another */
static float max_spin = 200.0f;
static float light_mass = 0.0f;  /* the second layer, for the tests that rebuild with it on */
static uint64_t character_category = 0; /* for the tests that rebuild with one */
static body_sync_authority_mode_t authority_mode = BODY_SYNC_AUTHORITY_HOST;
/* Velocities a test holds on bodies of a side, set after its apply as a game would. */
typedef struct drive {
    struct side *side;
    uint32_t body;
    b3Vec3 v;
} drive_t;
static drive_t drives[4];
static uint32_t drive_count;
static bool lose_guest_fates; /* the guest's packets arrive, but it hears each lost */
/* The host's word that its copy stands on a guest's rest pose, lost on its way for these bodies. */
static bool drop_rest_word[BODIES];
/* ...or kept back on its way until held_word_deliver (one word at most). */
static bool hold_rest_word[BODIES];
static uint8_t held_word[64];
static uint32_t held_word_size;
static uint8_t held_word_from;
static uint32_t playback_delay = 1; /* ticks; the harness delivers every packet in its tick */
static const body_sync_id_t ID0 = 1u << 16;

static int count_assert(const char *condition, const char *file, int line) {
    (void)condition;
    (void)file;
    (void)line;
    box3d_asserts++;
    return 0;
}

static void build(side_t *s, uint8_t seat) {
    b3WorldDef def = b3DefaultWorldDef();
    def.gravity = (b3Vec3){0.0f, -12.0f, 0.0f};
    s->world = b3CreateWorld(&def);
    s->seat = seat;
    memset(s->numbers, 0, sizeof(s->numbers));
    b3BodyDef floor = b3DefaultBodyDef();
    floor.position = (b3Vec3){0.0f, -0.5f, 0.0f};
    b3BodyId ground = b3CreateBody(s->world, &floor);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull slab = b3MakeBoxHull(39.0f, 0.5f, 39.0f);
    b3CreateHullShape(ground, &shape, &slab.base);
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    shape.enableContactEvents = true;
    body_sync_config_t config = {.world = s->world,
                                 .seat = seat,
                                 .seats = SEATS,
                                 .tick_hz = 60,
                                 .bounds_min = {-40.0f, -15.0f, -40.0f},
                                 .bounds_max = {40.0f, 50.0f, 40.0f},
                                 .max_speed = max_speed,
                                 .light_mass_max = light_mass,
                                 .character_category = character_category,
                                 .authority = authority_mode,
                                 .max_spin = max_spin,
                                 .delay_min = playback_delay,
                                 .delay_max = playback_delay};
    s->sync = body_sync_create(&config);
    TEST_ASSERT_NOT_NULL(s->sync);
    for (uint32_t i = 0; i < BODIES; i++) {
        b3BodyDef d = b3DefaultBodyDef();
        d.type = b3_dynamicBody;
        d.position = (b3Vec3){(float)(i % 8) * 1.0f, 0.2f, (float)(i / 8) * 1.0f};
        s->bodies[i] = b3CreateBody(s->world, &d);
        b3CreateHullShape(s->bodies[i], &shape, &cube.base);
        /* The last body is a character: sent every packet whatever it does. */
        body_sync_bind_t bind = {.body = s->bodies[i], .body_class = i == BODIES - 1 ? BODY_SYNC_CLASS_CHARACTER : i == BODIES - 2 ? BODY_SYNC_CLASS_HEAVY : BODY_SYNC_CLASS_LIGHT,
                                 .authority = BODY_SYNC_SEAT_HOST};
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(s->sync, body_sync_id_make(i, 1), &bind));
    }
}

static uint8_t forge_flags; /* nonzero: the record carries the flags group with these flags */
static uint32_t guest_tick_offset; /* added to the tick the guest hears the host's states at: a clock jump */

void setUp(void) {
    b3SetAssertFcn(count_assert);
    box3d_asserts = 0;
    drive_count = 0;
    guest_tick_offset = 0;
    forge_flags = 0;
    lose_guest_fates = false;
    memset(drop_rest_word, 0, sizeof(drop_rest_word));
    memset(hold_rest_word, 0, sizeof(hold_rest_word));
    held_word_size = 0;
    build(&host, BODY_SYNC_SEAT_HOST);
    build(&guest, GUEST);
    build(&other, OTHER);
    body_sync_seat_joined(host.sync, GUEST);
    body_sync_seat_joined(host.sync, OTHER);
    body_sync_seat_joined(guest.sync, BODY_SYNC_SEAT_HOST);
    body_sync_seat_joined(other.sync, BODY_SYNC_SEAT_HOST);
}

void tearDown(void) {
    side_t *sides[] = {&host, &guest, &other};
    for (int i = 0; i < 3; i++) {
        body_sync_destroy(sides[i]->sync);
        b3DestroyWorld(sides[i]->world);
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, box3d_asserts, "the seam handed Box3D something it asserts on");
}

/* The tick's one packet, delivered, its fate answered at once. */
/* Packet fates come back this many ticks after the send (a link's round trip); 0 at once. */
static uint32_t fate_delay = 0;
static struct {
    side_t *from;
    uint8_t seat;
    uint32_t number;
    uint32_t due;
} fates[256];
static uint32_t fate_count;

static void state(side_t *from, side_t *to) {
    uint32_t size = 0;
    for (uint32_t i = 0; i < fate_count;) {
        if (fates[i].from == from && fates[i].seat == to->seat && fates[i].due <= tick_no) {
            body_sync_resolve(from->sync, fates[i].seat, fates[i].number, true);
            fates[i] = fates[--fate_count];
        } else {
            i++;
        }
    }
    if (body_sync_write_state(from->sync, to->seat, packet, 1200, &size)) {
        TEST_ASSERT_TRUE(size <= 1000);
        uint32_t at = tick_no + (from == &host && to == &guest ? guest_tick_offset : 0u);
        TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_OK, body_sync_receive_state(to->sync, from->seat, at, packet, size), body_sync_last_error(to->sync));
        uint32_t n = from->numbers[to->seat]++;
        body_sync_state_sent(from->sync, to->seat, n);
        if (fate_delay == 0 || fate_count == 256) {
            body_sync_resolve(from->sync, to->seat, n, !(lose_guest_fates && from == &guest));
        } else {
            fates[fate_count].from = from;
            fates[fate_count].seat = to->seat;
            fates[fate_count].number = n;
            fates[fate_count].due = tick_no + fate_delay;
            fate_count++;
        }
    }
    TEST_ASSERT_FALSE(body_sync_write_state(from->sync, to->seat, packet, 1200, &size)); /* one a tick */
}

static void records(side_t *from, side_t *to) {
    uint32_t size = 0;
    while (body_sync_peek_record(from->sync, to->seat, packet, sizeof(packet), &size)) {
        uint32_t slot = size >= 6 ? (uint32_t)(packet[2] | packet[3] << 8) : BODIES;
        bool dropped = size >= 6 && packet[1] == STUB_REC_REST && slot < BODIES && drop_rest_word[slot];
        if (size >= 6 && packet[1] == STUB_REC_REST && slot < BODIES && hold_rest_word[slot] && size <= sizeof(held_word)) {
            memcpy(held_word, packet, size);
            held_word_size = size;
            held_word_from = from->seat;
            dropped = true;
        }
        if (!dropped) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_record(to->sync, from->seat, tick_no, packet, size));
        }
        body_sync_pop_record(from->sync, to->seat);
    }
}

static void step(side_t *s) {
    body_sync_apply(s->sync, tick_no);
    for (uint32_t k = 0; k < drive_count; k++) {
        if (drives[k].side == s) {
            b3Body_SetLinearVelocity(s->bodies[drives[k].body], drives[k].v);
        }
    }
    b3World_Step(s->world, 1.0f / 60.0f, 4);
    body_sync_collect(s->sync, tick_no);
}

static void tick_all(void) {
    tick_no++;
    step(&host);
    step(&guest);
    step(&other);
    state(&host, &guest);
    state(&host, &other);
    state(&guest, &host);
    state(&other, &host);
    records(&host, &guest);
    records(&host, &other);
    records(&guest, &host);
    records(&other, &host);
}

static void grant(side_t *g, body_sync_id_t id, body_sync_hold_t hold) {
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(g->sync, id, hold));
    records(g, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    }
    records(&host, &guest);
    records(&host, &other);
}

static float speed_of(b3BodyId body) {
    b3Vec3 v = b3Body_GetLinearVelocity(body);
    return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
}

/* Held by the rest hold or driven: kinematic, or pinned (every axis locked). */
static bool held_still(b3BodyId body) {
    b3MotionLocks l = b3Body_GetMotionLocks(body);
    return b3Body_GetType(body) == b3_kinematicBody || (l.linearX && l.linearY && l.linearZ && l.angularX && l.angularY && l.angularZ);
}

static float apart(b3BodyId a, b3BodyId b) {
    b3Vec3 p = b3Body_GetPosition(a), q = b3Body_GetPosition(b);
    return sqrtf((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) + (p.z - q.z) * (p.z - q.z));
}

static float apart_from(b3BodyId body, b3Vec3 q) {
    b3Vec3 p = b3Body_GetPosition(body);
    return sqrtf((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) + (p.z - q.z) * (p.z - q.z));
}

/* At rest the worlds agree to the precise grid, and a quiet world sends nothing. */
static void test_worlds_at_rest_agree_and_go_quiet(void) {
    b3Body_SetLinearVelocity(host.bodies[3], (b3Vec3){2.0f, 3.0f, 0.0f});
    for (int i = 0; i < 240; i++) {
        tick_all();
    }
    for (uint32_t i = 0; i < BODIES; i++) {
        TEST_ASSERT_FALSE(b3Body_IsAwake(host.bodies[i]));
        TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[i], guest.bodies[i]) <= 0.5f * SYNC_SIM_POSITION_STEP * 1.8f, "a copy at rest is off the host's pose");
        TEST_ASSERT_TRUE(apart(host.bodies[i], other.bodies[i]) <= 0.5f * SYNC_SIM_POSITION_STEP * 1.8f);
    }
    tick_no++;
    step(&host);
    uint32_t size = 0;
    /* only the character goes out, every packet: one record */
    TEST_ASSERT_TRUE_MESSAGE(!body_sync_write_state(host.sync, GUEST, packet, 1200, &size) || size <= 19, "a world at rest still sends");
    body_sync_traffic_t t;
    TEST_ASSERT_TRUE(body_sync_traffic(host.sync, GUEST, &t));
    TEST_ASSERT_TRUE(t.sent_bytes[BODY_SYNC_TRAFFIC_COPY] > 0 && t.sent_bytes[BODY_SYNC_TRAFFIC_SIM] > 0);
}

/* A granted guest's poses count once it has declared the new number; a release hands the body
   back with the guest's velocity. */
static void test_a_guests_body_comes_back_moving(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    tick_all();
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){3.0f, 2.0f, 3.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){8.0f, 0.0f, 0.0f});
    tick_all();
    tick_all();
    tick_all(); /* a tick of playback delay */
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[0], guest.bodies[0]) < 0.5f, "the host did not take the guest's poses");
    tick_all(); /* the host relays what it took a tick later */
    TEST_ASSERT_TRUE_MESSAGE(apart(other.bodies[0], guest.bodies[0]) < 1.0f, "the host did not relay the guest's body");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    records(&guest, &host);
    tick_no++;
    step(&host);
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_TRUE_MESSAGE(speed_of(host.bodies[0]) > 4.0f, "the body lost its velocity at the handover");
}

/* A guest lets its flight go in mid-air and the host does not hear of it for 20 ticks, while her
   character's states go on: playback passes the flight's newest state, waits, and freezes at
   SYNC_FREEZE_TICKS. The host's copy flies on its own motion throughout, as the body did; driven
   back to the frozen pose it would turn round toward where it was. The host's velocity along the
   throw at the end, `planted` with the frozen flight driven. */
static void throw_and_release_unheard(uint32_t ticks) {
    const body_sync_id_t flyer = body_sync_id_make(9, 1);
    tick_all();
    grant(&guest, body_sync_id_make(BODIES - 1, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[9], (b3Vec3){1.0f, 2.0f, 1.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[9], (b3Vec3){6.0f, 4.0f, 0.0f});
    grant(&guest, flyer, BODY_SYNC_HOLD_UNTIL_SETTLED); /* thrown up and along, over the others */
    for (int k = 0; k < 4; k++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[9], guest.bodies[9]) < 0.5f, "the host did not play the flight");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, flyer));
    for (uint32_t k = 0; k < ticks; k++) {
        tick_no++;
        step(&host);
        step(&guest);
        state(&host, &guest);
        state(&guest, &host);
        records(&host, &guest);
    }
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_local(host.sync, flyer), "the release reached the host: the case is not met");
}

/* A flight whose release the host hears 45 ticks late: the host's copy has coasted, falling, and
   flies faster than it was thrown (7.2 m/s; about 8.4 m/s by then). The take-back takes off only
   the correction the copy carried, next to nothing here, and keeps what it gained. */
static void test_a_flight_taken_back_late_keeps_the_speed_it_gained_falling(void) {
    const body_sync_id_t flyer = body_sync_id_make(9, 1);
    throw_and_release_unheard(45);
    float before = speed_of(host.bodies[9]);
    TEST_ASSERT_TRUE_MESSAGE(before > 7.4f, "the copy did not fall faster than its throw: the case is not met");
    records(&guest, &host);
    tick_no++;
    step(&host);
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(host.sync, flyer), "the host did not take the flight back");
    float after = speed_of(host.bodies[9]);
    char what[96];
    snprintf(what, sizeof(what), "the take-back changed the flight's speed from %.2f to %.2f m/s", (double)before, (double)after);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(after - before) < 0.5f, what);
}

static float flight_unheard_for_20_ticks(bool planted) {
    if (planted) {
        body_sync_plant_frozen_drive(host.sync);
    }
    throw_and_release_unheard(20);
    return b3Body_GetLinearVelocity(host.bodies[9]).x;
}

static void test_a_frozen_flight_goes_on_its_own_motion(void) {
    float on = flight_unheard_for_20_ticks(false);
    TEST_ASSERT_TRUE_MESSAGE(on > 5.0f, "the host's copy of a frozen flight lost its motion");
    tearDown();
    setUp();
    float back = flight_unheard_for_20_ticks(true);
    TEST_ASSERT_TRUE_MESSAGE(back < 0.0f, "the planted pull to the frozen pose did not turn the copy round");
}

/* A pose written under an old grant is rejected after a revoke and a re-grant. */
static void test_a_pose_of_an_old_grant_is_rejected(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    tick_all();
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){5.0f, 5.0f, 5.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){4.0f, 0.0f, 0.0f}); /* due every tick */
    tick_no++;
    step(&guest);
    uint32_t old_size = 0;
    TEST_ASSERT_TRUE(body_sync_write_state(guest.sync, BODY_SYNC_SEAT_HOST, packet, 1200, &old_size));
    uint8_t old[1200];
    memcpy(old, packet, old_size);
    body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_assign(host.sync, ID0, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_traffic_t t0, t1;
    body_sync_traffic(host.sync, GUEST, &t0);
    body_sync_receive_state(host.sync, GUEST, tick_no, old, old_size);
    body_sync_traffic(host.sync, GUEST, &t1);
    TEST_ASSERT_TRUE(t1.rejected > t0.rejected);
}

/* Becoming local continues the last owner's flags and holder; the type is the hold's, never the
   last owner's. */
static void test_flags_and_holder_move_with_authority_and_the_hold_sets_the_type(void) {
    tick_all();
    b3Body_SetType(host.bodies[0], b3_kinematicBody);
    body_sync_set_flags(host.sync, ID0, 5);
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL_UINT8(5, body_sync_flags(guest.sync, ID0));
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_apply(guest.sync, tick_no);
    TEST_ASSERT_EQUAL_UINT8(5, body_sync_flags(guest.sync, ID0));
    TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(guest.bodies[0]), "the grant handed over a type nobody holds it by");
    b3Body_SetType(guest.bodies[0], b3_kinematicBody); /* she carries it; the host takes it back with no holder */
    body_sync_set_flags(guest.sync, ID0, 3);
    body_sync_set_holder(guest.sync, ID0, body_sync_id_make(39, 1));
    tick_all();
    tick_all();
    body_sync_authority_t a;
    body_sync_authority(host.sync, ID0, &a);
    TEST_ASSERT_EQUAL_UINT32(body_sync_id_make(39, 1), a.holder);
    body_sync_set_holder(guest.sync, ID0, BODY_SYNC_ID_NONE);
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    tick_all();
    tick_all();
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(host.bodies[0]));
    TEST_ASSERT_EQUAL_UINT8(3, body_sync_flags(host.sync, ID0));
    body_sync_authority(host.sync, ID0, &a);
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, a.holder);
}

/* Motion locks travel with the state: a grant continues the last owner's, not this side's. */
static void test_locks_follow_the_last_owner(void) {
    const b3MotionLocks locked = {.angularX = true, .angularY = true, .angularZ = true};
    b3Body_SetMotionLocks(host.bodies[0], locked);
    b3Body_SetMotionLocks(guest.bodies[0], locked);
    tick_all();
    b3MotionLocks l = b3Body_GetMotionLocks(guest.bodies[0]);
    TEST_ASSERT_FALSE(l.angularX || l.angularY || l.angularZ); /* a copy turns freely */
    b3Body_SetMotionLocks(host.bodies[0], (b3MotionLocks){0});
    tick_all();
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    l = b3Body_GetMotionLocks(guest.bodies[0]);
    TEST_ASSERT_FALSE(l.angularX || l.angularY || l.angularZ);
    b3Body_SetMotionLocks(guest.bodies[0], locked);
    tick_all();
    body_sync_seat_left(host.sync, GUEST);
    tick_no++;
    step(&host);
    l = b3Body_GetMotionLocks(host.bodies[0]);
    TEST_ASSERT_TRUE(l.angularX && l.angularY && l.angularZ);
}

/* Untrusted bytes through both receive calls, with apply, step and collect after them: FORMAT
   or OK, never a Box3D assert, never a body outside the box. */
/* Bit flips on a host packet to the other guest that relays a guest's body with its origin
   and data bytes, through apply, a step and collect. */
static void fuzz_relayed(void) {
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    const uint8_t bytes[BODY_SYNC_DATA_MAX] = {9, 8, 7, 6, 5, 4, 3, 2};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_data(guest.sync, ID0, bytes, sizeof(bytes)));
    for (int i = 0; i < 3; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){1.0f, 2.0f, 0.0f});
        tick_all();
    }
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){1.0f, 2.0f, 0.0f});
    tick_no++;
    step(&guest);
    state(&guest, &host);
    step(&host);
    uint32_t size = 0;
    TEST_ASSERT_TRUE(body_sync_write_state(host.sync, OTHER, packet, 1200, &size));
    uint8_t valid[1200], buffer[1200];
    memcpy(valid, packet, size);
    uint64_t seed = 0xFACE;
    for (int i = 0; i < 20000; i++) {
        memcpy(buffer, valid, size);
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        uint32_t flips = 1 + (uint32_t)((seed >> 60) % 4u);
        for (uint32_t f = 0; f < flips; f++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            buffer[(seed >> 33) % size] ^= (uint8_t)(1u << ((seed >> 20) % 8));
        }
        body_sync_result_t r = body_sync_receive_state(other.sync, BODY_SYNC_SEAT_HOST, tick_no + (uint32_t)i, buffer, size);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        if (i % 16 == 0) {
            step(&other);
        }
    }
    tick_no += 20000u;
}

static void test_receive_fuzz(void) {
    for (int i = 0; i < 4; i++) {
        tick_all();
    }
    fuzz_relayed();
    b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){3.0f, 4.0f, 0.0f});
    tick_no++;
    step(&host);
    uint32_t size = 0;
    TEST_ASSERT_TRUE(body_sync_write_state(host.sync, GUEST, packet, 1200, &size));
    uint8_t valid[1200], buffer[1300];
    memcpy(valid, packet, size);
    for (uint32_t cut = 0; cut < size; cut++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_FORMAT, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, valid, cut));
    }
    uint64_t seed = 0x5EED;
    for (int i = 0; i < 20000; i++) {
        memcpy(buffer, valid, size);
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        uint32_t flips = 1 + (uint32_t)((seed >> 60) % 4u);
        for (uint32_t f = 0; f < flips; f++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            buffer[(seed >> 33) % size] ^= (uint8_t)(1u << ((seed >> 20) % 8));
        }
        body_sync_result_t r = body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + (uint32_t)i, buffer, size);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        r = body_sync_receive_state(host.sync, GUEST, tick_no + (uint32_t)i, buffer, size);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        if (i % 16 == 0) {
            step(&guest);
            step(&host);
        }
    }
    for (int i = 0; i < 20000; i++) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        uint32_t n = (uint32_t)((seed >> 33) % sizeof(buffer));
        for (uint32_t k = 0; k < n; k++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            buffer[k] = (uint8_t)(seed >> 56);
        }
        body_sync_result_t r = body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 30000u + (uint32_t)i, buffer, n);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        r = body_sync_receive_record(guest.sync, BODY_SYNC_SEAT_HOST, 3, buffer, n % 16);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        r = body_sync_receive_record(host.sync, GUEST, 3, buffer, n % 16);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        if (i % 16 == 0) {
            step(&guest);
            step(&host);
        }
    }
    for (uint32_t i = 0; i < BODIES; i++) {
        b3Vec3 p = b3Body_GetPosition(guest.bodies[i]);
        TEST_ASSERT_TRUE(isfinite(p.x) && isfinite(p.y) && isfinite(p.z));
        TEST_ASSERT_TRUE(fabsf(p.x) <= 41.0f && fabsf(p.z) <= 41.0f && p.y >= -16.0f && p.y <= 51.0f);
    }
}

/* Limits the wire cannot carry refuse create. */
static void test_create_refuses_limits_too_wide_for_the_wire(void) {
    body_sync_config_t config = {.world = host.world, .seat = 0, .seats = 2, .tick_hz = 60, .bounds_min = {-5000.0f, -1.0f, -1.0f},
                                 .bounds_max = {5000.0f, 1.0f, 1.0f}, .max_speed = 10.0f, .max_spin = 10.0f};
    TEST_ASSERT_NULL(body_sync_create(&config));
    config.bounds_min[0] = -100.0f;
    config.bounds_max[0] = 100.0f;
    body_sync_t *ok = body_sync_create(&config);
    TEST_ASSERT_NOT_NULL(ok);
    body_sync_destroy(ok);
    config.state_budget = 60; /* two seats: no room for a record after the characters */
    TEST_ASSERT_NULL(body_sync_create(&config));
    config.state_budget = 1000;
    ok = body_sync_create(&config);
    TEST_ASSERT_NOT_NULL(ok);
    body_sync_destroy(ok);
    TEST_ASSERT_EQUAL_STRING("real 0.8.0", body_sync_implementation());
}

/* A carried body and a character move with velocity zero (teleported each step), yet they go
   out every tick; a guest's flags reach the other guest through the host. */
static void test_carried_bodies_characters_and_relayed_flags(void) {
    tick_all();
    tick_all();
    body_sync_set_holder(host.sync, body_sync_id_make(6, 1), body_sync_id_make(39, 1));
    for (int i = 0; i < 12; i++) {
        float x = 2.0f + 0.05f * (float)i;
        b3Body_SetTransform(host.bodies[6], (b3Vec3){x, 1.0f, 2.0f}, b3Quat_identity);
        b3Body_SetLinearVelocity(host.bodies[6], (b3Vec3){0.0f, 0.0f, 0.0f});
        b3Body_SetTransform(host.bodies[39], (b3Vec3){-x, 1.0f, -2.0f}, b3Quat_identity);
        b3Body_SetLinearVelocity(host.bodies[39], (b3Vec3){0.0f, 0.0f, 0.0f});
        tick_all();
        if (i > 2) {
            TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[6], guest.bodies[6]) < 0.15f, "a carried body lagged its rate");
            TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[39], guest.bodies[39]) < 0.15f, "a character lagged its rate");
        }
    }
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    body_sync_set_flags(guest.sync, ID0, 11);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){2.0f, 0.0f, 0.0f});
    for (int i = 0; i < 4; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(11, body_sync_flags(other.sync, ID0), "the host's relay dropped the guest's flags");
}

/* A take-over moves physics to the newest state received and leaves the drawn pose where the
   copy showed it: the render offset holds the difference, and physics never sees it. It happens
   at the claim, so the caller's own moves from then on are never undone. */
static void test_a_take_over_keeps_the_drawn_pose(void) {
    tick_all();
    tick_all();
    for (int i = 0; i < 6; i++) {
        b3Body_SetLinearVelocity(host.bodies[2], (b3Vec3){6.0f, 0.0f, 0.0f});
        tick_all();
    }
    const body_sync_id_t id = body_sync_id_make(2, 1);
    b3Vec3 drawn = b3Body_GetPosition(guest.bodies[2]), newest = b3Body_GetPosition(host.bodies[2]);
    float offset[3], turn[4];
    TEST_ASSERT_TRUE(body_sync_render_offset(guest.sync, id, offset, turn));
    drawn.x += offset[0];
    drawn.y += offset[1];
    drawn.z += offset[2];
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, id, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    body_sync_apply(guest.sync, ++tick_no);
    b3Vec3 p = b3Body_GetPosition(guest.bodies[2]);
    TEST_ASSERT_TRUE(body_sync_render_offset(guest.sync, id, offset, turn));
    /* The host's copy records carry 1/512 m. */
    TEST_ASSERT_TRUE_MESSAGE(fabsf(p.x - newest.x) <= SYNC_COPY_POSITION_STEP && fabsf(p.y - newest.y) <= SYNC_COPY_POSITION_STEP,
                             "physics did not continue from the newest state");
    TEST_ASSERT_TRUE_MESSAGE(fabsf(p.x + offset[0] - drawn.x) < 1e-4f && fabsf(p.y + offset[1] - drawn.y) < 1e-4f, "the drawn pose jumped");
    TEST_ASSERT_TRUE(fabsf(offset[0]) > 0.05f); /* the copy played a tick behind the newest */
}

/* A claim takes over from the pose the claimant shows, as a take does: a moving copy is not put
   ahead to the newest state, and its render offset is not grown. */
static void test_a_claim_goes_on_from_the_pose_the_claimant_shows(void) {
    tick_all();
    tick_all();
    for (int i = 0; i < 6; i++) {
        b3Body_SetLinearVelocity(host.bodies[2], (b3Vec3){6.0f, 0.0f, 0.0f});
        tick_all();
    }
    const body_sync_id_t id = body_sync_id_make(2, 1);
    b3Vec3 shown = b3Body_GetPosition(guest.bodies[2]);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(host.bodies[2]).x - shown.x) > 0.05f, "the copy played its owner's present");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_TRUE_MESSAGE(apart_from(guest.bodies[2], shown) < 1e-4f, "the claim moved the body");
}

/* The offset a guest's claim leaves on a copy that glides out of a placement (its owner teleported
   3 m, past what max_speed reaches in a step), and how far the claim moved what is drawn. `plant`
   1 keeps the offset at the take, 2 bakes unchecked; `onto_her` stands her own body on the drawn
   pose before the claim; `ground` lays a static triangle mesh on the guest's floor (1) and gives
   the box a second shape on both sides, a compound of two (2), or a long thin plank flush with its
   bottom (4). */
static b3MeshData *ground_mesh;

static void claim_a_gliding_copy(int plant, bool onto_her, int ground, float *offset_left, float *drawn_moved) {
    tearDown();
    setUp();
    if (plant == 1) {
        body_sync_plant_take_unbaked(guest.sync);
    } else if (plant == 2) {
        body_sync_plant_bake_unchecked(guest.sync);
    }
    if (ground & 1) {
        if (!ground_mesh) {
            ground_mesh = b3CreateGridMesh(20, 20, 1.0f, 0, false);
        }
        b3BodyDef d = b3DefaultBodyDef();
        b3BodyId level = b3CreateBody(guest.world, &d);
        b3ShapeDef def = b3DefaultShapeDef();
        b3CreateMeshShape(level, &def, ground_mesh, (b3Vec3){1.0f, 1.0f, 1.0f});
    }
    if (ground & 6) {
        side_t *sides[] = {&host, &guest};
        for (int k = 0; k < 2; k++) {
            b3ShapeDef def = b3DefaultShapeDef();
            b3BoxHull knob = b3MakeOffsetBoxHull(0.1f, 0.1f, 0.1f, (b3Vec3){0.0f, 0.3f, 0.0f});
            b3BoxHull plank = b3MakeOffsetBoxHull(1.0f, 0.02f, 0.1f, (b3Vec3){0.0f, -0.18f, 0.0f});
            b3CreateHullShape(sides[k]->bodies[2], &def, (ground & 4) ? &plank.base : &knob.base);
        }
    }
    if (onto_her) {
        grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    }
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(2, 1);
    b3Vec3 at = b3Body_GetPosition(host.bodies[2]);
    b3Body_SetTransform(host.bodies[2], (b3Vec3){at.x + 3.0f, at.y, at.z}, b3Quat_identity);
    b3Body_SetAwake(host.bodies[2], true);
    float o[3] = {0}, turn[4];
    for (int i = 0; i < 10 && sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]) < 1.0f; i++) {
        tick_all();
        body_sync_render_offset(guest.sync, id, o, turn);
    }
    TEST_ASSERT_TRUE_MESSAGE(sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]) >= 1.0f, "the copy was not placed");
    b3Vec3 p = b3Body_GetPosition(guest.bodies[2]);
    const float drawn[3] = {p.x + o[0], p.y + o[1], p.z + o[2]};
    if (onto_her) {
        b3Body_SetTransform(guest.bodies[0], (b3Vec3){drawn[0], drawn[1], drawn[2]}, b3Quat_identity);
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    body_sync_render_offset(guest.sync, id, o, turn);
    p = b3Body_GetPosition(guest.bodies[2]);
    *offset_left = sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
    const float d[3] = {p.x + o[0] - drawn[0], p.y + o[1] - drawn[1], p.z + o[2] - drawn[2]};
    *drawn_moved = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

/* A guest's claim takes a gliding copy over from its drawn pose: the offset goes into the body, so
   nothing drawn moves and no glide goes on in her own hand. Planted to keep the offset, it fails. */
static void test_a_claim_bakes_the_drawn_offset(void) {
    float left, moved;
    claim_a_gliding_copy(0, false, 0, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left < 1e-4f, "the claim left the copy's glide in the offset");
    TEST_ASSERT_TRUE_MESSAGE(moved < 1e-3f, "the claim moved what is drawn");
    claim_a_gliding_copy(1, false, 0, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left >= 0.5f, "the check passed a claim planted to keep its offset");
}

/* The bake's check meets a level of any shape: on a triangle mesh floor (which the manifold
   cannot measure: Box3D's own overlap of the shrunk box answers) a claim still bakes, and so does
   a box of two shapes resting on it. */
static void test_a_claim_bakes_on_a_mesh_ground(void) {
    float left, moved;
    claim_a_gliding_copy(0, false, 1, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left < 1e-4f, "a claim on a mesh floor did not bake");
    TEST_ASSERT_TRUE_MESSAGE(moved < 1e-3f, "the claim moved what is drawn");
    claim_a_gliding_copy(0, false, 3, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left < 1e-4f, "a claim of a compound box on a mesh floor did not bake");
    TEST_ASSERT_TRUE_MESSAGE(moved < 1e-3f, "the claim moved what is drawn");
    claim_a_gliding_copy(0, false, 5, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left < 1e-4f, "a claim of a box with a long thin plank on a mesh floor did not bake");
    TEST_ASSERT_TRUE_MESSAGE(moved < 1e-3f, "the claim moved what is drawn");
    tearDown();
    b3DestroyMesh(ground_mesh);
    ground_mesh = NULL;
    setUp();
}

/* A bake is a placement: where the drawn pose lies inside a body this side simulates (her own body
   stands there), the claim keeps the copy's pose and its offset, which glides out by the law.
   Planted to bake unchecked, the body goes into hers. */
static void test_a_bake_never_lands_inside_this_sides_body(void) {
    float left, moved;
    claim_a_gliding_copy(0, true, 0, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left >= 0.5f, "the claim baked the copy into this side's body");
    TEST_ASSERT_TRUE_MESSAGE(moved < 1e-3f, "the claim moved what is drawn");
    claim_a_gliding_copy(2, true, 0, &left, &moved);
    TEST_ASSERT_TRUE_MESSAGE(left < 1e-4f, "the check passed a bake planted unchecked");
}

/* What the caller does with a body it just claimed stays done: a grab carries it to the hand and
   makes it kinematic before the next apply, which must neither put it back at the newest state
   nor leave that jump in the render offset (the drawn body would overshoot the hand). */
static void test_a_claimed_body_keeps_what_the_caller_did_to_it(void) {
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(2, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    const b3Vec3 hand = {2.0f, 1.0f, 1.5f};
    b3Body_SetType(guest.bodies[2], b3_kinematicBody);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, id, body_sync_id_make(39, 1)));
    b3Body_SetTransform(guest.bodies[2], hand, b3Quat_identity);
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    body_sync_collect(guest.sync, tick_no);
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    }
    records(&host, &guest);
    body_sync_apply(guest.sync, ++tick_no);
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(guest.bodies[2]), "the apply undid the caller's motion type");
    TEST_ASSERT_TRUE_MESSAGE(apart_from(guest.bodies[2], hand) < 1e-4f, "the apply put the body back");
    float offset[3], turn[4];
    bool has = body_sync_render_offset(guest.sync, id, offset, turn);
    TEST_ASSERT_TRUE_MESSAGE(!has || sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]) < 1e-3f, "the drawn body overshoots the hand");
}

/* A copy is never driven past max_speed: a move it could not make in one step is a placement,
   and the render offset takes it. */
static void test_a_copy_is_never_driven_past_max_speed(void) {
    tick_all();
    tick_all();
    b3Vec3 at = b3Body_GetPosition(host.bodies[3]);
    b3Body_SetTransform(host.bodies[3], (b3Vec3){at.x + 1.8f, at.y, at.z}, b3Quat_identity); /* 1.8 m > 100 m/s / 60 */
    float most = 0.0f;
    for (int i = 0; i < 4; i++) {
        tick_all();
        b3Vec3 v = b3Body_GetLinearVelocity(guest.bodies[3]);
        TEST_ASSERT_TRUE_MESSAGE(sqrtf(v.x * v.x + v.y * v.y + v.z * v.z) <= 100.0f + 1e-3f, "a copy was driven past max_speed");
        float offset[3], turn[4];
        body_sync_render_offset(guest.sync, body_sync_id_make(3, 1), offset, turn);
        most = fabsf(offset[0]) > most ? fabsf(offset[0]) : most;
    }
    TEST_ASSERT_TRUE_MESSAGE(most > 1.0f, "the placement's jump did not go to the render offset");
    TEST_ASSERT_TRUE(apart(host.bodies[3], guest.bodies[3]) < 0.05f);
}

/* The host's copy of a guest's body is driven by the guest's word plus a correction: the motion
   it reaches Box3D with stays within max_speed and max_spin when the owner sends the most the
   wire allows and the copy is off its pose. */
static void test_a_copys_motion_stays_within_the_caps(void) {
    max_spin = 20.0f; /* a spin Box3D turns in its steps unclipped */
    tearDown();
    setUp();
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(3, 1);
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    b3Body_SetTransform(guest.bodies[3], (b3Vec3){-30.0f, 3.0f, 0.0f}, b3Quat_identity);
    b3Body_SetGravityScale(guest.bodies[3], 0.0f);
    drives[drive_count++] = (drive_t){&guest, 3, {99.9f, 0.0f, 0.0f}};
    float fastest = 0.0f, spun = 0.0f;
    for (int i = 0; i < 24; i++) {
        b3Body_SetAngularVelocity(guest.bodies[3], (b3Vec3){0.0f, 19.99f, 0.0f});
        tick_no++;
        step(&guest);
        state(&guest, &host);
        records(&guest, &host);
        /* the copy a step behind its pose and turned off it */
        b3Vec3 at = b3Body_GetPosition(host.bodies[3]);
        b3Body_SetTransform(host.bodies[3], (b3Vec3){at.x - 0.1f, at.y, at.z}, b3MakeQuatFromAxisAngle((b3Vec3){0.0f, 1.0f, 0.0f}, 0.05f * (float)i));
        body_sync_apply(host.sync, tick_no);
        b3Vec3 v = b3Body_GetLinearVelocity(host.bodies[3]), w = b3Body_GetAngularVelocity(host.bodies[3]);
        float speed = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z), spin = sqrtf(w.x * w.x + w.y * w.y + w.z * w.z);
        TEST_ASSERT_TRUE_MESSAGE(speed <= 100.0f * (1.0f + 1e-5f), "a copy went into Box3D past max_speed");
        TEST_ASSERT_TRUE_MESSAGE(spin <= 20.0f * (1.0f + 1e-5f), "a copy went into Box3D past max_spin");
        fastest = speed > fastest ? speed : fastest;
        spun = spin > spun ? spin : spun;
        b3World_Step(host.world, 1.0f / 60.0f, 4);
        body_sync_collect(host.sync, tick_no);
    }
    TEST_ASSERT_TRUE(fastest > 95.0f && spun > 19.0f); /* the drive ran at the caps */
    max_spin = 200.0f;
    tearDown();
    setUp();
}

/* A guest hears every timeline through the host: when it joins the host again, the relayed
   timelines start over in its playback as in its receiver. */
static void test_a_guest_rejoining_forgets_the_relayed_timelines(void) {
    tick_all();
    grant(&other, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 20; i++) {
        b3Body_SetLinearVelocity(other.bodies[0], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_all();
    }
    double played = 0.0;
    TEST_ASSERT_TRUE(body_sync_playback(guest.sync, ID0, &played));
    body_sync_seat_left(guest.sync, BODY_SYNC_SEAT_HOST);
    body_sync_seat_joined(guest.sync, BODY_SYNC_SEAT_HOST);
    TEST_ASSERT_FALSE_MESSAGE(body_sync_playback(guest.sync, ID0, &played), "a relayed timeline outlived the guest's new join");
}

/* The host relays a guest's state with its age, the ticks since it took it, and stops once it
   is older than SYNC_RELAY_AGE_MAX; the other guest plays it at its own time, not the relay's. */
static void test_a_relayed_state_carries_its_age(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 20; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_all();
    }
    const uint32_t taken = tick_no;
    double before = 0.0;
    TEST_ASSERT_TRUE(body_sync_playback(other.sync, ID0, &before));
    TEST_ASSERT_TRUE(before <= (double)taken);
    const sync_limits_t limits = {{-40.0f, -15.0f, -40.0f}, {40.0f, 50.0f, 40.0f}, 100.0f, 200.0f};
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &limits));
    uint32_t relayed = 0, newest_age = 0, last_age = 0; /* last_age: the age less n */
    for (uint32_t n = 1; n <= 70; n++) {
        tick_no++;
        step(&host);
        uint32_t size = 0;
        while (body_sync_write_state(host.sync, OTHER, packet, 1200, &size)) {
            uint32_t count = 0;
            char why[96];
            TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, packet, size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
            for (uint32_t k = 0; k < count; k++) {
                if (got[k].slot == 0) {
                    TEST_ASSERT_TRUE(got[k].origin.relayed && got[k].origin.seat == GUEST);
                    /* The guest's last state went out a tick or two before `taken`: from there
                       the age is the host's ticks since, on every resend. */
                    uint32_t lead = got[k].origin.age - n;
                    TEST_ASSERT_TRUE_MESSAGE(got[k].origin.age >= n && lead <= 2 && (relayed == 0 || lead == last_age),
                                             "a relay's age is not the ticks since the host took the state");
                    last_age = lead;
                    relayed++;
                    newest_age = got[k].origin.age;
                }
            }
            if (n <= 20) {
                TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(other.sync, BODY_SYNC_SEAT_HOST, tick_no, packet, size));
            }
            uint32_t number = host.numbers[OTHER]++;
            body_sync_state_sent(host.sync, OTHER, number);
            body_sync_resolve(host.sync, OTHER, number, false); /* lost: it goes again, older */
        }
        if (n <= 20) {
            body_sync_apply(other.sync, tick_no);
            double played = 0.0;
            TEST_ASSERT_TRUE(body_sync_playback(other.sync, ID0, &played));
            TEST_ASSERT_TRUE_MESSAGE(played <= (double)taken, "the other guest played a relayed state at the relay's time");
        }
    }
    TEST_ASSERT_TRUE(relayed >= 30);
    /* Resent every tick or two up to the oldest age the wire carries, and never past it. */
    TEST_ASSERT_TRUE_MESSAGE(newest_age + 2 >= SYNC_RELAY_AGE_MAX && newest_age <= SYNC_RELAY_AGE_MAX, "a relay stopped early or ran past its age");
}

/* On the host a guest's dynamic body is held dynamic, so it pushes and is held as the guest's
   own would be; elsewhere copies stay kinematic. */
static void test_a_guests_body_is_dynamic_on_the_host(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 4; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){2.0f, 0.0f, 0.0f});
        tick_all();
    }
    TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(host.bodies[0]), "the host held a guest's body kinematic");
    TEST_ASSERT_EQUAL(b3_kinematicBody, b3Body_GetType(other.bodies[0]));
    TEST_ASSERT_EQUAL(b3_kinematicBody, b3Body_GetType(guest.bodies[1]));
}

/* A body already local keeps the velocity it simulated when a record moves its motion: a
   throw made while a claim is optimistic survives the host's grant, which carries motion. */
static void test_a_local_body_keeps_its_velocity_on_a_motion_take(void) {
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    tick_no++;
    step(&guest); /* local at once: the copy is taken over */
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){8.0f, 0.0f, 0.0f});
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    }
    records(&host, &guest);
    tick_no++;
    step(&guest);
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetLinearVelocity(guest.bodies[0]).x > 7.0f, "a motion take reset a local body's own velocity");
}

/* The host's states of a body a guest claimed optimistically, sent before the host refused,
   are what the guest's copy plays once the refusal arrives: not the snapshots from before the
   claim. */
static void test_a_copy_again_plays_what_came_while_it_was_local(void) {
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    b3Body_SetTransform(host.bodies[0], (b3Vec3){6.0f, 0.2f, 6.0f}, b3Quat_identity);
    for (int i = 0; i < 4; i++) { /* the host moves it and says so; the guest is still local */
        tick_no++;
        step(&host);
        step(&guest);
        state(&host, &guest);
    }
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    for (int i = 0; i < 4; i++) { /* nothing more from the host: the buffer is all it has */
        tick_no++;
        step(&guest);
    }
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[0], guest.bodies[0]) < 0.05f, "a copy again did not play the host's state");
}

/* A body a guest took and moved, a copy again before the host says anything newer, stays where
   the guest left it: it never goes back to the snapshots from before its take, and reports no
   playback, before the apply that drives it as a copy nor after it: those snapshots are no
   picture of what it shows. */
static void test_a_copy_again_does_not_replay_old_snapshots(void) {
    tick_all();
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){5.0f, 0.2f, 5.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){0.0f, 0.0f, 0.0f});
    tick_no++;
    step(&guest);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    double played;
    TEST_ASSERT_FALSE_MESSAGE(body_sync_playback(guest.sync, ID0, &played), "a copy not yet driven reported a playback");
    tick_no++;
    step(&guest);
    b3Vec3 at = b3Body_GetPosition(guest.bodies[0]);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(at.x - 5.0f) < 0.05f && fabsf(at.z - 5.0f) < 0.05f, "a copy went back to snapshots from before its take");
    TEST_ASSERT_FALSE_MESSAGE(body_sync_playback(guest.sync, ID0, &played), "a copy with only snapshots from before its take reported a playback");
}

/* A body that was local from its bind and becomes a copy for the first time keeps its drawn
   pose: the first placement goes to the render offset. */
static void test_a_body_bound_local_keeps_its_drawn_pose_as_a_copy(void) {
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(9, 1);
    b3Vec3 at = b3Body_GetPosition(host.bodies[9]);
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    /* The guest moves it before its first state goes out: the host's first snapshot of it is
       0.5 m from where the host draws it, and the copy's first placement is there. */
    tick_no++;
    step(&host);
    body_sync_apply(guest.sync, tick_no);
    b3Body_SetTransform(guest.bodies[9], (b3Vec3){at.x + 0.5f, at.y, at.z}, b3Quat_identity);
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    body_sync_collect(guest.sync, tick_no);
    step(&other);
    state(&host, &guest);
    state(&host, &other);
    state(&guest, &host);
    state(&other, &host);
    float last = at.x;
    for (int i = 0; i < 5; i++) { /* that snapshot plays a tick or two later; the offset gives it back */
        tick_all();
        float offset[3], turn[4];
        body_sync_render_offset(host.sync, id, offset, turn);
        float drawn = b3Body_GetPosition(host.bodies[9]).x + offset[0];
        TEST_ASSERT_TRUE_MESSAGE(fabsf(drawn - last) < 0.1f, "a body bound local jumped on its first copy entry");
        last = drawn;
    }
    for (int i = 0; i < 20; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[9], guest.bodies[9]) < 0.05f, "the copy never reached the guest's pose");
}

/* A forced move that overtakes a claim still waiting leaves the owner's snapshots good: the
   copy plays them, not the claimant's pose. */
static void test_a_forced_move_while_the_claim_waits_keeps_the_owners_snapshots(void) {
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(10, 1);
    b3Vec3 at = b3Body_GetPosition(host.bodies[10]);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    tick_no++;
    step(&guest);
    b3Body_SetTransform(guest.bodies[10], (b3Vec3){at.x + 0.6f, at.y, at.z}, b3Quat_identity);
    tick_no++;
    step(&guest);
    records(&guest, &host); /* the claim waits on the host, unanswered */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, id, OTHER, BODY_SYNC_HOLD_UNTIL_RELEASE));
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    for (int i = 0; i < 3; i++) { /* nothing more from the host */
        tick_no++;
        step(&guest);
    }
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, id));
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(guest.bodies[10]).x - at.x) < 0.05f, "the owner's snapshots were dropped");
}

static const sync_limits_t LIMITS = {{-40.0f, -15.0f, -40.0f}, {40.0f, 50.0f, 40.0f}, 100.0f, 200.0f};

/* A host packet by hand: one copy record of `slot` at x, relayed from `origin` when nonzero,
   stamped with ownership `forge_number`, and naming `origin` its owner under it in the authority
   group when that is nonzero (the bodies are bound under 0). */
static uint8_t forge_generation = 1;
static uint16_t forge_number;

static uint32_t forge(uint16_t slot, float x, uint8_t origin, uint8_t age) {
    static sync_codec_t codec;
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    sync_record_t r;
    memset(&r, 0, sizeof(r));
    r.slot = slot;
    r.generation_low = forge_generation;
    r.position[0] = x;
    r.position[1] = 0.2f;
    r.rotation[3] = 1.0f;
    r.origin = (sync_origin_t){.relayed = origin != 0, .seat = origin, .age = age, .number = forge_number};
    if (forge_number != 0) {
        r.rare.groups = SYNC_RARE_AUTHORITY;
        r.rare.seat = origin;
        r.rare.number = forge_number;
        r.rare.hold = (uint8_t)BODY_SYNC_HOLD_UNTIL_RELEASE;
    }
    if (forge_flags != 0) {
        r.rare.groups |= SYNC_RARE_FLAGS;
        r.rare.flags = forge_flags;
    }
    TEST_ASSERT_TRUE(sync_codec_limit(&codec, &r));
    sync_packet_writer_t w;
    sync_packet_begin(&w, packet, sizeof(packet));
    TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &r));
    return sync_packet_finish(&w);
}

/* The host takes no relayed record from a guest, and a guest none that names the host or
   itself: either would let a peer drive another's timeline. */
static void test_a_forged_relay_is_refused(void) {
    tick_all();
    uint32_t size = forge(0, 1.0f, OTHER, 3);
    TEST_ASSERT_EQUAL(BODY_SYNC_FORMAT, body_sync_receive_state(host.sync, GUEST, tick_no, packet, size));
    size = forge(0, 1.0f, GUEST, 3);
    TEST_ASSERT_EQUAL(BODY_SYNC_FORMAT, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, packet, size));
    size = forge(0, 1.0f, OTHER, 3);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, packet, size));
}

/* A guest hears two timelines of a body: the host's and, relayed, its guest owner's, whose
   sample ticks run behind the host's by the relay's age. A relayed state of the new owner after
   the host's own is taken: it is not ordered against the host's clock. A late one of the host's
   after it is an older ownership's and is not. */
static void test_a_relayed_state_after_the_hosts_own_is_taken(void) {
    tick_all();
    const body_sync_id_t id = body_sync_id_make(5, 1);
    body_sync_traffic_t t0, t1;
    uint32_t size = forge(5, 1.0f, 0, 0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 1u, packet, size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t0);
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, id, &seen));
    forge_number = (uint16_t)(seen.number + 1u);
    size = forge(5, 1.2f, OTHER, 15);
    forge_number = 0;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 2u, packet, size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t1);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(t0.stale, t1.stale, "a relayed state was ordered against the host's timeline");
    TEST_ASSERT_EQUAL_UINT32(t0.rejected, t1.rejected);
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, id, &seen));
    TEST_ASSERT_EQUAL_UINT8(OTHER, seen.seat);
    size = forge(5, 1.1f, 0, 0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 1u, packet, size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t0);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(t1.stale + 1u, t0.stale, "a late state of the old ownership was taken");
}

/* A body gone from one guest to the host and on to the other guest: until the new owner's first
   state comes, the host relays nothing of it, never the old owner's pose stamped as the new one's. */
static void test_the_host_relays_no_old_owners_state_under_a_new_owner(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    const b3Vec3 old = b3Body_GetPosition(guest.bodies[0]);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    records(&host, &other);
    tick_all();
    b3Body_SetTransform(host.bodies[0], (b3Vec3){old.x + 5.0f, old.y, old.z}, b3Quat_identity);
    for (int i = 0; i < 3; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, OTHER, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    records(&host, &other);
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    for (int n = 0; n < 4; n++) {
        tick_no++;
        step(&host);
        uint32_t size = 0;
        while (body_sync_write_state(host.sync, GUEST, packet, 1200, &size)) {
            uint32_t count = 0;
            char why[96];
            TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, packet, size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
            for (uint32_t k = 0; k < count; k++) {
                TEST_ASSERT_FALSE_MESSAGE(got[k].slot == 0 && got[k].origin.relayed && fabsf(got[k].position[0] - old.x) < 1.0f,
                                          "the host relayed the old owner's pose under the new owner");
            }
            uint32_t number = host.numbers[GUEST]++;
            body_sync_state_sent(host.sync, GUEST, number);
            body_sync_resolve(host.sync, GUEST, number, true);
        }
    }
}

/* The host's state to the guest this tick, written and acked but held back: late in flight. */
static uint8_t held_packet[1500];
static uint32_t held_size, held_tick;

static bool carries(const uint8_t *data, uint32_t size, uint16_t slot) {
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    uint32_t count = 0;
    char why[96];
    TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, data, size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
    for (uint32_t k = 0; k < count; k++) {
        if (got[k].slot == slot) {
            return true;
        }
    }
    return false;
}

/* Ticks every side until the host's packet to the guest carries `slot`, and holds that one back. */
static void tick_until_held(uint16_t slot) {
    for (int i = 0; i < 60; i++) {
        tick_no++;
        step(&host);
        step(&guest);
        step(&other);
        state(&other, &host);
        state(&guest, &host);
        uint32_t size = 0;
        TEST_ASSERT_TRUE(body_sync_write_state(host.sync, GUEST, held_packet, 1200, &size));
        uint32_t n = host.numbers[GUEST]++;
        body_sync_state_sent(host.sync, GUEST, n);
        body_sync_resolve(host.sync, GUEST, n, true);
        if (carries(held_packet, size, slot)) {
            held_size = size;
            held_tick = tick_no;
            return;
        }
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, held_packet, size));
        state(&host, &other);
    }
    TEST_FAIL_MESSAGE("the host never sent the body");
}

static void hold_back_host_state(uint16_t slot) {
    held_size = 0;
    TEST_ASSERT_TRUE(body_sync_write_state(host.sync, GUEST, held_packet, 1200, &held_size));
    held_tick = tick_no;
    uint32_t n = host.numbers[GUEST]++;
    body_sync_state_sent(host.sync, GUEST, n);
    body_sync_resolve(host.sync, GUEST, n, true);
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    uint32_t count = 0;
    char why[96];
    TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, held_packet, held_size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
    bool has = false;
    for (uint32_t k = 0; k < count; k++) {
        has = has || got[k].slot == slot;
    }
    TEST_ASSERT_TRUE_MESSAGE(has, "the held-back packet does not carry the body");
}

/* The other guest wins box 5 and carries it; `claim_first`: the guest's own claim of it waits
   unheard meanwhile and is refused after. `rejoin_first`: the guest joined the host again just
   before, so it holds no state of the box. `late_host`: a host state of the box from before the
   move arrives after the new owner's. The guest ends with the new owner's holder and motion,
   which the host's relays carried once and do not repeat. */
static void carried_by_the_other(bool claim_first, bool rejoin_first, bool late_host) {
    tick_all();
    const body_sync_id_t box = body_sync_id_make(5, 1), carrier = body_sync_id_make(39, 1);
    for (int i = 0; i < 3; i++) {
        b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_all();
    }
    if (late_host) {
        b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_no++;
        step(&host);
        step(&guest);
        step(&other);
        hold_back_host_state(5);
        state(&host, &other);
        state(&guest, &host);
        state(&other, &host);
    }
    if (rejoin_first) {
        body_sync_seat_left(guest.sync, BODY_SYNC_SEAT_HOST);
        body_sync_seat_joined(guest.sync, BODY_SYNC_SEAT_HOST);
    }
    if (claim_first) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    }
    grant(&other, box, BODY_SYNC_HOLD_UNTIL_RELEASE);
    b3Body_SetType(other.bodies[5], b3_kinematicBody);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(other.sync, box, carrier));
    for (int i = 0; i < 10; i++) { /* the guest's claim, if any, stays unheard */
        tick_no++;
        step(&host);
        step(&guest);
        step(&other);
        state(&other, &host);
        state(&host, &other);
        state(&host, &guest);
        records(&other, &host);
        records(&host, &other);
        if (!claim_first) {
            state(&guest, &host);
            records(&host, &guest);
        }
    }
    if (late_host) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, held_tick, held_packet, held_size));
    }
    if (claim_first) {
        records(&guest, &host);
        body_sync_claim_event_t c;
        while (body_sync_poll_claim(host.sync, &c)) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
        }
        records(&host, &guest);
    }
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, box));
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, box, &seen));
    TEST_ASSERT_EQUAL_UINT8(OTHER, seen.seat);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(carrier, seen.holder, "the guest lost the new owner's holder");
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(guest.bodies[5]), "the guest's copy lost the new owner's motion");
}

static void test_a_claim_waiting_takes_the_new_owners_groups_from_its_first_relay(void) { carried_by_the_other(true, false, false); }

/* A late state of the old owner is of an older ownership: it replaces nothing of the new one's. */
static void test_a_late_state_of_the_old_owner_keeps_the_new_owners_groups(void) { carried_by_the_other(false, false, true); }
static void test_a_late_state_of_the_old_owner_keeps_the_groups_a_claim_waiting_took(void) { carried_by_the_other(true, false, true); }

/* With no state of the body held, a claim waiting still keeps the groups of the first relay. */
static void test_a_claim_waiting_with_no_state_held_keeps_the_relays_groups(void) { carried_by_the_other(true, true, false); }

/* One tick of every side, the guest's reliable records to the host and the host's to the guest
   delivered only when asked: a claim unheard, an announcement late. */
static void tick_some(bool guest_records, bool host_records) {
    tick_no++;
    step(&host);
    step(&guest);
    step(&other);
    state(&host, &guest);
    state(&host, &other);
    state(&guest, &host);
    state(&other, &host);
    if (host_records) {
        records(&host, &guest);
    }
    records(&host, &other);
    if (guest_records) {
        records(&guest, &host);
    }
    records(&other, &host);
}

/* The other guest owns box 5 and drives it along x at 2 m/s. */
static void the_other_drives_the_box(void) {
    tick_all();
    grant(&other, body_sync_id_make(5, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    drives[drive_count++] = (drive_t){&other, 5, {2.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
}

/* The guest's copy of box 5 goes on with the other guest's, under its ownership. */
static void the_guest_follows_the_others_box(void) {
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, body_sync_id_make(5, 1), &seen));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(OTHER, seen.seat, "the guest lost the box's owner");
    TEST_ASSERT_TRUE_MESSAGE(apart(other.bodies[5], guest.bodies[5]) < 0.3f, "the guest's copy froze");
}

/* A claim of the other guest's box, cancelled before the host answers, leaves the owner's stream
   to the copy: the cancel moves no owner. */
static void test_a_cancelled_claim_keeps_the_owners_stream(void) {
    the_other_drives_the_box();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    tick_some(false, true);
    tick_some(false, true);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, box));
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    the_guest_follows_the_others_box();
}

/* The same claim timed out unanswered. */
static void test_a_timed_out_claim_keeps_the_owners_stream(void) {
    the_other_drives_the_box();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    for (uint32_t i = 0; i < (uint32_t)(SYNC_POLICY_CLAIM_ANSWER_MAX_S * 60.0f) + 20u; i++) {
        tick_some(false, true);
    }
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, box));
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    the_guest_follows_the_others_box();
}

/* The box moves to the other guest while the guest's clock of the host jumps: the relays the
   recovering clock refuses carry the new ownership, acked, and the announcement is late. The
   refused samples still bring it. */
static void test_samples_the_clock_refuses_still_bring_the_owner(void) {
    tick_all();
    grant(&other, body_sync_id_make(6, 1), BODY_SYNC_HOLD_UNTIL_RELEASE); /* the other's timeline runs */
    drives[drive_count++] = (drive_t){&other, 6, {1.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    guest_tick_offset = 200;
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(other.sync, box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&other, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    }
    records(&host, &other);
    drives[drive_count++] = (drive_t){&other, 5, {2.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 30; i++) {
        tick_some(true, false);
    }
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, box, &seen));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(OTHER, seen.seat, "the refused samples' ownership was lost");
    TEST_ASSERT_TRUE_MESSAGE(apart(other.bodies[5], guest.bodies[5]) < 0.3f, "the guest's copy froze");
}

/* States of the box that reach the guest before it binds the box are dropped, acked; bound
   under the scene's authority after, it takes the owner from the stamps that follow. */
static void test_a_body_bound_after_its_states_takes_the_owner_from_the_stamps(void) {
    tick_all();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(guest.sync, box));
    grant(&other, box, BODY_SYNC_HOLD_UNTIL_RELEASE);
    drives[drive_count++] = (drive_t){&other, 5, {2.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 5; i++) {
        tick_all();
    }
    body_sync_bind_t bind = {.body = guest.bodies[5], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(guest.sync, box, &bind));
    the_guest_follows_the_others_box();
}

/* HOST -> other guest -> HOST: a host state of the first ownership, late, is refused after the
   host took the box back, though on the same timeline as the host's newest. */
static void test_a_late_state_of_an_earlier_host_ownership_is_refused(void) {
    tick_all();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    for (int i = 0; i < 3; i++) {
        b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_all();
    }
    b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){1.0f, 0.0f, 0.0f});
    tick_no++;
    step(&host);
    step(&guest);
    step(&other);
    hold_back_host_state(5);
    state(&host, &other);
    state(&guest, &host);
    state(&other, &host);
    grant(&other, box, BODY_SYNC_HOLD_UNTIL_RELEASE);
    drives[drive_count++] = (drive_t){&other, 5, {2.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, box, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    records(&host, &other);
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    uint32_t count = 0;
    char why[96];
    TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, held_packet, held_size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
    body_sync_traffic_t t0, t1;
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, held_tick, held_packet, held_size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t1);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(t0.stale + count, t1.stale, "a late record of an earlier ownership was taken");
}

/* Delivers the held-back host packet's record of `slot`, alone, to the guest: it must be refused. */
static void the_held_record_is_refused(uint16_t slot) {
    static sync_codec_t codec;
    static sync_record_t got[BODY_SYNC_BODIES_MAX];
    static uint8_t one[256];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    uint32_t count = 0;
    char why[96];
    TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, held_packet, held_size, got, BODY_SYNC_BODIES_MAX, &count, why, sizeof(why)));
    sync_packet_writer_t w;
    sync_packet_begin(&w, one, sizeof(one));
    for (uint32_t k = 0; k < count; k++) {
        if (got[k].slot == slot) {
            TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &got[k]));
        }
    }
    uint32_t size = sync_packet_finish(&w);
    body_sync_traffic_t t0, t1;
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, held_tick, one, size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t1);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(t0.stale + 1u, t1.stale, "a late record of an earlier ownership was taken");
}

/* The guest has followed the other guest's box; the host's announcement of its own take reaches
   it before any host state of the box. A relay of the other's, its newest sample, late, is of
   the ownership before: refused. */
static void test_an_announced_ownership_orders_before_its_first_state(void) {
    the_other_drives_the_box();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    tick_until_held(5);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, box, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, box, &seen));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(BODY_SYNC_SEAT_HOST, seen.seat, "the announcement did not reach the guest");
    the_held_record_is_refused(5);
}

/* HOST -> other guest -> HOST, and the guest hears no state between: the announcement alone moves
   its ownership past the host's first, whose late state is refused. */
static void test_an_announcement_alone_moves_past_the_first_ownership(void) {
    tick_all();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    drives[drive_count++] = (drive_t){&host, 5, {1.0f, 0.0f, 0.0f}};
    tick_until_held(5);
    drive_count--;
    grant(&other, box, BODY_SYNC_HOLD_UNTIL_RELEASE);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, box, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    records(&host, &other);
    body_sync_authority_t seen;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, box, &seen));
    TEST_ASSERT_TRUE_MESSAGE(seen.number != 0, "the announcement did not reach the guest");
    the_held_record_is_refused(5);
}

/* HOST -> the guest -> HOST, the guest's own take and release: a host state from before its take,
   late past the whole ownership, is of the first ownership and refused. */
static void test_a_state_from_before_the_guests_own_take_is_refused_after_it(void) {
    tick_all();
    const body_sync_id_t box = body_sync_id_make(5, 1);
    drives[drive_count++] = (drive_t){&host, 5, {1.0f, 0.0f, 0.0f}};
    tick_until_held(5);
    drive_count--;
    grant(&guest, box, BODY_SYNC_HOLD_UNTIL_RELEASE);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, box));
    for (int i = 0; i < 5; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, box));
    records(&guest, &host);
    records(&host, &guest);
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, box));
    the_held_record_is_refused(5);
}

/* One record of the other guest's box at a tick far ahead of its clock, under the right number:
   its pose is refused, and the host goes on taking the owner's ordinary ticks after it. */
static void test_a_refused_future_tick_leaves_the_hosts_order(void) {
    the_other_drives_the_box();
    uint32_t size = 0;
    for (int i = 0; i < 60 && size == 0; i++) {
        tick_no++;
        step(&host);
        step(&guest);
        step(&other);
        TEST_ASSERT_TRUE(body_sync_write_state(other.sync, BODY_SYNC_SEAT_HOST, packet, 1200, &size));
        if (!carries(packet, size, 5)) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(host.sync, OTHER, tick_no, packet, size));
            uint32_t m = other.numbers[BODY_SYNC_SEAT_HOST]++;
            body_sync_state_sent(other.sync, BODY_SYNC_SEAT_HOST, m);
            body_sync_resolve(other.sync, BODY_SYNC_SEAT_HOST, m, true);
            size = 0;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(size != 0, "the other guest never sent the box");
    body_sync_traffic_t t0, t1;
    body_sync_traffic(host.sync, OTHER, &t0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(host.sync, OTHER, tick_no + 5000u, packet, size));
    body_sync_traffic(host.sync, OTHER, &t1);
    TEST_ASSERT_TRUE_MESSAGE(t1.rejected > t0.rejected, "the far tick was not refused");
    uint32_t n = other.numbers[BODY_SYNC_SEAT_HOST]++;
    body_sync_state_sent(other.sync, BODY_SYNC_SEAT_HOST, n);
    body_sync_resolve(other.sync, BODY_SYNC_SEAT_HOST, n, true);
    drives[drive_count - 1].v = (b3Vec3){-2.0f, 0.0f, 0.0f}; /* a coasting copy would go on the other way */
    body_sync_traffic(host.sync, OTHER, &t0);
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    body_sync_traffic(host.sync, OTHER, &t1);
    TEST_ASSERT_TRUE_MESSAGE(t1.stale - t0.stale < 10u, "the owner's ticks after the far one read as stale");
    TEST_ASSERT_TRUE_MESSAGE(apart(other.bodies[5], host.bodies[5]) < 0.3f, "the host's copy froze behind the far tick");
}

/* The host's flags of a box change in the first packet after the guest's clock of the host
   jumps: refused, its groups are known at the host all the same and never sent again. The copy
   plays them once the clock recovers. */
static void test_groups_of_a_refused_sample_play_after_the_clock_recovers(void) {
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, box, 3));
    drives[drive_count++] = (drive_t){&host, 5, {1.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 20; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8(3, body_sync_flags(guest.sync, box));
    guest_tick_offset = 200;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, box, 5));
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(5, body_sync_flags(guest.sync, box), "the copy plays the flags from before the refused sample");
}

/* While the guest's claim of the host's box waits, a host state with new flags arrives, then an
   older one late. Refused, the copy plays them: the new flags show only once its playback
   reaches their sample, not with the older sample's pose. */
static void test_a_late_older_sample_shows_no_newer_groups_before_their_tick(void) {
    for (int i = 0; i < 20; i++) {
        tick_all();
    }
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL_UINT8(0, body_sync_flags(guest.sync, box));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, box, BODY_SYNC_HOLD_UNTIL_RELEASE));
    const b3Vec3 at = b3Body_GetPosition(host.bodies[5]);
    forge_flags = 5;
    uint32_t size = forge(5, at.x + 3.0f, 0, 0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 3, packet, size));
    forge_flags = 3;
    size = forge(5, at.x, 0, 0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 1, packet, size));
    forge_flags = 0;
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, box));
    bool shown = false;
    for (int i = 0; i < 30 && !shown; i++) {
        tick_no++;
        step(&guest);
        shown = body_sync_flags(guest.sync, box) == 5;
        if (shown) {
            TEST_ASSERT_TRUE_MESSAGE(b3Body_GetPosition(guest.bodies[5]).x > at.x + 2.5f, "the new flags showed with the older sample's pose");
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(shown, "the new flags never showed");
}

/* A sleeping box's flags change while the guest's clock of the host jumps: the one packet that
   carries them is refused and acknowledged, and the box sends no pose after. The copy plays the
   new flags all the same. */
static void test_groups_of_a_sleeping_body_play_though_their_sample_was_refused(void) {
    const body_sync_id_t box = body_sync_id_make(5, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, box, 3));
    for (int i = 0; i < 240; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE(b3Body_IsAwake(host.bodies[5]));
    TEST_ASSERT_EQUAL_UINT8(3, body_sync_flags(guest.sync, box));
    guest_tick_offset = 200;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, box, 5));
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE(b3Body_IsAwake(host.bodies[5]));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(5, body_sync_flags(guest.sync, box), "the sleeping copy kept the flags from before the refused sample");
}

/* A tick far ahead of the clock is dropped and counted, and moves no copy; records the seam does
   not take (here for a body of another generation) do not feed the clock. */
static void test_only_honest_taken_records_move_a_timeline(void) {
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    const body_sync_id_t watched = body_sync_id_make(6, 1);
    double before = 0.0, after = 0.0;
    TEST_ASSERT_TRUE(body_sync_playback(guest.sync, watched, &before));
    body_sync_traffic_t t0, t1;
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t0);
    uint32_t size = forge(5, 3.0f, 0, 0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 5000u, packet, size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t1);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(t0.rejected + 1u, t1.rejected, "a forged far tick was not counted");
    tick_no++;
    body_sync_apply(guest.sync, tick_no);
    TEST_ASSERT_TRUE(body_sync_playback(guest.sync, watched, &after));
    TEST_ASSERT_TRUE_MESSAGE(after - before < 3.0, "a forged far tick moved the timeline");
    tick_all();
    const uint32_t real_newest = tick_no;
    forge_generation = 2; /* stale: dropped and counted, never taken */
    for (int i = 0; i < 20; i++) {
        tick_no++;
        body_sync_apply(guest.sync, tick_no);
        size = forge(0, 1.0f, 0, 0);
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, packet, size));
    }
    forge_generation = 1;
    TEST_ASSERT_TRUE(body_sync_playback(guest.sync, watched, &after));
    TEST_ASSERT_TRUE_MESSAGE(after <= (double)real_newest, "records the seam dropped moved its clock");
}

/* A claimant refused is a copy again: its drawn pose goes on from where it was, the render
   offset taking the move back to the owner's pose. */
static void test_a_copy_again_keeps_its_drawn_pose(void) {
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(4, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    tick_no++;
    step(&guest);
    b3Vec3 at = b3Body_GetPosition(guest.bodies[4]);
    b3Body_SetTransform(guest.bodies[4], (b3Vec3){at.x + 0.4f, at.y, at.z}, b3Quat_identity);
    tick_no++;
    step(&guest);
    float offset[3], turn[4];
    b3Vec3 p = b3Body_GetPosition(guest.bodies[4]);
    body_sync_render_offset(guest.sync, id, offset, turn);
    float drawn_before = p.x + offset[0];
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    tick_all();
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, id));
    p = b3Body_GetPosition(guest.bodies[4]);
    body_sync_render_offset(guest.sync, id, offset, turn);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(p.x + offset[0] - drawn_before) < 0.05f, "the drawn pose jumped back to the owner's");
    TEST_ASSERT_TRUE(fabsf(p.x - at.x) < 0.01f); /* physics is the owner's */
}

/* The handover records carry the data bytes, as they carry flags: a grant right after the host
   set them, and a release right after the guest did, need no state packet. */
static void test_the_data_rides_in_the_handover(void) {
    tick_all();
    const body_sync_id_t id = body_sync_id_make(7, 1);
    const uint8_t mine[3] = {4, 5, 6}, theirs[2] = {9, 1};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_data(host.sync, id, mine, 3));
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_no++;
    body_sync_apply(guest.sync, tick_no);
    uint8_t got[BODY_SYNC_DATA_MAX];
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(3, body_sync_data(guest.sync, id, got, sizeof(got)), "the grant lost the data");
    TEST_ASSERT_EQUAL_MEMORY(mine, got, 3);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_data(guest.sync, id, theirs, 2));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, id));
    records(&guest, &host);
    tick_no++;
    body_sync_apply(host.sync, tick_no);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(2, body_sync_data(host.sync, id, got, sizeof(got)), "the release lost the data");
    TEST_ASSERT_EQUAL_MEMORY(theirs, got, 2);
}

/* Flags and data on a copy read as of its playback time, not as of the newest packet. */
static void test_a_copy_reads_its_groups_at_playback_time(void) {
    tick_all();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(8, 1);
    const uint8_t bytes[1] = {42};
    body_sync_set_flags(host.sync, id, 5);
    body_sync_set_data(host.sync, id, bytes, 1);
    tick_all(); /* received after the guest's apply: not yet played */
    uint8_t got[BODY_SYNC_DATA_MAX];
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, body_sync_flags(guest.sync, id), "flags read as of the newest packet");
    TEST_ASSERT_EQUAL_UINT32(0, body_sync_data(guest.sync, id, got, sizeof(got)));
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL_UINT8(5, body_sync_flags(guest.sync, id));
    TEST_ASSERT_EQUAL_UINT32(1, body_sync_data(guest.sync, id, got, sizeof(got)));
}

/* A dynamic hold follows its owner: kinematic when the owner made it so, its locks as the owner
   set them (a character cannot tip over on the host). */
static void test_a_dynamic_hold_follows_its_owners_motion(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetMotionLocks(guest.bodies[0], (b3MotionLocks){.angularX = true, .angularZ = true});
    for (int i = 0; i < 4; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_all();
    }
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(host.bodies[0]));
    b3MotionLocks l = b3Body_GetMotionLocks(host.bodies[0]);
    TEST_ASSERT_TRUE_MESSAGE(l.angularX && l.angularZ && !l.angularY && !l.linearX, "the dynamic hold dropped its owner's locks");
    b3Body_SetType(guest.bodies[0], b3_kinematicBody);
    for (int i = 0; i < 3; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(host.bodies[0]), "a kinematic owner's body was held dynamic");
}

/* Past the offset's reach a dynamic copy is placed, keeping its owner's velocity; a body that is
   a copy again with nothing played yet stops where it is. With max_speed this high the speed
   cap would let the correction drive it, so the 2 m rule is what places it. */
static void test_a_far_dynamic_copy_is_placed_moving(void) {
    tearDown();
    max_speed = 400.0f;
    setUp();
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 4; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){2.0f, 0.0f, 0.0f});
        tick_all();
    }
    b3Vec3 at = b3Body_GetPosition(guest.bodies[0]);
    /* across, clear of the host's own bodies: a placement into one of them would wait */
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){at.x, at.y, at.z - 3.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){2.0f, 0.0f, 0.0f});
    bool placed = false;
    for (int i = 0; i < 6 && !placed; i++) { /* a slow body's snapshots come every other tick */
        tick_all();
        placed = apart(host.bodies[0], guest.bodies[0]) < 0.15f;
    }
    max_speed = 100.0f;
    TEST_ASSERT_TRUE_MESSAGE(placed, "a dynamic copy 3 m off was corrected, not placed");
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetLinearVelocity(host.bodies[0]).x > 1.5f, "a placed dynamic copy was stopped");
}

/* A copy with nothing ever received (the host has no such body) is held still, whatever
   velocity it was left with. */
static void test_a_copy_with_nothing_known_stays(void) {
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_dynamicBody;
    d.gravityScale = 0.0f;
    d.position = (b3Vec3){-5.0f, 3.0f, -5.0f};
    b3BodyId extra = b3CreateBody(guest.world, &d);
    b3ShapeDef sd = b3DefaultShapeDef();
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    b3CreateHullShape(extra, &sd, &cube.base);
    body_sync_bind_t bind = {.body = extra, .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(guest.sync, body_sync_id_make(60, 1), &bind));
    b3Body_SetLinearVelocity(extra, (b3Vec3){3.0f, 0.0f, 0.0f});
    for (int i = 0; i < 3; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(extra).x + 5.0f) < 0.06f, "a copy with nothing to play coasted");
}

static void layer_with(float kg) {
    tearDown();
    light_mass = kg;
    setUp();
    light_mass = 0.0f;
}

static void layer_on(void) { layer_with(100.0f); /* the suite's cubes weigh 64 kg */ }

/* One guest tick with the guest's own body 1 driven along a velocity before its step. */
static void tick_driving(b3Vec3 v, int *asleep_after_apply) {
    tick_no++;
    step(&host);
    body_sync_apply(guest.sync, tick_no);
    *asleep_after_apply += b3Body_IsAwake(guest.bodies[1]) ? 0 : 1;
    b3Body_SetLinearVelocity(guest.bodies[1], v);
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    body_sync_collect(guest.sync, tick_no);
    step(&other);
    state(&host, &guest);
    state(&guest, &host);
    records(&guest, &host);
    records(&host, &guest);
}

/* Which copies the layer holds soft: on a guest, light ones of the host's with no holder, not
   heavy, not characters; never on the host; none with the knob at 0. */
static void test_the_layer_holds_only_free_light_copies_on_a_guest(void) {
    tick_all();
    tick_all();
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(5, 1)), "the layer is on with the knob at 0");
    layer_on();
    tick_all();
    tick_all();
    TEST_ASSERT_TRUE(body_sync_is_predicted(guest.sync, body_sync_id_make(5, 1)));
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(guest.bodies[5]));
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(BODIES - 2, 1)), "a heavy copy was held soft");
    TEST_ASSERT_FALSE(body_sync_is_predicted(guest.sync, body_sync_id_make(BODIES - 1, 1)));
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    tick_all();
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(host.sync, ID0), "the host held a copy soft");
    TEST_ASSERT_TRUE(body_sync_is_predicted(other.sync, body_sync_id_make(5, 1)));
    body_sync_set_holder(host.sync, body_sync_id_make(6, 1), body_sync_id_make(BODIES - 1, 1));
    for (int i = 0; i < 3; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(6, 1)), "a held copy was held soft");
}

/* Before its owner's first state a copy is what it was bound as: a kinematic base stays kinematic,
   never dropped dynamic under the layer to fall until a state comes. */
static void test_a_copy_before_its_first_state_keeps_its_bound_base(void) {
    layer_on();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(5, 2); /* a generation the host never sends */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(guest.sync, body_sync_id_make(5, 1)));
    b3Body_SetType(guest.bodies[5], b3_kinematicBody);
    body_sync_bind_t bind = {.body = guest.bodies[5], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(guest.sync, id, &bind));
    for (int i = 0; i < 6; i++) {
        tick_all();
        TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(guest.bodies[5]), "a kinematic copy went dynamic before its first state");
        TEST_ASSERT_FALSE(body_sync_is_predicted(guest.sync, id));
    }
}

/* Light is the body's dynamic mass: a body bound held turns kinematic, which Box3D gives none,
   and a heavy one read after that would be held soft as a light copy. */
static void test_a_heavy_body_bound_held_is_not_light(void) {
    layer_with(20.0f); /* the suite's cubes weigh 64 kg */
    tick_all();
    const body_sync_id_t id = body_sync_id_make(5, 2);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(guest.sync, body_sync_id_make(5, 1)));
    body_sync_bind_t bind = {.body = guest.bodies[5], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = GUEST,
                             .hold = BODY_SYNC_HOLD_UNTIL_RELEASE, .holder = body_sync_id_make(BODIES - 1, 1)};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(guest.sync, id, &bind));
    TEST_ASSERT_EQUAL(b3_kinematicBody, b3Body_GetType(guest.bodies[5]));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, id));
    for (int i = 0; i < 3; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, id), "a 64 kg body bound held was taken for light");
}

/* A state whose body names itself its holder is refused whole and counted; a holder this side has
   not bound is an ordering effect, read as none and counted stale. */
static void test_a_received_holder_is_checked(void) {
    for (int i = 0; i < 90; i++) {
        tick_all(); /* quiet: the host sends nothing more of the cubes */
    }
    static sync_codec_t codec;
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    body_sync_traffic_t before, after;
    for (int round = 0; round < 2; round++) {
        sync_record_t r;
        memset(&r, 0, sizeof(r));
        r.slot = 3;
        r.generation_low = 1;
        r.position[0] = 3.0f;
        r.position[1] = 0.2f;
        r.rotation[3] = 1.0f;
        r.rare.groups = SYNC_RARE_HOLDER;
        r.rare.holder_slot = round == 0 ? 3 : 37; /* itself; then a slot bound under another generation */
        r.rare.holder_generation_low = round == 0 ? 1 : 3;
        TEST_ASSERT_TRUE(sync_codec_limit(&codec, &r));
        sync_packet_writer_t w;
        sync_packet_begin(&w, packet, sizeof(packet));
        TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &r));
        uint32_t size = sync_packet_finish(&w);
        TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &before));
        body_sync_result_t got = body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, packet, size);
        TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &after));
        if (round == 0) {
            TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_FORMAT, got, "a body holding itself was taken");
            TEST_ASSERT_EQUAL_UINT32(before.refused + 1u, after.refused);
        } else {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, got);
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(before.stale + 1u, after.stale, "a holder read as none went uncounted");
            body_sync_authority_t a;
            TEST_ASSERT_TRUE(body_sync_authority(guest.sync, body_sync_id_make(3, 1), &a));
            TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, a.holder);
        }
    }
    /* The refused holder was counted with the state that named it; a later state of the body that
       names no holder does not count it again. */
    sync_record_t r;
    memset(&r, 0, sizeof(r));
    r.slot = 3;
    r.generation_low = 1;
    r.position[0] = 3.1f;
    r.position[1] = 0.2f;
    r.rotation[3] = 1.0f;
    TEST_ASSERT_TRUE(sync_codec_limit(&codec, &r));
    sync_packet_writer_t w;
    sync_packet_begin(&w, packet, sizeof(packet));
    TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &r));
    uint32_t size = sync_packet_finish(&w);
    TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &before));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 5u, packet, size));
    TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &after));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(before.stale, after.stale, "a refused holder was counted again by a state that did not name it");
}

/* A refused holder is counted with the record whose holder group the receiver merged: an older
   state that reaches the copy after the claim ended merged none, and counts nothing. */
static void test_a_reordered_older_state_does_not_count_a_refused_holder_again(void) {
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
    static sync_codec_t codec;
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &LIMITS));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    body_sync_traffic_t before, after;
    /* The third state repeats the first one's sample: its holder group is not merged again. */
    const uint32_t ahead[3] = {tick_no + 6u, tick_no + 3u, tick_no + 6u};
    for (int round = 0; round < 3; round++) {
        sync_record_t r;
        memset(&r, 0, sizeof(r));
        r.slot = 0;
        r.generation_low = 1;
        r.position[0] = 3.0f;
        r.position[1] = 0.2f;
        r.rotation[3] = 1.0f;
        r.rare.groups = SYNC_RARE_HOLDER;
        r.rare.holder_slot = 37; /* a slot bound under another generation */
        r.rare.holder_generation_low = 3;
        TEST_ASSERT_TRUE(sync_codec_limit(&codec, &r));
        sync_packet_writer_t w;
        sync_packet_begin(&w, packet, sizeof(packet));
        TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &r));
        uint32_t size = sync_packet_finish(&w);
        TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &before));
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, ahead[round], packet, size));
        TEST_ASSERT_TRUE(body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &after));
        if (round == 0) {
            TEST_ASSERT_TRUE_MESSAGE(after.stale > before.stale, "the refused holder of a claimed body went uncounted");
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
        } else {
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(before.stale, after.stale, "a state counted the holder it did not merge");
        }
    }
}

/* What the host relays of a guest's body carries its motion as the guest sent it: an honest relay
   never hands the other guests a base type that nobody set. */
static void test_a_relay_carries_the_owners_base(void) {
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_base_motion(host.sync, ID0, true));
    tick_all();
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    drives[drive_count++] = (drive_t){&guest, 0, {1.0f, 0.0f, 0.0f}};
    for (int i = 0; i < 40; i++) {
        tick_all();
        body_sync_authority_t a;
        TEST_ASSERT_TRUE(body_sync_authority(other.sync, ID0, &a));
        TEST_ASSERT_TRUE_MESSAGE(a.base_kinematic, "the relay lost the owner's base");
        TEST_ASSERT_TRUE(body_sync_authority(host.sync, ID0, &a));
        TEST_ASSERT_TRUE(a.base_kinematic);
    }
}

/* A soft copy answers this guest's own body in the same step; the host has not moved it yet. */
static void test_a_soft_copy_answers_the_guests_own_body_at_once(void) {
    layer_on();
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    tick_all();
    b3Vec3 target = b3Body_GetPosition(guest.bodies[1]); /* one metre along x */
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){target.x - 0.45f, 0.2f, target.z}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){6.0f, 0.0f, 0.0f});
    float moved = 0.0f;
    for (int i = 0; i < 6 && moved < 0.01f; i++) {
        tick_no++;
        step(&guest);
        moved = b3Body_GetPosition(guest.bodies[1]).x - target.x;
    }
    TEST_ASSERT_TRUE_MESSAGE(moved >= 0.01f, "a soft copy stood like a wall");
    TEST_ASSERT_TRUE(fabsf(b3Body_GetPosition(host.bodies[1]).x - target.x) < 1e-4f);
}

/* At rest the layer agrees exactly and never jitters: 600 ticks of a sleeping world, every guest
   copy asleep and still, on the host's pose. */
static void test_the_layer_at_rest_is_exact_and_still(void) {
    layer_on();
    for (int i = 0; i < 300; i++) {
        tick_all();
    }
    b3Vec3 before[BODIES];
    for (uint32_t i = 0; i < BODIES - 1; i++) {
        before[i] = b3Body_GetPosition(guest.bodies[i]);
    }
    for (int i = 0; i < 600; i++) {
        tick_all();
    }
    for (uint32_t i = 0; i < BODIES - 1; i++) {
        b3Vec3 now = b3Body_GetPosition(guest.bodies[i]);
        TEST_ASSERT_FALSE_MESSAGE(b3Body_IsAwake(guest.bodies[i]), "a copy at rest was woken");
        TEST_ASSERT_TRUE_MESSAGE(now.x == before[i].x && now.y == before[i].y && now.z == before[i].z, "a copy at rest moved");
        TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[i], guest.bodies[i]) <= 0.5f * SYNC_SIM_POSITION_STEP * 1.8f, "a copy at rest is off the host's pose");
    }
}

/* The host moving a body wakes its soft copy and pulls it there. */
static void test_a_host_move_pulls_the_soft_copy(void) {
    layer_on();
    for (int i = 0; i < 120; i++) {
        tick_all();
    }
    b3Vec3 at = b3Body_GetPosition(host.bodies[5]);
    b3Body_SetTransform(host.bodies[5], (b3Vec3){at.x + 0.3f, at.y, at.z}, b3Quat_identity);
    b3Body_SetAwake(host.bodies[5], true); /* a set transform alone leaves it asleep, unsent */
    for (int i = 0; i < 120; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[5], guest.bodies[5]) < SYNC_SOFT_DEAD_M, "a soft copy did not follow its owner");
}

/* The pull's own lag of correction, apart from any difference of two simulations: one box slides at
   0.5 m/s on a frictionless floor in every world (Box3D steps worlds bit-identically, so the
   copy's simulation is its owner's and friction takes nothing from the pull), and the guest's soft
   copy, knocked 2 cm across its path outside the seam, is steered back by the pull alone. Derived
   from sync_soft.h: unclamped (2 cm / PULL_S is under PULL_SPEED), the copy's velocity relative to
   its owner u and its error e obey u' = u + BLEND (e / PULL_S - u), e' = e - u' dt from e = 2 cm,
   u = 0, pulled past DEAD_M: at BLEND 0.3, PULL_S 0.25 s and dt 1/60 s the error is under the dead
   zone (1 cm) 12 steps after the knock. The pull aims at the decoded pose, within half a grid step
   (1 mm) of the owner's across the path, which moves the start and the end by 1 mm each: 14. */
static void test_a_knocked_soft_copy_is_pulled_back_within_the_pulls_lag(void) {
    const uint32_t box = 5;
    layer_on();
    side_t *sides[] = {&host, &guest, &other};
    for (int k = 0; k < 3; k++) {
        b3ShapeId shape;
        b3Body_GetShapes(sides[k]->bodies[box], &shape, 1);
        b3Shape_SetFriction(shape, 0.0f);
    }
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    b3Body_SetLinearVelocity(host.bodies[box], (b3Vec3){0.5f, 0.0f, 0.0f});
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(box, 1)) && !body_sync_is_pull_paused(guest.sync, body_sync_id_make(box, 1)),
                             "the copy of the sliding box is not pulled: the case is not met");
    const float owner_z = b3Body_GetPosition(host.bodies[box]).z, knock = 0.02f;
    b3Vec3 p = b3Body_GetPosition(guest.bodies[box]);
    b3Body_SetTransform(guest.bodies[box], (b3Vec3){p.x, p.y, p.z + knock}, b3Body_GetRotation(guest.bodies[box]));
    int back = -1;
    for (int i = 1; i <= 60 && back < 0; i++) {
        tick_all();
        TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(host.bodies[box]).z - owner_z) < 1e-5f, "the owner left its line: the case is not met");
        back = fabsf(b3Body_GetPosition(guest.bodies[box]).z - owner_z) < 0.01f ? i : -1; /* the dead zone */
    }
    char what[64];
    snprintf(what, sizeof(what), "the knocked copy came back in %d ticks", back);
    TEST_ASSERT_TRUE_MESSAGE(back > 0 && back <= 14, what);
}

/* A grab and a release of a soft copy keep its pose: it was dynamic and simulated here already. */
static void test_a_soft_copy_taken_and_released_does_not_jump(void) {
    layer_on();
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    const body_sync_id_t id = body_sync_id_make(7, 1);
    b3Body_SetLinearVelocity(guest.bodies[7], (b3Vec3){0.5f, 0.0f, 0.0f}); /* this side's own prediction moved it */
    tick_no++;
    step(&guest);
    b3Vec3 before = b3Body_GetPosition(guest.bodies[7]);
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_no++;
    body_sync_apply(guest.sync, tick_no);
    b3Vec3 now = b3Body_GetPosition(guest.bodies[7]);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(now.x - before.x) < 1e-5f, "the take placed a soft copy");
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    body_sync_collect(guest.sync, tick_no);
    before = b3Body_GetPosition(guest.bodies[7]);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, id));
    tick_no++;
    body_sync_apply(guest.sync, tick_no);
    now = b3Body_GetPosition(guest.bodies[7]);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(now.x - before.x) < 1e-5f, "the release placed it");
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(guest.bodies[7]));
}

/* A soft copy whose owner takes flight turns driven by a placement: a kinematic sweep from where
   this side's prediction left it would bat the soft copies on its way. */
static void test_a_copy_taking_flight_is_placed_not_swept(void) {
    layer_on();
    for (int i = 0; i < 120; i++) {
        tick_all();
    }
    b3Vec3 at = b3Body_GetPosition(guest.bodies[5]);
    b3Body_SetTransform(guest.bodies[5], (b3Vec3){at.x, at.y, at.z + 0.8f}, b3Quat_identity); /* this side's prediction */
    b3Body_SetAwake(host.bodies[5], true);
    b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){0.0f, 0.0f, -8.0f}); /* away from its neighbours along x */
    bool driven = false;
    for (int i = 0; i < 60; i++) {
        tick_all();
        if (b3Body_GetType(guest.bodies[5]) == b3_kinematicBody) {
            driven = true;
            b3Vec3 v = b3Body_GetLinearVelocity(guest.bodies[5]);
            TEST_ASSERT_TRUE_MESSAGE(sqrtf(v.x * v.x + v.y * v.y + v.z * v.z) < 12.0f, "the copy swept to its owner's path");
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(driven, "a flying owner's copy stayed soft");
}

/* Makes the host's body `slot` collide with nothing, unpulled, at `spot`: it stays where a guest's
   own body stands on her side, and the host's world never parts the two. */
static void host_body_through(uint32_t slot, b3Vec3 spot) {
    b3ShapeId shape;
    b3Body_GetShapes(host.bodies[slot], &shape, 1);
    b3Filter none = b3Shape_GetFilter(shape);
    none.maskBits = 0;
    b3Shape_SetFilter(shape, none, false);
    b3Body_SetGravityScale(host.bodies[slot], 0.0f);
    b3Body_SetTransform(host.bodies[slot], spot, b3Quat_identity);
    b3Body_SetAwake(host.bodies[slot], true);
}

/* A copy whose owner's pose lies inside the guest's own body: how close it came to her body in
   the first `early` ticks, and the first tick it stood within 0.1 m of its owner's pose, where only
   a placement puts it while her body is there (-1 never). */
typedef struct inside_run {
    float early_nearest;
    int placed_at;
} inside_run_t;

static inside_run_t watch_copy(uint32_t slot, b3Vec3 spot, int early, int ticks) {
    inside_run_t r = {INFINITY, -1};
    for (int i = 0; i < ticks; i++) {
        tick_all();
        float d = apart(guest.bodies[slot], guest.bodies[0]);
        if (i < early) {
            r.early_nearest = d < r.early_nearest ? d : r.early_nearest;
        }
        if (r.placed_at < 0 && apart_from(guest.bodies[slot], spot) < 0.1f) {
            r.placed_at = i;
        }
    }
    return r;
}

/* The layer's snap: the host's body rests where her body stands on her side, and her soft copy of
   it lies 2 m off, past the snap. */
static inside_run_t snap_onto_her(bool planted) {
    layer_on();
    if (planted) {
        body_sync_plant_place_in_agent(guest.sync);
    }
    const b3Vec3 spot = {5.0f, 0.2f, -2.0f};
    host_body_through(5, spot);
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    b3Body_SetTransform(guest.bodies[0], spot, b3Quat_identity);
    b3Body_SetAwake(guest.bodies[0], true);
    b3Body_SetTransform(guest.bodies[5], (b3Vec3){spot.x, spot.y, spot.z + 2.0f}, b3Quat_identity); /* this side's prediction */
    b3Body_SetAwake(guest.bodies[5], true);
    return watch_copy(5, spot, (int)SYNC_SOFT_PAUSE_MAX_TICKS - 5, 3 * (int)SYNC_SOFT_PAUSE_MAX_TICKS + 30);
}

/* No placement puts a copy inside a body this side simulates (README "Playback", No placement
   inside this side's bodies): the copy stays beside it, two cubes of 0.4 m touching at most, for
   the longest pause. One that stays there longer is where its owner holds the body: the wait
   begins at the snap's first tick and counts on, so the copy is placed within it and a tick of
   the harness's. Planted to place at once, the copy lands inside her body. */
static void test_a_copy_is_never_placed_inside_this_sides_body(void) {
    inside_run_t clean = snap_onto_her(false);
    TEST_ASSERT_TRUE_MESSAGE(clean.early_nearest >= 0.4f - B3_LINEAR_SLOP, "a copy was placed inside this side's body");
    TEST_ASSERT_TRUE_MESSAGE(clean.placed_at >= 0 && clean.placed_at <= (int)SYNC_SOFT_PAUSE_MAX_TICKS + 3,
                             "a copy waited past its bound on a pose inside this side's body");
    TEST_ASSERT_TRUE_MESSAGE(snap_onto_her(true).early_nearest < 0.2f, "the check passed a copy planted to be placed inside");
}

/* A driven copy (heavy, kinematic on a guest) whose owner moved past what max_speed reaches in a
   step: its placement lands where the guest's own body stands. */
static inside_run_t heavy_onto_her(bool planted) {
    tearDown();
    setUp();
    if (planted) {
        body_sync_plant_place_in_agent(guest.sync);
    }
    const b3Vec3 spot = {5.0f, 0.2f, -2.0f};
    tick_all();
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    b3Body_SetTransform(guest.bodies[0], spot, b3Quat_identity);
    b3Body_SetAwake(guest.bodies[0], true);
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    host_body_through(BODIES - 2, spot);
    return watch_copy(BODIES - 2, spot, (int)SYNC_SOFT_PAUSE_MAX_TICKS - 5, (int)SYNC_SOFT_PAUSE_MAX_TICKS + 30);
}

/* The rule covers every placement, a driven copy's past max_speed among them: it waits beside her
   body for the longest pause, then is placed (its owner holds the body there), counted from the
   host's move, which reaches her playback within 5 ticks here (a packet a tick, played a tick
   behind). Planted to place at once, the heavy copy lands inside her body. */
static void test_a_driven_copy_waits_beside_this_sides_body(void) {
    inside_run_t clean = heavy_onto_her(false);
    TEST_ASSERT_TRUE_MESSAGE(clean.early_nearest >= 0.4f - B3_LINEAR_SLOP, "a driven copy was placed inside this side's body");
    TEST_ASSERT_TRUE_MESSAGE(clean.placed_at >= 0 && clean.placed_at <= (int)SYNC_SOFT_PAUSE_MAX_TICKS + 5, "a driven copy waited past its bound");
    TEST_ASSERT_TRUE_MESSAGE(heavy_onto_her(true).early_nearest < 0.2f, "the check passed a driven copy planted to be placed inside");
}

/* The layer never puts a body to sleep: this guest's own body sliding along a copy at rest is
   awake after every apply (forcing a copy asleep sleeps its whole island). */
static void test_a_local_body_sliding_on_a_resting_copy_stays_awake(void) {
    layer_on();
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
    grant(&guest, body_sync_id_make(1, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[1], (b3Vec3){0.401f, 0.2f, -0.3f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[1], (b3Vec3){0.0f, 0.0f, 0.15f}); /* sliding from the first tick */
    int asleep = 0;
    for (int i = 0; i < 60; i++) {
        tick_driving((b3Vec3){0.0f, 0.0f, 0.15f}, &asleep);
    }
    /* The first apply after the take finds it as the take left it, layer or not. */
    TEST_ASSERT_TRUE_MESSAGE(asleep <= 1, "the layer put this side's own sliding body to sleep");
}

/* A push from standstill: this side's body, stopped against a copy in the rest hold, pushes it
   from the next step on, at a walk and slower, as far as it pushes a body of its own; the host's
   body follows. */
static float push_for_two_seconds(float speed, bool own_both) {
    layer_on();
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
    grant(&guest, body_sync_id_make(1, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    if (own_both) {
        grant(&guest, body_sync_id_make(0, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    }
    tick_all();
    b3Body_SetTransform(guest.bodies[1], (b3Vec3){0.401f, 0.2f, 0.0f}, b3Quat_identity);
    int asleep = 0;
    float jump = 0.0f, prev = 0.0f;
    for (int i = 0; i < 120; i++) {
        tick_driving((b3Vec3){-speed, 0.0f, 0.0f}, &asleep);
        float offset[3], turn[4];
        float now = body_sync_render_offset(guest.sync, body_sync_id_make(0, 1), offset, turn) ? sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]) : 0.0f;
        jump = now - prev > jump ? now - prev : jump;
        prev = now;
    }
    /* Pressed for two seconds, past the pause's chain: the stall waits, nothing places it. */
    TEST_ASSERT_TRUE_MESSAGE(jump < 0.002f, "a pressed copy was placed");
    return -b3Body_GetPosition(guest.bodies[0]).x;
}

static void push_from_standstill(float speed) {
    float own = push_for_two_seconds(speed, true);
    TEST_ASSERT_TRUE(own > 0.01f);
    float copy = push_for_two_seconds(speed, false);
    TEST_ASSERT_TRUE_MESSAGE(copy > 0.7f * own, "a copy in the rest hold stood against a push from standstill");
    TEST_ASSERT_TRUE_MESSAGE(-b3Body_GetPosition(host.bodies[0]).x > 0.5f * own, "the host's body never followed");
}

static void test_a_push_from_standstill_at_a_walk(void) { push_from_standstill(0.5f); }
static void test_a_push_from_standstill_slower_than_a_lean_mark(void) { push_from_standstill(0.2f); }

/* A copy its owner holds until settled (a throw in flight) or moves kinematically is never soft. */
static void test_no_soft_hold_for_a_settling_or_kinematic_owner(void) {
    layer_on();
    tick_all();
    grant(&other, body_sync_id_make(4, 1), BODY_SYNC_HOLD_UNTIL_SETTLED);
    b3Body_SetLinearVelocity(other.bodies[4], (b3Vec3){0.5f, 3.0f, 0.0f});
    for (int i = 0; i < 4; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(4, 1)), "a body held until settled was soft");
    b3Body_SetType(host.bodies[6], b3_kinematicBody);
    b3Body_SetLinearVelocity(host.bodies[6], (b3Vec3){0.3f, 0.0f, 0.0f});
    for (int i = 0; i < 4; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(6, 1)), "a kinematic owner's copy was soft");
}

/* A character standing still against a copy does not keep it from its owner: moved 3 cm on the
   host, the copy is within 1 cm 40 ticks later. */
static void test_a_leaning_character_does_not_hold_a_copy_off(void) {
    layer_on();
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    grant(&guest, body_sync_id_make(1, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[1], (b3Vec3){0.401f, 0.2f, 0.0f}, b3Quat_identity); /* standing at body 0 */
    b3Vec3 at = b3Body_GetPosition(host.bodies[0]);
    b3Body_SetTransform(host.bodies[0], (b3Vec3){at.x - 0.03f, at.y, at.z}, b3Quat_identity);
    b3Body_SetAwake(host.bodies[0], true);
    int asleep = 0;
    for (int i = 0; i < 40; i++) {
        tick_driving((b3Vec3){0.0f, 0.0f, 0.0f}, &asleep);
    }
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[0], guest.bodies[0]) < 0.01f, "a lean held the copy off its owner");
}

/* A soft copy this side pushed, then took, keeps its own pose: the take never places it on the
   owner's older one. */
static void test_a_pushed_soft_copy_taken_keeps_its_pose(void) {
    layer_on();
    for (int i = 0; i < 4; i++) {
        tick_all();
    }
    const body_sync_id_t id = body_sync_id_make(7, 1);
    TEST_ASSERT_TRUE(body_sync_is_predicted(guest.sync, id));
    b3Vec3 at = b3Body_GetPosition(guest.bodies[7]);
    b3Body_SetTransform(guest.bodies[7], (b3Vec3){at.x + 0.05f, at.y, at.z}, b3Quat_identity);
    b3Vec3 before = b3Body_GetPosition(guest.bodies[7]);
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_no++;
    body_sync_apply(guest.sync, tick_no);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(guest.bodies[7]).x - before.x) < 1e-5f, "the take placed the soft copy on its owner");
}

/* A body this side releases goes on from its own simulation: no placement on the owner's older
   pose, though that is 10 cm away. */
static void test_a_released_body_goes_on_from_its_own_pose(void) {
    layer_on();
    tick_all();
    const body_sync_id_t id = body_sync_id_make(9, 1);
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Vec3 at = b3Body_GetPosition(guest.bodies[9]);
    b3Body_SetTransform(guest.bodies[9], (b3Vec3){at.x, at.y, at.z + 0.10f}, b3Quat_identity);
    tick_no++;
    step(&guest);
    b3Vec3 before = b3Body_GetPosition(guest.bodies[9]);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, id));
    tick_no++;
    body_sync_apply(guest.sync, tick_no);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(guest.bodies[9]).z - before.z) < 1e-5f, "the release placed the body");
    TEST_ASSERT_TRUE(body_sync_is_predicted(guest.sync, id));
}

/* A hit by this side's body pauses the pull: the copy stays where the hit sent it for the pause,
   then comes back to its owner. */
static void test_a_hit_pauses_the_pull(void) {
    layer_on();
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    grant(&guest, body_sync_id_make(1, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[1], (b3Vec3){0.8f, 0.2f, 0.0f}, b3Quat_identity);
    int asleep = 0;
    for (int i = 0; i < 7; i++) {
        tick_driving((b3Vec3){-6.0f, 0.0f, 0.0f}, &asleep); /* into body 0 and on, already moving as it comes */
    }
    for (int i = 0; i < 3; i++) {
        tick_driving((b3Vec3){0.0f, 0.0f, 0.0f}, &asleep);
    }
    float away = apart(host.bodies[0], guest.bodies[0]);
    TEST_ASSERT_TRUE_MESSAGE(away > 0.05f, "the hit did not move the copy");
    for (int i = 0; i < 15; i++) {
        tick_driving((b3Vec3){0.0f, 0.0f, 0.0f}, &asleep);
        TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[0], guest.bodies[0]) > 0.5f * away, "the pull ran inside the pause");
    }
    for (int i = 0; i < 240; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[0], guest.bodies[0]) < 0.01f, "the copy never came back");
}

/* A layer copy keeps this side's character bits, so its own character meets it; with the layer
   off a LIGHT copy loses them. */
static void test_a_layer_copy_keeps_the_character_bits(void) {
    character_category = 0x2;
    layer_on();
    tick_all();
    tick_all();
    b3ShapeId shape;
    b3Body_GetShapes(guest.bodies[5], &shape, 1);
    TEST_ASSERT_TRUE_MESSAGE((b3Shape_GetFilter(shape).maskBits & 0x2) != 0, "a layer copy lost the character bits");
    layer_with(0.0f);
    tick_all();
    tick_all();
    b3Body_GetShapes(guest.bodies[5], &shape, 1);
    character_category = 0;
    TEST_ASSERT_TRUE_MESSAGE((b3Shape_GetFilter(shape).maskBits & 0x2) == 0, "a driven LIGHT copy kept the character bits");
}

/* The mass threshold: the suite's 64 kg cubes are under 100 kg, over 50 kg. */
static void test_the_layer_mass_threshold(void) {
    layer_with(50.0f);
    tick_all();
    tick_all();
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(5, 1)), "a copy over the threshold was soft");
    layer_with(64.0f);
    tick_all();
    tick_all();
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(5, 1)), "a copy at the threshold was not soft");
}

/* light_mass_max out of range refuses the seam. */
static void test_a_bad_light_mass_is_refused(void) {
    const float bad[] = {-1.0f, NAN, INFINITY, -INFINITY, 1.1e6f};
    b3WorldDef wd = b3DefaultWorldDef();
    b3WorldId world = b3CreateWorld(&wd);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        body_sync_config_t config = {.world = world, .seat = 0, .seats = SEATS, .tick_hz = 60, .bounds_min = {-40.0f, -15.0f, -40.0f},
                                     .bounds_max = {40.0f, 50.0f, 40.0f}, .max_speed = 100.0f, .max_spin = 200.0f, .light_mass_max = bad[i]};
        body_sync_t *sync = body_sync_create(&config);
        TEST_ASSERT_NULL_MESSAGE(sync, "a bad light_mass_max was taken");
        if (sync) {
            body_sync_destroy(sync);
        }
    }
    b3DestroyWorld(world);
}

/* One guest tick with its own body 5 driven along a velocity before its step. */
static void tick_driving5(b3Vec3 v, int *asleep_after_apply) {
    tick_no++;
    step(&host);
    body_sync_apply(guest.sync, tick_no);
    *asleep_after_apply += b3Body_IsAwake(guest.bodies[5]) ? 0 : 1;
    b3Body_SetLinearVelocity(guest.bodies[5], v);
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    body_sync_collect(guest.sync, tick_no);
    step(&other);
    state(&host, &guest);
    state(&guest, &host);
    records(&guest, &host);
    records(&host, &guest);
}

/* One guest tick with its own body 9 spinning in place, before the step. */
static void tick_spinning(void) {
    tick_no++;
    step(&host);
    body_sync_apply(guest.sync, tick_no);
    b3Body_SetAngularVelocity(guest.bodies[9], (b3Vec3){0.0f, 8.0f, 0.0f});
    b3Body_SetLinearVelocity(guest.bodies[9], (b3Vec3){0.0f, 0.0f, 0.0f});
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    body_sync_collect(guest.sync, tick_no);
    step(&other);
    state(&host, &guest);
    state(&guest, &host);
    records(&guest, &host);
    records(&host, &guest);
}

/* A soft copy struck hard by another copy (no body of this side's touches it, so only the hit
   can pause it) coasts through the pause unsteered, and the pause is the measured one. */
static void struck_by_a_copy(uint32_t delay) {
    fate_delay = delay;
    fate_count = 0;
    layer_on();
    grant(&guest, body_sync_id_make(9, 1), BODY_SYNC_HOLD_UNTIL_RELEASE); /* the guest sends while it holds it */
    for (int i = 0; i < 120; i++) {
        tick_all();
    }
    /* Spinning between copies 0 and 1, body 9 marks both soft without touching them. */
    b3Body_SetTransform(guest.bodies[9], (b3Vec3){0.5f, 0.2f, 0.55f}, b3Quat_identity);
    for (int i = 0; i < 3; i++) {
        tick_spinning();
    }
    TEST_ASSERT_TRUE(body_sync_is_predicted(guest.sync, body_sync_id_make(0, 1)));
    TEST_ASSERT_TRUE(body_sync_is_predicted(guest.sync, body_sync_id_make(1, 1)));
    tick_no++;
    step(&host);
    body_sync_apply(guest.sync, tick_no);
    b3Body_SetAngularVelocity(guest.bodies[9], (b3Vec3){0.0f, 8.0f, 0.0f});
    b3Body_SetLinearVelocity(guest.bodies[1], (b3Vec3){-8.0f, 0.0f, 0.0f}); /* copy 1 flung at copy 0 */
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    body_sync_collect(guest.sync, tick_no);
    for (int i = 0; i < 8; i++) {
        tick_spinning();
    }
    float hit = -b3Body_GetLinearVelocity(guest.bodies[0]).x;
    TEST_ASSERT_TRUE_MESSAGE(hit > 1.0f, "copy 0 was not struck");
    for (int i = 0; i < 3; i++) {
        tick_spinning();
    }
    /* Friction alone takes 0.1 m/s a tick; a pull would steer it back at once. */
    TEST_ASSERT_TRUE_MESSAGE(-b3Body_GetLinearVelocity(guest.bodies[0]).x > hit - 0.5f, "a struck copy was steered inside the pause");
    uint32_t pause = sync_soft_pause(body_sync_round_trip(guest.sync, BODY_SYNC_SEAT_HOST), 1);
    float away = apart(host.bodies[0], guest.bodies[0]);
    for (uint32_t i = 12; i + 2u < pause; i++) {
        tick_spinning();
        float now = apart(host.bodies[0], guest.bodies[0]);
        TEST_ASSERT_TRUE_MESSAGE(now > away - 0.005f, "a struck copy was pulled before the pause ran out");
        away = now > away ? now : away;
    }
    fate_delay = 0;
    fate_count = 0;
}

static void test_a_struck_copy_is_not_pulled_in_the_pause(void) { struck_by_a_copy(0); }

static void test_a_struck_copy_waits_the_measured_round_trip(void) {
    struck_by_a_copy(40);
    TEST_ASSERT_TRUE(fabsf(body_sync_round_trip(guest.sync, BODY_SYNC_SEAT_HOST) - 40.0f) <= 2.0f);
}

/* With the character's category set, a soft copy keeps it: this side's body running into one is
   slowed by it, never passes. */
static void test_this_sides_body_is_slowed_by_a_soft_copy(void) {
    character_category = 0x1;
    layer_on();
    character_category = 0;
    tick_all();
    grant(&guest, body_sync_id_make(1, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[1], (b3Vec3){0.6f, 0.2f, 0.0f}, b3Quat_identity);
    int asleep = 0;
    for (int i = 0; i < 10; i++) {
        tick_driving((b3Vec3){-2.0f, 0.0f, 0.0f}, &asleep);
    }
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetPosition(guest.bodies[1]).x - b3Body_GetPosition(guest.bodies[0]).x > 0.39f, "this side's body passed through a soft copy");
}

/* With the character's category set, a copy in the rest hold keeps it: a slow walk into a resting
   copy meets it, it does not walk into it. */
static void test_a_slow_walk_meets_a_resting_copy(void) {
    character_category = 0x1;
    layer_on();
    character_category = 0;
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
    grant(&guest, body_sync_id_make(1, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[1], (b3Vec3){0.45f, 0.2f, 0.0f}, b3Quat_identity);
    int asleep = 0;
    for (int i = 0; i < 30; i++) {
        tick_driving((b3Vec3){-0.1f, 0.0f, 0.0f}, &asleep);
        TEST_ASSERT_TRUE_MESSAGE(b3Body_GetPosition(guest.bodies[1]).x - b3Body_GetPosition(guest.bodies[0]).x > 0.39f, "a slow walk went into a resting copy");
    }
}

/* Marks spread through contacts: pushing the near box of a touching row turns the far box soft
   at once, beyond the pusher's own reach. */
static void test_marks_spread_through_a_touching_row(void) {
    layer_on();
    b3Body_SetTransform(host.bodies[2], (b3Vec3){-0.4f, 0.2f, 0.0f}, b3Quat_identity);
    b3Body_SetTransform(host.bodies[3], (b3Vec3){-0.8f, 0.2f, 0.0f}, b3Quat_identity);
    b3Body_SetAwake(host.bodies[2], true);
    b3Body_SetAwake(host.bodies[3], true);
    for (int i = 0; i < 150; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE(body_sync_is_predicted(guest.sync, body_sync_id_make(3, 1)));
    grant(&guest, body_sync_id_make(1, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[1], (b3Vec3){0.5f, 0.2f, 0.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[1], (b3Vec3){-1.0f, 0.0f, 0.0f});
    int asleep = 0;
    bool far_soft = false;
    for (int i = 0; i < 4 && !far_soft; i++) {
        tick_driving((b3Vec3){-1.0f, 0.0f, 0.0f}, &asleep);
        far_soft = body_sync_is_predicted(guest.sync, body_sync_id_make(3, 1));
    }
    TEST_ASSERT_TRUE_MESSAGE(far_soft, "the far box of a touching row stayed a wall");
}

/* A soft copy back inside the dead zone joins the rest hold exactly on its owner's pose, with
   nothing for the offset to carry. */
static void test_the_rest_hold_is_joined_exactly(void) {
    layer_on();
    tick_all();
    tick_all();
    b3Vec3 at = b3Body_GetPosition(guest.bodies[5]);
    b3Body_SetTransform(guest.bodies[5], (b3Vec3){at.x + 0.005f, at.y, at.z}, b3Quat_identity);
    for (int i = 0; i < 120 && body_sync_is_predicted(guest.sync, body_sync_id_make(5, 1)); i++) {
        tick_all(); /* stops on the tick it joins the hold, before any offset could decay */
    }
    TEST_ASSERT_FALSE(body_sync_is_predicted(guest.sync, body_sync_id_make(5, 1)));
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[5], guest.bodies[5]) <= SYNC_SOFT_HOLD_M, "the rest hold is off its owner's pose"); /* a copy record's grid */
    float offset[3], turn[4];
    TEST_ASSERT_TRUE(body_sync_render_offset(guest.sync, body_sync_id_make(5, 1), offset, turn));
    TEST_ASSERT_TRUE_MESSAGE(fabsf(offset[0]) + fabsf(offset[1]) + fabsf(offset[2]) < 1e-4f, "joining the rest hold left an offset");
}

/* On a 670 ms link the seam measures the round trip from the fates, and the layer's pause covers
   it and the playback delay: a body this side releases is not pulled for that long. */
static void test_the_pause_scales_with_the_measured_round_trip(void) {
    fate_delay = 40; /* well past the pause's floor */
    fate_count = 0;
    layer_on();
    const body_sync_id_t id = body_sync_id_make(9, 1);
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_RELEASE); /* the guest sends while it holds a body */
    for (int i = 0; i < 120; i++) {
        tick_all();
    }
    float rtt = body_sync_round_trip(guest.sync, BODY_SYNC_SEAT_HOST);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(rtt - 40.0f) <= 2.0f, "the measured round trip is off the link's");
    b3Vec3 at = b3Body_GetPosition(guest.bodies[9]);
    b3Body_SetTransform(guest.bodies[9], (b3Vec3){at.x, at.y, at.z + 0.3f}, b3Quat_identity);
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, id));
    float off = apart(host.bodies[9], guest.bodies[9]);
    uint32_t pause = sync_soft_pause(rtt, 1); /* this harness's playback delay is 1 tick */
    TEST_ASSERT_TRUE(pause > SYNC_SOFT_PAUSE_TICKS);
    for (uint32_t i = 0; i + 2u < pause; i++) {
        tick_all();
        TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[9], guest.bodies[9]) > off - 0.01f, "a released body was pulled before the measured pause ran out");
    }
    for (int i = 0; i < 120; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[9], guest.bodies[9]) < 0.01f, "the released body never came back");
    fate_delay = 0;
    fate_count = 0;
}

/* A press reaches through a touching row: pushed slower than a mover marks, the far box turns soft
   too, never a wall behind the near one. */
static void test_a_press_reaches_through_a_touching_row(void) {
    layer_on();
    b3Body_SetTransform(host.bodies[2], (b3Vec3){-0.4f, 0.2f, 0.0f}, b3Quat_identity);
    b3Body_SetTransform(host.bodies[3], (b3Vec3){-0.8f, 0.2f, 0.0f}, b3Quat_identity);
    b3Body_SetAwake(host.bodies[2], true);
    b3Body_SetAwake(host.bodies[3], true);
    for (int i = 0; i < 150; i++) {
        tick_all();
    }
    grant(&guest, body_sync_id_make(1, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[1], (b3Vec3){0.401f, 0.2f, 0.0f}, b3Quat_identity);
    int asleep = 0;
    bool far_soft = false;
    for (int i = 0; i < 6 && !far_soft; i++) {
        tick_driving((b3Vec3){-0.2f, 0.0f, 0.0f}, &asleep);
        far_soft = body_sync_is_predicted(guest.sync, body_sync_id_make(3, 1));
    }
    TEST_ASSERT_TRUE_MESSAGE(far_soft, "a press did not reach the far box of a touching row");
}

/* Category 0x2 for every body, 0x1 (the character category) for the guest's walker, body 5. */
static void give_categories(void) {
    side_t *sides[3] = {&host, &guest, &other};
    for (int k = 0; k < 3; k++) {
        for (uint32_t b = 0; b < BODIES; b++) {
            b3ShapeId shape;
            b3Body_GetShapes(sides[k]->bodies[b], &shape, 1);
            b3Filter f = b3Shape_GetFilter(shape);
            f.categoryBits = sides[k] == &guest && b == 5 ? 0x1u : 0x2u;
            b3Shape_SetFilter(shape, f, true);
        }
    }
}

static uint64_t mask_of(b3BodyId body) {
    b3ShapeId shape;
    b3Body_GetShapes(body, &shape, 1);
    return b3Shape_GetFilter(shape).maskBits;
}

/* A light body handed back to the host after a carry (another guest carried and dropped it, or
   threw it and it landed, or the host's own character threw it) is a layer copy here again: the
   character bits the carry took come back, and this side's walker is stopped at it. The walker is
   body 5, next to body 4: a body teleported across the row would have its host copy sweep the
   bodies on its way. */
static void walk_into_handed_back(int how) {
    character_category = 0x1;
    layer_on();
    character_category = 0;
    give_categories();
    const body_sync_id_t id = body_sync_id_make(4, 1), carrier = body_sync_id_make(BODIES - 1, 1);
    tick_all();
    side_t *owner = how == 2 ? &host : &other;
    if (how != 2) {
        grant(&other, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    }
    body_sync_set_holder(owner->sync, id, carrier);
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE((mask_of(guest.bodies[4]) & 0x1u) == 0, "a carried copy kept the character bits");
    body_sync_set_holder(owner->sync, id, BODY_SYNC_ID_NONE);
    if (how != 0) {
        b3Body_SetLinearVelocity(owner->bodies[4], (b3Vec3){0.0f, 3.0f, 1.5f}); /* thrown: handed back in flight */
    }
    if (how != 2) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(other.sync, id));
    }
    for (int i = 0; i < 150; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE((mask_of(guest.bodies[4]) & 0x1u) != 0, "the character bits did not come back after the carry");
    grant(&guest, body_sync_id_make(5, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Vec3 at = b3Body_GetPosition(guest.bodies[4]);
    b3Body_SetTransform(guest.bodies[5], (b3Vec3){at.x + 0.45f, 0.2f, at.z}, b3Quat_identity);
    int asleep = 0;
    for (int i = 0; i < 60; i++) { /* 0.2 m of walk: through the copy it would end 0.25 m from its centre */
        tick_driving5((b3Vec3){-0.2f, 0.0f, 0.0f}, &asleep);
        TEST_ASSERT_TRUE_MESSAGE(b3Body_GetPosition(guest.bodies[5]).x - b3Body_GetPosition(guest.bodies[4]).x > 0.37f, "this side's body passed into a handed-back copy");
    }
}

static void test_a_copy_another_guest_dropped_stops_this_sides_body(void) { walk_into_handed_back(0); }
static void test_a_copy_another_guest_threw_stops_this_sides_body_where_it_landed(void) { walk_into_handed_back(1); }
static void test_a_body_the_host_threw_stops_this_sides_body_where_it_landed(void) { walk_into_handed_back(2); }

/* ---- authority follows interaction ---- */

static void interaction_on(void) {
    tearDown();
    light_mass = 100.0f;
    authority_mode = BODY_SYNC_AUTHORITY_INTERACTION;
    setUp();
    light_mass = 0.0f;
    authority_mode = BODY_SYNC_AUTHORITY_HOST;
}

static body_sync_id_t id_of(uint32_t i) { return body_sync_id_make(i, 1); }

/* Body `i` of `s` carried by `s` (a holder named: one of its agents, the game moving it) at x, z. */
/* The hand is a carried agent driven dynamic, as a physics carry is: it gets its holder after
   the take-over, which would set a held body kinematic, and no move of authority follows. */
static void hand(side_t *s, uint32_t i, float x, float z) {
    grant(s, id_of(i), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all(); /* its take-over's placement first */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(s->sync, id_of(i), id_of(BODIES - 1)));
    b3Body_SetTransform(s->bodies[i], (b3Vec3){x, 0.2f, z}, b3Quat_identity);
}

static void drive(side_t *s, uint32_t i, b3Vec3 v) {
    TEST_ASSERT_TRUE(drive_count < 4);
    drives[drive_count++] = (drive_t){s, i, v};
}

static void stop_driving(side_t *s, uint32_t i) {
    for (uint32_t k = 0; k < drive_count; k++) {
        if (drives[k].side == s && drives[k].body == i) {
            drives[k] = drives[--drive_count];
            return;
        }
    }
}

/* The hand put away: still carried, out of every contact. */
static void put_away(side_t *s, uint32_t i) {
    stop_driving(s, i);
    b3Body_SetTransform(s->bodies[i], (b3Vec3){-30.0f, 0.2f, -30.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(s->bodies[i], (b3Vec3){0.0f, 0.0f, 0.0f});
    b3Body_SetAngularVelocity(s->bodies[i], (b3Vec3){0.0f, 0.0f, 0.0f});
}

/* A scene change made on every side alike, before anyone moves it. */
static void place_everywhere(uint32_t i, float x, float y, float z) {
    side_t *sides[] = {&host, &guest, &other};
    for (int k = 0; k < 3; k++) {
        b3Body_SetTransform(sides[k]->bodies[i], (b3Vec3){x, y, z}, b3Quat_identity);
        b3Body_SetAwake(sides[k]->bodies[i], true); /* the host sends the new pose */
    }
}

static uint8_t seat_on_host(uint32_t i) {
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, id_of(i), &a));
    return a.seat;
}

static void settle_interaction(void) {
    interaction_on();
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
}

/* Ticks until `i` is local on `s`; false after `max`. */
static bool tick_until_local(side_t *s, uint32_t i, int max) {
    for (int k = 0; k < max; k++) {
        tick_all();
        if (body_sync_is_local(s->sync, id_of(i))) {
            return true;
        }
    }
    return false;
}

/* A take goes on from the pose the copy shows. A copy in flight plays the playback delay behind
   the newest state, which a placement at the take would jump to. */
static void test_a_take_keeps_the_copys_pose(void) {
    playback_delay = 6;
    settle_interaction();
    playback_delay = 1;
    hand(&guest, 1, 3.0f, -1.2f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, 0.5f});
    b3Body_SetLinearVelocity(host.bodies[3], (b3Vec3){0.0f, 1.5f, -6.0f});
    bool taken = false;
    for (int k = 0; k < 60 && !taken; k++) {
        tick_all();
        taken = body_sync_is_local(guest.sync, id_of(3));
    }
    TEST_ASSERT_TRUE_MESSAGE(taken, "the hand never took the thrown box");
    b3Vec3 before = b3Body_GetPosition(guest.bodies[3]);
    body_sync_apply(guest.sync, ++tick_no);
    TEST_ASSERT_TRUE_MESSAGE(apart_from(guest.bodies[3], before) < 1e-3f, "the take moved the body");
}

/* The take's body goes out dynamic: the reads come before the takes, and a copy in flight is
   driven kinematic until its resume. The claim here reaches the host before the take tick's
   state, which the host then takes at the number that state declares. */
static void test_a_taken_body_never_goes_out_kinematic(void) {
    settle_interaction();
    hand(&guest, 1, 3.0f, -1.2f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, 0.5f});
    b3Body_SetLinearVelocity(host.bodies[3], (b3Vec3){0.0f, 1.5f, -6.0f});
    bool owned = false;
    for (int k = 0; k < 60; k++) {
        tick_no++;
        step(&host);
        step(&guest);
        step(&other);
        records(&guest, &host);
        records(&other, &host);
        state(&host, &guest);
        state(&host, &other);
        state(&guest, &host);
        state(&other, &host);
        records(&host, &guest);
        records(&host, &other);
        owned = owned || seat_on_host(3) == GUEST;
        TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(host.bodies[3]), "the host heard the take kinematic");
    }
    TEST_ASSERT_TRUE_MESSAGE(owned, "the hand never took the thrown box");
}

/* A pile leaning on a character never sleeps: it creeps, its owner's pose crossing a step of the
   copy grid now and then. Box 2 creeps at `speed` away from box 3, resting 3 cm off it; the
   guest's copies are watched while it does. */
static void creep_box(float speed, bool *left_hold, bool *neighbour_left, float *gap) {
    layer_on();
    place_everywhere(3, 2.43f, 0.2f, 0.0f);
    for (int i = 0; i < 150; i++) {
        tick_all();
    }
    *left_hold = *neighbour_left = false;
    *gap = 0.0f;
    const float d = speed / 60.0f * 0.70710678f; /* diagonal: the grid steps in two axes */
    for (int i = 0; i < 240; i++) {
        b3Vec3 p = b3Body_GetPosition(host.bodies[2]);
        b3Body_SetTransform(host.bodies[2], (b3Vec3){p.x - d, p.y, p.z + d}, b3Body_GetRotation(host.bodies[2]));
        b3Body_SetAwake(host.bodies[2], true);
        tick_all();
        *left_hold = *left_hold || body_sync_is_predicted(guest.sync, id_of(2));
        *neighbour_left = *neighbour_left || body_sync_is_predicted(guest.sync, id_of(3));
        float g = apart(host.bodies[2], guest.bodies[2]);
        *gap = g > *gap ? g : *gap;
    }
}

/* Slower than the creep bound the owner rests: its copy stays in the rest hold, following on the
   grid within a step and the grid's rounding, and its catch-up steps (0.2 m/s for a tick) turn
   no resting neighbour soft. Faster than the bound it moves, and the copy leaves the hold. */
static void test_a_creeping_pile_stays_in_the_rest_hold(void) {
    bool left, neighbour;
    float gap;
    creep_box(0.015f, &left, &neighbour, &gap); /* the random sweep's creep */
    TEST_ASSERT_FALSE_MESSAGE(left, "a creeping owner's copy left the rest hold");
    TEST_ASSERT_FALSE_MESSAGE(neighbour, "a held copy's catch-up step turned its resting neighbour soft");
    TEST_ASSERT_TRUE_MESSAGE(gap <= 2.0f * SYNC_SOFT_HOLD_M, "the held copy did not follow its creeping owner");
    creep_box(0.06f, &left, &neighbour, &gap); /* twice the creep bound */
    TEST_ASSERT_TRUE_MESSAGE(left, "an owner moving past the creep bound kept its copy in the rest hold");
}

/* A host's copy resting against this guest's own body, the two pictures of their contact a few
   millimetres apart (each world settled its pile its own way, and the copy grid rounds both), is
   a resting contact, not an overlap: the copy stays in the rest hold and nothing places it. Both
   pictures are held still, as a pile pins them. The disagreement, 4 mm, is under Box3D's linear
   slop (5 mm) and over the slop's share of a cube's face when the cube's corners are pulled in by
   it (5 mm / sqrt(3), 2.9 mm); the owner's pose sits on the copy grid, so the copy plays it
   exactly. A placement moves the render offset by at least 2 mm in a tick (the pull's own steps
   are slower and the offset decays). */
static float kinematic_depth_in(b3BodyId body);
static void test_a_copy_resting_against_this_sides_body_stays_in_the_rest_hold(void) {
    const uint32_t mine = 2, copy = 3;
    const float d = 0.004f;
    settle_interaction();
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, mine, 60)); /* taken by interaction: no holder */
    put_away(&guest, 1);
    lose_guest_fates = true; /* she keeps it */
    const b3Vec3 owner = {2.0f + 203.0f / 512.0f, 0.2f, -1.5f}, at = {owner.x - 0.4f + d, 0.2f, -1.5f};
    const b3Vec3 still = {0.0f, 0.0f, 0.0f};
    float prev = 0.0f, deepest = 0.0f;
    int placements = 0, soft = 0;
    for (int i = 0; i < 180; i++) {
        tick_no++;
        b3Body_SetTransform(host.bodies[copy], owner, b3Quat_identity);
        b3Body_SetLinearVelocity(host.bodies[copy], still);
        b3Body_SetAngularVelocity(host.bodies[copy], still);
        step(&host);
        /* Her body is held before her apply, as a game that moved it, and again before her step. */
        b3Body_SetTransform(guest.bodies[mine], at, b3Quat_identity);
        body_sync_apply(guest.sync, tick_no);
        b3Body_SetTransform(guest.bodies[mine], at, b3Quat_identity);
        b3Body_SetLinearVelocity(guest.bodies[mine], still);
        b3Body_SetAngularVelocity(guest.bodies[mine], still);
        b3World_Step(guest.world, 1.0f / 60.0f, 4);
        body_sync_collect(guest.sync, tick_no);
        step(&other);
        state(&host, &guest);
        state(&guest, &host);
        records(&guest, &host);
        records(&host, &guest);
        if (i < 60) {
            continue; /* the owner's jump to its pose, its stillness and the playback delay */
        }
        float offset[3], spin[4];
        float now = body_sync_render_offset(guest.sync, id_of(copy), offset, spin) ? sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]) : 0.0f;
        placements += i > 60 && now - prev >= 0.002f ? 1 : 0;
        prev = now;
        soft += body_sync_is_predicted(guest.sync, id_of(copy)) ? 1 : 0;
        deepest = fmaxf(deepest, kinematic_depth_in(guest.bodies[mine]));
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(mine)), "she gave her body back: the case is not met");
    char what[96];
    snprintf(what, sizeof(what), "the copy left the rest hold for %d ticks and was placed %d times", soft, placements);
    TEST_ASSERT_TRUE_MESSAGE(soft == 0 && placements == 0, what);
    /* Held (kinematic or pinned), the copy shows the depth Box3D sees: the case's. */
    TEST_ASSERT_TRUE_MESSAGE(deepest > B3_LINEAR_SLOP / sqrtf(3.0f) && deepest <= B3_LINEAR_SLOP, "the copy never rested that deep in her body: the case is not met");
}

/* Whether a contact between the two bodies pushed them apart in the last step: the seam's lean. */
static bool leans_on(b3BodyId body, b3BodyId on) {
    b3ContactData contacts[16];
    int n = b3Body_GetContactData(on, contacts, 16);
    for (int k = 0; k < n; k++) {
        b3BodyId a = b3Shape_GetBody(contacts[k].shapeIdA), b = b3Shape_GetBody(contacts[k].shapeIdB);
        if (!B3_ID_EQUALS(a, body) && !B3_ID_EQUALS(b, body)) {
            continue;
        }
        for (int m = 0; m < contacts[k].manifoldCount; m++) {
            for (int p = 0; p < contacts[k].manifolds[m].pointCount; p++) {
                if (contacts[k].manifolds[m].points[p].totalNormalImpulse > 0.0f) {
                    return true;
                }
            }
        }
    }
    return false;
}

/* A copy her held box lies on is leaned on, and rests in the hold as any copy of a resting owner:
   kept soft, it could follow its owner's creep only by a pull her box pins, which stalls into a
   placement while the world rests. Held, it is never predicted and nothing places it. */
static void test_a_leaned_copy_rests_in_the_hold(void) {
    const uint32_t copy = 0, mine = 1;
    layer_on();
    place_everywhere(copy, 4.0f, 0.2f, -1.5f);
    place_everywhere(mine, 4.0f, 0.6f, -1.5f);
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
    grant(&guest, id_of(mine), BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 150; i++) {
        tick_all(); /* the take, the owner's stillness and the offset of the first placements */
    }
    int leaned = 0, soft = 0;
    float offset_m = 0.0f, offset_rad = 0.0f;
    for (int i = 0; i < 180; i++) {
        tick_all();
        leaned += leans_on(guest.bodies[mine], guest.bodies[copy]) ? 1 : 0;
        soft += body_sync_is_predicted(guest.sync, id_of(copy)) ? 1 : 0;
        float offset[3], spin[4];
        if (body_sync_render_offset(guest.sync, id_of(copy), offset, spin)) {
            offset_m = fmaxf(offset_m, sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]));
            offset_rad = fmaxf(offset_rad, 2.0f * acosf(fminf(1.0f, fabsf(spin[3]))));
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(leaned == 180, "her box does not lean on the copy throughout: the case is not met");
    char what[96];
    snprintf(what, sizeof(what), "the leaned copy was soft for %d ticks, its offset reached %.4f m %.4f rad", soft, (double)offset_m, (double)offset_rad);
    /* A placement shows as millimetres or a hundredth of a radian; under these is float noise. */
    TEST_ASSERT_TRUE_MESSAGE(soft == 0 && offset_m < 1e-4f && offset_rad < 1e-3f, what);
}

/* Her held box lies on a copy of the host's box, held in the rest hold; the host's box slips
   0.03 rad under it, within twice a hold step (creep: it rests on), and the held copy follows it at
   once by a placement, never a sweep. */
static const uint32_t slip_copy = 0, slip_mine = 1;
static void slip_under_her_box(void) {
    layer_on();
    place_everywhere(slip_copy, 4.0f, 0.2f, -1.5f);
    place_everywhere(slip_mine, 4.0f, 0.6f, -1.5f);
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
    grant(&guest, body_sync_id_make(slip_mine, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 150; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(slip_copy, 1)), "the copy is not in the rest hold: the case is not met");
    const float half = 0.015f;
    b3Quat slip = {{0.0f, sinf(half), 0.0f}, cosf(half)};
    b3Body_SetTransform(host.bodies[slip_copy], b3Body_GetPosition(host.bodies[slip_copy]), b3MulQuat(slip, b3Body_GetRotation(host.bodies[slip_copy])));
    b3Body_SetAwake(host.bodies[slip_copy], true);
}

static float spin_of(b3BodyId body) { return b3Length(b3Body_GetAngularVelocity(body)); }

/* The turn between a body's rotation and `was`, radians. */
static float turned_from(b3BodyId body, b3Quat was) {
    b3Quat q = b3Body_GetRotation(body);
    float d = fabsf(q.v.x * was.v.x + q.v.y * was.v.y + q.v.z * was.v.z + q.s * was.s);
    return 2.0f * acosf(fminf(1.0f, d));
}

/* The held copy follows its owner's slip by a placement, so it never carries a velocity (no
   sweep), and her box, shoved only as far as that step reaches, marks nothing: the copy never
   turns soft. Its offset never passes a step of the grid. */
static void test_a_hold_step_under_her_box_is_no_mark(void) {
    slip_under_her_box();
    const b3Quat before = b3Body_GetRotation(guest.bodies[slip_copy]);
    int soft = 0;
    float offset_m = 0.0f, offset_rad = 0.0f, sweep = 0.0f;
    for (int i = 0; i < 60; i++) {
        tick_all();
        soft += body_sync_is_predicted(guest.sync, body_sync_id_make(slip_copy, 1)) ? 1 : 0;
        sweep = fmaxf(sweep, spin_of(guest.bodies[slip_copy]));
        float offset[3], spin[4];
        if (body_sync_render_offset(guest.sync, body_sync_id_make(slip_copy, 1), offset, spin)) {
            offset_m = fmaxf(offset_m, sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]));
            offset_rad = fmaxf(offset_rad, 2.0f * acosf(fminf(1.0f, fabsf(spin[3]))));
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(turned_from(guest.bodies[slip_copy], before) > SYNC_SOFT_HOLD_RAD, "the held copy never followed its owner's slip: the case is not met");
    char what[128];
    snprintf(what, sizeof(what), "the held copy spun at %.3f rad/s, was soft for %d ticks, its offset reached %.4f m %.4f rad", (double)sweep, soft,
             (double)offset_m, (double)offset_rad);
    TEST_ASSERT_TRUE_MESSAGE(sweep < 1e-3f && soft == 0 && offset_m <= 0.0034f && offset_rad <= 0.0195f, what); /* a step: SYNC_SOFT_HOLD_M, _RAD */
}

/* Her box beside the held copy, in contact 1 cm off its side (inside Box3D's speculative
   distance; the step's 6 mm corner swing stays out of her), as the copy follows its owner's slip
   by a placement: her box set going along that side at a walk, 1 m/s, outruns anything the step
   shoves, the step's fastest point read as a sweep over its tick (0.03 rad over the copy's
   0.35 m half-diagonal: 0.62 m/s), so it is her own mover and marks the copy at the next apply. */
static void test_a_walk_along_a_held_copys_side_marks_it(void) {
    layer_on();
    place_everywhere(slip_copy, 4.0f, 0.2f, -1.5f);
    place_everywhere(slip_mine, 4.41f, 0.2f, -1.5f);
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
    grant(&guest, body_sync_id_make(slip_mine, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 150; i++) {
        tick_all();
    }
    const body_sync_id_t id = body_sync_id_make(slip_copy, 1);
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, id), "the copy beside her box is not in the rest hold: the case is not met");
    const float half = 0.015f;
    b3Quat slip = {{0.0f, sinf(half), 0.0f}, cosf(half)};
    b3Body_SetTransform(host.bodies[slip_copy], b3Body_GetPosition(host.bodies[slip_copy]), b3MulQuat(slip, b3Body_GetRotation(host.bodies[slip_copy])));
    b3Body_SetAwake(host.bodies[slip_copy], true);
    const b3Quat before = b3Body_GetRotation(guest.bodies[slip_copy]);
    bool stepped = false;
    for (int i = 0; i < 30 && !stepped; i++) {
        tick_all();
        stepped = turned_from(guest.bodies[slip_copy], before) > SYNC_SOFT_HOLD_RAD;
        TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, id), "the copy left the hold before the walk: the case is not met");
    }
    TEST_ASSERT_TRUE_MESSAGE(stepped, "the held copy never followed its owner's slip: the case is not met");
    b3Body_SetLinearVelocity(guest.bodies[slip_mine], (b3Vec3){0.0f, 0.0f, 1.0f});
    tick_all();
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_predicted(guest.sync, id), "a walk along the side of a held copy that just stepped marked nothing");
}

/* Her box set going at a walk as the held copy steps under it is her own motion: it marks the
   copy, which turns soft from kinematic at that apply. A held copy is never swept, so it starts
   from its owner's motion (the owner turned by a set, not a spin) and spins nothing it carries. */
static void test_a_held_copy_turned_soft_leaves_the_sweep_behind(void) {
    slip_under_her_box();
    const body_sync_id_t id = body_sync_id_make(slip_copy, 1);
    const b3Quat before = b3Body_GetRotation(guest.bodies[slip_copy]);
    bool stepped = false, turned = false;
    float spin_then = 0.0f;
    for (int i = 0; i < 60 && !turned; i++) {
        tick_no++;
        step(&host);
        body_sync_apply(guest.sync, tick_no);
        if (stepped && body_sync_is_predicted(guest.sync, id)) {
            turned = true;
            spin_then = spin_of(guest.bodies[slip_copy]);
        }
        if (!stepped && held_still(guest.bodies[slip_copy]) && turned_from(guest.bodies[slip_copy], before) > SYNC_SOFT_HOLD_RAD) {
            stepped = true;
            b3Body_SetLinearVelocity(guest.bodies[slip_mine], (b3Vec3){1.0f, 0.0f, 0.0f});
        }
        b3World_Step(guest.world, 1.0f / 60.0f, 4);
        body_sync_collect(guest.sync, tick_no);
        step(&other);
        state(&host, &guest);
        state(&host, &other);
        state(&guest, &host);
        state(&other, &host);
        records(&host, &guest);
        records(&host, &other);
        records(&guest, &host);
        records(&other, &host);
    }
    TEST_ASSERT_TRUE_MESSAGE(stepped && turned, "her box's walk never turned the stepped copy soft: the case is not met");
    char what[80];
    snprintf(what, sizeof(what), "the copy turned soft spinning at %.3f rad/s", (double)spin_then);
    TEST_ASSERT_TRUE_MESSAGE(spin_then < 0.1f, what);
}

/* Her held box lies on the host's box, held in the rest hold. The host's box is set 5 mm aside
   (past a step of the copy grid, still a rest: its owner's creep) and the held copy follows. The
   correction places it without velocity: her box, which friction would drag along a sweep of
   5 mm in a tick (0.3 m/s), gains less speed than a lean (SYNC_SOFT_LEAN_SPEED, a stop from
   nothing). */
static float hold_step_drags(bool sweep) {
    layer_on();
    if (sweep) {
        body_sync_plant_hold_sweep(guest.sync);
    }
    place_everywhere(slip_copy, 4.0f, 0.2f, -1.5f);
    place_everywhere(slip_mine, 4.0f, 0.6f, -1.5f);
    for (int i = 0; i < 90; i++) {
        tick_all();
    }
    grant(&guest, body_sync_id_make(slip_mine, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 150; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(slip_copy, 1)), "the copy is not in the rest hold: the case is not met");
    const b3Vec3 at = b3Body_GetPosition(guest.bodies[slip_copy]);
    b3Vec3 p = b3Body_GetPosition(host.bodies[slip_copy]);
    b3Body_SetTransform(host.bodies[slip_copy], (b3Vec3){p.x + 0.005f, p.y, p.z}, b3Body_GetRotation(host.bodies[slip_copy]));
    b3Body_SetAwake(host.bodies[slip_copy], true);
    float fastest = 0.0f;
    for (int i = 0; i < 60; i++) {
        tick_all();
        fastest = fmaxf(fastest, speed_of(guest.bodies[slip_mine]));
    }
    TEST_ASSERT_TRUE_MESSAGE(apart_from(guest.bodies[slip_copy], at) > SYNC_SOFT_HOLD_M, "the held copy never followed its owner: the case is not met");
    return fastest;
}

static void test_a_correction_at_rest_gives_her_box_no_speed(void) {
    float fastest = hold_step_drags(false);
    char what[80];
    snprintf(what, sizeof(what), "her box reached %.4f m/s", (double)fastest);
    TEST_ASSERT_TRUE_MESSAGE(fastest < SYNC_SOFT_LEAN_SPEED, what);
}

static void test_a_correction_at_rest_planted_as_a_sweep_drags_her_box(void) {
    TEST_ASSERT_TRUE_MESSAGE(hold_step_drags(true) > SYNC_SOFT_LEAN_SPEED, "the planted sweep dragged nothing: the check cannot see the defect");
}

/* The guest's box goes back at rest while her own pose and the host's are apart by the copy
   grid and by how each world settled it (`host_off`: the host's copy set aside, as its world may
   have settled it). The host settles its copy exactly on her rest pose and says so; only then
   does she give it up, so at the return the two worlds hold one pose: her body moves by nothing
   when it turns into a copy, nor when the host's first states of it come, and the host goes on
   from her very pose. Returns the most her body moved from her release on. */
typedef struct return_run {
    float moved;     /* her body from its pose at the release, metres (and quaternion components) */
    float host_gap;  /* the host's body from hers at the release */
    float offset_m;  /* her copy's render offset, the most it reached */
    bool returned;
} return_run_t;

static return_run_t return_at_rest(float host_off, void (*plant)(body_sync_t *)) {
    settle_interaction();
    if (plant) {
        plant(host.sync);
        plant(guest.sync);
    }
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    put_away(&guest, 1);
    return_run_t run = {0};
    bool moved_aside = host_off == 0.0f;
    b3Vec3 left = {0};
    b3Quat turned = b3Quat_identity;
    for (int k = 0; k < 300 && !run.returned; k++) {
        tick_all();
        if (!moved_aside && speed_of(guest.bodies[2]) < 1e-3f && k > 30) {
            b3Vec3 p = b3Body_GetPosition(host.bodies[2]);
            b3Body_SetTransform(host.bodies[2], (b3Vec3){p.x + host_off, p.y, p.z}, b3Body_GetRotation(host.bodies[2]));
            moved_aside = true;
        }
        if (!body_sync_is_local(guest.sync, id_of(2))) {
            run.returned = true;
            left = b3Body_GetPosition(guest.bodies[2]);
            turned = b3Body_GetRotation(guest.bodies[2]);
            run.host_gap = apart(host.bodies[2], guest.bodies[2]);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(run.returned, "the box never went back: the case is not met");
    double played = 0.0;
    int heard = 0;
    for (int k = 0; k < 240 && heard < 120; k++) {
        tick_all();
        heard += body_sync_playback(guest.sync, id_of(2), &played) ? 1 : 0;
        run.moved = fmaxf(run.moved, apart_from(guest.bodies[2], left));
        b3Quat q = b3Body_GetRotation(guest.bodies[2]);
        run.moved = fmaxf(run.moved, fabsf(q.v.x - turned.v.x) + fabsf(q.v.y - turned.v.y) + fabsf(q.v.z - turned.v.z) + fabsf(q.s - turned.s));
        float offset[3], spin[4];
        if (body_sync_render_offset(guest.sync, id_of(2), offset, spin)) {
            run.offset_m = fmaxf(run.offset_m, sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]));
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(heard == 120, "the host's states of the returned box did not come: the case is not met");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(BODY_SYNC_SEAT_HOST, seat_on_host(2), "the host never took the return: the case is not met");
    return run;
}

/* A move under a tenth of a millimetre no eye sees: float noise, and a held body's own settling
   within its step before it is set back; a correction shows as millimetres. */
#define RETURN_STILL_M 1e-4f

static void test_a_body_returned_at_rest_moves_on_neither_side(void) {
    return_run_t run = return_at_rest(0.003f, NULL);
    char what[128];
    snprintf(what, sizeof(what), "at her release the host's body was %.6f m off hers; hers moved %.6f, its offset reached %.6f m", (double)run.host_gap,
             (double)run.moved, (double)run.offset_m);
    TEST_ASSERT_TRUE_MESSAGE(run.host_gap <= RETURN_STILL_M && run.moved <= RETURN_STILL_M && run.offset_m <= RETURN_STILL_M, what);
}

/* The old return, planted: the host leaves its copy as its world settled it within a step of the
   grid and the guest gives the body up on her rest pose's arrival alone. Her body then moves by
   the host's 3 mm once it is a copy. */
static void plant_old_return(body_sync_t *s) {
    body_sync_plant_rest_dead_zone(s);
    body_sync_plant_rest_unconfirmed(s);
}

static void test_a_return_planted_without_confirmation_moves_her_body(void) {
    return_run_t run = return_at_rest(0.003f, plant_old_return);
    TEST_ASSERT_TRUE_MESSAGE(run.moved > 1e-3f || run.host_gap > 1e-3f, "the planted return moved nothing: the check cannot see the defect");
}

/* The host confirms her rest only on a copy that stands on it. A body of the host's game in the
   way (the seam does not bind it; a placement waits beside it, README "No placement inside this
   side's bodies") knocks the host's copy off her pose: she keeps the body however long her rest
   pose has been acknowledged. Once the way is clear the host sets its copy on her pose, confirms,
   and she returns the body onto a copy that stands on her pose. The host's word from before the
   knock is lost on its way, so only a word said with the copy off her pose could let her go. */
static bool rest_unconfirmed_planted;

static void test_the_host_confirms_her_rest_only_once_its_copy_stands_on_it(void) {
    settle_interaction();
    if (rest_unconfirmed_planted) {
        body_sync_plant_rest_unconfirmed(guest.sync);
    }
    drop_rest_word[2] = true;
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    put_away(&guest, 1);
    for (int k = 0; k < 90; k++) {
        tick_all();
    }
    if (rest_unconfirmed_planted && !body_sync_is_local(guest.sync, id_of(2))) {
        return; /* the planted return let her go with the host's word lost: what the check sees */
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)) && speed_of(guest.bodies[2]) < 1e-3f, "her box is not hers at rest: the case is not met");
    b3Vec3 box = b3Body_GetPosition(guest.bodies[2]);
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_kinematicBody;
    d.position = (b3Vec3){box.x + 0.35f, box.y, box.z};
    b3BodyId blocker = b3CreateBody(host.world, &d);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    b3CreateHullShape(blocker, &shape, &cube.base);
    for (int k = 0; k < 3; k++) {
        tick_all();
    }
    drop_rest_word[2] = false;
    float off = 0.0f;
    for (int k = 0; k < 45; k++) {
        tick_all();
        off = fmaxf(off, apart(host.bodies[2], guest.bodies[2]));
        if (rest_unconfirmed_planted && !body_sync_is_local(guest.sync, id_of(2))) {
            b3DestroyBody(blocker);
            return; /* the planted return let her go off the host's copy: what the check sees */
        }
        TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)), "she gave the box up while the host's copy stood off her rest pose");
    }
    TEST_ASSERT_FALSE_MESSAGE(rest_unconfirmed_planted, "the planted return waited for the host's copy: the check cannot see the defect");
    TEST_ASSERT_TRUE_MESSAGE(off > 1e-3f, "the blocker never knocked the host's copy off her pose: the case is not met");
    b3DestroyBody(blocker);
    bool returned = false;
    for (int k = 0; k < 120 && !returned; k++) {
        float gap = apart(host.bodies[2], guest.bodies[2]);
        tick_all();
        if (!body_sync_is_local(guest.sync, id_of(2))) {
            returned = true;
            char what[96];
            snprintf(what, sizeof(what), "she returned the box onto a host copy %.6f m off her pose", (double)gap);
            /* Read after both steps: each world settles its body off the rest pose it was set on by
               at most a cell of the sim grid's diagonal before the return sets both back on it;
               knocked, the host's copy lay centimetres off. */
            TEST_ASSERT_TRUE_MESSAGE(gap <= 2.0f * 1.7320508f * SYNC_SIM_POSITION_STEP, what);
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(returned, "the box never went back once the host's copy stood on her pose");
}

static void test_a_return_planted_without_the_word_leaves_the_hosts_copy_off(void) {
    rest_unconfirmed_planted = true;
    test_the_host_confirms_her_rest_only_once_its_copy_stands_on_it();
    rest_unconfirmed_planted = false;
}

/* Without the host's word she keeps the body at rest (it goes back only by the age bound), and no
   grab of it hangs on the missing word: her own grab is hers at once, and another guest's claim is
   answered as any claim. */
static void test_a_guest_without_the_hosts_word_keeps_the_body_and_no_grab_hangs(void) {
    settle_interaction();
    drop_rest_word[2] = true;
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    put_away(&guest, 1);
    for (int k = 0; k < 240; k++) {
        tick_all();
        TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)), "she gave the box up without the host's word");
    }
    TEST_ASSERT_TRUE_MESSAGE(speed_of(guest.bodies[2]) < 1e-3f, "the box never came to rest: the case is not met");
    TEST_ASSERT_EQUAL_UINT8(GUEST, seat_on_host(2));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, id_of(2), BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)), "her own grab of the kept box waited");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, id_of(2)));
    for (int k = 0; k < 30; k++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(BODY_SYNC_SEAT_HOST, seat_on_host(2), "her let-go after the grab never reached the host");
}

/* A body she owns by interaction that rested carries no action of hers: set going by a correction
   (here a velocity the test gives it, as a pull or a shove would) it touches the host's box at a
   walk and takes nothing. Planted, the rule's undoing takes it. */
static uint32_t correction_takes(bool planted) {
    settle_interaction();
    if (planted) {
        body_sync_plant_correction_takes(guest.sync);
    }
    drop_rest_word[2] = true; /* she keeps the box at rest */
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    put_away(&guest, 1);
    for (int k = 0; k < 120; k++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)) && speed_of(guest.bodies[2]) < 1e-3f, "her box is not hers at rest: the case is not met");
    b3Vec3 box = b3Body_GetPosition(guest.bodies[2]);
    place_everywhere(3, box.x + 0.45f, 0.2f, box.z);
    for (int k = 0; k < 30; k++) {
        tick_all();
    }
    const float was = b3Body_GetPosition(guest.bodies[3]).x;
    body_sync_traffic_t before;
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &before);
    for (int k = 0; k < 30; k++) {
        b3Body_SetLinearVelocity(guest.bodies[2], (b3Vec3){0.6f, 0.0f, 0.0f});
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetPosition(guest.bodies[3]).x > was + 0.002f || body_sync_is_local(guest.sync, id_of(3)),
                             "her box never reached the host's: the case is not met");
    body_sync_traffic_t after;
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &after);
    return after.takes - before.takes;
}

static void test_a_body_moved_by_a_correction_takes_nothing(void) { TEST_ASSERT_EQUAL_UINT32(0, correction_takes(false)); }

static void test_a_correction_planted_as_an_action_takes(void) {
    TEST_ASSERT_TRUE_MESSAGE(correction_takes(true) > 0, "the planted rule took nothing: the check cannot see the defect");
}

/* A body of this side's asleep outside the config box is no rest: set on its rest pose clamped
   into the box it would jump there. The host's own box asleep on a ledge 5 m past the box stays
   where it lies. Planted, the rest hold clamps it back to the box's edge. */
static float out_of_box_jump(bool planted) {
    settle_interaction();
    if (planted) {
        body_sync_plant_rest_out_of_box(host.sync);
    }
    b3BodyDef d = b3DefaultBodyDef();
    d.position = (b3Vec3){45.0f, -0.5f, 0.0f};
    b3BodyId ledge = b3CreateBody(host.world, &d);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull slab = b3MakeBoxHull(3.0f, 0.5f, 3.0f);
    b3CreateHullShape(ledge, &shape, &slab.base);
    b3Body_SetTransform(host.bodies[5], (b3Vec3){45.0f, 0.2f, 0.0f}, b3Quat_identity);
    b3Body_SetAwake(host.bodies[5], true);
    bool slept = false;
    float jump = 0.0f;
    for (int k = 0; k < 240; k++) {
        tick_all();
        slept = slept || !b3Body_IsAwake(host.bodies[5]);
        jump = fmaxf(jump, fabsf(b3Body_GetPosition(host.bodies[5]).x - 45.0f));
    }
    TEST_ASSERT_TRUE_MESSAGE(slept, "the box never fell asleep on the ledge: the case is not met");
    return jump;
}

static void test_a_body_asleep_outside_the_box_stays_where_it_lies(void) {
    float jump = out_of_box_jump(false);
    char what[80];
    snprintf(what, sizeof(what), "the box asleep past the box moved %.4f m", (double)jump);
    TEST_ASSERT_TRUE_MESSAGE(jump < 1e-3f, what);
}

static void test_a_rest_hold_planted_outside_the_box_moves_it(void) {
    TEST_ASSERT_TRUE_MESSAGE(out_of_box_jump(true) > 1.0f, "the planted hold moved nothing: the check cannot see the defect");
}

/* The host's word names a rest; she gives the body up only while that rest still holds at the
   release. Her box, asleep on its rest pose with the word on its way, is moved 1 mm (past
   REST_HOLD_DRIFT_M, within the 2 mm a quiet body may wander) and, with `back`, set back on its
   pose the next tick: the old rest ended, a new one begins on the same pose. She never releases
   with her body set back further than the drift bound, and the new rest gets its own word: the box
   goes back well before the age bound (600 ticks). Planted, the release checks only the rest of
   the last collect and sets her body back the whole millimetre. Returns the largest set-back at a
   release, and whether she released. The host's word for the first rest is held on its way and
   arrives just before the move. */
typedef struct drift_run {
    float set_back;
    bool returned;
    int returned_after;
} drift_run_t;

static drift_run_t drift_at_the_release(bool back, bool planted) {
    settle_interaction();
    if (planted) {
        body_sync_plant_release_drifted(guest.sync);
    }
    hold_rest_word[2] = true;
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    put_away(&guest, 1);
    for (int k = 0; k < 120; k++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)) && speed_of(guest.bodies[2]) < 1e-3f && held_word_size > 0,
                             "her box is not hers at rest with the host's word on its way: the case is not met");
    hold_rest_word[2] = false;
    /* The word arrives (the back case: it is lost), and in the step before her next collect her
       body moves 1 mm. */
    if (!back) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_record(guest.sync, held_word_from, tick_no, held_word, held_word_size));
    }
    const b3Vec3 rest = b3Body_GetPosition(guest.bodies[2]);
    b3Body_SetTransform(guest.bodies[2], (b3Vec3){rest.x + 0.001f, rest.y, rest.z}, b3Body_GetRotation(guest.bodies[2]));
    drift_run_t run = {0};
    for (int k = 0; k < 400 && !run.returned; k++) {
        if (back && k == 1) {
            b3Body_SetTransform(guest.bodies[2], rest, b3Body_GetRotation(guest.bodies[2]));
        }
        b3Vec3 before = b3Body_GetPosition(guest.bodies[2]);
        tick_all();
        if (!body_sync_is_local(guest.sync, id_of(2))) {
            run.returned = true;
            run.returned_after = k;
            run.set_back = fabsf(b3Body_GetPosition(guest.bodies[2]).x - before.x);
        }
    }
    return run;
}

static void test_a_release_checks_the_rest_still_holds(void) {
    drift_run_t run = drift_at_the_release(false, false);
    char what[96];
    snprintf(what, sizeof(what), "she released with her body set back %.6f m", (double)run.set_back);
    TEST_ASSERT_TRUE_MESSAGE(run.returned, "the box never went back after its rest ended: no word came for the new one");
    TEST_ASSERT_TRUE_MESSAGE(run.set_back <= 1.7320508f * SYNC_SIM_POSITION_STEP, what);
    TEST_ASSERT_TRUE_MESSAGE(run.returned_after < 300, "the new rest waited for the age bound");
}

static void test_a_release_planted_on_the_last_collects_rest_sets_her_body_back(void) {
    drift_run_t run = drift_at_the_release(false, true);
    TEST_ASSERT_TRUE_MESSAGE(run.returned && run.set_back > 0.5e-3f, "the planted release set nothing back: the check cannot see the defect");
}

/* A rest moved past its bound and set back on the very pose is a new episode all the same, with a
   new stamp sent and its own word: the box goes back within a few round trips, not by the age
   bound. The word for the first episode is lost here, so only a word for the new one lets her go. */
static void test_a_rest_resettled_on_its_pose_gets_a_word_of_its_own(void) {
    drift_run_t run = drift_at_the_release(true, false);
    TEST_ASSERT_TRUE_MESSAGE(run.returned, "the box resettled on its pose never went back: no word came for the new episode");
    TEST_ASSERT_TRUE_MESSAGE(run.returned_after < 300, "the resettled rest waited for the age bound");
}

/* The host's word crosses a knock: its copy, confirmed on her rest pose, is pushed off it by a body
   of the host's game that now stands there, and her release comes on the word already on its way.
   The host goes on from its copy's own pose, never set back on hers inside the blocker. Planted,
   the host places it on her pose all the same. Returns the farthest the host's body moved in one
   tick from the word's arrival on. */
static float return_into_blocker(bool planted) {
    settle_interaction();
    if (planted) {
        body_sync_plant_return_placed(host.sync);
    }
    hold_rest_word[2] = true;
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    put_away(&guest, 1);
    for (int k = 0; k < 120; k++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)) && held_word_size > 0, "the host's word for her rest is not on its way: the case is not met");
    hold_rest_word[2] = false;
    b3Vec3 box = b3Body_GetPosition(guest.bodies[2]);
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_kinematicBody;
    d.position = (b3Vec3){box.x + 0.35f, box.y, box.z};
    b3BodyId blocker = b3CreateBody(host.world, &d);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    b3CreateHullShape(blocker, &shape, &cube.base);
    for (int k = 0; k < 10; k++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[2], guest.bodies[2]) > 0.01f, "the blocker never knocked the host's copy off her pose: the case is not met");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_record(guest.sync, held_word_from, tick_no, held_word, held_word_size));
    float jump = 0.0f;
    bool returned = false;
    for (int k = 0; k < 60; k++) {
        b3Vec3 was = b3Body_GetPosition(host.bodies[2]);
        tick_all();
        jump = fmaxf(jump, apart_from(host.bodies[2], was));
        returned = returned || seat_on_host(2) == BODY_SYNC_SEAT_HOST;
    }
    b3DestroyBody(blocker);
    TEST_ASSERT_TRUE_MESSAGE(returned, "she never gave the box up on the word: the case is not met");
    return jump;
}

static void test_a_return_after_a_knock_goes_on_from_the_hosts_copy(void) {
    float jump = return_into_blocker(false);
    char what[96];
    snprintf(what, sizeof(what), "the host's body moved %.4f m in one tick at the return", (double)jump);
    TEST_ASSERT_TRUE_MESSAGE(jump < 0.01f, what);
}

static void test_a_return_planted_onto_her_pose_lands_inside_the_blocker(void) {
    TEST_ASSERT_TRUE_MESSAGE(return_into_blocker(true) > 0.01f, "the planted placement moved nothing: the check cannot see the defect");
}

/* A guest that never hears the host hold its rest pose keeps the body; it returns once it does. */
static void test_a_return_waits_for_the_hosts_acknowledgement(void) {
    settle_interaction();
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    for (int k = 0; k < 10; k++) {
        tick_all();
    }
    put_away(&guest, 1);
    lose_guest_fates = true; /* every state reaches the host; the guest hears each lost */
    for (int k = 0; k < 150; k++) {
        tick_all();
        TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)), "returned before the host acknowledged the rest pose");
    }
    TEST_ASSERT_TRUE_MESSAGE(speed_of(guest.bodies[2]) < 1e-3f, "the box never came to rest");
    lose_guest_fates = false;
    for (int k = 0; k < 60 && seat_on_host(2) != BODY_SYNC_SEAT_HOST; k++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8(BODY_SYNC_SEAT_HOST, seat_on_host(2));
}

/* The host's character meets a guest's body owned by interaction: the copy keeps the character's
   bits, so the touch takes it back. Without them the guest's own simulation would still push the
   box ahead of the character's copy there, and the host's agent would never come first. */
static void test_the_hosts_character_is_stopped_by_a_guests_body(void) {
    character_category = 0x2;
    settle_interaction();
    character_category = 0;
    b3ShapeId shape;
    b3Body_GetShapes(host.bodies[BODIES - 1], &shape, 1);
    b3Filter f = b3Shape_GetFilter(shape);
    f.categoryBits = 0x2;
    b3Shape_SetFilter(shape, f, true);
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    put_away(&guest, 1);
    lose_guest_fates = true; /* the guest keeps the box */
    for (int k = 0; k < 30; k++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8(GUEST, seat_on_host(2));
    b3Vec3 box = b3Body_GetPosition(host.bodies[2]);
    b3Body_SetTransform(host.bodies[BODIES - 1], (b3Vec3){box.x, 0.2f, box.z - 1.0f}, b3Quat_identity);
    drive(&host, BODIES - 1, (b3Vec3){0.0f, 0.0f, 1.0f});
    for (int k = 0; k < 90 && seat_on_host(2) != BODY_SYNC_SEAT_HOST; k++) {
        tick_all();
        float gap = b3Body_GetPosition(host.bodies[2]).z - b3Body_GetPosition(host.bodies[BODIES - 1]).z;
        TEST_ASSERT_TRUE_MESSAGE(gap > 0.3f, "the host's character walked through the guest's box");
    }
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(BODY_SYNC_SEAT_HOST, seat_on_host(2), "the host's character met the box and never took it back");
    body_sync_traffic_t t;
    body_sync_traffic(host.sync, GUEST, &t);
    TEST_ASSERT_EQUAL_UINT32(1, t.reclaims);
}

/* The host's state of a body sent before it granted the take, arriving after the grant, is
   dropped: played once the body is a copy again, it would pull it back to where it was then. */
static void test_a_state_from_before_the_grant_is_dropped(void) {
    settle_interaction();
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    drive(&host, 2, (b3Vec3){0.0f, 0.0f, -0.3f}); /* the host moves it: its states go out */
    bool taken = false;
    uint8_t late[1500];
    uint32_t late_size = 0;
    for (int k = 0; k < 60 && !taken; k++) {
        tick_no++;
        step(&host);
        step(&guest);
        step(&other);
        taken = body_sync_is_local(guest.sync, id_of(2));
        if (taken) {
            stop_driving(&host, 2);
            TEST_ASSERT_TRUE(body_sync_write_state(host.sync, GUEST, late, 1200, &late_size));
            body_sync_state_sent(host.sync, GUEST, host.numbers[GUEST]);
            body_sync_resolve(host.sync, GUEST, host.numbers[GUEST]++, true);
        } else {
            state(&host, &guest);
        }
        state(&host, &other);
        state(&guest, &host);
        state(&other, &host);
        records(&guest, &host);
        records(&host, &guest);
        records(&host, &other);
        records(&other, &host);
    }
    TEST_ASSERT_TRUE_MESSAGE(taken, "the hand never took the box");
    TEST_ASSERT_EQUAL_UINT8(GUEST, seat_on_host(2));
    body_sync_traffic_t t0, t1;
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, late, late_size));
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t1);
    TEST_ASSERT_TRUE_MESSAGE(t1.stale > t0.stale, "the state from before the grant was kept");
    for (int k = 0; k < 10; k++) {
        tick_all();
    }
    put_away(&guest, 1);
    for (int k = 0; k < 300 && body_sync_is_local(guest.sync, id_of(2)); k++) {
        tick_all();
    }
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)), "the box never returned");
    b3Vec3 rest = b3Body_GetPosition(guest.bodies[2]);
    for (int k = 0; k < 30; k++) {
        tick_all();
        TEST_ASSERT_TRUE_MESSAGE(apart_from(guest.bodies[2], rest) < 0.01f, "the copy went back to a pose from before the grant");
    }
}

/* A body owned by interaction returns only once every owned body it touches is quiet too. */
static void test_a_quiet_body_waits_for_its_moving_neighbour(void) {
    settle_interaction();
    place_everywhere(3, 2.0f, 0.6f, 0.0f); /* on box 2 */
    for (int k = 0; k < 30; k++) {
        tick_all();
    }
    hand(&guest, 1, 2.0f, 0.5f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    for (int k = 0; k < 60 && !(body_sync_is_local(guest.sync, id_of(2)) && body_sync_is_local(guest.sync, id_of(3))); k++) {
        tick_all();
    }
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, id_of(2)) && body_sync_is_local(guest.sync, id_of(3)));
    for (int k = 0; k < 3; k++) {
        tick_all();
    }
    put_away(&guest, 1);
    drive(&guest, 3, (b3Vec3){0.1f, 0.0f, 0.0f}); /* sliding on box 2, slower than sleep */
    b3Body_EnableSleep(guest.bodies[3], false);
    b3Vec3 still = b3Body_GetPosition(guest.bodies[2]);
    for (int k = 0; k < 120; k++) {
        tick_all();
        TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)), "returned while a body it touches still moved");
        still = k == 60 ? b3Body_GetPosition(guest.bodies[2]) : still;
    }
    /* Quiet itself (under SYNC_POLICY_QUIET_M over the last second): only its neighbour holds it. */
    TEST_ASSERT_TRUE_MESSAGE(apart_from(guest.bodies[2], still) < 0.002f, "box 2 never came to rest");
    stop_driving(&guest, 3);
    b3Body_EnableSleep(guest.bodies[3], true);
    for (int k = 0; k < 120 && seat_on_host(2) != BODY_SYNC_SEAT_HOST; k++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8(BODY_SYNC_SEAT_HOST, seat_on_host(2));
}

/* The host sets its copy of her resting box on her rest pose once and then leaves it where its
   own solver settles it within the drift bound: set back every tick, a copy its world balances a
   hair off her pose was pushed back out of the overlap each step, and the island around it never
   slept. A settle is stood in for by a move of the host's copy 0.2 mm aside (under the 0.42 mm
   bound); one past the bound is set back (the knock in the confirmation's test). */
static float rest_copy_set_back(bool planted) {
    settle_interaction();
    if (planted) {
        body_sync_plant_rest_replaced(host.sync);
    }
    drop_rest_word[2] = true;
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE_MESSAGE(tick_until_local(&guest, 2, 60), "she never took the box: the case is not met");
    put_away(&guest, 1);
    for (int k = 0; k < 120; k++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)) && speed_of(guest.bodies[2]) < 1e-3f, "her box is not hers at rest: the case is not met");
    TEST_ASSERT_TRUE_MESSAGE(apart(host.bodies[2], guest.bodies[2]) < 1e-4f, "the host's copy never stood on her rest pose: the case is not met");
    b3Vec3 p = b3Body_GetPosition(host.bodies[2]);
    b3Vec3 aside = {p.x + 0.0002f, p.y, p.z};
    b3Body_SetTransform(host.bodies[2], aside, b3Body_GetRotation(host.bodies[2]));
    for (int k = 0; k < 10; k++) {
        tick_all();
    }
    drop_rest_word[2] = false;
    return apart_from(host.bodies[2], aside);
}

static void test_the_hosts_copy_settled_within_the_bound_stays(void) {
    float moved = rest_copy_set_back(false);
    char what[96];
    snprintf(what, sizeof(what), "the host's copy settled 0.2 mm off her pose was moved %.6f m", (double)moved);
    TEST_ASSERT_TRUE_MESSAGE(moved < 1e-5f, what);
}

static void test_a_copy_set_back_every_tick_is_seen(void) {
    float moved = rest_copy_set_back(true);
    TEST_ASSERT_TRUE_MESSAGE(moved > 1e-4f, "the planted copy stayed aside: the check cannot see it");
}

/* Her character stands still against what she sees; in the host's world a box backed by a wall
   stands 4 mm into her pose, so the host's copy of her stands off it. Driven onto her pose it
   pressed the box every tick and the box never stayed asleep, as a pile her character leans on
   never did. Returns the ticks of the last 120 the box was awake. */
static int pressed_box_awake(bool planted) {
    settle_interaction();
    if (planted) {
        body_sync_plant_agent_pressed(host.sync);
    }
    const uint32_t her = BODIES - 1;
    grant(&guest, id_of(her), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[her], (b3Vec3){-6.0f, 0.2f, -6.0f}, b3Quat_identity);
    b3Body_EnableSleep(guest.bodies[her], false); /* a character's controller keeps her awake */
    for (int k = 0; k < 90; k++) {
        tick_all();
    }
    b3Vec3 at = b3Body_GetPosition(guest.bodies[her]);
    TEST_ASSERT_TRUE_MESSAGE(speed_of(guest.bodies[her]) < 1e-3f && apart(host.bodies[her], guest.bodies[her]) < 1e-3f, "she does not stand still on the host: the case is not met");
    b3BodyDef d = b3DefaultBodyDef();
    d.position = (b3Vec3){at.x + 0.5f + 0.3f, 0.5f, at.z};
    b3BodyId wall = b3CreateBody(host.world, &d);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull slab = b3MakeBoxHull(0.1f, 0.5f, 0.5f);
    b3CreateHullShape(wall, &shape, &slab.base);
    d.type = b3_dynamicBody;
    d.position = (b3Vec3){at.x + 0.4f - 0.004f, 0.2f, at.z};
    b3BodyId box = b3CreateBody(host.world, &d);
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    b3CreateHullShape(box, &shape, &cube.base);
    b3Body_SetTransform(host.bodies[her], (b3Vec3){at.x - 0.0045f, at.y, at.z}, b3Body_GetRotation(host.bodies[her]));
    int awake = 0;
    for (int k = 0; k < 240; k++) {
        tick_all();
        awake += k >= 120 && b3Body_IsAwake(box) ? 1 : 0;
    }
    float off = apart(host.bodies[her], guest.bodies[her]);
    char what[96];
    snprintf(what, sizeof(what), "the host's copy of her stands %.4f m off her pose", (double)off);
    TEST_ASSERT_TRUE_MESSAGE(off < 0.01f, what);
    b3DestroyBody(box);
    b3DestroyBody(wall);
    b3Body_EnableSleep(guest.bodies[her], true);
    return awake;
}

/* Nothing between her copy and her pose: the floor under it is no press against a move along it.
   The host's copy of her, set 4.5 mm off her pose and a hair above it (the floor's normal then has
   a share of the error), closes on it as a free copy does, to within a step of the copy grid (a
   still, awake owner's pose is followed only past one: SYNC_SOFT_HOLD_M). Returns how far apart
   they stand, horizontally, after 2 s. */
static float open_floor_gap(void) {
    settle_interaction();
    const uint32_t her = BODIES - 1;
    grant(&guest, id_of(her), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[her], (b3Vec3){-6.0f, 0.2f, -6.0f}, b3Quat_identity);
    b3Body_EnableSleep(guest.bodies[her], false);
    for (int k = 0; k < 90; k++) {
        tick_all();
    }
    b3Vec3 at = b3Body_GetPosition(guest.bodies[her]);
    TEST_ASSERT_TRUE_MESSAGE(speed_of(guest.bodies[her]) < 1e-3f && apart(host.bodies[her], guest.bodies[her]) < 1e-3f, "she does not stand still on the host: the case is not met");
    b3Body_SetTransform(host.bodies[her], (b3Vec3){at.x - 0.0045f, at.y + 0.0002f, at.z}, b3Body_GetRotation(host.bodies[her]));
    for (int k = 0; k < 120; k++) {
        tick_all();
    }
    b3Vec3 h = b3Body_GetPosition(host.bodies[her]), g = b3Body_GetPosition(guest.bodies[her]);
    b3Body_EnableSleep(guest.bodies[her], true);
    return sqrtf((h.x - g.x) * (h.x - g.x) + (h.z - g.z) * (h.z - g.z));
}

static void test_a_still_character_on_an_open_floor_closes_on_her_pose(void) {
    float gap = open_floor_gap();
    char what[96];
    snprintf(what, sizeof(what), "the host's copy of her stays %.5f m off her pose", (double)gap);
    TEST_ASSERT_TRUE_MESSAGE(gap <= SYNC_SOFT_HOLD_M, what);
}

static void test_a_still_character_held_off_its_pose_is_not_pressed_on(void) {
    int awake = pressed_box_awake(false);
    char what[96];
    snprintf(what, sizeof(what), "the box she stands against was awake %d of 120 ticks", awake);
    TEST_ASSERT_TRUE_MESSAGE(awake == 0, what);
}

static void test_a_character_planted_to_press_keeps_the_box_awake(void) {
    TEST_ASSERT_TRUE_MESSAGE(pressed_box_awake(true) > 60, "the planted press let the box sleep: the check cannot see the press");
}

/* She returns box 2 at rest while box 3, still hers (its word dropped), lies on it. Box 2 stays
   dynamic while her box leans on it; planted to enter the rest hold at once, it is pinned and keeps
   the contacts box 3 rests on. Turned kinematic (planted), it dropped them and Box3D built them anew
   without their impulses, a jolt that set a leaning pile of hers sliding (the stand's rest breaks).
   Returns whether box 2 was held after the return, and box 3's fastest speed and largest move in a
   tick over the next 60 ticks. */
typedef struct lean_run {
    bool held;
    float leaner_speed;
    float leaner_step;
} lean_run_t;

static lean_run_t return_under_her_lean(bool hold_at_once, bool hold_kinematic) {
    settle_interaction();
    if (hold_at_once) {
        body_sync_plant_return_drops_lean(guest.sync);
    }
    if (hold_kinematic) {
        body_sync_plant_hold_kinematic(guest.sync);
    }
    place_everywhere(3, 2.0f, 0.6f, 0.0f); /* on box 2 */
    for (int k = 0; k < 30; k++) {
        tick_all();
    }
    drop_rest_word[3] = true;
    hand(&guest, 1, 2.0f, 0.5f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    for (int k = 0; k < 60 && !(body_sync_is_local(guest.sync, id_of(2)) && body_sync_is_local(guest.sync, id_of(3))); k++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)) && body_sync_is_local(guest.sync, id_of(3)), "she never took both boxes: the case is not met");
    put_away(&guest, 1);
    lean_run_t run = {0};
    bool returned = false;
    for (int k = 0; k < 300 && !returned; k++) {
        tick_all();
        returned = !body_sync_is_local(guest.sync, id_of(2));
    }
    TEST_ASSERT_TRUE_MESSAGE(returned && body_sync_is_local(guest.sync, id_of(3)), "box 2 never went back with box 3 still hers: the case is not met");
    for (int k = 0; k < 60; k++) {
        b3Vec3 was = b3Body_GetPosition(guest.bodies[3]);
        tick_all();
        run.held = run.held || held_still(guest.bodies[2]);
        run.leaner_speed = fmaxf(run.leaner_speed, speed_of(guest.bodies[3]));
        run.leaner_step = fmaxf(run.leaner_step, apart_from(guest.bodies[3], was));
    }
    drop_rest_word[3] = false;
    return run;
}

/* Box 2 rests as a copy on the guest, pinned (all locks, no mass), its owner's locks `locked` when
   the pin began; the owner then sets them free while the copy stays pinned. */
static bool pinned_copy(b3BodyId body) {
    b3MotionLocks l = b3Body_GetMotionLocks(body);
    return b3Body_GetType(body) == b3_dynamicBody && b3Body_GetMass(body) == 0.0f && l.linearX && l.linearY && l.linearZ && l.angularX &&
           l.angularY && l.angularZ;
}

/* A guest's flight (held until settled) is its owner's to drive: while the guest owns it and it
   rests, the other guest's copy is driven, never pinned. Returns whether it was pinned, and the
   ticks the case held (owned, at rest). */
static bool flight_at_rest_pinned(bool planted, int *at_rest) {
    settle_interaction();
    if (planted) {
        body_sync_plant_rest_held_on_flights(other.sync);
    }
    grant(&guest, id_of(2), BODY_SYNC_HOLD_UNTIL_SETTLED);
    b3Body_SetLinearVelocity(guest.bodies[2], (b3Vec3){0.0f, 1.5f, 0.0f});
    bool pinned = false;
    *at_rest = 0;
    for (int k = 0; k < 240; k++) {
        tick_all();
        if (seat_on_host(2) == GUEST && speed_of(guest.bodies[2]) < 1e-3f) {
            (*at_rest)++;
            pinned = pinned || pinned_copy(other.bodies[2]);
        }
    }
    return pinned;
}

static void test_a_flight_at_rest_is_never_pinned(void) {
    int at_rest = 0;
    bool pinned = flight_at_rest_pinned(false, &at_rest);
    TEST_ASSERT_TRUE_MESSAGE(at_rest > 0, "the flight was never at rest while the guest owned it: the case is not met");
    TEST_ASSERT_FALSE_MESSAGE(pinned, "the other guest's copy of a flight at rest was pinned");
}

static void test_a_flight_pinned_by_a_planted_rest_hold_is_seen(void) {
    int at_rest = 0;
    TEST_ASSERT_TRUE_MESSAGE(flight_at_rest_pinned(true, &at_rest), "the planted rest hold never pinned the flight: the check cannot see the defect");
}

static void pin_box_2_with_owner_locks(b3MotionLocks locked) {
    settle_interaction();
    b3Body_SetMotionLocks(host.bodies[2], locked);
    /* Moved, so its copy leaves the hold, takes the owner's locks and is pinned anew with them. */
    b3Body_SetLinearVelocity(host.bodies[2], (b3Vec3){0.0f, 0.0f, -0.8f});
    for (int k = 0; k < 150; k++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(pinned_copy(guest.bodies[2]), "box 2 never rested pinned on the guest: the case is not met");
    b3Body_SetMotionLocks(host.bodies[2], (b3MotionLocks){0});
    b3Body_SetAwake(host.bodies[2], true);
    for (int k = 0; k < 60; k++) {
        tick_all();
    }
}

static float spin_inertia(b3BodyId body) {
    b3Matrix3 i = b3Body_GetLocalRotationalInertia(body);
    return fminf(i.cx.x, fminf(i.cy.y, i.cz.z));
}

/* Pinned while its rotation was fixed (Box3D zeroes a fixed rotation's inertia), box 2 is taken
   after its owner freed rotation: it turns with the shapes' inertia, never the zero of the pin. */
static void test_a_pinned_copy_freed_of_its_rotation_lock_turns_when_taken(void) {
    pin_box_2_with_owner_locks((b3MotionLocks){.angularX = true, .angularY = true, .angularZ = true});
    grant(&guest, id_of(2), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3MotionLocks l = b3Body_GetMotionLocks(guest.bodies[2]);
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)) && !l.angularX && !l.angularY && !l.angularZ,
                             "box 2 was not taken with its rotation free: the case is not met");
    char what[96];
    snprintf(what, sizeof(what), "box 2 turns free with inertia %.5f kg m2", (double)spin_inertia(guest.bodies[2]));
    TEST_ASSERT_TRUE_MESSAGE(spin_inertia(guest.bodies[2]) > 0.0f, what);
}

/* The world outlives the seam: a copy pinned when its seam is destroyed keeps its own mass and locks. */
static void test_a_destroyed_seam_leaves_no_copy_pinned(void) {
    pin_box_2_with_owner_locks((b3MotionLocks){0});
    TEST_ASSERT_TRUE_MESSAGE(pinned_copy(guest.bodies[2]), "box 2 left the pin: the case is not met");
    body_sync_destroy(guest.sync);
    guest.sync = NULL;
    char what[96];
    snprintf(what, sizeof(what), "box 2 left with mass %.3f kg, pinned %d", (double)b3Body_GetMass(guest.bodies[2]), pinned_copy(guest.bodies[2]));
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetMass(guest.bodies[2]) > 0.0f && !pinned_copy(guest.bodies[2]) && spin_inertia(guest.bodies[2]) > 0.0f, what);
}

static void test_a_body_she_leans_on_stays_dynamic_at_the_return(void) {
    lean_run_t run = return_under_her_lean(false, false);
    char what[112];
    snprintf(what, sizeof(what), "box 2 held under her box: %d; box 3 then reached %.4f m/s", run.held, (double)run.leaner_speed);
    TEST_ASSERT_TRUE_MESSAGE(!run.held && run.leaner_speed < 0.05f, what);
}

static void test_a_box_on_a_copy_entering_the_hold_stays_at_rest(void) {
    lean_run_t run = return_under_her_lean(true, false);
    char what[112];
    snprintf(what, sizeof(what), "held %d; box 3 reached %.4f m/s and moved %.5f m in a tick", run.held, (double)run.leaner_speed, (double)run.leaner_step);
    TEST_ASSERT_TRUE_MESSAGE(run.held && run.leaner_speed < 0.05f && run.leaner_step < 1e-4f, what);
}

/* Box 3, hers, stands tilted against box 2's side: a lean held by friction at both contacts. She
   releases box 2, which enters the rest hold under the lean. Pinned, it keeps the contact
   box 3 leans on; turned kinematic (planted), it dropped it, and the contact Box3D built anew had no
   impulse to hold the lean for a step: box 3 slid. A static slab backs box 2, so the lean cannot push
   it away. Returns box 3's tilt before the release, whether box 2 was held, and box 3's fastest speed
   and largest move in a tick over the next 60 ticks. */
/* A lean that kept its contacts does not move: under the solver's noise, far below a slide. */
#define LEAN_HELD_SPEED 1e-3f

typedef struct lean_pile {
    float tilt;
    lean_run_t run;
} lean_pile_t;

static lean_pile_t release_under_a_leaning_box(bool hold_kinematic) {
    settle_interaction();
    if (hold_kinematic) {
        body_sync_plant_hold_kinematic(guest.sync);
    }
    side_t *sides[] = {&host, &guest, &other};
    b3BodyId slabs[3];
    for (int k = 0; k < 3; k++) {
        b3BodyDef d = b3DefaultBodyDef();
        d.position = (b3Vec3){1.75f, 0.5f, 0.0f}; /* box 2's back face, so the lean cannot push it away */
        slabs[k] = b3CreateBody(sides[k]->world, &d);
        b3ShapeDef shape = b3DefaultShapeDef();
        b3BoxHull slab = b3MakeBoxHull(0.05f, 0.5f, 0.5f);
        b3CreateHullShape(slabs[k], &shape, &slab.base);
    }
    b3Quat tilted = b3MakeQuatFromAxisAngle((b3Vec3){0.0f, 0.0f, 1.0f}, -0.6f);
    for (int k = 0; k < 3; k++) {
        b3Body_SetTransform(sides[k]->bodies[3], (b3Vec3){2.48f, 0.279f, 0.0f}, tilted);
        b3Body_SetAwake(sides[k]->bodies[3], true);
    }
    for (int k = 0; k < 120; k++) {
        tick_all();
    }
    lean_pile_t pile = {0};
    b3Quat q = b3Body_GetRotation(guest.bodies[3]);
    pile.tilt = 2.0f * acosf(fminf(1.0f, fabsf(q.s)));
    grant(&guest, id_of(3), BODY_SYNC_HOLD_UNTIL_RELEASE);
    grant(&guest, id_of(2), BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int k = 0; k < 30; k++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, id_of(2)));
    bool returned = false;
    for (int k = 0; k < 120 && !returned; k++) {
        tick_all();
        returned = !body_sync_is_local(guest.sync, id_of(2));
    }
    TEST_ASSERT_TRUE_MESSAGE(returned && body_sync_is_local(guest.sync, id_of(3)), "box 2 never went back with box 3 still hers: the case is not met");
    for (int k = 0; k < 60; k++) {
        b3Vec3 was = b3Body_GetPosition(guest.bodies[3]);
        tick_all();
        pile.run.held = pile.run.held || held_still(guest.bodies[2]);
        pile.run.leaner_speed = fmaxf(pile.run.leaner_speed, speed_of(guest.bodies[3]));
        pile.run.leaner_step = fmaxf(pile.run.leaner_step, apart_from(guest.bodies[3], was));
    }
    for (int k = 0; k < 3; k++) {
        b3DestroyBody(slabs[k]);
    }
    return pile;
}

static void test_a_box_leaning_on_a_copy_entering_the_hold_stays(void) {
    lean_pile_t pile = release_under_a_leaning_box(false);
    char what[128];
    snprintf(what, sizeof(what), "tilt %.3f rad, held %d; box 3 reached %.4f m/s and moved %.5f m in a tick", (double)pile.tilt, pile.run.held,
             (double)pile.run.leaner_speed, (double)pile.run.leaner_step);
    TEST_ASSERT_TRUE_MESSAGE(pile.tilt > 0.1f && pile.run.held, what);
    TEST_ASSERT_TRUE_MESSAGE(pile.run.leaner_speed < LEAN_HELD_SPEED, what);
}

static void test_a_hold_planted_kinematic_jolts_the_box_leaning_on_it(void) {
    lean_pile_t pile = release_under_a_leaning_box(true);
    char what[128];
    snprintf(what, sizeof(what), "tilt %.3f rad, held %d; box 3 reached %.4f m/s and moved %.5f m in a tick", (double)pile.tilt, pile.run.held,
             (double)pile.run.leaner_speed, (double)pile.run.leaner_step);
    TEST_ASSERT_TRUE_MESSAGE(pile.tilt > 0.1f && pile.run.held, what);
    TEST_ASSERT_TRUE_MESSAGE(pile.run.leaner_speed >= LEAN_HELD_SPEED, what);
}

/* A body the host's agent sets going is the host's until it rests: a guest's touch never takes it. */
static void test_what_the_hosts_agent_sets_going_stays_the_hosts(void) {
    settle_interaction();
    b3Body_SetTransform(host.bodies[BODIES - 1], (b3Vec3){2.0f, 0.2f, 0.6f}, b3Quat_identity);
    drive(&host, BODIES - 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    hand(&guest, 1, 1.4f, -0.3f);
    for (int k = 0; k < 10; k++) {
        tick_all();
    }
    drive(&guest, 1, (b3Vec3){1.0f, 0.0f, 0.0f});
    for (int k = 0; k < 60; k++) {
        tick_all();
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(BODY_SYNC_SEAT_HOST, seat_on_host(2), "a guest took a body the host's agent set going");
    }
    TEST_ASSERT_TRUE_MESSAGE(apart_from(guest.bodies[1], b3Body_GetPosition(guest.bodies[2])) < 0.5f, "the hand never reached the box");
}

/* A body owned by interaction takes only a body at rest at its owner: one its owner moves was set
   going by someone else. */
static void test_an_owned_body_never_takes_a_moving_one(void) {
    settle_interaction();
    place_everywhere(3, 2.0f, 0.2f, -0.7f);
    for (int k = 0; k < 30; k++) {
        tick_all();
    }
    drive(&host, 3, (b3Vec3){0.0f, 0.0f, -0.3f});
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.2f});
    bool met = false;
    for (int k = 0; k < 90; k++) {
        tick_all();
        met = met || apart(guest.bodies[2], guest.bodies[3]) < 0.45f;
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(BODY_SYNC_SEAT_HOST, seat_on_host(3), "an owned body took one its owner moves");
    }
    TEST_ASSERT_TRUE_MESSAGE(met, "the owned box never met the moving one");
    TEST_ASSERT_EQUAL_UINT8(GUEST, seat_on_host(2));
}

/* A guest's throw that hits a body it may not take (the heavy box, a character, the other guest's
   box) is judged by the host, as under the host policy: it comes back to the host at the hit, long
   before it rests, and the body it hit keeps its owner. */
static void test_a_throw_into_an_untakable_body_returns_to_the_host(void) {
    const uint32_t box = 5, targets[3] = {BODIES - 2, BODIES - 1, 7};
    const uint8_t owners[3] = {BODY_SYNC_SEAT_HOST, BODY_SYNC_SEAT_HOST, OTHER};
    const char *names[3] = {"the heavy box", "a character", "the other guest's box"};
    for (int k = 0; k < 3; k++) {
        settle_interaction();
        const uint32_t hit = targets[k];
        place_everywhere(hit, 3.0f, 0.2f, -2.0f);
        place_everywhere(box, 1.5f, 0.2f, -2.0f);
        for (int i = 0; i < 30; i++) {
            tick_all();
        }
        if (owners[k] == OTHER) {
            grant(&other, id_of(hit), BODY_SYNC_HOLD_UNTIL_RELEASE);
        }
        grant(&guest, id_of(box), BODY_SYNC_HOLD_UNTIL_SETTLED);
        b3Body_SetLinearVelocity(guest.bodies[box], (b3Vec3){6.0f, 0.0f, 0.0f});
        int met = -1, back = -1;
        char what[128];
        for (int i = 0; i < 90 && back < 0; i++) {
            tick_all();
            met = met < 0 && apart(guest.bodies[box], guest.bodies[hit]) < 0.45f ? i : met;
            back = met >= 0 && seat_on_host(box) == BODY_SYNC_SEAT_HOST ? i : back;
            snprintf(what, sizeof(what), "the throw took %s", names[k]);
            TEST_ASSERT_EQUAL_UINT8_MESSAGE(owners[k], seat_on_host(hit), what);
        }
        snprintf(what, sizeof(what), "the throw never met %s", names[k]);
        TEST_ASSERT_TRUE_MESSAGE(met >= 0, what);
        /* The hit's step, its collect's return and the record's arrival share one tick here. */
        snprintf(what, sizeof(what), "the throw stayed the thrower's %d ticks after it hit %s", back < 0 ? 90 - met : back - met, names[k]);
        TEST_ASSERT_TRUE_MESSAGE(back >= 0 && back - met <= 2, what);
    }
}

/* A take names a body: the host grants it only where its own world shows one of the claimant's
   agents touching it. Claims of far bodies no agent of the guest's is near are refused; a take of
   the body her hand touches is granted. */
static void test_a_take_of_a_body_no_agent_touches_is_refused(void) {
    settle_interaction();
    hand(&guest, 1, 2.0f, 0.6f);
    for (int k = 0; k < 10; k++) {
        tick_all();
    }
    /* This case tests the host's gate on takes, not the guest's own: the forger's takes run ahead in
       its seat's one count, so the seam's own takes after them read as copies, and the near take
       below is forged in the same count. A real hand's take is granted in
       test_a_take_at_the_edge_of_its_reach_is_granted. */
    uint16_t sequence = 900;
    for (uint32_t i = 16; i < 32; i++) {
        stub_record_t r = {.type = STUB_REC_CLAIM, .id = id_of(i), .hold = BODY_SYNC_HOLD_UNTIL_REST, .sequence = sequence++};
        uint32_t size = stub_wire_put_record(&r, packet, sizeof(packet));
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_record(host.sync, GUEST, tick_no, packet, size));
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(BODY_SYNC_SEAT_HOST, seat_on_host(i), "a forged take of a far body was granted");
    }
    body_sync_traffic_t t;
    body_sync_traffic(host.sync, GUEST, &t);
    TEST_ASSERT_EQUAL_UINT32(16, t.take_refusals);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    for (int k = 0; k < 60 && seat_on_host(2) != GUEST; k++) {
        tick_all();
        stub_record_t r = {.type = STUB_REC_CLAIM, .id = id_of(2), .hold = BODY_SYNC_HOLD_UNTIL_REST, .sequence = sequence++};
        uint32_t size = stub_wire_put_record(&r, packet, sizeof(packet));
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_record(host.sync, GUEST, tick_no, packet, size));
    }
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(GUEST, seat_on_host(2), "the take of the body the hand touches was refused");
}

/* One tick with the guest's records to the host held back while `hold`: its take waits as long
   as the test says, the host's states reaching it, and acknowledged, meanwhile. */
static void tick_holding(bool hold) {
    tick_no++;
    step(&host);
    step(&guest);
    step(&other);
    state(&host, &guest);
    state(&host, &other);
    state(&guest, &host);
    state(&other, &host);
    records(&host, &guest);
    records(&host, &other);
    if (!hold) {
        records(&guest, &host);
    }
    records(&other, &host);
}

static b3Vec3 drawn_at(const side_t *s, uint32_t i) {
    float offset[3], turn[4];
    TEST_ASSERT_TRUE(body_sync_render_offset(s->sync, id_of(i), offset, turn));
    b3Vec3 p = b3Body_GetPosition(s->bodies[i]);
    return (b3Vec3){p.x + offset[0], p.y + offset[1], p.z + offset[2]};
}

static float distance_of(b3Vec3 a, b3Vec3 b) { return sqrtf((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

/* The hand takes a box; while its claim waits up to `wait` ticks, the host's character sets the
   box going from behind, so the host refuses the take, and the hand presses on. The refusals of
   the hand's takes while the host's agent holds the box. */
static uint32_t refused_take(uint32_t wait) {
    settle_interaction();
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    bool taken = false;
    for (int k = 0; k < 60 && !taken; k++) {
        tick_holding(true);
        taken = body_sync_is_local(guest.sync, id_of(2));
    }
    TEST_ASSERT_TRUE_MESSAGE(taken, "the hand never took the box");
    /* The host's character pushes the box along x from behind, the hand presses its side and
       keeps up with it. */
    b3Vec3 box = b3Body_GetPosition(host.bodies[2]);
    b3Body_SetTransform(host.bodies[BODIES - 1], (b3Vec3){box.x - 0.45f, 0.2f, box.z}, b3Quat_identity);
    drive(&host, BODIES - 1, (b3Vec3){1.5f, 0.0f, 0.0f});
    stop_driving(&guest, 1);
    drive(&guest, 1, (b3Vec3){1.5f, 0.0f, -0.3f});
    /* The guest's records reach the host once every `wait` ticks: each take waits up to that. */
    body_sync_traffic_t t;
    body_sync_authority_t a;
    bool active = false, ended = false;
    uint32_t before = 0, refusals = 0;
    for (uint32_t k = 0; k < 150; k++) {
        tick_holding(k % wait != wait - 1u);
        TEST_ASSERT_TRUE(body_sync_authority(host.sync, id_of(2), &a));
        bool now = a.seat == BODY_SYNC_SEAT_HOST && a.hold == BODY_SYNC_HOLD_UNTIL_REST;
        body_sync_traffic(host.sync, GUEST, &t);
        if (now && !active) {
            before = t.take_refusals;
        }
        ended = ended || (active && !now);
        active = active || now;
        if (active && !ended) {
            refusals = t.take_refusals - before;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(active, "the host's character never set the box going");
    return refusals;
}

/* The host counts each rare group as known once the packet that carried it arrived. A take that
   waits drops the host's states of its body (it simulates the body itself), so a guest that also
   dropped their groups would hold the hold from before its take once refused, and take the box
   the host's agent sets going again at every touch. */
static void test_a_refused_take_is_not_repeated(void) {
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, refused_take(20), "a take the host refused for its own agent's push was sent again");
}

/* A refused take hands the box to the host's picture without a visible jump, however far the
   take carried it. Bound: the render offset's release of that placement, a tenth of it a tick
   (README "Playback", the render offset), beyond the owner's own move. */
static void test_a_refused_take_does_not_jump(void) {
    /* The host's copy of the hand plays 20 ticks behind: while the take waits, the hand carries the
       box away on the guest and the host's world still holds it where its character touched it. */
    playback_delay = 20;
    settle_interaction();
    playback_delay = 1;
    hand(&guest, 1, 1.4f, 0.0f);
    drive(&guest, 1, (b3Vec3){4.0f, 0.0f, 0.0f});
    bool taken = false;
    for (int k = 0; k < 60 && !taken; k++) {
        tick_holding(true);
        taken = body_sync_is_local(guest.sync, id_of(2));
    }
    TEST_ASSERT_TRUE_MESSAGE(taken, "the hand never took the box");
    b3Vec3 box = b3Body_GetPosition(host.bodies[2]);
    b3Body_SetTransform(host.bodies[BODIES - 1], (b3Vec3){box.x, 0.2f, box.z - 0.45f}, b3Quat_identity);
    drive(&host, BODIES - 1, (b3Vec3){0.0f, 0.0f, 0.5f});
    b3Vec3 drawn = drawn_at(&guest, 2), owner = b3Body_GetPosition(host.bodies[2]), body = b3Body_GetPosition(guest.bodies[2]);
    float owner_moved = 0.0f, jump = 0.0f, placed = 0.0f;
    bool refused = false;
    for (uint32_t k = 0; k < 150; k++) {
        tick_holding(k < 40u);
        b3Vec3 d = drawn_at(&guest, 2), o = b3Body_GetPosition(host.bodies[2]), p = b3Body_GetPosition(guest.bodies[2]);
        /* The copy plays a tick behind: its owner's move is this tick's or the one before. */
        float moved = distance_of(o, owner), allowed = moved > owner_moved ? moved : owner_moved;
        float j = distance_of(d, drawn) - allowed;
        jump = j > jump ? j : jump;
        placed = distance_of(p, body) > placed ? distance_of(p, body) : placed;
        drawn = d;
        owner = o;
        body = p;
        owner_moved = moved;
        refused = refused || (k >= 40u && !body_sync_is_local(guest.sync, id_of(2)));
    }
    TEST_ASSERT_TRUE_MESSAGE(refused, "the host never refused the take");
    TEST_ASSERT_TRUE_MESSAGE(placed > 1.0f, "the refusal never placed the box a metre off, where a tenth of it passes the law's 2 cm");
    TEST_ASSERT_TRUE_MESSAGE(jump <= 0.1f * placed + 1e-3f, "the refused take's drawn pose jumped");
}

/* Only a walk this side's own body starts wakes a resting heap whole: a soft copy flying at a row
   of resting copies 1 cm apart frees the one it comes at, not the row behind it, which a walk
   through the touch distance would free in the same apply. */
static void test_a_soft_copy_does_not_wake_a_heap_whole(void) {
    layer_on();
    const float row[3] = {-0.95f, -1.36f, -1.77f};
    for (uint32_t k = 0; k < 3; k++) {
        place_everywhere(2u + k, row[k], 0.2f, 0.0f);
    }
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    for (uint32_t k = 0; k < 3; k++) {
        TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(2u + k, 1)), "the row was not resting in the hold");
    }
    grant(&guest, body_sync_id_make(1, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[1], (b3Vec3){0.6f, 0.2f, 0.0f}, b3Quat_identity);
    int asleep = 0;
    for (int i = 0; i < 7; i++) {
        tick_driving((b3Vec3){-3.0f, 0.0f, 0.0f}, &asleep); /* into body 0 and on: soft, slower than a flight */
    }
    bool reached = false;
    for (int i = 0; i < 40 && !reached; i++) {
        tick_driving((b3Vec3){0.0f, 0.0f, 0.0f}, &asleep);
        reached = body_sync_is_predicted(guest.sync, body_sync_id_make(2, 1));
        if (reached) {
            TEST_ASSERT_FALSE_MESSAGE(body_sync_is_predicted(guest.sync, body_sync_id_make(4, 1)), "a soft copy woke the resting row whole");
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(reached, "the flying copy never reached the row");
}

/* The host's take-back goes on from its own simulation of the body: its pose does not move at
   the reclaim, though the guest's newest state of the moving body is elsewhere. */
static void test_a_take_back_goes_on_from_the_hosts_own_pose(void) {
    character_category = 0x2;
    playback_delay = 6; /* the host's copy plays well behind the guest's newest state */
    settle_interaction();
    character_category = 0;
    playback_delay = 1;
    b3ShapeId shape;
    b3Body_GetShapes(host.bodies[BODIES - 1], &shape, 1);
    b3Filter f = b3Shape_GetFilter(shape);
    f.categoryBits = 0x2;
    b3Shape_SetFilter(shape, f, true);
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    for (int k = 0; k < 10; k++) {
        tick_all();
    }
    b3Vec3 box = b3Body_GetPosition(host.bodies[2]);
    b3Body_SetTransform(host.bodies[BODIES - 1], (b3Vec3){box.x, 0.2f, box.z - 0.7f}, b3Quat_identity);
    drive(&host, BODIES - 1, (b3Vec3){0.0f, 0.0f, 1.5f});
    bool back = false;
    for (int k = 0; k < 60 && !back; k++) {
        tick_all();
        back = seat_on_host(2) == BODY_SYNC_SEAT_HOST;
    }
    TEST_ASSERT_TRUE_MESSAGE(back, "the host's character never took the box back");
    b3Vec3 before = b3Body_GetPosition(host.bodies[2]);
    body_sync_apply(host.sync, ++tick_no);
    TEST_ASSERT_TRUE_MESSAGE(apart_from(host.bodies[2], before) < 1e-3f, "the take-back moved the host's body");
}

/* The take-back of a body the guest drives fast: the host's copy plays the playback delay behind
   the guest's newest state, and a take-back placed there would jump the host's body that far. */
static void test_a_take_back_of_a_fast_body_keeps_the_hosts_pose(void) {
    character_category = 0x2;
    playback_delay = 6;
    settle_interaction();
    character_category = 0;
    playback_delay = 1;
    b3ShapeId shape;
    b3Body_GetShapes(host.bodies[BODIES - 1], &shape, 1);
    b3Filter f = b3Shape_GetFilter(shape);
    f.categoryBits = 0x2;
    b3Shape_SetFilter(shape, f, true);
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    stop_driving(&guest, 1);
    drive(&guest, 2, (b3Vec3){0.0f, 0.0f, -2.5f});
    for (int k = 0; k < 6; k++) {
        tick_all();
    }
    b3Vec3 box = b3Body_GetPosition(host.bodies[2]);
    b3Body_SetTransform(host.bodies[BODIES - 1], (b3Vec3){box.x, 0.2f, box.z - 0.6f}, b3Quat_identity);
    drive(&host, BODIES - 1, (b3Vec3){0.0f, 0.0f, 1.5f});
    bool back = false;
    for (int k = 0; k < 60 && !back; k++) {
        tick_all();
        back = seat_on_host(2) == BODY_SYNC_SEAT_HOST;
    }
    TEST_ASSERT_TRUE_MESSAGE(back, "the host's character never took the box back");
    TEST_ASSERT_TRUE_MESSAGE(apart_from(host.bodies[2], b3Body_GetPosition(guest.bodies[2])) > 0.1f, "the host's copy was not behind the guest's newest state");
    b3Vec3 before = b3Body_GetPosition(host.bodies[2]);
    body_sync_apply(host.sync, ++tick_no);
    TEST_ASSERT_TRUE_MESSAGE(apart_from(host.bodies[2], before) < 1e-3f, "the take-back of a fast body moved the host's body");
}

/* Where bodies two guests own by interaction touch, the host takes both back. */
static void test_the_host_takes_back_two_guests_touching_bodies(void) {
    settle_interaction();
    hand(&guest, 0, 1.55f, 1.0f);
    hand(&other, 5, 3.45f, 1.0f);
    drive(&guest, 0, (b3Vec3){1.0f, 0.0f, 0.0f});
    drive(&other, 5, (b3Vec3){-1.0f, 0.0f, 0.0f});
    body_sync_traffic_t g, o;
    bool both = false;
    for (int k = 0; k < 90 && !both; k++) {
        tick_all();
        body_sync_traffic(host.sync, GUEST, &g);
        body_sync_traffic(host.sync, OTHER, &o);
        both = g.reclaims > 0 && o.reclaims > 0;
    }
    TEST_ASSERT_TRUE_MESSAGE(g.takes > 0 && o.takes > 0, "a guest never took its box");
    TEST_ASSERT_TRUE_MESSAGE(both, "the host left two guests' touching bodies with them");
}

/* How deep a held body (kinematic or pinned) lies inside `body` as its last step's contacts saw it, in metres. */
static float kinematic_depth_in(b3BodyId body) {
    float deepest = 0.0f;
    b3ContactData contacts[16];
    int n = b3Body_GetContactData(body, contacts, 16);
    for (int k = 0; k < n; k++) {
        b3BodyId a = b3Shape_GetBody(contacts[k].shapeIdA), b = b3Shape_GetBody(contacts[k].shapeIdB);
        b3BodyId them = B3_ID_EQUALS(a, body) ? b : a;
        for (int m = 0; m < contacts[k].manifoldCount && held_still(them); m++) {
            for (int p = 0; p < contacts[k].manifolds[m].pointCount; p++) {
                deepest = fmaxf(deepest, -contacts[k].manifolds[m].points[p].separation);
            }
        }
    }
    return deepest;
}

/* One tick with the guest's body `c` run along x at `run` before its step, as a controller does
   (the rest of its velocity left to the world); none when `run` is NULL. */
static void tick_running(uint32_t c, const float *run) {
    tick_no++;
    step(&host);
    body_sync_apply(guest.sync, tick_no);
    if (run) {
        b3Vec3 v = b3Body_GetLinearVelocity(guest.bodies[c]);
        b3Body_SetLinearVelocity(guest.bodies[c], (b3Vec3){*run, v.y, v.z});
    }
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    body_sync_collect(guest.sync, tick_no);
    step(&other);
    state(&host, &guest);
    state(&guest, &host);
    records(&guest, &host);
    records(&host, &guest);
}

/* This guest's character runs into a row of resting light copies, and her own copy on the host
   pushes them past the flight speed. Here her push already moved them, soft; driven kinematic
   along the owner's older path while still against her, they would be placed inside her and
   fling her. Derived bounds: nothing she meets moves faster than her run, and Box3D pushes a
   body out of an overlap at no more than its contact speed (3 m/s), so she never passes their
   sum; no driven copy lies in her deeper than Box3D's linear slop, the depth of a resting
   contact. */
static void test_a_run_into_copies_its_own_push_sets_flying_does_not_fling_her(void) {
    const uint32_t c = BODIES - 1, row[4] = {1, 2, 3, 4};
    const float run = 6.0f, contact_speed = 3.0f;
    playback_delay = 6; /* the host's picture plays well behind her own pushes */
    layer_on();
    playback_delay = 1;
    for (int k = 0; k < 4; k++) {
        place_everywhere(row[k], 2.0f + 0.41f * (float)k, 0.2f, -3.0f);
    }
    place_everywhere(c, 1.4f, 0.2f, -3.0f);
    for (int i = 0; i < 150; i++) {
        tick_all();
    }
    grant(&guest, id_of(c), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    bool flew = false;
    float fastest = 0.0f, deepest = 0.0f;
    for (int i = 0; i < 45; i++) {
        tick_running(c, &run);
        fastest = fmaxf(fastest, speed_of(guest.bodies[c]));
        deepest = fmaxf(deepest, kinematic_depth_in(guest.bodies[c]));
        for (int k = 0; k < 4; k++) {
            flew = flew || speed_of(host.bodies[row[k]]) >= SYNC_SOFT_FLIGHT_SPEED;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(flew, "her copy on the host never set the row flying: the case is not met");
    char what[96];
    snprintf(what, sizeof(what), "her character was flung to %.2f m/s", (double)fastest);
    TEST_ASSERT_TRUE_MESSAGE(fastest <= run + contact_speed, what);
    snprintf(what, sizeof(what), "a kinematic copy lay %.4f m inside her", (double)deepest);
    TEST_ASSERT_TRUE_MESSAGE(deepest <= B3_LINEAR_SLOP, what);
}

/* A copy far from this guest's standing character, out of every reach and mark, whose owner
   flies straight through where she stands: on the host her copy is filtered out of its way, so
   only this side's older owner path crosses her. Driven along that path it would be placed and
   swept into her; it is never inside her deeper than Box3D's linear slop. */
static void test_a_flying_copys_path_through_her_never_places_it_inside_her(void) {
    const uint32_t c = BODIES - 1, flyer = 1;
    playback_delay = 6;
    layer_on();
    playback_delay = 1;
    place_everywhere(flyer, 1.0f, 0.2f, -3.0f);
    place_everywhere(c, 4.0f, 0.2f, -3.0f);
    b3ShapeId shape;
    b3Body_GetShapes(host.bodies[c], &shape, 1);
    b3Filter f = b3Shape_GetFilter(shape);
    f.categoryBits = 0x4u;
    b3Shape_SetFilter(shape, f, true);
    b3Body_GetShapes(host.bodies[flyer], &shape, 1);
    f = b3Shape_GetFilter(shape);
    f.maskBits = ~0x4ull;
    b3Shape_SetFilter(shape, f, true);
    for (int i = 0; i < 150; i++) {
        tick_all();
    }
    grant(&guest, id_of(c), BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    drive(&host, flyer, (b3Vec3){8.0f, 0.0f, 0.0f});
    float deepest = 0.0f;
    for (int i = 0; i < 60; i++) {
        tick_running(c, NULL);
        deepest = fmaxf(deepest, kinematic_depth_in(guest.bodies[c]));
    }
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetPosition(host.bodies[flyer]).x > 5.0f, "the owner never flew past where she stood: the case is not met");
    char what[96];
    snprintf(what, sizeof(what), "a kinematic copy lay %.4f m inside her", (double)deepest);
    TEST_ASSERT_TRUE_MESSAGE(deepest <= B3_LINEAR_SLOP, what);
}

/* Another guest's throw, held until it settles, flies through where this guest's character
   stands; on the thrower her copy is filtered out of its way, so the owner's path crosses her.
   It strikes her here, never passes through her. Derived bound: the two cubes' inscribed spheres
   (0.2 m each) overlap no deeper than the cubes do, and the flight reaches at most one step of
   travel (v dt) plus Box3D's linear slop into her before the contact acts, so their centres stay
   0.4 m less that apart. The host holds the throw dynamic with the character bits on. */
static void test_another_seats_throw_never_passes_through_this_sides_character(void) {
    const uint32_t c = BODIES - 1, flyer = 1;
    const float speed = 8.0f, inner = 0.2f, dt = 1.0f / 60.0f;
    const uint64_t her_bits = 0x1u;
    character_category = her_bits;
    layer_on();
    character_category = 0;
    side_t *sides[3] = {&host, &guest, &other};
    for (int k = 0; k < 3; k++) {
        for (uint32_t b = 0; b < BODIES; b++) {
            b3ShapeId shape;
            b3Body_GetShapes(sides[k]->bodies[b], &shape, 1);
            b3Filter f = b3Shape_GetFilter(shape);
            f.categoryBits = b == c ? her_bits : 0x2u;
            if (sides[k] == &other && b == flyer) {
                f.maskBits = ~her_bits;
            }
            b3Shape_SetFilter(shape, f, true);
        }
    }
    place_everywhere(flyer, 1.0f, 0.2f, -3.0f);
    place_everywhere(c, 4.0f, 0.2f, -3.0f);
    for (int i = 0; i < 150; i++) {
        tick_all();
    }
    grant(&guest, id_of(c), BODY_SYNC_HOLD_UNTIL_RELEASE);
    grant(&other, id_of(flyer), BODY_SYNC_HOLD_UNTIL_SETTLED);
    tick_all();
    drive(&other, flyer, (b3Vec3){speed, 0.0f, 0.0f});
    float nearest = INFINITY;
    int host_ticks = 0, host_bits = 0;
    for (int i = 0; i < 60; i++) {
        tick_all();
        nearest = fminf(nearest, apart(guest.bodies[flyer], guest.bodies[c]));
        body_sync_authority_t a;
        if (body_sync_authority(host.sync, id_of(flyer), &a) && a.seat == OTHER && a.hold == BODY_SYNC_HOLD_UNTIL_SETTLED) {
            host_ticks++;
            host_bits += (mask_of(host.bodies[flyer]) & her_bits) != 0;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetPosition(other.bodies[flyer]).x > 5.0f, "the owner never flew past where she stood: the case is not met");
    TEST_ASSERT_TRUE_MESSAGE(host_ticks > 0, "the host never held the throw: the case is not met");
    TEST_ASSERT_EQUAL_INT_MESSAGE(host_ticks, host_bits, "the host's copy of the throw let its character through");
    char what[96];
    snprintf(what, sizeof(what), "the throw's centre came %.3f m from hers", (double)nearest);
    TEST_ASSERT_TRUE_MESSAGE(nearest >= 2.0f * inner - (speed * dt + B3_LINEAR_SLOP), what);
}

/* A carried box pressed at a lean's speed into a body this side owns, pinned against a wall: the
   body is quiet but leaned on. Returned there, its copy would be a wall the box pushes into and the
   push would take it again, take and return for as long as the press lasts. */
static void test_a_body_leaned_on_by_its_owner_never_ping_pongs(void) {
    settle_interaction();
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    stop_driving(&guest, 1);
    for (int k = 0; k < 30; k++) {
        tick_all(); /* box 2 slides to a stop */
    }
    b3Vec3 at = b3Body_GetPosition(guest.bodies[2]);
    side_t *sides[] = {&host, &guest, &other};
    for (int k = 0; k < 3; k++) {
        b3BodyDef def = b3DefaultBodyDef();
        def.position = (b3Vec3){at.x, 0.5f, at.z - 0.3f};
        b3BodyId wall = b3CreateBody(sides[k]->world, &def);
        b3ShapeDef shape = b3DefaultShapeDef();
        b3BoxHull slab = b3MakeBoxHull(1.0f, 0.5f, 0.1f);
        b3CreateHullShape(wall, &shape, &slab.base);
    }
    b3Body_SetTransform(guest.bodies[1], (b3Vec3){at.x, 0.2f, at.z + 0.401f}, b3Quat_identity);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -0.04f});
    int retakes = 0;
    bool was_local = true;
    for (int k = 0; k < 900; k++) {
        tick_all();
        bool local = body_sync_is_local(guest.sync, id_of(2));
        retakes += local && !was_local ? 1 : 0;
        was_local = local;
    }
    /* One take may start the press (the box is set against it); every further one is a cycle. */
    TEST_ASSERT_TRUE_MESSAGE(retakes <= 1, "a body leaned on by its owner went back and forth");
}

/* A throw leaves the hand inside its thrower's reach, and on another side her copy and its copy
   play from different states. Every side keeps them apart until the throw has travelled her
   half-width, its own half-diagonal and the speculative distance at its release speed, and no
   longer: a later touch is a real one. */
static void test_a_throw_is_kept_off_its_thrower_until_it_clears_her_on_every_side(void) {
    layer_on();
    const uint32_t box = 1, her = BODIES - 1;
    const float speed = 6.0f, dt = 1.0f / 60.0f, half = 0.2f;
    place_everywhere(her, 4.0f, 0.2f, -3.0f);
    place_everywhere(box, 4.45f, 0.2f, -3.0f);
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    grant(&guest, id_of(box), BODY_SYNC_HOLD_UNTIL_RELEASE);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, id_of(box), id_of(her)));
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, id_of(box), BODY_SYNC_ID_NONE));
    grant(&guest, id_of(box), BODY_SYNC_HOLD_UNTIL_SETTLED);
    b3Body_SetLinearVelocity(guest.bodies[box], (b3Vec3){speed, 0.0f, 0.0f});
    side_t *sides[3] = {&guest, &host, &other};
    int kept[3] = {0, 0, 0};
    for (int i = 0; i < 60; i++) {
        tick_all();
        for (int k = 0; k < 3; k++) {
            kept[k] += b3Body_GetJointCount(sides[k]->bodies[her]) > 0 ? 1 : 0;
        }
    }
    const float s = B3_SPECULATIVE_DISTANCE;
    const int bound = (int)ceilf((half + s + (half + s) * sqrtf(3.0f)) / (speed * dt));
    const char *names[3] = {"the thrower", "the host", "the other guest"};
    for (int k = 0; k < 3; k++) {
        char what[96];
        snprintf(what, sizeof(what), "%s kept the throw off her for %d ticks (1..%d)", names[k], kept[k], bound);
        TEST_ASSERT_TRUE_MESSAGE(kept[k] >= 1 && kept[k] <= bound, what);
    }
}

/* One tick as tick_all, without the guest's states to the host unless `states`, and without the
   guest at all unless `joined`. */
static void tick_part(bool joined, bool states) {
    tick_no++;
    step(&host);
    if (joined) {
        step(&guest);
    }
    step(&other);
    if (joined) {
        state(&host, &guest);
    }
    state(&host, &other);
    if (joined && states) {
        state(&guest, &host);
    }
    state(&other, &host);
    if (joined) {
        records(&host, &guest);
    }
    records(&host, &other);
    if (joined) {
        records(&guest, &host);
    }
    records(&other, &host);
}

/* A body this side owns by interaction and then carries is the game's to move: never given back
   while carried, held still out of every contact past the age bound (SYNC_POLICY_AGE_TICKS). */
static void test_a_carried_owned_body_is_never_given_back(void) {
    settle_interaction();
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    TEST_ASSERT_TRUE(tick_until_local(&guest, 2, 60));
    for (int k = 0; k < 10; k++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, id_of(2), id_of(BODIES - 1)));
    put_away(&guest, 1);
    int lost_at = -1;
    for (int k = 0; k < (int)SYNC_POLICY_AGE_TICKS + 100 && lost_at < 0; k++) {
        b3Body_SetTransform(guest.bodies[2], (b3Vec3){-20.0f, 1.0f, -20.0f}, b3Quat_identity);
        b3Body_SetLinearVelocity(guest.bodies[2], (b3Vec3){0.0f, 0.0f, 0.0f});
        tick_all();
        lost_at = body_sync_is_local(guest.sync, id_of(2)) ? -1 : k;
    }
    char m[96];
    snprintf(m, sizeof m, "the guest gave back the body it carries after %d ticks", lost_at);
    TEST_ASSERT_TRUE_MESSAGE(lost_at < 0, m);
}

/* A throw's filter is a joint in the caller's world, which outlives the seam: it goes with it. */
static void test_destroy_leaves_no_filter_in_the_world(void) {
    layer_on();
    const uint32_t box = 1, her = BODIES - 1;
    place_everywhere(her, 4.0f, 0.2f, -3.0f);
    place_everywhere(box, 4.45f, 0.2f, -3.0f);
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    grant(&guest, id_of(box), BODY_SYNC_HOLD_UNTIL_RELEASE);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, id_of(box), id_of(her)));
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, id_of(box), BODY_SYNC_ID_NONE));
    grant(&guest, id_of(box), BODY_SYNC_HOLD_UNTIL_SETTLED);
    b3Body_SetLinearVelocity(guest.bodies[box], (b3Vec3){6.0f, 0.0f, 0.0f});
    tick_all();
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetJointCount(guest.bodies[her]) > 0, "no filter kept the throw off her: the case is not met");
    body_sync_destroy(guest.sync);
    guest.sync = NULL;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, b3Body_GetJointCount(guest.bodies[her]), "the destroyed seam left its filter in the world");
}

/* A copy of more than 4 shapes far from every agent of this side lies inside none of them: at
   rest it stays in the rest hold, never soft. */
static void test_a_many_shaped_copy_far_from_every_agent_is_held(void) {
    layer_on();
    const uint32_t box = 5;
    side_t *sides[] = {&host, &guest, &other};
    b3ShapeDef def = b3DefaultShapeDef();
    for (int k = 0; k < 3; k++) {
        for (int c = 0; c < 4; c++) {
            b3Sphere ball = {{c & 1 ? 0.1f : -0.1f, 0.0f, c & 2 ? 0.1f : -0.1f}, 0.05f};
            b3CreateSphereShape(sides[k]->bodies[box], &def, &ball);
        }
    }
    TEST_ASSERT_TRUE(b3Body_GetShapeCount(guest.bodies[box]) > 4);
    hand(&guest, 1, -20.0f, -20.0f); /* an agent of the guest's, far away */
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    int soft = 0;
    for (int i = 0; i < 60; i++) {
        tick_all();
        soft += body_sync_is_predicted(guest.sync, id_of(box)) ? 1 : 0;
    }
    char what[80];
    snprintf(what, sizeof(what), "the far copy of 5 shapes was soft for %d of 60 ticks", soft);
    TEST_ASSERT_TRUE_MESSAGE(soft == 0, what);
}

/* The take's evidence at the edge of its reach. The guest's hand jumps next to a box and runs at
   it at 6 m/s; the host's copy plays 6 ticks behind, still where the hand stood, and the guest's
   last 3 states before the contact are lost. Only the newest state the host holds is near the
   box, 0.3 m off it, and only the hand's sent speed reaches that far: 0.15 m slop plus 6 m/s over
   the delay and a tick, 0.85 m. The shown copy is metres away and at rest. */
static void test_a_take_at_the_edge_of_its_reach_is_granted(void) {
    playback_delay = 6;
    settle_interaction();
    playback_delay = 1;
    hand(&guest, 1, -3.0f, 0.0f);
    for (int k = 0; k < 30; k++) {
        tick_all();
    }
    b3Vec3 box = b3Body_GetPosition(guest.bodies[2]);
    b3Body_SetTransform(guest.bodies[1], (b3Vec3){box.x - 0.9f, 0.2f, box.z}, b3Quat_identity);
    drive(&guest, 1, (b3Vec3){6.0f, 0.0f, 0.0f});
    tick_all();
    tick_all();
    bool taken = false;
    float shown = 0.0f;
    for (int k = 0; k < 8 && !taken; k++) {
        tick_part(true, false);
        taken = body_sync_is_local(guest.sync, id_of(2));
        shown = apart(host.bodies[1], host.bodies[2]);
    }
    TEST_ASSERT_TRUE_MESSAGE(taken, "the hand never took the box");
    TEST_ASSERT_TRUE_MESSAGE(shown > 2.0f, "the host's copy of the hand was near the box: the case is not met");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(GUEST, seat_on_host(2), "a take within reach of the newest state and the sent speed was refused");
}

/* A guest that leaves mid-heap hands its bodies back from its newest state, and they are the
   host's until they rest: held until rest there, so no other guest takes them while they move,
   and that hold ends once they are quiet, within the age bound. */
static void test_a_leavers_moving_bodies_are_the_hosts_until_they_rest(void) {
    settle_interaction();
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.5f});
    for (int k = 0; k < 60 && seat_on_host(2) != GUEST; k++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(GUEST, seat_on_host(2), "the hand never took the box");
    tick_all();
    TEST_ASSERT_TRUE_MESSAGE(speed_of(guest.bodies[2]) > SYNC_POLICY_AGENT_SPEED, "the box was not moving: the case is not met");
    body_sync_seat_left(host.sync, GUEST);
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, id_of(2), &a));
    TEST_ASSERT_EQUAL_UINT8(BODY_SYNC_SEAT_HOST, a.seat);
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_HOLD_UNTIL_REST, a.hold, "the leaver's moving body lost its hold until rest");
    int ended = -1;
    for (int k = 0; k < (int)SYNC_POLICY_AGE_TICKS + 60 && ended < 0; k++) {
        tick_part(false, false);
        TEST_ASSERT_TRUE(body_sync_authority(host.sync, id_of(2), &a));
        ended = a.hold == BODY_SYNC_HOLD_UNTIL_RELEASE ? k : -1;
    }
    TEST_ASSERT_TRUE_MESSAGE(ended >= 0, "the leaver's body never came back to the host's own");
}

/* A body is given back only once its take is answered: while the take waits the host drops the
   body's states (they declare the grant's number, not yet its own), so their acknowledgement
   says nothing of what the host holds, and a release then would hand back a pose the host never
   had. The take held back 120 ticks while the box comes to rest, it stays the guest's. */
static void test_a_body_is_not_given_back_while_its_take_waits(void) {
    settle_interaction();
    hand(&guest, 1, 2.0f, 0.6f);
    drive(&guest, 1, (b3Vec3){0.0f, 0.0f, -1.0f});
    bool taken = false;
    for (int k = 0; k < 60 && !taken; k++) {
        tick_holding(true);
        taken = body_sync_is_local(guest.sync, id_of(2));
    }
    TEST_ASSERT_TRUE_MESSAGE(taken, "the hand never took the box");
    for (int k = 0; k < 10; k++) {
        tick_holding(true);
    }
    put_away(&guest, 1);
    int still = 0;
    for (int k = 0; k < 120; k++) {
        tick_holding(true);
        TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)), "the box was given back while its take waited");
        still += speed_of(guest.bodies[2]) < 1e-3f ? 1 : 0;
    }
    TEST_ASSERT_TRUE_MESSAGE(still > (int)SYNC_POLICY_QUIET_TICKS, "the box never came to rest: the case is not met");
    for (int k = 0; k < 120 && body_sync_is_local(guest.sync, id_of(2)); k++) {
        tick_all();
    }
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_local(guest.sync, id_of(2)), "the box was never given back after the grant");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_worlds_at_rest_agree_and_go_quiet);
    RUN_TEST(test_a_guests_body_comes_back_moving);
    RUN_TEST(test_a_frozen_flight_goes_on_its_own_motion);
    RUN_TEST(test_a_flight_taken_back_late_keeps_the_speed_it_gained_falling);
    RUN_TEST(test_a_pose_of_an_old_grant_is_rejected);
    RUN_TEST(test_flags_and_holder_move_with_authority_and_the_hold_sets_the_type);
    RUN_TEST(test_locks_follow_the_last_owner);
    RUN_TEST(test_receive_fuzz);
    RUN_TEST(test_create_refuses_limits_too_wide_for_the_wire);
    RUN_TEST(test_carried_bodies_characters_and_relayed_flags);
    RUN_TEST(test_a_take_over_keeps_the_drawn_pose);
    RUN_TEST(test_a_claimed_body_keeps_what_the_caller_did_to_it);
    RUN_TEST(test_a_claim_goes_on_from_the_pose_the_claimant_shows);
    RUN_TEST(test_a_claim_bakes_the_drawn_offset);
    RUN_TEST(test_a_bake_never_lands_inside_this_sides_body);
    RUN_TEST(test_a_claim_bakes_on_a_mesh_ground);
    RUN_TEST(test_a_copy_is_never_driven_past_max_speed);
    RUN_TEST(test_a_copys_motion_stays_within_the_caps);
    RUN_TEST(test_a_guest_rejoining_forgets_the_relayed_timelines);
    RUN_TEST(test_a_relayed_state_carries_its_age);
    RUN_TEST(test_a_guests_body_is_dynamic_on_the_host);
    RUN_TEST(test_a_local_body_keeps_its_velocity_on_a_motion_take);
    RUN_TEST(test_a_copy_again_plays_what_came_while_it_was_local);
    RUN_TEST(test_a_copy_again_does_not_replay_old_snapshots);
    RUN_TEST(test_a_forged_relay_is_refused);
    RUN_TEST(test_a_relayed_state_after_the_hosts_own_is_taken);
    RUN_TEST(test_the_host_relays_no_old_owners_state_under_a_new_owner);
    RUN_TEST(test_a_claim_waiting_takes_the_new_owners_groups_from_its_first_relay);
    RUN_TEST(test_a_late_state_of_the_old_owner_keeps_the_new_owners_groups);
    RUN_TEST(test_a_late_state_of_the_old_owner_keeps_the_groups_a_claim_waiting_took);
    RUN_TEST(test_a_claim_waiting_with_no_state_held_keeps_the_relays_groups);
    RUN_TEST(test_a_cancelled_claim_keeps_the_owners_stream);
    RUN_TEST(test_a_timed_out_claim_keeps_the_owners_stream);
    RUN_TEST(test_samples_the_clock_refuses_still_bring_the_owner);
    RUN_TEST(test_a_body_bound_after_its_states_takes_the_owner_from_the_stamps);
    RUN_TEST(test_a_late_state_of_an_earlier_host_ownership_is_refused);
    RUN_TEST(test_an_announced_ownership_orders_before_its_first_state);
    RUN_TEST(test_an_announcement_alone_moves_past_the_first_ownership);
    RUN_TEST(test_a_state_from_before_the_guests_own_take_is_refused_after_it);
    RUN_TEST(test_a_refused_future_tick_leaves_the_hosts_order);
    RUN_TEST(test_groups_of_a_refused_sample_play_after_the_clock_recovers);
    RUN_TEST(test_a_late_older_sample_shows_no_newer_groups_before_their_tick);
    RUN_TEST(test_groups_of_a_sleeping_body_play_though_their_sample_was_refused);
    RUN_TEST(test_only_honest_taken_records_move_a_timeline);
    RUN_TEST(test_a_copy_again_keeps_its_drawn_pose);
    RUN_TEST(test_the_data_rides_in_the_handover);
    RUN_TEST(test_a_copy_reads_its_groups_at_playback_time);
    RUN_TEST(test_a_dynamic_hold_follows_its_owners_motion);
    RUN_TEST(test_a_far_dynamic_copy_is_placed_moving);
    RUN_TEST(test_a_copy_with_nothing_known_stays);
    RUN_TEST(test_a_body_bound_local_keeps_its_drawn_pose_as_a_copy);
    RUN_TEST(test_a_forced_move_while_the_claim_waits_keeps_the_owners_snapshots);
    RUN_TEST(test_the_layer_holds_only_free_light_copies_on_a_guest);
    RUN_TEST(test_a_soft_copy_answers_the_guests_own_body_at_once);
    RUN_TEST(test_the_layer_at_rest_is_exact_and_still);
    RUN_TEST(test_a_host_move_pulls_the_soft_copy);
    RUN_TEST(test_a_soft_copy_taken_and_released_does_not_jump);
    RUN_TEST(test_a_copy_taking_flight_is_placed_not_swept);
    RUN_TEST(test_a_copy_is_never_placed_inside_this_sides_body);
    RUN_TEST(test_a_driven_copy_waits_beside_this_sides_body);
    RUN_TEST(test_a_local_body_sliding_on_a_resting_copy_stays_awake);
    RUN_TEST(test_no_soft_hold_for_a_settling_or_kinematic_owner);
    RUN_TEST(test_a_leaning_character_does_not_hold_a_copy_off);
    RUN_TEST(test_a_pushed_soft_copy_taken_keeps_its_pose);
    RUN_TEST(test_a_released_body_goes_on_from_its_own_pose);
    RUN_TEST(test_a_hit_pauses_the_pull);
    RUN_TEST(test_a_soft_copy_does_not_wake_a_heap_whole);
    RUN_TEST(test_a_layer_copy_keeps_the_character_bits);
    RUN_TEST(test_the_layer_mass_threshold);
    RUN_TEST(test_a_bad_light_mass_is_refused);
    RUN_TEST(test_a_push_from_standstill_at_a_walk);
    RUN_TEST(test_a_push_from_standstill_slower_than_a_lean_mark);
    RUN_TEST(test_a_struck_copy_is_not_pulled_in_the_pause);
    RUN_TEST(test_a_struck_copy_waits_the_measured_round_trip);
    RUN_TEST(test_a_press_reaches_through_a_touching_row);
    RUN_TEST(test_a_copy_another_guest_dropped_stops_this_sides_body);
    RUN_TEST(test_a_copy_another_guest_threw_stops_this_sides_body_where_it_landed);
    RUN_TEST(test_a_body_the_host_threw_stops_this_sides_body_where_it_landed);

    RUN_TEST(test_this_sides_body_is_slowed_by_a_soft_copy);
    RUN_TEST(test_a_slow_walk_meets_a_resting_copy);
    RUN_TEST(test_marks_spread_through_a_touching_row);
    RUN_TEST(test_the_rest_hold_is_joined_exactly);
    RUN_TEST(test_the_pause_scales_with_the_measured_round_trip);
    RUN_TEST(test_a_take_keeps_the_copys_pose);
    RUN_TEST(test_a_taken_body_never_goes_out_kinematic);
    RUN_TEST(test_a_creeping_pile_stays_in_the_rest_hold);
    RUN_TEST(test_a_copy_resting_against_this_sides_body_stays_in_the_rest_hold);
    RUN_TEST(test_a_leaned_copy_rests_in_the_hold);
    RUN_TEST(test_a_hold_step_under_her_box_is_no_mark);
    RUN_TEST(test_a_walk_along_a_held_copys_side_marks_it);
    RUN_TEST(test_a_throw_into_an_untakable_body_returns_to_the_host);
    RUN_TEST(test_a_held_copy_turned_soft_leaves_the_sweep_behind);
    RUN_TEST(test_a_knocked_soft_copy_is_pulled_back_within_the_pulls_lag);
    RUN_TEST(test_a_body_returned_at_rest_moves_on_neither_side);
    RUN_TEST(test_a_return_planted_without_confirmation_moves_her_body);
    RUN_TEST(test_the_host_confirms_her_rest_only_once_its_copy_stands_on_it);
    RUN_TEST(test_a_return_planted_without_the_word_leaves_the_hosts_copy_off);
    RUN_TEST(test_a_guest_without_the_hosts_word_keeps_the_body_and_no_grab_hangs);
    RUN_TEST(test_a_correction_at_rest_gives_her_box_no_speed);
    RUN_TEST(test_a_correction_at_rest_planted_as_a_sweep_drags_her_box);
    RUN_TEST(test_a_flight_at_rest_is_never_pinned);
    RUN_TEST(test_a_flight_pinned_by_a_planted_rest_hold_is_seen);
    RUN_TEST(test_a_body_moved_by_a_correction_takes_nothing);
    RUN_TEST(test_a_correction_planted_as_an_action_takes);
    RUN_TEST(test_a_return_waits_for_the_hosts_acknowledgement);
    RUN_TEST(test_a_body_asleep_outside_the_box_stays_where_it_lies);
    RUN_TEST(test_a_rest_hold_planted_outside_the_box_moves_it);
    RUN_TEST(test_a_release_checks_the_rest_still_holds);
    RUN_TEST(test_a_release_planted_on_the_last_collects_rest_sets_her_body_back);
    RUN_TEST(test_a_rest_resettled_on_its_pose_gets_a_word_of_its_own);
    RUN_TEST(test_a_return_after_a_knock_goes_on_from_the_hosts_copy);
    RUN_TEST(test_a_return_planted_onto_her_pose_lands_inside_the_blocker);
    RUN_TEST(test_the_hosts_character_is_stopped_by_a_guests_body);
    RUN_TEST(test_a_state_from_before_the_grant_is_dropped);
    RUN_TEST(test_a_quiet_body_waits_for_its_moving_neighbour);
    RUN_TEST(test_the_hosts_copy_settled_within_the_bound_stays);
    RUN_TEST(test_a_copy_set_back_every_tick_is_seen);
    RUN_TEST(test_a_still_character_held_off_its_pose_is_not_pressed_on);
    RUN_TEST(test_a_character_planted_to_press_keeps_the_box_awake);
    RUN_TEST(test_a_body_she_leans_on_stays_dynamic_at_the_return);
    RUN_TEST(test_a_box_on_a_copy_entering_the_hold_stays_at_rest);
    RUN_TEST(test_a_box_leaning_on_a_copy_entering_the_hold_stays);
    RUN_TEST(test_a_hold_planted_kinematic_jolts_the_box_leaning_on_it);
    RUN_TEST(test_a_pinned_copy_freed_of_its_rotation_lock_turns_when_taken);
    RUN_TEST(test_a_destroyed_seam_leaves_no_copy_pinned);
    RUN_TEST(test_a_still_character_on_an_open_floor_closes_on_her_pose);
    RUN_TEST(test_what_the_hosts_agent_sets_going_stays_the_hosts);
    RUN_TEST(test_an_owned_body_never_takes_a_moving_one);
    RUN_TEST(test_the_host_takes_back_two_guests_touching_bodies);
    RUN_TEST(test_a_take_of_a_body_no_agent_touches_is_refused);
    RUN_TEST(test_a_refused_take_is_not_repeated);
    RUN_TEST(test_a_refused_take_does_not_jump);
    RUN_TEST(test_a_take_back_goes_on_from_the_hosts_own_pose);
    RUN_TEST(test_a_take_back_of_a_fast_body_keeps_the_hosts_pose);
    RUN_TEST(test_a_run_into_copies_its_own_push_sets_flying_does_not_fling_her);
    RUN_TEST(test_a_flying_copys_path_through_her_never_places_it_inside_her);
    RUN_TEST(test_another_seats_throw_never_passes_through_this_sides_character);
    RUN_TEST(test_a_body_leaned_on_by_its_owner_never_ping_pongs);
    RUN_TEST(test_a_throw_is_kept_off_its_thrower_until_it_clears_her_on_every_side);
    RUN_TEST(test_a_carried_owned_body_is_never_given_back);
    RUN_TEST(test_destroy_leaves_no_filter_in_the_world);
    RUN_TEST(test_a_many_shaped_copy_far_from_every_agent_is_held);
    RUN_TEST(test_a_take_at_the_edge_of_its_reach_is_granted);
    RUN_TEST(test_a_leavers_moving_bodies_are_the_hosts_until_they_rest);
    RUN_TEST(test_a_body_is_not_given_back_while_its_take_waits);
    RUN_TEST(test_a_copy_before_its_first_state_keeps_its_bound_base);
    RUN_TEST(test_a_heavy_body_bound_held_is_not_light);
    RUN_TEST(test_a_received_holder_is_checked);
    RUN_TEST(test_a_reordered_older_state_does_not_count_a_refused_holder_again);
    RUN_TEST(test_a_relay_carries_the_owners_base);
    return UNITY_END();
}
