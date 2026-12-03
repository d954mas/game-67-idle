#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "features/body_sync/body_sync.h"
#include "body_sync_core.h"
#include "stub_wire.h"
#include "sync_authority.h"
#include "sync_policy.h"
#ifdef SEAM_REAL
#include "sync_codec.h"
#endif
#include "unity.h"

/* The stub on three seams that pass bytes by hand: the contract, case by case, on real Box3D
   bodies. Each case names the behaviour it pins, so a stub that loses it fails here. */

enum { BODIES = 300, SEATS = 3, GUEST = 1, OTHER = 2 };
#define CAT_CHARACTER (1ull << 5) /* this endpoint's own characters, as the config names them */

typedef struct side {
    b3WorldId world;
    b3BodyId bodies[BODIES];
    body_sync_t *sync;
    uint8_t seat;
} side_t;

static side_t host, guest, other;
/* The seam suite runs on both implementations: built once with each (SEAM_REAL for the real
   seam). The real one gets a budget that holds every body, so one packet a tick carries what
   the stub's several do; its fates are answered at once. */
#ifdef SEAM_REAL
enum { CAPACITY = 16000 };
#else
enum { CAPACITY = 1200 };
#endif
static uint8_t packet[CAPACITY + 64];
static uint32_t numbers[SEATS][SEATS];
static uint32_t tick_back[SEATS]; /* a seat whose session restarted stamps fewer ticks */
static uint32_t tick_no = 100;
static int box3d_asserts;

static int count_assert(const char *condition, const char *file, int line) {
    (void)condition;
    (void)file;
    (void)line;
    box3d_asserts++;
    return 0;
}

static body_sync_config_t config_for(b3WorldId world, uint8_t seat) {
    return (body_sync_config_t){.world = world,
                                .seat = seat,
                                .seats = SEATS,
                                .tick_hz = 60,
                                .bounds_min = {-100.0f, -20.0f, -100.0f},
                                .bounds_max = {100.0f, 60.0f, 100.0f},
                                .max_speed = 100.0f,
                                .max_spin = 200.0f,
                                .state_budget = CAPACITY,
                                /* The shortest playback delay: the suite delivers every packet in its tick. */
                                .delay_min = 1,
                                .delay_max = 1,
                                .character_category = CAT_CHARACTER};
}

static void build(side_t *s, uint8_t seat) {
    b3WorldDef def = b3DefaultWorldDef();
    def.gravity = (b3Vec3){0.0f, -12.0f, 0.0f};
    s->world = b3CreateWorld(&def);
    s->seat = seat;
    b3BodyDef floor = b3DefaultBodyDef();
    floor.position = (b3Vec3){0.0f, -0.5f, 0.0f};
    b3BodyId ground = b3CreateBody(s->world, &floor);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull slab = b3MakeBoxHull(90.0f, 0.5f, 90.0f);
    b3CreateHullShape(ground, &shape, &slab.base);
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    shape.enableContactEvents = true;
    body_sync_config_t config = config_for(s->world, seat);
    s->sync = body_sync_create(&config);
    TEST_ASSERT_NOT_NULL(s->sync);
    for (uint32_t i = 0; i < BODIES; i++) {
        b3BodyDef d = b3DefaultBodyDef();
        d.type = b3_dynamicBody;
        d.position = (b3Vec3){(float)(i % 20) * 1.0f, 0.2f, (float)(i / 20) * 1.0f};
        s->bodies[i] = b3CreateBody(s->world, &d);
        b3CreateHullShape(s->bodies[i], &shape, &cube.base);
        if (i == 12) { /* two shapes: the masks are kept per shape */
            b3BoxHull tall = b3MakeBoxHull(0.1f, 0.3f, 0.1f);
            b3CreateHullShape(s->bodies[i], &shape, &tall.base);
        }
        body_sync_bind_t bind = {.body = s->bodies[i], .body_class = i == 11 ? BODY_SYNC_CLASS_HEAVY : BODY_SYNC_CLASS_LIGHT,
                                 .authority = BODY_SYNC_SEAT_HOST};
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(s->sync, body_sync_id_make(i, 1), &bind));
    }
}

void setUp(void) {
    memset(tick_back, 0, sizeof(tick_back));
    b3SetAssertFcn(count_assert);
    box3d_asserts = 0;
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

static uint32_t state(side_t *from, side_t *to) {
    uint32_t size = 0, packets = 0;
    while (body_sync_write_state(from->sync, to->seat, packet, CAPACITY, &size)) {
        TEST_ASSERT_TRUE(size <= CAPACITY && size > 0);
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(to->sync, from->seat, tick_no - tick_back[from->seat], packet, size));
        uint32_t n = numbers[from->seat][to->seat]++;
        body_sync_state_sent(from->sync, to->seat, n);
        body_sync_resolve(from->sync, to->seat, n, true);
        packets++;
    }
    return packets;
}

static uint32_t records(side_t *from, side_t *to) {
    uint32_t size = 0, n = 0;
    while (body_sync_peek_record(from->sync, to->seat, packet, sizeof(packet), &size)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_record(to->sync, from->seat, tick_no, packet, size));
        body_sync_pop_record(from->sync, to->seat);
        n++;
    }
    return n;
}

static void step(side_t *s) {
    body_sync_apply(s->sync, tick_no);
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

/* A guest claims, the host answers every polled claim with `granted`. */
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

static const body_sync_id_t ID0 = 1u << 16;

/* One host state of one body naming `seat` and `number`, in the linked implementation's bytes. */
static uint32_t one_state(body_sync_id_t id, uint8_t seat, uint16_t number, float x, float y, float z) {
#ifdef SEAM_REAL
    body_sync_config_t c = config_for(host.world, 0);
    sync_limits_t limits = {{c.bounds_min[0], c.bounds_min[1], c.bounds_min[2]}, {c.bounds_max[0], c.bounds_max[1], c.bounds_max[2]}, c.max_speed, c.max_spin};
    sync_codec_t codec;
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &limits));
    sync_record_t r;
    memset(&r, 0, sizeof(r));
    r.slot = (uint16_t)body_sync_id_slot(id);
    r.generation_low = (uint8_t)(body_sync_id_generation(id) & SYNC_GEN_MASK);
    r.position[0] = x;
    r.position[1] = y;
    r.position[2] = z;
    r.rotation[3] = 1.0f;
    r.rare.groups = SYNC_RARE_AUTHORITY;
    r.rare.seat = seat;
    r.rare.number = number;
    TEST_ASSERT_TRUE(sync_codec_limit(&codec, &r));
    sync_packet_writer_t w;
    sync_packet_begin(&w, packet, sizeof(packet));
    TEST_ASSERT_TRUE(sync_packet_add(&w, &codec, &r));
    return sync_packet_finish(&w);
#else
    stub_body_state_t b = {.id = id, .seat = seat, .number = number, .position = {x, y, z}, .rotation = {0, 0, 0, 1}};
    stub_wire_put_body(packet + STUB_HEADER_BYTES, &b);
    stub_wire_put_header(packet, 1);
    return STUB_HEADER_BYTES + STUB_BODY_BYTES;
#endif
}

static void test_every_body_reaches_the_guest_within_the_packet_limit(void) {
    step(&host);
    uint32_t packets = state(&host, &guest);
#ifdef SEAM_REAL
    TEST_ASSERT_EQUAL_UINT32(1, packets); /* a budgeted sender: one packet a tick */
#else
    TEST_ASSERT_EQUAL_UINT32((BODIES + stub_wire_bodies_fit(1200) - 1) / stub_wire_bodies_fit(1200), packets);
    body_sync_traffic_t t;
    TEST_ASSERT_TRUE(body_sync_traffic(host.sync, GUEST, &t));
    TEST_ASSERT_EQUAL_UINT64((uint64_t)BODIES * STUB_COPY_BYTES, t.sent_bytes[BODY_SYNC_TRAFFIC_COPY]);
#endif
    step(&guest);
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, body_sync_id_make(7, 1)));
    TEST_ASSERT_EQUAL(b3_kinematicBody, b3Body_GetType(guest.bodies[7]));
}

/* A copy is driven to its pose at the step's speed, not teleported and not at another rate. */
static void test_copy_is_driven_over_one_step(void) {
    tick_all();
    tick_all(); /* the copy has been placed on its first pose */
    b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){3.0f, 0.0f, 0.0f});
    tick_no++;
    step(&host);
    state(&host, &guest);
    b3Vec3 target = b3Body_GetPosition(host.bodies[0]);
#ifdef SEAM_REAL
    /* A playback delay of one tick: the copy shows this pose a tick later. */
    step(&guest);
    tick_no++;
    step(&host);
    state(&host, &guest);
#endif
    body_sync_apply(guest.sync, tick_no);
    TEST_ASSERT_TRUE_MESSAGE(speed_of(guest.bodies[0]) > 1.0f, "the copy was snapped, not driven");
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    b3Vec3 at = b3Body_GetPosition(guest.bodies[0]);
#ifdef SEAM_REAL
    const float miss = 0.06f; /* the copy's grid, and playback between two ticks: one tick of motion */
#else
    const float miss = 1e-4f;
#endif
    TEST_ASSERT_TRUE_MESSAGE(fabsf(at.x - target.x) < miss && fabsf(at.y - target.y) < miss, "the copy missed its pose in one step");
}

/* An older state from the same sender never replaces a newer one. */
static void test_an_older_state_is_stale(void) {
    tick_all();
    b3Body_SetTransform(host.bodies[0], (b3Vec3){5.0f, 0.2f, 5.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){4.0f, 0.0f, 0.0f}); /* due at once on a budgeted sender too */
    body_sync_collect(host.sync, tick_no);
    tick_no += 10;
    state(&host, &guest);
    b3Body_SetTransform(host.bodies[0], (b3Vec3){9.0f, 0.2f, 9.0f}, b3Quat_identity);
    body_sync_collect(host.sync, tick_no);
    tick_no -= 5;
    state(&host, &guest);
    body_sync_apply(guest.sync, tick_no);
    b3World_Step(guest.world, 1.0f / 60.0f, 4);
    b3Vec3 at = b3Body_GetPosition(guest.bodies[0]);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(at.x - 5.0f) < 1e-3f, "an older state moved the copy");
    body_sync_traffic_t t;
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t);
    TEST_ASSERT_TRUE(t.stale >= 1);
}

/* Claims: the claimant simulates at once, the host takes its poses only after the grant, the
   granted hold is the claim's, a refusal turns the loser back into a copy. */
static void test_claims_answers_and_holds(void) {
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(other.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    tick_no++;
    step(&guest);
    state(&guest, &host);
    body_sync_traffic_t t;
    body_sync_traffic(host.sync, GUEST, &t);
    TEST_ASSERT_EQUAL_UINT32(1, t.rejected);
    records(&guest, &host);
    records(&other, &host);
    body_sync_claim_event_t first, second, none;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &first));
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &second));
    TEST_ASSERT_FALSE(body_sync_poll_claim(host.sync, &none));
    TEST_ASSERT_EQUAL_UINT8(GUEST, first.seat);
    TEST_ASSERT_EQUAL(BODY_SYNC_HOLD_UNTIL_SETTLED, first.hold);
    TEST_ASSERT_TRUE(first.sequence != 0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &first, true));
    TEST_ASSERT_EQUAL(BODY_SYNC_UNKNOWN, body_sync_answer(host.sync, &first, true)); /* answered already */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &second, false));
    body_sync_authority_t a;
    body_sync_authority(host.sync, ID0, &a);
    TEST_ASSERT_EQUAL_UINT8(GUEST, a.seat);
    TEST_ASSERT_EQUAL(BODY_SYNC_HOLD_UNTIL_SETTLED, a.hold);
    records(&host, &guest);
    records(&host, &other);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_FALSE(body_sync_is_local(other.sync, ID0));
    body_sync_authority(guest.sync, ID0, &a);
    TEST_ASSERT_EQUAL(BODY_SYNC_HOLD_UNTIL_SETTLED, a.hold);
    /* the host now takes the owner's poses, and the owner keeps its own hold against the host's
       state, which still says UNTIL_RELEASE for a moment */
    tick_all();
    body_sync_traffic(host.sync, GUEST, &t);
    TEST_ASSERT_EQUAL_UINT32(1, t.rejected);
    body_sync_authority(guest.sync, ID0, &a);
    TEST_ASSERT_EQUAL(BODY_SYNC_HOLD_UNTIL_SETTLED, a.hold);
}

/* A release that crosses the host's grant leaves the body with the host. */
/* A host state that arrives in the same poll as the grant belongs to the ownership before it: once
   the guest gives the body back, its copy plays nothing (body_sync_playback false) until a host
   state sent after the return comes. */
static void test_a_state_beside_the_grant_is_never_played_after_the_return(void) {
    tick_all();
    tick_all();
    tick_no++;
    step(&host);
    state(&host, &guest); /* a host state, not yet applied */
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    step(&guest);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    for (int i = 0; i < 5; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    tick_no++;
    step(&guest);
    double played = 0.0;
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_FALSE_MESSAGE(body_sync_playback(guest.sync, ID0, &played), "a copy plays a state of the ownership before the grant");
    records(&guest, &host);
    for (int i = 0; i < 4 && !body_sync_playback(guest.sync, ID0, &played); i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_playback(guest.sync, ID0, &played), "the host's states since the return never play");
}

static void test_a_release_crossing_the_grant_stays_with_the_host(void) {
    tick_all();
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&guest, &host);
    body_sync_claim_event_t c;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &c));
    body_sync_answer(host.sync, &c, true); /* the grant is on its way */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, ID0));
    records(&host, &guest); /* the grant arrives after the release */
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, ID0));
    records(&guest, &host); /* the release reaches the host */
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    records(&host, &guest);
    for (int i = 0; i < 3; i++) {
        tick_all();
    }
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
}

/* Claim then release before the host hears either: the claim is withdrawn, never polled, and
   the body stays the host's. */
static void test_a_released_claim_is_withdrawn(void) {
    tick_all();
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_release(guest.sync, ID0);
    records(&guest, &host);
    body_sync_claim_event_t c;
    TEST_ASSERT_FALSE_MESSAGE(body_sync_poll_claim(host.sync, &c), "a withdrawn claim was polled");
    tick_all();
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, ID0));
}

/* The owner's hold is its own: a grant of a claim made with another hold does not overwrite a
   hold the claimant changed while it waited. */
static void test_the_owner_keeps_its_hold_through_the_grant(void) {
    tick_all();
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&guest, &host);
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED); /* thrown before the answer */
    body_sync_claim_event_t c;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &c));
    TEST_ASSERT_EQUAL(BODY_SYNC_HOLD_UNTIL_RELEASE, c.hold);
    body_sync_answer(host.sync, &c, true);
    records(&host, &guest);
    body_sync_authority_t a;
    body_sync_authority(guest.sync, ID0, &a);
    TEST_ASSERT_EQUAL_UINT8(GUEST, a.seat);
    TEST_ASSERT_EQUAL(BODY_SYNC_HOLD_UNTIL_SETTLED, a.hold);
}

/* The host sends a guest every body but its own: they would only cost bytes. */
static void test_the_host_does_not_echo_a_guests_bodies(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    body_sync_traffic_t before, after;
    body_sync_traffic(host.sync, GUEST, &before);
    tick_no++;
    step(&host);
    state(&host, &guest);
    body_sync_traffic(host.sync, GUEST, &after);
#ifdef SEAM_REAL
    (void)before;
    (void)after;
    tick_no++;
    b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){3.0f, 0.0f, 0.0f}); /* something to send */
    step(&host);
    uint32_t size = 0, count = 0;
    TEST_ASSERT_TRUE(body_sync_write_state(host.sync, GUEST, packet, CAPACITY, &size));
    body_sync_config_t c = config_for(host.world, 0);
    sync_limits_t limits = {{c.bounds_min[0], c.bounds_min[1], c.bounds_min[2]}, {c.bounds_max[0], c.bounds_max[1], c.bounds_max[2]}, c.max_speed, c.max_spin};
    static sync_codec_t codec;
    static sync_record_t got[BODIES];
    TEST_ASSERT_TRUE(sync_codec_init(&codec, &limits));
    TEST_ASSERT_TRUE(sync_packet_read(&codec, SEATS, packet, size, got, BODIES, &count, NULL, 0));
    for (uint32_t i = 0; i < count; i++) {
        TEST_ASSERT_TRUE_MESSAGE(got[i].slot != 0, "the host sent a guest its own body");
    }
#else
    TEST_ASSERT_EQUAL_UINT64((uint64_t)(BODIES - 1) * STUB_COPY_BYTES, after.sent_bytes[BODY_SYNC_TRAFFIC_COPY] - before.sent_bytes[BODY_SYNC_TRAFFIC_COPY]);
#endif
}

/* An honest body past the box or the speeds is written at the limits, so the peer accepts it
   and no session closes over it. */
/* The host's clock line for a guest is its own seat's tick for the host, none on a guest, and,
   on the stub, the least lag of the guest's last state packets: when the guest's clock falls
   300 ticks behind (a throttled tab), the line follows within that window instead of keeping the
   old lag, which would put her ticks 300 ticks in the past for good. */
static void test_the_line_follows_a_clock_that_falls_behind(void) {
    uint32_t at = 0;
    TEST_ASSERT_TRUE(body_sync_seat_line_tick(host.sync, BODY_SYNC_SEAT_HOST, 77, &at));
    TEST_ASSERT_EQUAL_UINT32(77, at);
    TEST_ASSERT_FALSE(body_sync_seat_line_tick(guest.sync, BODY_SYNC_SEAT_HOST, 77, &at));
#ifndef SEAM_REAL
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE(body_sync_seat_line_tick(host.sync, GUEST, tick_no, &at));
    TEST_ASSERT_TRUE((int32_t)(at - tick_no) >= -2 && (int32_t)(at - tick_no) <= 2);
    tick_back[GUEST] = 300;
    for (int i = 0; i < 200; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE(body_sync_seat_line_tick(host.sync, GUEST, tick_no - tick_back[GUEST], &at));
    TEST_ASSERT_TRUE_MESSAGE((int32_t)(at - tick_no) >= -2 && (int32_t)(at - tick_no) <= 2, "the line kept a lag the guest's clock left behind");
#endif
}

static void test_writes_stay_within_the_limits(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){0.0f, -30.0f, 0.0f}, b3Quat_identity);
    body_sync_collect(guest.sync, tick_no);
    tick_no++;
    state(&guest, &host); /* fails inside state() on anything but OK */
    b3Body_SetTransform(host.bodies[5], (b3Vec3){0.0f, 5.0f, 0.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){0.0f, -150.0f, 0.0f});
    b3Body_SetAngularVelocity(host.bodies[5], (b3Vec3){300.0f, 0.0f, 0.0f});
    body_sync_collect(host.sync, tick_no);
    tick_no++;
    state(&host, &guest);
    body_sync_traffic_t t;
    body_sync_traffic(host.sync, GUEST, &t);
    TEST_ASSERT_EQUAL_UINT32(0, t.refused);
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t);
    TEST_ASSERT_EQUAL_UINT32(0, t.refused);
}

/* A grant and a forced move hand the new owner no holder, even of a body the host's own
   character carried; a claimant that set its own holder before the grant keeps it. */
static void test_new_owners_start_without_the_old_carrier(void) {
    tick_all();
    body_sync_set_holder(host.sync, ID0, body_sync_id_make(298, 1));
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_authority_t a;
    body_sync_authority(guest.sync, ID0, &a);
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, a.holder);
    body_sync_set_holder(guest.sync, ID0, body_sync_id_make(297, 1));
    tick_all();
    body_sync_assign(host.sync, ID0, OTHER, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&host, &other);
    records(&host, &guest);
    body_sync_authority(other.sync, ID0, &a);
    TEST_ASSERT_TRUE(body_sync_is_local(other.sync, ID0));
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, a.holder);
    /* the host taking a carried body by its own claim does not inherit the guest's carrier */
    body_sync_set_holder(other.sync, ID0, body_sync_id_make(296, 1));
    tick_all();
    body_sync_claim(host.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_authority(host.sync, ID0, &a);
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, a.holder);
    /* a claimant that set its holder while it waited keeps it through the grant */
    body_sync_id_t id = body_sync_id_make(4, 1);
    body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_set_holder(guest.sync, id, body_sync_id_make(297, 1));
    records(&guest, &host);
    body_sync_claim_event_t c;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &c));
    body_sync_answer(host.sync, &c, true);
    records(&host, &guest);
    body_sync_authority(guest.sync, id, &a);
    TEST_ASSERT_EQUAL_UINT32(body_sync_id_make(297, 1), a.holder);
}

/* A release the guest sent before the host moved the body to it by force is stale: it must
   not take the body back. */
static void test_a_stale_release_does_not_undo_a_forced_move(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    body_sync_assign(host.sync, ID0, GUEST, BODY_SYNC_HOLD_UNTIL_SETTLED);
    records(&host, &guest);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    records(&guest, &host); /* the old release arrives */
    records(&host, &guest);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_FALSE(body_sync_is_local(host.sync, ID0));
}

/* A refusal not yet delivered, a release, then a forced move to the same guest: the forced
   move still lands, so the body is never left with nobody simulating it. */
static void test_a_forced_move_lands_after_an_answer(void) {
    tick_all();
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&guest, &host);
    body_sync_claim_event_t c;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &c));
    body_sync_answer(host.sync, &c, false);
    body_sync_release(guest.sync, ID0);
    records(&guest, &host);
    body_sync_assign(host.sync, ID0, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&host, &guest);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_FALSE(body_sync_is_local(host.sync, ID0));
    /* the same with the refusal delivered first */
    tick_all();
    body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&host, &guest);
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&guest, &host);
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &c));
    body_sync_answer(host.sync, &c, false);
    records(&host, &guest);
    body_sync_assign(host.sync, ID0, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&host, &guest);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
}

/* A release always withdraws its seat's claim of the body, also when it takes the body back.
   Left pending, the claim would be granted to a guest that reads the grant as stale, and the
   body would be left with nobody simulating it. */
static void test_a_release_that_returns_the_body_withdraws_the_claim_too(void) {
    tick_all();
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&guest, &host); /* pending at the host, not yet polled */
    body_sync_assign(host.sync, ID0, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&host, &guest);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    records(&guest, &host);
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    body_sync_claim_event_t c;
    TEST_ASSERT_FALSE_MESSAGE(body_sync_poll_claim(host.sync, &c), "a claim outlived its claimant's release");
    records(&host, &guest);
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
}

/* The answer names the claim it answers: one for an older claim is not the pending one's. */
static void test_an_answer_counts_only_for_its_claim(void) {
    tick_all();
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE); /* sequence 1 */
    body_sync_release(guest.sync, ID0);
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE); /* sequence 2, pending */
    stub_record_t old = {.type = STUB_REC_ASSIGN, .id = ID0, .seat = BODY_SYNC_SEAT_HOST, .number = 0, .sequence = 1};
    uint32_t size = stub_wire_put_record(&old, packet, sizeof(packet));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_record(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, packet, size));
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, ID0), "an answer to claim 1 ended claim 2");
}

/* answer() refuses an event whose claim is no longer pending: superseded, its seat gone, the
   body unbound. */
static void test_answer_refuses_claims_no_longer_pending(void) {
    tick_all();
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&guest, &host);
    body_sync_claim_event_t first, second;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &first));
    body_sync_release(guest.sync, ID0);
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&guest, &host);
    TEST_ASSERT_EQUAL(BODY_SYNC_UNKNOWN, body_sync_answer(host.sync, &first, true));
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &second));
    TEST_ASSERT_TRUE(second.sequence != first.sequence);
    /* a seat that leaves takes its pending claims with it */
    body_sync_claim(other.sync, body_sync_id_make(3, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_claim(other.sync, body_sync_id_make(8, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&other, &host);
    body_sync_claim_event_t polled, none;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &polled));
    body_sync_seat_left(host.sync, OTHER);
    TEST_ASSERT_FALSE(body_sync_poll_claim(host.sync, &none));
    TEST_ASSERT_EQUAL(BODY_SYNC_UNKNOWN, body_sync_answer(host.sync, &polled, true));
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, body_sync_id_make(3, 1)));
    /* an unbound body takes its pending claims with it */
    body_sync_id_t id = body_sync_id_make(6, 1);
    body_sync_claim(guest.sync, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&guest, &host);
    body_sync_unbind(host.sync, id);
    body_sync_bind_t bind = {.body = host.bodies[6], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    body_sync_bind(host.sync, body_sync_id_make(6, 2), &bind);
    TEST_ASSERT_FALSE(body_sync_poll_claim(host.sync, &none));
}

/* Claim sequences never reach 0, also across the 16-bit wrap: the host refuses a claim of 0. */
static void test_claim_sequences_skip_zero_at_the_wrap(void) {
    tick_all();
    stub_record_t r;
    char why[96];
    uint32_t size;
    for (uint32_t i = 0; i < 70000; i++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
        TEST_ASSERT_TRUE(body_sync_peek_record(guest.sync, BODY_SYNC_SEAT_HOST, packet, sizeof(packet), &size));
        TEST_ASSERT_TRUE_MESSAGE(stub_wire_read_record(packet, size, SEATS, false, &r, why, sizeof(why)), why);
        TEST_ASSERT_TRUE(r.sequence != 0);
        body_sync_pop_record(guest.sync, BODY_SYNC_SEAT_HOST);
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
        body_sync_pop_record(guest.sync, BODY_SYNC_SEAT_HOST);
    }
}

/* Only an announcement with a newer number moves authority, and a host state never makes a
   guest local: crafted bytes that try either change nothing. */
static void test_authority_moves_only_by_newer_announcements(void) {
    tick_all();
    stub_record_t same = {.type = STUB_REC_ASSIGN, .id = ID0, .seat = GUEST, .number = 0, .hold = 0, .sequence = 0};
    uint32_t size = stub_wire_put_record(&same, packet, sizeof(packet));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_record(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, packet, size));
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_local(guest.sync, ID0), "an equal number moved authority");
    size = one_state(ID0, GUEST, 50, 0.0f, 0.2f, 0.0f);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 1, packet, size));
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_local(guest.sync, ID0), "a host state made the guest local");
    same.number = 1;
    size = stub_wire_put_record(&same, packet, sizeof(packet));
    body_sync_receive_record(guest.sync, BODY_SYNC_SEAT_HOST, tick_no, packet, size);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0)); /* a newer forced move does */
}

/* Claim, release, claim before the host hears any: only the second claim is polled and counts. */
static void test_only_the_newest_claim_counts(void) {
    tick_all();
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_release(guest.sync, ID0);
    body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    records(&guest, &host);
    body_sync_claim_event_t c, none;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &c));
    TEST_ASSERT_FALSE_MESSAGE(body_sync_poll_claim(host.sync, &none), "a withdrawn claim was polled");
    TEST_ASSERT_EQUAL(BODY_SYNC_HOLD_UNTIL_SETTLED, c.hold);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    records(&host, &guest);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    body_sync_authority_t a;
    body_sync_authority(guest.sync, ID0, &a);
    TEST_ASSERT_EQUAL_UINT8(GUEST, a.seat);
}

/* No claim is lost, however many arrive in one tick. */
static void test_every_claim_is_polled(void) {
    tick_all();
    for (uint32_t i = 0; i < 200; i++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, body_sync_id_make(i, 1), BODY_SYNC_HOLD_UNTIL_RELEASE));
    }
    for (uint32_t i = 200; i < BODIES; i++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(other.sync, body_sync_id_make(i, 1), BODY_SYNC_HOLD_UNTIL_RELEASE));
    }
    records(&guest, &host);
    records(&other, &host);
    body_sync_claim_event_t c;
    uint32_t polled = 0;
    while (body_sync_poll_claim(host.sync, &c)) {
        polled++;
        body_sync_answer(host.sync, &c, true);
    }
    TEST_ASSERT_EQUAL_UINT32(BODIES, polled);
    for (int k = 0; k < 3; k++) {
        tick_all();
    }
    uint32_t both = 0;
    for (uint32_t i = 0; i < BODIES; i++) {
        side_t *g = i < 200 ? &guest : &other;
        both += body_sync_is_local(g->sync, body_sync_id_make(i, 1)) && body_sync_is_local(host.sync, body_sync_id_make(i, 1)) ? 1u : 0u;
    }
    TEST_ASSERT_EQUAL_UINT32(0, both);
}

/* A forced move, a host claim and a left seat all continue the body with its newest velocity. */
static void test_forced_moves_keep_the_velocity(void) {
    for (int how = 0; how < 3; how++) {
        if (how > 0) {
            tearDown();
            setUp();
        }
        tick_all();
        grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
        tick_all();
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){0.0f, 8.0f, 0.0f});
        body_sync_collect(guest.sync, tick_no);
        tick_no++;
        state(&guest, &host);
        if (how == 0) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
        } else if (how == 1) {
            body_sync_claim(host.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
        } else {
            body_sync_seat_left(host.sync, GUEST);
        }
        body_sync_apply(host.sync, tick_no);
        TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
        TEST_ASSERT_TRUE_MESSAGE(speed_of(host.bodies[0]) > 7.0f, "the body lost its velocity at the handover");
    }
}

/* After a revoke and a re-grant, a late pose of the old grant is not taken. */
static void test_a_pose_of_an_old_grant_is_rejected(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){5.0f, 5.0f, 5.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){4.0f, 0.0f, 0.0f}); /* due at once on a budgeted sender too */
    body_sync_collect(guest.sync, tick_no);
    uint32_t old_size = 0;
    body_sync_write_state(guest.sync, BODY_SYNC_SEAT_HOST, packet, 1200, &old_size);
    uint8_t old[1200];
    memcpy(old, packet, old_size);
    uint32_t old_tick = ++tick_no;
    uint32_t first = old_size;
    while (body_sync_write_state(guest.sync, BODY_SYNC_SEAT_HOST, packet, 1200, &old_size)) {
    }
#ifdef SEAM_REAL
    old_size = first;
#else
    (void)first;
    old_size = STUB_HEADER_BYTES + STUB_BODY_BYTES;
#endif
    body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_assign(host.sync, ID0, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_traffic_t t0, t1;
    body_sync_traffic(host.sync, GUEST, &t0);
    body_sync_receive_state(host.sync, GUEST, old_tick, old, old_size);
    body_sync_traffic(host.sync, GUEST, &t1);
    TEST_ASSERT_EQUAL_UINT32(t0.rejected + 1, t1.rejected);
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
    /* the owner carries it kinematic; the host takes it back with no holder, dynamic */
    b3Body_SetType(guest.bodies[0], b3_kinematicBody);
    body_sync_set_flags(guest.sync, ID0, 3);
    body_sync_set_holder(guest.sync, ID0, body_sync_id_make(299, 1));
    tick_all();
    tick_all();
    body_sync_set_holder(guest.sync, ID0, BODY_SYNC_ID_NONE);
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    tick_all();
    tick_all();
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(host.bodies[0]));
    TEST_ASSERT_EQUAL_UINT8(3, body_sync_flags(host.sync, ID0));
    body_sync_authority_t a;
    body_sync_authority(host.sync, ID0, &a);
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, a.holder);
}

/* A revoke learned from the host's state first, then a new grant: the guest starts from the
   host's holder, not the one it had before. */
static void test_a_revoke_seen_by_state_first_clears_the_holder(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_set_holder(guest.sync, ID0, body_sync_id_make(299, 1));
    tick_all();
    body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_no++;
    step(&host);
    state(&host, &guest);
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, ID0));
    records(&host, &guest);
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    tick_all();
    body_sync_authority_t g, h;
    body_sync_authority(guest.sync, ID0, &g);
    body_sync_authority(host.sync, ID0, &h);
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, g.holder);
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, h.holder);
}

/* One judge of contacts: a thrown body goes back to the host on its first contact with a
   moving body, long before it would sleep. */
/* The character that let a body go is no contact that ends its settled hold. */
static void test_a_settled_hold_ignores_its_last_holder(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    body_sync_set_holder(guest.sync, ID0, body_sync_id_make(1, 1));
    body_sync_set_holder(guest.sync, ID0, BODY_SYNC_ID_NONE);
    body_sync_apply(guest.sync, tick_no);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){6.0f, 0.0f, 0.0f}); /* into body 1 */
    for (int ticks = 0; ticks < 20; ticks++) {
        tick_no++;
        b3World_Step(guest.world, 1.0f / 60.0f, 4);
        body_sync_collect(guest.sync, tick_no);
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(guest.sync, ID0), "a touch of the last holder ended the hold");
}

static void test_a_settled_hold_ends_at_the_first_contact(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    body_sync_apply(guest.sync, tick_no);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){6.0f, 0.0f, 0.0f});
    int ticks = 0;
    for (; ticks < 30 && body_sync_is_local(guest.sync, ID0); ticks++) {
        tick_no++;
        b3World_Step(guest.world, 1.0f / 60.0f, 4);
        body_sync_collect(guest.sync, tick_no);
    }
    TEST_ASSERT_FALSE_MESSAGE(body_sync_is_local(guest.sync, ID0), "the hold did not end at the contact");
    TEST_ASSERT_TRUE(b3Body_IsAwake(guest.bodies[0]));
    records(&guest, &host);
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
}

static void test_a_settled_hold_ends_at_rest(void) {
    body_sync_id_t id = body_sync_id_make(5, 1);
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_SETTLED);
    for (int i = 0; i < 300 && body_sync_is_local(guest.sync, id); i++) {
        tick_no++;
        step(&guest);
    }
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, id));
    records(&guest, &host);
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, id));
}

static void test_stale_generations_left_seats_and_refusals(void) {
    body_sync_id_t old = body_sync_id_make(9, 1);
    step(&host);
    uint32_t size;
    TEST_ASSERT_TRUE(body_sync_write_state(host.sync, GUEST, packet, 1200, &size));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(guest.sync, old));
    body_sync_bind_t bind = {.body = guest.bodies[9], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST, .number = 7};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(guest.sync, body_sync_id_make(9, 2), &bind));
    body_sync_authority_t a;
    body_sync_authority(guest.sync, body_sync_id_make(9, 2), &a);
    TEST_ASSERT_EQUAL_UINT16(7, a.number);
    TEST_ASSERT_EQUAL(BODY_SYNC_TAKEN, body_sync_bind(guest.sync, body_sync_id_make(9, 3), &bind));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, 5, packet, size));
    body_sync_traffic_t t;
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t);
    TEST_ASSERT_EQUAL_UINT32(1, t.stale);
    TEST_ASSERT_EQUAL(BODY_SYNC_UNKNOWN, body_sync_claim(guest.sync, old, BODY_SYNC_HOLD_UNTIL_RELEASE));

    body_sync_id_t id = body_sync_id_make(2, 1);
    body_sync_assign(host.sync, id, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    TEST_ASSERT_FALSE(body_sync_is_local(host.sync, id));
    body_sync_seat_left(host.sync, GUEST);
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, id));
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_assign(host.sync, id, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_assign(guest.sync, id, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_set_flags(host.sync, id, 0x10));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, id, 0x05));
    TEST_ASSERT_EQUAL_UINT8(0x05, body_sync_flags(host.sync, id));

    /* a guest without a host can neither claim nor release */
    body_sync_claim(other.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_seat_left(other.sync, BODY_SYNC_SEAT_HOST);
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_release(other.sync, ID0));
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_claim(other.sync, body_sync_id_make(3, 1), BODY_SYNC_HOLD_UNTIL_RELEASE));
}

/* A full queue answers FULL on the guest; the host owes and never drops an announcement. */
static void test_queues_never_drop(void) {
    tick_all();
    body_sync_result_t r = BODY_SYNC_OK;
    uint32_t taken = 0;
    for (uint32_t i = 0; i < BODIES && r == BODY_SYNC_OK; i++) {
        r = body_sync_claim(guest.sync, body_sync_id_make(i, 1), BODY_SYNC_HOLD_UNTIL_RELEASE);
        taken += r == BODY_SYNC_OK ? 1u : 0u;
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_FULL, r);
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_RECORDS_QUEUED, taken);
    for (uint32_t i = 0; i < BODIES; i++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, body_sync_id_make(i, 1), OTHER, BODY_SYNC_HOLD_UNTIL_RELEASE));
    }
    TEST_ASSERT_EQUAL_UINT32(BODIES, records(&host, &other));
    for (uint32_t i = 0; i < BODIES; i++) {
        TEST_ASSERT_TRUE(body_sync_is_local(other.sync, body_sync_id_make(i, 1)));
    }
}

/* Truncations, bit flips and random bytes on both receive calls: OK or FORMAT, nothing else,
   and every accepted packet goes through apply, a step and collect without a Box3D assert. */
static void test_receive_fuzz(void) {
    tick_all();
    step(&host);
    uint32_t size;
    TEST_ASSERT_TRUE(body_sync_write_state(host.sync, GUEST, packet, 1200, &size));
    uint8_t valid[1200], buffer[1300];
    memcpy(valid, packet, size);
    uint64_t seed = 0x1234;
    for (uint32_t cut = 0; cut < size; cut++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_FORMAT, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, 1, valid, cut));
    }
    for (int i = 0; i < 3000; i++) {
        memcpy(buffer, valid, size);
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        buffer[(seed >> 33) % size] ^= (uint8_t)(1u << ((seed >> 20) % 8));
        body_sync_result_t r = body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + (uint32_t)i, buffer, size);
        TEST_ASSERT_TRUE(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
        if (r == BODY_SYNC_OK && i % 8 == 0) {
            step(&guest);
        }
    }
#ifndef SEAM_REAL /* the stub's own byte layout: the codec's suite covers the real one */
    /* rotations at the edge of the tolerance reach Box3D unit */
    for (int i = 0; i < 64; i++) {
        memcpy(buffer, valid, size);
        float w = 1.0f + 0.0099f * ((float)(i % 3) - 1.0f);
        memcpy(buffer + STUB_HEADER_BYTES + 6 + 12 + 12, &w, 4); /* id, flags, locks, position, rotation xyz */
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, tick_no + 5000u + (uint32_t)i, buffer, size));
        b3Body_SetTransform(guest.bodies[0], (b3Vec3){30.0f, 5.0f, 30.0f}, b3Quat_identity);
        step(&guest);
    }
#endif
    for (int i = 0; i < 3000; i++) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        uint32_t n = (uint32_t)((seed >> 33) % sizeof(buffer));
        for (uint32_t k = 0; k < n; k++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            buffer[k] = (uint8_t)(seed >> 56);
        }
        body_sync_result_t r = body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, 3, buffer, n);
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
    stub_record_t assign = {.type = STUB_REC_ASSIGN, .id = body_sync_id_make(1, 1), .seat = GUEST, .number = 9};
    uint32_t rs = stub_wire_put_record(&assign, buffer, sizeof(buffer));
    TEST_ASSERT_EQUAL(BODY_SYNC_FORMAT, body_sync_receive_record(host.sync, GUEST, 4, buffer, rs));
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_receive_state(guest.sync, OTHER, 4, valid, size));
    body_sync_traffic_t t;
    body_sync_traffic(guest.sync, BODY_SYNC_SEAT_HOST, &t);
    TEST_ASSERT_TRUE(t.refused >= size);
}

/* Motion locks travel with the pose: whoever simulates a body next continues the last owner's
   locks, never ones this endpoint held before the body was a copy. */
static const b3MotionLocks ANGULAR_LOCKED = {.angularX = true, .angularY = true, .angularZ = true};

static int angular_locks(const side_t *s) {
    b3MotionLocks l = b3Body_GetMotionLocks(s->bodies[0]);
    return l.angularX + l.angularY + l.angularZ;
}

static void lock_everywhere(void) {
    b3Body_SetMotionLocks(host.bodies[0], ANGULAR_LOCKED);
    b3Body_SetMotionLocks(guest.bodies[0], ANGULAR_LOCKED);
    b3Body_SetMotionLocks(other.bodies[0], ANGULAR_LOCKED);
    tick_all();
}

static void test_locks_follow_the_last_owner_on_a_grant(void) {
    lock_everywhere();
    TEST_ASSERT_EQUAL_INT(0, angular_locks(&guest)); /* a copy turns freely to its owner's rotation */
    b3Body_SetMotionLocks(host.bodies[0], (b3MotionLocks){0}); /* the host frees them: a knock */
    tick_all();
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_EQUAL_INT(0, angular_locks(&guest));
    b3Body_SetMotionLocks(guest.bodies[0], ANGULAR_LOCKED);
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    tick_all();
    tick_all();
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_EQUAL_INT(3, angular_locks(&host));
}

static void test_locks_follow_the_last_owner_when_a_settled_hold_returns(void) {
    lock_everywhere();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    tick_all();
    b3Body_SetMotionLocks(guest.bodies[0], (b3MotionLocks){0});
    tick_all();
    for (int i = 0; i < 300 && body_sync_is_local(guest.sync, ID0); i++) {
        tick_all();
    }
    tick_all();
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_EQUAL_INT(0, angular_locks(&host));
}

static void test_locks_follow_the_last_owner_when_its_seat_leaves(void) {
    lock_everywhere();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetMotionLocks(guest.bodies[0], (b3MotionLocks){0});
    tick_all();
    body_sync_seat_left(host.sync, GUEST);
    tick_no++;
    step(&host); /* the guest is gone: nothing more from it */
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_EQUAL_INT(0, angular_locks(&host));
}

static void test_locks_follow_the_last_owner_on_a_forced_move(void) {
    lock_everywhere();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetMotionLocks(guest.bodies[0], (b3MotionLocks){0});
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, OTHER, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    records(&host, &other);
    tick_all();
    tick_all();
    TEST_ASSERT_TRUE(body_sync_is_local(other.sync, ID0));
    TEST_ASSERT_EQUAL_INT(0, angular_locks(&other));
}

/* A body gone from the guest to the host and on to the other guest: the host relays nothing of
   the guest's old states under the new owner, so no copy goes back to where the guest left it. */
static void test_no_copy_goes_back_to_an_old_owners_pose(void) {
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
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE(fabsf(b3Body_GetPosition(guest.bodies[0]).x - old.x) > 4.0f);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, OTHER, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    records(&host, &other);
    for (int i = 0; i < 30; i++) {
        tick_all();
        TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(guest.bodies[0]).x - old.x) > 4.0f, "a copy went back to the old owner's pose");
    }
}

/* Steps every world with no state packet delivered: only reliable records move. */
static void tick_dark(void) {
    tick_no++;
    step(&host);
    step(&guest);
    step(&other);
}

/* HOST -> the guest -> HOST, the guest's own take and release: a host state from before its take,
   late past the whole ownership, is of the first ownership and plays nothing. */
static void test_a_state_from_before_a_guests_own_take_plays_nothing_after_it(void) {
    static uint8_t late[8][CAPACITY + 64];
    static uint32_t late_size[8];
    tick_all();
    tick_all();
    const b3Vec3 start = b3Body_GetPosition(guest.bodies[0]);
    b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){0.0f, 0.5f, 0.0f}); /* awake: sent this tick */
    tick_dark();
    uint32_t held = 0, size = 0;
    while (held < 8 && body_sync_write_state(host.sync, GUEST, late[held], CAPACITY, &size)) {
        late_size[held++] = size;
        uint32_t n = numbers[BODY_SYNC_SEAT_HOST][GUEST]++;
        body_sync_state_sent(host.sync, GUEST, n);
        body_sync_resolve(host.sync, GUEST, n, true);
    }
    const uint32_t late_tick = tick_no;
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){start.x + 5.0f, start.y, start.z}, b3Quat_identity);
    for (int i = 0; i < 10; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    records(&guest, &host);
    records(&host, &guest);
    for (uint32_t k = 0; k < held; k++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, late_tick, late[k], late_size[k]));
    }
    for (int i = 0; i < 40; i++) {
        tick_dark();
        TEST_ASSERT_TRUE_MESSAGE(b3Body_GetPosition(guest.bodies[0]).x > start.x + 4.0f, "the copy went back to the pose from before the guest's take");
    }
}

/* A handover does not wait for the state that would carry the body's flags and locks: the grant
   and the release carry them. The type is the hold's on both sides. */
static void test_a_handover_carries_flags_and_locks(void) {
    tick_all();
    tick_all();
    body_sync_set_flags(host.sync, ID0, 6);
    b3Body_SetType(host.bodies[0], b3_kinematicBody);
    b3Body_SetMotionLocks(host.bodies[0], (b3MotionLocks){.angularY = true});
    tick_dark();
    tick_dark();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_dark();
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_EQUAL_UINT8(6, body_sync_flags(guest.sync, ID0));
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(guest.bodies[0]));
    b3MotionLocks l = b3Body_GetMotionLocks(guest.bodies[0]);
    TEST_ASSERT_TRUE(l.angularY && !l.angularX && !l.angularZ);
    /* and back: the guest changes them and releases before any state of it reaches the host */
    body_sync_set_flags(guest.sync, ID0, 9);
    b3Body_SetType(guest.bodies[0], b3_kinematicBody);
    b3Body_SetMotionLocks(guest.bodies[0], (b3MotionLocks){.angularX = true, .angularZ = true});
    tick_dark();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    records(&guest, &host);
    tick_dark();
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_EQUAL_UINT8(9, body_sync_flags(host.sync, ID0));
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(host.bodies[0]));
    l = b3Body_GetMotionLocks(host.bodies[0]);
    TEST_ASSERT_TRUE(l.angularX && l.angularZ && !l.angularY);
}

/* A grant of the host's own body to a guest carries the flags and data the host set, not those of
   a guest that owned it before: what the host received of that guest is an older ownership's,
   on the host itself and on the new owner, at the grant and after. */
static void test_a_grant_of_the_hosts_body_carries_the_hosts_flags(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    const uint8_t mine = 1, hosts = 2;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(guest.sync, ID0, 0x05));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_data(guest.sync, ID0, &mine, 1));
    for (int i = 0; i < 6; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0x05, body_sync_flags(host.sync, ID0), "the guest's flags never reached the host: the case proves nothing");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    for (int i = 0; i < 6; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, ID0, 0x0A));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_data(host.sync, ID0, &hosts, 1));
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(other.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&other, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    }
    records(&host, &other);
    for (int k = 0; k < 4; k++) {
        uint8_t data = 0;
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(0x0A, body_sync_flags(host.sync, ID0), "the host reads an older owner's flags");
        TEST_ASSERT_EQUAL_UINT32(1, body_sync_data(host.sync, ID0, &data, 1));
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(hosts, data, "the host reads an older owner's data");
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(0x0A, body_sync_flags(other.sync, ID0), "the new owner goes on from an older owner's flags");
        TEST_ASSERT_EQUAL_UINT32(1, body_sync_data(other.sync, ID0, &data, 1));
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(hosts, data, "the new owner goes on from an older owner's data");
        tick_all();
    }
}

/* A grant may name the hold the host reads for the claimant; a hold no claim can name is refused
   and answers nothing, so the claim stays pending. */
static void test_a_grant_as_an_unclaimable_hold_is_refused(void) {
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED));
    records(&guest, &host);
    body_sync_claim_event_t c;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &c));
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_answer_as(host.sync, &c, BODY_SYNC_HOLD_UNTIL_REST));
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_answer_as(host.sync, &c, (body_sync_hold_t)7));
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, ID0, &a));
    TEST_ASSERT_EQUAL_UINT8(BODY_SYNC_SEAT_HOST, a.seat);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer_as(host.sync, &c, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, ID0, &a));
    TEST_ASSERT_EQUAL_UINT8(GUEST, a.seat);
    TEST_ASSERT_EQUAL(BODY_SYNC_HOLD_UNTIL_RELEASE, a.hold);
}

/* The host keeps older states for 16 characters; one more binds as any body and is counted, and
   an unbind frees its place for the next. */
static void test_characters_past_the_agent_rings_are_counted(void) {
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull cube = b3MakeBoxHull(0.3f, 0.9f, 0.3f);
    body_sync_id_t ids[17];
    for (uint32_t i = 0; i < 17; i++) {
        b3BodyDef d = b3DefaultBodyDef();
        d.type = b3_dynamicBody;
        d.position = (b3Vec3){(float)i * 2.0f, 0.9f, 40.0f};
        b3BodyId body = b3CreateBody(host.world, &d);
        b3CreateHullShape(body, &shape, &cube.base);
        ids[i] = body_sync_id_make(BODIES + i, 1);
        body_sync_bind_t bind = {.body = body, .body_class = BODY_SYNC_CLASS_CHARACTER, .authority = BODY_SYNC_SEAT_HOST};
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(host.sync, ids[i], &bind));
        TEST_ASSERT_EQUAL_UINT32(i < 16 ? 0u : 1u, body_sync_agent_overflow(host.sync));
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(host.sync, ids[0]));
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_dynamicBody;
    b3BodyId body = b3CreateBody(host.world, &d);
    b3CreateHullShape(body, &shape, &cube.base);
    body_sync_bind_t bind = {.body = body, .body_class = BODY_SYNC_CLASS_CHARACTER, .authority = BODY_SYNC_SEAT_HOST};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(host.sync, body_sync_id_make(BODIES + 17, 1), &bind));
    TEST_ASSERT_EQUAL_UINT32(1, body_sync_agent_overflow(host.sync));
    TEST_ASSERT_EQUAL_UINT32(0, body_sync_agent_overflow(guest.sync));
}

/* A late state packet arriving after a newer one changes nothing: it neither counts as a pose
   nor moves back the authority number its sender declared. */
static void test_a_late_packet_changes_nothing(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){2.0f, 0.0f, 0.0f});
    tick_no++;
    step(&host);
    step(&guest);
    uint32_t old_size = 0;
    TEST_ASSERT_TRUE(body_sync_write_state(guest.sync, BODY_SYNC_SEAT_HOST, packet, CAPACITY, &old_size));
    static uint8_t old[CAPACITY];
    memcpy(old, packet, old_size);
    uint32_t old_tick = tick_no;
    body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_assign(host.sync, ID0, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE);
    records(&host, &guest);
    tick_all(); /* the guest declares the new number */
    tick_all();
    body_sync_traffic_t t0, t1;
    body_sync_receive_state(host.sync, GUEST, old_tick, old, old_size); /* itself stale or rejected */
    body_sync_traffic(host.sync, GUEST, &t0);
    for (int i = 0; i < 6; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){2.0f + (float)(i % 2), 0.0f, 0.0f});
        tick_all();
    }
    body_sync_traffic(host.sync, GUEST, &t1);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(t0.rejected, t1.rejected, "a late packet made the host reject the owner's poses");
    b3Vec3 g = b3Body_GetPosition(guest.bodies[0]), h = b3Body_GetPosition(host.bodies[0]);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(g.x - h.x) < 0.2f, "the host's copy froze");
}

/* A copy holds still without news, and one placed far away does not drift on the velocity it
   was driven with before. */
static void test_a_copy_stops_without_news_and_after_a_jump(void) {
    tick_all();
    tick_all();
    for (int i = 0; i < 3; i++) {
        b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){3.0f, 0.0f, 0.0f});
        tick_all();
    }
    TEST_ASSERT_TRUE(speed_of(guest.bodies[0]) > 1.0f); /* driven */
    b3Vec3 last = b3Body_GetPosition(guest.bodies[0]);
    tick_dark();
    tick_dark();
    b3Vec3 now = b3Body_GetPosition(guest.bodies[0]);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(now.x - last.x) < 0.06f, "a copy without news coasted");
    tick_dark();
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(guest.bodies[0]).x - now.x) < 1e-5f, "a copy without news coasted");
    for (int i = 0; i < 3; i++) {
        b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){3.0f, 0.0f, 0.0f});
        tick_all();
    }
    b3Body_SetTransform(host.bodies[0], (b3Vec3){12.0f, 0.2f, 12.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){0.0f, 0.0f, 0.0f});
    tick_all();
    tick_all(); /* the copy jumps, and steps once from there */
#ifdef SEAM_REAL
    for (int i = 0; i < 6; i++) {
        tick_all(); /* playback delay, and the pace catching up the dark ticks */
    }
#endif
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(guest.bodies[0]).x - 12.0f) < 0.02f, "a placed copy drifted on its old velocity");
}

/* A guest that leaves and comes back with its tick count started over is heard again. */
static void test_a_rejoined_guest_with_new_ticks_is_heard(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    for (int i = 0; i < 4; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){1.0f, 0.0f, 0.0f});
        tick_all();
    }
    body_sync_seat_left(host.sync, GUEST);
    body_sync_seat_joined(host.sync, GUEST);
    body_sync_destroy(guest.sync);
    body_sync_config_t config = config_for(guest.world, GUEST);
    guest.sync = body_sync_create(&config);
    TEST_ASSERT_NOT_NULL(guest.sync);
    for (uint32_t i = 0; i < BODIES; i++) {
        body_sync_bind_t bind = {.body = guest.bodies[i], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(guest.sync, body_sync_id_make(i, 1), &bind));
    }
    body_sync_seat_joined(guest.sync, BODY_SYNC_SEAT_HOST);
    tick_back[GUEST] = 90; /* its new session counts from far below the old one */
    numbers[GUEST][BODY_SYNC_SEAT_HOST] = 0;
    numbers[BODY_SYNC_SEAT_HOST][GUEST] = 0;
    tick_all();
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    body_sync_traffic_t t0, t1;
    body_sync_traffic(host.sync, GUEST, &t0);
    for (int i = 0; i < 8; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){-1.5f, 0.0f, 0.0f});
        tick_all();
    }
    body_sync_traffic(host.sync, GUEST, &t1);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(t0.stale, t1.stale, "the rejoined guest's packets read as stale");
    b3Vec3 g = b3Body_GetPosition(guest.bodies[0]), h = b3Body_GetPosition(host.bodies[0]);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(g.x - h.x) < 0.1f, "the host froze the rejoined guest's body");
}

/* A body its owner carried (kinematic, at its driver's velocity) that the host takes back with no
   holder falls from rest: the carry's velocity was never its own. */
static void test_a_take_back_from_a_carry_starts_at_rest(void) {
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    b3Body_SetType(guest.bodies[0], b3_kinematicBody);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, ID0, body_sync_id_make(299, 1)));
    for (int i = 0; i < 10; i++) {
        b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){1.5f, 0.0f, 0.0f});
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(host.bodies[0]));
    TEST_ASSERT_TRUE_MESSAGE(speed_of(host.bodies[0]) < 1e-4f, "the take-back kept the carry's velocity");
}

/* The base type travels with the body: what its owner sets for when nobody holds it outlives every
   later move, whoever simulates it next; only the owner sets it. */
static void test_a_base_motion_travels_and_outlives_every_move(void) {
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_set_base_motion(guest.sync, ID0, true));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_base_motion(host.sync, ID0, true));
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(host.bodies[0]), "a free body did not take its base at once");
    tick_all();
    tick_all();
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, ID0, &a));
    TEST_ASSERT_TRUE_MESSAGE(a.base_kinematic, "the copy did not hear the base");
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(guest.bodies[0]), "the grant lost the host's base");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_base_motion(guest.sync, ID0, false)); /* knocked over */
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(guest.bodies[0]));
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(host.bodies[0]), "the move put back the bind's type over the owner's base");
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, ID0, &a));
    TEST_ASSERT_FALSE(a.base_kinematic);
    /* A held body is its holder's to drive; let go, it takes its base. */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, ID0, body_sync_id_make(299, 1)));
    b3Body_SetType(host.bodies[0], b3_kinematicBody);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_base_motion(host.sync, ID0, false));
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(host.bodies[0]), "a held body was given its base");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, ID0, BODY_SYNC_ID_NONE));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(host.bodies[0]));
}

/* The host's release lets go as a holder set to none does: a carried body takes its base, never
   hangs kinematic with nobody holding it. */
static void test_the_hosts_release_lets_go_of_a_carried_body(void) {
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, ID0, body_sync_id_make(299, 1)));
    b3Body_SetType(host.bodies[0], b3_kinematicBody);
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(host.sync, ID0));
    TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(host.bodies[0]), "released, it hangs kinematic with no holder");
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(host.bodies[0]));
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, ID0, &a));
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, a.holder);
}

/* A claim the host refuses leaves nothing of the claimant's own base behind: the copy reads the
   owner's, and the next claim starts from it. */
static void test_a_refused_claim_keeps_the_owners_base(void) {
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_base_motion(guest.sync, ID0, true)); /* optimistic */
    records(&guest, &host);
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    /* At the refusal, before any state: a host at rest may send none for long. */
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, ID0, &a));
    TEST_ASSERT_FALSE_MESSAGE(a.base_kinematic, "a refused claim's own base outlived the refusal");
    for (int i = 0; i < 4; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, ID0, &a));
    TEST_ASSERT_FALSE(a.base_kinematic);
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(guest.bodies[0]), "the next claim started from the refused one's base");
}

/* The owner's base heard while a claim waits is the one the copy keeps once the claim is refused:
   the host has no reason to send it again. */
static void test_a_base_heard_while_a_claim_waits_survives_its_refusal(void) {
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_base_motion(host.sync, ID0, true));
    tick_all();
    tick_all();
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, ID0, &a));
    TEST_ASSERT_TRUE(a.base_kinematic);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_base_motion(host.sync, ID0, false)); /* knocked over */
    tick_all(); /* the host's state with the new base, then the claim */
    body_sync_claim_event_t c;
    while (body_sync_poll_claim(host.sync, &c)) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, false));
    }
    records(&host, &guest);
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, ID0, &a));
    TEST_ASSERT_FALSE_MESSAGE(a.base_kinematic, "the copy lost the base the host sent while its claim waited");
    for (int i = 0; i < 4; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, ID0, &a));
    TEST_ASSERT_FALSE(a.base_kinematic);
}

/* A forced move starts with no holder even to the seat that has the body: on the host itself, and
   on a guest that owns it, which takes the record's hold. */
static void test_a_forced_move_to_the_owner_starts_with_no_holder(void) {
    tick_all();
    const body_sync_id_t carrier = body_sync_id_make(299, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, ID0, carrier));
    b3Body_SetType(host.bodies[0], b3_kinematicBody);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, ID0, &a));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(BODY_SYNC_ID_NONE, a.holder, "a forced move to the host kept the carrier");
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(host.bodies[0]));
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, ID0, carrier));
    b3Body_SetType(guest.bodies[0], b3_kinematicBody);
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, GUEST, BODY_SYNC_HOLD_UNTIL_SETTLED));
    records(&host, &guest);
    tick_all();
    TEST_ASSERT_TRUE(body_sync_is_local(guest.sync, ID0));
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, ID0, &a));
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_HOLD_UNTIL_SETTLED, a.hold, "the owner kept its hold over the forced one");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(BODY_SYNC_ID_NONE, a.holder, "the owner kept its carrier through a forced move");
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(guest.bodies[0]));
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, ID0, &a));
    TEST_ASSERT_EQUAL(BODY_SYNC_HOLD_UNTIL_SETTLED, a.hold);
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, a.holder);
}

/* A guest's interaction body bound on the host counts toward that guest's bound from the bind, so
   its unbind and moves never take the count below zero. */
static void test_a_bound_interaction_body_counts_for_its_owner(void) {
    const sync_authority_t *auth = body_sync_core_authority(host.sync);
    TEST_ASSERT_EQUAL_UINT32(0, sync_authority_owned(auth, GUEST));
    const body_sync_id_t id = body_sync_id_make(5, 2);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(host.sync, body_sync_id_make(5, 1)));
    body_sync_bind_t bind = {.body = host.bodies[5], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = GUEST, .hold = BODY_SYNC_HOLD_UNTIL_REST};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(host.sync, id, &bind));
    TEST_ASSERT_EQUAL_UINT32(1, sync_authority_owned(auth, GUEST));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(host.sync, id));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, sync_authority_owned(auth, GUEST), "the count fell below zero");
    const body_sync_id_t again = body_sync_id_make(5, 3);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(host.sync, again, &bind));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, again, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL_UINT32(0, sync_authority_owned(auth, GUEST));
}

/* A late joiner's world for body_sync_table_apply: scene bodies in slots 0 and 1, spawns made on
   demand in the air with no floor below; template 1 cannot be made. */
typedef struct joiner {
    b3WorldId world;
    b3BodyId bodies[BODY_SYNC_BODIES_MAX];
    uint32_t live;
    uint32_t unbindable; /* slot + 1 whose bind the world answers with a static body, 0 none */
} joiner_t;
static joiner_t joiner;

static b3BodyId joiner_make(uint32_t slot, const float at[3], const float turn[4]) {
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_dynamicBody;
    d.position = (b3Vec3){at[0], at[1], at[2]};
    d.rotation = (b3Quat){{turn[0], turn[1], turn[2]}, turn[3]};
    b3BodyId body = b3CreateBody(joiner.world, &d);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    b3CreateHullShape(body, &shape, &cube.base);
    joiner.bodies[slot] = body;
    joiner.live++;
    return body;
}

static body_sync_id_t joiner_scene(void *context, uint32_t slot) {
    (void)context;
    return slot < 2 && b3Body_IsValid(joiner.bodies[slot]) ? body_sync_id_make(slot, 1) : BODY_SYNC_ID_NONE;
}

static b3BodyId joiner_spawn(void *context, const body_sync_table_entry_t *e) {
    (void)context;
    return e->source == 1 ? b3_nullBodyId : joiner_make(body_sync_id_slot(e->id), e->position, e->rotation);
}

static void joiner_remove(void *context, body_sync_id_t id) {
    (void)context;
    b3DestroyBody(joiner.bodies[body_sync_id_slot(id)]);
    joiner.bodies[body_sync_id_slot(id)] = b3_nullBodyId;
    joiner.live--;
}

static bool joiner_bind(void *context, body_sync_id_t id, b3BodyId *body, body_sync_class_t *body_class) {
    (void)context;
    *body = joiner.bodies[body_sync_id_slot(id)];
    *body_class = BODY_SYNC_CLASS_LIGHT;
    if (joiner.unbindable == body_sync_id_slot(id) + 1u) {
        b3BodyDef d = b3DefaultBodyDef();
        *body = b3CreateBody(joiner.world, &d); /* static: no seam binds it */
    }
    return b3Body_IsValid(*body);
}

static const float UNIT[4] = {0.0f, 0.0f, 0.0f, 1.0f};

static body_sync_t *joiner_start(void) {
    memset(&joiner, 0, sizeof(joiner));
    b3WorldDef def = b3DefaultWorldDef();
    def.gravity = (b3Vec3){0.0f, -12.0f, 0.0f};
    joiner.world = b3CreateWorld(&def);
    joiner_make(0, (const float[3]){0.0f, 1.0f, 0.0f}, UNIT);
    joiner_make(1, (const float[3]){1.0f, 1.0f, 0.0f}, UNIT);
    body_sync_config_t config = config_for(joiner.world, OTHER);
    config.light_mass_max = 20.0f;
    body_sync_t *seam = body_sync_create(&config);
    TEST_ASSERT_NOT_NULL(seam);
    body_sync_seat_joined(seam, BODY_SYNC_SEAT_HOST);
    return seam;
}

static const body_sync_table_world_t JOINER_WORLD = {
    .slots = BODY_SYNC_BODIES_MAX,
    .spawn_base = 2,
    .template_count = 2,
    .scene_id = joiner_scene,
    .spawn = joiner_spawn,
    .remove = joiner_remove,
    .bind = joiner_bind,
};

/* A table is taken whole or not at all: a spawn that fails undoes the spawns before it and leaves
   the scene bodies the table lacks; a table taken binds a body in a hand held, and it hangs in
   that hand instead of falling before its owner's first state. */
static void test_a_late_joiner_takes_its_table_whole_or_not_at_all(void) {
    memset(&joiner, 0, sizeof(joiner));
    b3WorldDef def = b3DefaultWorldDef();
    def.gravity = (b3Vec3){0.0f, -12.0f, 0.0f};
    joiner.world = b3CreateWorld(&def);
    joiner_make(0, (const float[3]){0.0f, 1.0f, 0.0f}, UNIT);
    joiner_make(1, (const float[3]){1.0f, 1.0f, 0.0f}, UNIT);
    body_sync_config_t config = config_for(joiner.world, OTHER);
    config.light_mass_max = 20.0f; /* a light copy with no holder would be simulated here, and fall */
    body_sync_t *seam = body_sync_create(&config);
    TEST_ASSERT_NOT_NULL(seam);
    body_sync_seat_joined(seam, BODY_SYNC_SEAT_HOST);
    const body_sync_id_t carrier = body_sync_id_make(500, 1);
    body_sync_table_entry_t e[3] = {
        {.id = body_sync_id_make(0, 1), .seat = GUEST, .number = 3, .holder = carrier, .flags = 2, .source = BODY_SYNC_TABLE_SCENE,
         .position = {0.0f, 2.0f, 0.0f}, .rotation = {0.0f, 0.0f, 0.0f, 1.0f}},
        {.id = carrier, .seat = GUEST, .source = 0, .position = {0.0f, 1.0f, 0.0f}, .rotation = {0.0f, 0.0f, 0.0f, 1.0f}},
        {.id = body_sync_id_make(501, 1), .hold = BODY_SYNC_HOLD_UNTIL_SETTLED, .source = 1, .position = {2.0f, 2.0f, 0.0f},
         .rotation = {0.0f, 0.0f, 0.0f, 1.0f}, .velocity = {3.0f, 0.0f, 0.0f}},
    };
    static uint8_t bytes[BODY_SYNC_TABLE_HEADER_BYTES + 3 * BODY_SYNC_TABLE_ENTRY_BYTES];
    body_sync_table_world_t world = JOINER_WORLD;
    char why[128];
    uint32_t size = body_sync_table_encode(e, 3, bytes, sizeof(bytes));
    TEST_ASSERT_FALSE(body_sync_table_apply(seam, bytes, size, &world, why, sizeof(why)));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(2, joiner.live, "a failed spawn left the world changed");
    TEST_ASSERT_TRUE(b3Body_IsValid(joiner.bodies[0]) && b3Body_IsValid(joiner.bodies[1]));
    body_sync_authority_t a;
    TEST_ASSERT_FALSE(body_sync_authority(seam, e[0].id, &a));
    size = body_sync_table_encode(e, 2, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE_MESSAGE(body_sync_table_apply(seam, bytes, size, &world, why, sizeof(why)), why);
    TEST_ASSERT_FALSE_MESSAGE(b3Body_IsValid(joiner.bodies[1]), "a scene body the host no longer has stayed");
    for (int i = 0; i < 20; i++) {
        body_sync_apply(seam, tick_no + (uint32_t)i);
        b3World_Step(joiner.world, 1.0f / 60.0f, 4);
        body_sync_collect(seam, tick_no + (uint32_t)i);
    }
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(joiner.bodies[0]).y - 2.0f) < 1e-3f, "the body in a hand fell");
    TEST_ASSERT_TRUE(body_sync_authority(seam, e[0].id, &a));
    TEST_ASSERT_EQUAL_UINT8(GUEST, a.seat);
    TEST_ASSERT_EQUAL_UINT16(3, a.number);
    TEST_ASSERT_EQUAL_UINT32(carrier, a.holder);
    TEST_ASSERT_EQUAL_UINT8(2, body_sync_flags(seam, e[0].id));
    body_sync_destroy(seam);
    b3DestroyWorld(joiner.world);
}

/* A body the world would hand the seam unbindable fails the table before anything changes: the
   spawns are undone, no body is bound, and the scene body the table lacks, its pose and type
   stay; a seam that already holds a body takes no table. */
static void test_a_table_the_seam_cannot_bind_changes_nothing(void) {
    body_sync_t *seam = joiner_start();
    body_sync_table_entry_t e[3] = {
        {.id = body_sync_id_make(0, 1), .seat = BODY_SYNC_SEAT_HOST, .source = BODY_SYNC_TABLE_SCENE, .position = {3.0f, 2.0f, 0.0f},
         .rotation = {0.0f, 0.0f, 0.0f, 1.0f}, .base_kinematic = true},
        {.id = body_sync_id_make(500, 1), .seat = BODY_SYNC_SEAT_HOST, .source = 0, .position = {0.0f, 1.0f, 2.0f}, .rotation = {0.0f, 0.0f, 0.0f, 1.0f}},
        {.id = body_sync_id_make(501, 1), .seat = BODY_SYNC_SEAT_HOST, .source = 0, .position = {2.0f, 1.0f, 2.0f}, .rotation = {0.0f, 0.0f, 0.0f, 1.0f}},
    };
    static uint8_t bytes[BODY_SYNC_TABLE_HEADER_BYTES + 3 * BODY_SYNC_TABLE_ENTRY_BYTES];
    body_sync_table_world_t world = JOINER_WORLD;
    char why[160] = "";
    uint32_t size = body_sync_table_encode(e, 3, bytes, sizeof(bytes));
    joiner.unbindable = 501 + 1;
    TEST_ASSERT_FALSE(body_sync_table_apply(seam, bytes, size, &world, why, sizeof(why)));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(why, "cannot bind"), why);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(2, joiner.live, "the spawns stayed");
    TEST_ASSERT_TRUE_MESSAGE(b3Body_IsValid(joiner.bodies[1]), "a scene body was removed by a table refused");
    body_sync_authority_t a;
    TEST_ASSERT_FALSE_MESSAGE(body_sync_authority(seam, e[0].id, &a), "a body stayed bound");
    TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(joiner.bodies[0]), "a scene body took the refused table's type");
    TEST_ASSERT_TRUE_MESSAGE(fabsf(b3Body_GetPosition(joiner.bodies[0]).x) < 1e-6f, "a scene body took the refused table's pose");
    joiner.unbindable = 0;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_table_apply(seam, bytes, size, &world, why, sizeof(why)), why);
    TEST_ASSERT_FALSE(body_sync_table_apply(seam, bytes, size, &world, why, sizeof(why)));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(why, "a seam with a body bound"), why);
    body_sync_destroy(seam);
    b3DestroyWorld(joiner.world);
}

/* The check lets a rotation be off a unit by its tolerance; Box3D takes only one within 20 float
   epsilons. Such a table reaches the world normalised: no assert (tearDown counts them), and the
   bodies turn as the host's do. */
static void test_a_rotation_off_a_unit_within_the_tolerance_is_normalised(void) {
    body_sync_t *seam = joiner_start();
    const float off = 1.0f + 0.9f * BODY_SYNC_TABLE_UNIT_TOLERANCE, h = 0.70710678f * off;
    body_sync_table_entry_t e[2] = {
        {.id = body_sync_id_make(0, 1), .seat = BODY_SYNC_SEAT_HOST, .source = BODY_SYNC_TABLE_SCENE, .position = {0.0f, 1.0f, 0.0f},
         .rotation = {0.0f, h, 0.0f, h}},
        {.id = body_sync_id_make(500, 1), .seat = BODY_SYNC_SEAT_HOST, .source = 0, .position = {0.0f, 1.0f, 2.0f}, .rotation = {0.0f, 0.0f, 0.0f, off}},
    };
    static uint8_t bytes[BODY_SYNC_TABLE_HEADER_BYTES + 2 * BODY_SYNC_TABLE_ENTRY_BYTES];
    body_sync_table_world_t world = JOINER_WORLD;
    char why[160] = "";
    uint32_t size = body_sync_table_encode(e, 2, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE_MESSAGE(body_sync_table_apply(seam, bytes, size, &world, why, sizeof(why)), why);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, box3d_asserts, "a rotation off a unit reached Box3D");
    b3Quat q = b3Body_GetRotation(joiner.bodies[0]);
    TEST_ASSERT_TRUE(fabsf(q.v.y - 0.70710678f) < 1e-4f && fabsf(q.s - 0.70710678f) < 1e-4f);
    body_sync_destroy(seam);
    b3DestroyWorld(joiner.world);
}

static uint8_t from_scene(void *context, body_sync_id_t id) {
    (void)context;
    (void)id;
    return BODY_SYNC_TABLE_SCENE;
}

static body_sync_id_t host_scene(void *context, uint32_t slot) {
    (void)context;
    return slot < BODIES ? body_sync_id_make(slot, 1) : BODY_SYNC_ID_NONE;
}

/* The host writes only what a joiner of its config takes: a body past the bounds is written at
   them, one past the speed or the spin within its limit, and the holder of a body whose carrier
   was unbound is none. */
static void test_a_table_written_is_a_table_checked(void) {
    tick_all();
    b3Body_SetTransform(host.bodies[3], (b3Vec3){150.0f, 1.0f, 0.0f}, (b3Quat){{0.0f, 0.0f, 0.0f}, 1.0f});
    b3Body_SetLinearVelocity(host.bodies[4], (b3Vec3){500.0f, 0.0f, 0.0f});
    b3Body_SetAngularVelocity(host.bodies[5], (b3Vec3){0.0f, 900.0f, 0.0f});
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, body_sync_id_make(6, 1), body_sync_id_make(7, 1)));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(host.sync, body_sync_id_make(7, 1)));
    static uint8_t table[BODY_SYNC_TABLE_MAX];
    char why[160] = "";
    uint32_t size = body_sync_table_write(host.sync, from_scene, NULL, table, sizeof(table), why, sizeof(why));
    TEST_ASSERT_TRUE_MESSAGE(size > 0, why);
    body_sync_config_t c = config_for(host.world, BODY_SYNC_SEAT_HOST);
    body_sync_table_limits_t limits = {.seats = SEATS,
                                       .max_speed = c.max_speed,
                                       .max_spin = c.max_spin,
                                       .slots = BODY_SYNC_BODIES_MAX,
                                       .spawn_base = BODIES,
                                       .scene_id = host_scene};
    memcpy(limits.bounds_min, c.bounds_min, sizeof(limits.bounds_min));
    memcpy(limits.bounds_max, c.bounds_max, sizeof(limits.bounds_max));
    uint32_t count = 0;
    TEST_ASSERT_TRUE_MESSAGE(body_sync_table_check(table, size, &limits, &count, why, sizeof(why)), why);
    TEST_ASSERT_EQUAL_UINT32(BODIES - 1u, count);
    for (uint32_t i = 0; i < count; i++) {
        body_sync_table_entry_t e;
        body_sync_table_entry(table, i, &e);
        if (e.id == body_sync_id_make(3, 1)) {
            TEST_ASSERT_TRUE_MESSAGE(e.position[0] == c.bounds_max[0], "a body past the bounds was not written at them");
        }
        if (e.id == body_sync_id_make(6, 1)) {
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(BODY_SYNC_ID_NONE, e.holder, "an unbound carrier was written");
        }
    }
    TEST_ASSERT_EQUAL_UINT32(0, body_sync_table_write(host.sync, from_scene, NULL, table, size - 1u, why, sizeof(why)));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(why, "capacity"), why);
}

/* A holder is a bound body other than the one it holds, and no chain of holders closes: an
   unbound id, another generation of a bound slot, the body itself and a loop are refused, by
   set_holder and by a bind alike. */
static void test_a_holder_is_another_bound_body_and_never_a_loop(void) {
    tick_all();
    const body_sync_id_t a = ID0, b = body_sync_id_make(1, 1), c = body_sync_id_make(2, 1);
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_INVALID, body_sync_set_holder(host.sync, a, body_sync_id_make(400, 1)), "an unbound holder");
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_INVALID, body_sync_set_holder(host.sync, a, body_sync_id_make(299, 2)), "another generation");
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_INVALID, body_sync_set_holder(host.sync, a, a), "the body itself");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, b, a));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, c, b));
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_INVALID, body_sync_set_holder(host.sync, a, b), "a loop of two");
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_INVALID, body_sync_set_holder(host.sync, a, c), "a loop of three");
    body_sync_authority_t got;
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, a, &got));
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, got.holder);
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_dynamicBody;
    b3BodyId extra = b3CreateBody(host.world, &d);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    b3CreateHullShape(extra, &shape, &cube.base);
    const body_sync_id_t fresh = body_sync_id_make(400, 1);
    body_sync_bind_t bind = {.body = extra, .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST, .holder = body_sync_id_make(401, 1)};
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_INVALID, body_sync_bind(host.sync, fresh, &bind), "a bind under an unbound holder");
    bind.holder = fresh;
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_INVALID, body_sync_bind(host.sync, fresh, &bind), "a bind under itself");
    bind.holder = body_sync_id_make(299, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(host.sync, fresh, &bind));
}

/* Unbinding a carrier lets go of what it holds by the motion rule on every side: a held body that
   turns dynamic starts at rest (its carrier drove it), one with a kinematic base stays kinematic,
   and a copy names no holder any more. */
static void test_unbinding_a_carrier_lets_go_by_the_rule(void) {
    tick_all();
    const body_sync_id_t carrier = body_sync_id_make(299, 1), box = ID0, statue = body_sync_id_make(1, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_base_motion(host.sync, statue, true));
    b3Body_SetType(host.bodies[0], b3_kinematicBody);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, box, carrier));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, statue, carrier));
    for (int i = 0; i < 4; i++) {
        b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){1.5f, 0.0f, 0.0f});
        tick_all();
    }
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, box, &a));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(carrier, a.holder, "the copy never heard the carrier");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(host.sync, carrier));
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, box, &a));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(BODY_SYNC_ID_NONE, a.holder, "a body still names a carrier that is gone");
    TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(host.bodies[0]), "the carry hangs kinematic with nothing to move it");
    TEST_ASSERT_TRUE_MESSAGE(speed_of(host.bodies[0]) < 1e-4f, "the carry's velocity was kept");
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(host.bodies[1]), "a kinematic base was lost");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(guest.sync, carrier));
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, box, &a));
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(BODY_SYNC_ID_NONE, a.holder, "a copy still names a carrier that is gone");
}

/* Letting go applies the rule at once: a held body takes its base type when its holder is set to
   none, whatever type the carry gave it. */
static void test_letting_go_takes_the_base_at_once(void) {
    tick_all();
    const body_sync_id_t carrier = body_sync_id_make(299, 1);
    b3Body_SetType(host.bodies[0], b3_kinematicBody);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, ID0, carrier));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, ID0, BODY_SYNC_ID_NONE));
    TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(host.bodies[0]), "let go, a dynamic base stayed kinematic");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_base_motion(host.sync, ID0, true));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, ID0, carrier));
    b3Body_SetType(host.bodies[0], b3_dynamicBody);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, ID0, BODY_SYNC_ID_NONE));
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(host.bodies[0]), "let go, a kinematic base stayed dynamic");
}

/* A claimant's carry stays kinematic through the grant, by its holder, and takes the locks the
   host changed. */
static void test_a_claimants_carry_stays_kinematic_and_takes_the_hosts_locks(void) {
    b3Body_SetMotionLocks(host.bodies[0], ANGULAR_LOCKED);
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&guest, &host);
    tick_no++;
    step(&guest); /* the take resumes */
    b3Body_SetType(guest.bodies[0], b3_kinematicBody); /* it carries the body */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(guest.sync, ID0, body_sync_id_make(299, 1)));
    body_sync_collect(guest.sync, tick_no);
    b3Body_SetMotionLocks(host.bodies[0], (b3MotionLocks){0}); /* the host knocks it */
    step(&host);
    body_sync_claim_event_t c;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &c));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    records(&host, &guest);
    tick_no++;
    step(&guest);
    TEST_ASSERT_EQUAL_MESSAGE(b3_kinematicBody, b3Body_GetType(guest.bodies[0]), "the grant dropped the claimant's carry");
    b3MotionLocks l = b3Body_GetMotionLocks(guest.bodies[0]);
    TEST_ASSERT_FALSE_MESSAGE(l.angularX || l.angularY || l.angularZ, "the claimant kept locks the host had freed");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    records(&guest, &host);
    tick_no++;
    step(&host);
    l = b3Body_GetMotionLocks(host.bodies[0]);
    TEST_ASSERT_FALSE_MESSAGE(l.angularX || l.angularY || l.angularZ, "the host's body came back locked");
}

/* A copy's hold is the owner's, from its state; a holder is named only by a body of that
   generation on the copy's side. */
static void test_a_copy_reads_hold_and_holder_from_its_owner(void) {
    tick_all();
    /* The guest's slot 5 holds generation 2, the host's generation 1. */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(guest.sync, body_sync_id_make(5, 1)));
    body_sync_bind_t bind = {.body = guest.bodies[5], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(guest.sync, body_sync_id_make(5, 2), &bind));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(host.sync, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, ID0, body_sync_id_make(5, 1)));
    b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){0.0f, 3.0f, 0.0f});
    tick_all();
    tick_all();
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, ID0, &a));
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_HOLD_UNTIL_SETTLED, a.hold, "a copy's hold did not come from its owner");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(BODY_SYNC_ID_NONE, a.holder, "a holder of another generation was taken");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(host.sync, ID0, body_sync_id_make(6, 1)));
    tick_all();
    tick_all();
    TEST_ASSERT_TRUE(body_sync_authority(guest.sync, ID0, &a));
    TEST_ASSERT_EQUAL_UINT32(body_sync_id_make(6, 1), a.holder);
}

/* A slot bound again starts over: the new body's rest pose goes out though the old body's was
   acknowledged at a pose the new one does not have. */
static void test_a_slot_bound_again_starts_over(void) {
    for (int i = 0; i < 60; i++) {
        tick_all();
    }
    body_sync_id_t old = body_sync_id_make(7, 1), young = body_sync_id_make(7, 2);
    side_t *sides[] = {&host, &guest, &other};
    for (int k = 0; k < 3; k++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(sides[k]->sync, old));
    }
    b3Body_SetTransform(host.bodies[7], (b3Vec3){7.0f, 0.2f, 9.0f}, b3Quat_identity);
    b3Body_SetAwake(host.bodies[7], false);
    for (int k = 0; k < 3; k++) {
        body_sync_bind_t bind = {.body = sides[k]->bodies[7], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(sides[k]->sync, young, &bind));
    }
    for (int i = 0; i < 4; i++) {
        tick_all();
    }
    b3Vec3 g = b3Body_GetPosition(guest.bodies[7]);
    TEST_ASSERT_TRUE_MESSAGE(fabsf(g.x - 7.0f) < 0.01f && fabsf(g.z - 9.0f) < 0.01f, "the new body was never sent: the slot kept the old one's memory");
}

/* What the host changes in the tick it answers or moves goes with the record. */
static void test_a_grant_carries_the_hosts_change_of_that_tick(void) {
    b3Body_SetMotionLocks(host.bodies[0], ANGULAR_LOCKED);
    tick_all();
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&guest, &host);
    b3Body_SetMotionLocks(host.bodies[0], (b3MotionLocks){0}); /* freed, then answered, no collect between */
    body_sync_claim_event_t c;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &c));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    records(&host, &guest);
    tick_no++;
    step(&guest);
    b3MotionLocks l = b3Body_GetMotionLocks(guest.bodies[0]);
    TEST_ASSERT_FALSE_MESSAGE(l.angularX || l.angularY || l.angularZ, "the grant carried the locks of the last collect");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    records(&guest, &host);
    tick_all();
    b3Body_SetType(host.bodies[0], b3_kinematicBody); /* changed, then moved by force at once */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, GUEST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&host, &guest);
    tick_no++;
    step(&guest);
    TEST_ASSERT_EQUAL_MESSAGE(b3_dynamicBody, b3Body_GetType(guest.bodies[0]), "a forced move handed over a type nobody holds it by");
}

/* A claimant keeps the flag bits it set itself; the others come from the grant. */
static void test_a_claimant_keeps_its_own_flag_bits_only(void) {
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(guest.sync, ID0, (uint8_t)(body_sync_flags(guest.sync, ID0) | 2u)));
    records(&guest, &host);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_flags(host.sync, ID0, (uint8_t)(body_sync_flags(host.sync, ID0) | 1u))); /* a knock */
    body_sync_claim_event_t c;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &c));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    records(&host, &guest);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(3, body_sync_flags(guest.sync, ID0), "the claimant's own bit or the host's knock was lost");
}

static uint64_t mask_of(b3BodyId body) {
    b3ShapeId shape;
    TEST_ASSERT_EQUAL_INT(1, b3Body_GetShapes(body, &shape, 1));
    return b3Shape_GetFilter(shape).maskBits;
}

/* Opaque data goes out from the owner and reads at the copy; a LIGHT copy stops colliding with
   this endpoint's own characters, and its mask comes back exactly when it is taken. */
static void test_data_travels_and_a_light_copy_lets_the_own_character_pass(void) {
    const body_sync_id_t id = body_sync_id_make(5, 1);
    b3ShapeId shape;
    b3Body_GetShapes(guest.bodies[5], &shape, 1);
    b3Filter own = b3Shape_GetFilter(shape);
    own.maskBits = 0x00FF00FF000000F0ull | CAT_CHARACTER;
    b3Shape_SetFilter(shape, own, false);
    tick_all();
    TEST_ASSERT_TRUE(mask_of(guest.bodies[5]) == (own.maskBits & ~CAT_CHARACTER));
    TEST_ASSERT_TRUE(mask_of(host.bodies[5]) == B3_DEFAULT_MASK_BITS); /* local: untouched */
    const uint8_t bytes[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_data(host.sync, id, bytes, 3));
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_set_data(guest.sync, id, bytes, 3));
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_set_data(host.sync, id, bytes, BODY_SYNC_DATA_MAX + 1));
    for (int i = 0; i < 4; i++) {
        b3Body_SetLinearVelocity(host.bodies[5], (b3Vec3){0.5f, 0.0f, 0.0f});
        tick_all();
    }
    uint8_t got[BODY_SYNC_DATA_MAX] = {0};
    TEST_ASSERT_EQUAL_UINT32(3, body_sync_data(guest.sync, id, got, sizeof(got)));
    TEST_ASSERT_EQUAL_MEMORY(bytes, got, 3);
    TEST_ASSERT_EQUAL_UINT32(2, body_sync_data(guest.sync, id, got, 2));
    /* The guest's own character walks through the light copy; the host simulates the box. */
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_dynamicBody;
    d.gravityScale = 0.0f;
    b3Vec3 at = b3Body_GetPosition(guest.bodies[5]);
    d.position = (b3Vec3){at.x - 0.8f, 0.3f, at.z};
    b3BodyId walker = b3CreateBody(guest.world, &d);
    b3ShapeDef sd = b3DefaultShapeDef();
    sd.filter.categoryBits = CAT_CHARACTER;
    b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
    b3CreateHullShape(walker, &sd, &cube.base);
    for (int i = 0; i < 45; i++) {
        b3Body_SetLinearVelocity(walker, (b3Vec3){2.0f, 0.0f, 0.0f});
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(b3Body_GetPosition(walker).x > at.x + 0.5f, "the own character was blocked by a light copy");
    b3DestroyBody(walker);
    grant(&guest, id, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    TEST_ASSERT_TRUE_MESSAGE(mask_of(guest.bodies[5]) == own.maskBits, "the mask did not come back exactly");
    TEST_ASSERT_EQUAL_UINT32(3, body_sync_data(guest.sync, id, got, sizeof(got))); /* the owner's bytes carry on */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_data(guest.sync, id, bytes + 4, 2));
    for (int i = 0; i < 3; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_UINT32(2, body_sync_data(host.sync, id, got, sizeof(got)));
    TEST_ASSERT_EQUAL_UINT8(5, got[0]);
    double owner_tick = -1.0;
    TEST_ASSERT_TRUE(body_sync_playback(host.sync, id, &owner_tick) && owner_tick >= 0.0);
    TEST_ASSERT_TRUE(body_sync_playback(guest.sync, id, &owner_tick) && owner_tick == (double)tick_no);
}

static uint64_t mask_at(b3BodyId body, int index) {
    b3ShapeId shapes[4];
    TEST_ASSERT_TRUE(b3Body_GetShapes(body, shapes, 4) > index);
    return b3Shape_GetFilter(shapes[index]).maskBits;
}

/* The seam takes the character bits off a LIGHT copy's shapes, each one, and puts back exactly
   those bits: what the caller did to the filter meanwhile stays, a shape added meanwhile is
   the caller's, a HEAVY copy keeps its masks, and unbind and a second copy entry do the same.
   Shapes are named by id: Box3D lists a new shape first. */
static uint64_t mask_of_shape(b3ShapeId shape) { return b3Shape_GetFilter(shape).maskBits; }

static void set_shape_mask(b3ShapeId shape, uint64_t mask) {
    b3Filter f = b3Shape_GetFilter(shape);
    f.maskBits = mask;
    b3Shape_SetFilter(shape, f, false);
}

static void test_mask_bits_are_taken_and_given_back_exactly(void) {
    const body_sync_id_t two = body_sync_id_make(12, 1), carried = body_sync_id_make(14, 1);
    b3ShapeId pair[2], held;
    TEST_ASSERT_EQUAL_INT(2, b3Body_GetShapes(guest.bodies[12], pair, 2));
    TEST_ASSERT_EQUAL_INT(1, b3Body_GetShapes(guest.bodies[14], &held, 1));
    set_shape_mask(held, 0); /* the caller's held filter when the copy starts */
    tick_all();
    TEST_ASSERT_TRUE(mask_of_shape(pair[0]) == (B3_DEFAULT_MASK_BITS & ~CAT_CHARACTER));
    TEST_ASSERT_TRUE(mask_of_shape(pair[1]) == (B3_DEFAULT_MASK_BITS & ~CAT_CHARACTER));
    TEST_ASSERT_TRUE_MESSAGE(mask_at(guest.bodies[11], 0) == B3_DEFAULT_MASK_BITS, "a heavy copy lost its character bit");
    /* Meanwhile the caller changes other bits, adds a shape and drops its held filter. */
    set_shape_mask(pair[0], (B3_DEFAULT_MASK_BITS & ~CAT_CHARACTER) & ~1ull);
    b3ShapeDef sd = b3DefaultShapeDef();
    sd.filter.maskBits = 0x0Full;
    b3BoxHull small = b3MakeBoxHull(0.05f, 0.05f, 0.05f);
    b3ShapeId added = b3CreateHullShape(guest.bodies[12], &sd, &small.base);
    set_shape_mask(held, B3_DEFAULT_MASK_BITS & ~CAT_CHARACTER);
    grant(&guest, two, BODY_SYNC_HOLD_UNTIL_RELEASE);
    grant(&guest, carried, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    TEST_ASSERT_TRUE_MESSAGE(mask_of_shape(pair[0]) == (B3_DEFAULT_MASK_BITS & ~1ull), "the caller's change was overwritten");
    TEST_ASSERT_TRUE(mask_of_shape(pair[1]) == B3_DEFAULT_MASK_BITS);
    TEST_ASSERT_TRUE_MESSAGE(mask_of_shape(added) == 0x0Full, "a shape added during the copy was changed");
    /* It had no character bit when the copy began: the seam took none and gives none back. */
    TEST_ASSERT_TRUE_MESSAGE(mask_of_shape(held) == (B3_DEFAULT_MASK_BITS & ~CAT_CHARACTER), "an old snapshot of the held filter came back");
    /* Released, it is a copy again: the bits go again; unbind gives them back. */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, two));
    records(&guest, &host);
    tick_all();
    tick_all();
    TEST_ASSERT_TRUE_MESSAGE((mask_of_shape(pair[1]) & CAT_CHARACTER) == 0, "a second copy entry kept the bit");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(guest.sync, two));
    TEST_ASSERT_TRUE_MESSAGE(mask_of_shape(pair[1]) == B3_DEFAULT_MASK_BITS, "unbind kept the bit off");
}

/* With character_category set, a body of more shapes than the seam keeps masks for is refused. */
static void test_bind_refuses_too_many_shapes(void) {
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_dynamicBody;
    d.position = (b3Vec3){-20.0f, 0.5f, -20.0f};
    b3BodyId many = b3CreateBody(guest.world, &d);
    b3ShapeDef sd = b3DefaultShapeDef();
    b3BoxHull cube = b3MakeBoxHull(0.1f, 0.1f, 0.1f);
    for (int i = 0; i < BODY_SYNC_SHAPES_MAX + 1; i++) {
        b3CreateHullShape(many, &sd, &cube.base);
    }
    body_sync_bind_t bind = {.body = many, .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_bind(guest.sync, body_sync_id_make(BODIES + 5, 1), &bind));
}

/* Destroying the seam gives the bits back too. */
static void test_destroy_gives_the_mask_bits_back(void) {
    tick_all();
    TEST_ASSERT_TRUE((mask_at(guest.bodies[20], 0) & CAT_CHARACTER) == 0);
    body_sync_destroy(guest.sync);
    uint64_t after = mask_at(guest.bodies[20], 0);
    body_sync_config_t config = config_for(guest.world, GUEST);
    guest.sync = body_sync_create(&config); /* tearDown destroys it, whatever the checks find */
    TEST_ASSERT_NOT_NULL(guest.sync);
    TEST_ASSERT_TRUE_MESSAGE(after == B3_DEFAULT_MASK_BITS, "destroy kept the character bit off");
}

/* The contact gate end to end: the guest's release travels in the seam's records, its claim of
   the contact that ended the flight after them, so the host has the body back before it judges
   the claim, and the claim still counts. The host's world around it is measured. */
static void test_a_contact_claim_counts_after_its_release(void) {
    tick_all();
    body_sync_id_t target = body_sync_id_make(1, 1);
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    tick_all(); /* the guest's first state reaches the host */
    uint16_t n = 0;
    TEST_ASSERT_FALSE(body_sync_contact_number(other.sync, ID0, &n) || body_sync_contact_number(guest.sync, target, &n)); /* copies */
    TEST_ASSERT_TRUE(body_sync_contact_number(guest.sync, ID0, &n));
    body_sync_contact_t c;
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, body_sync_check_contact(host.sync, GUEST, ID0, n, target, tick_no, &c));
    /* neighbours a metre apart, 0.4 m cubes, nearly still: a finite gap under a metre */
    TEST_ASSERT_TRUE(c.gap >= 0.0f && c.gap < 1.0f);
    TEST_ASSERT_TRUE(c.reach >= 0.15f && isfinite(c.reach));
    TEST_ASSERT_TRUE(c.approach_max >= 0.0f && isfinite(c.approach_max));
    TEST_ASSERT_FALSE(c.ended);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    records(&guest, &host);
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_CONTACT_OK, body_sync_check_contact(host.sync, GUEST, ID0, n, target, tick_no, &c),
                              "the claim of a flight its own release ended was rejected");
    TEST_ASSERT_TRUE(c.ended && c.ended_age_ticks == 0);
    TEST_ASSERT_TRUE(c.gap >= 0.0f && c.gap < 1.0f);
    /* the host's recall of that flight's body, before the release arrived */
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    tick_all();
    TEST_ASSERT_TRUE(body_sync_contact_number(guest.sync, ID0, &n));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    records(&guest, &host);
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_REVOKED, body_sync_check_contact(host.sync, GUEST, ID0, n, target, tick_no, &c));
    TEST_ASSERT_TRUE(c.gap >= 0.0f && c.gap < 1.0f); /* measured all the same: the game may log it */
}

/* A seat that gave a body back is measured where it left it, not where the next owner flies it,
   and its claim lapses after the grace: one far landing is not credited to both. */
static void test_an_ended_flight_is_measured_where_its_seat_left_it(void) {
    tick_all();
    body_sync_id_t far_target = body_sync_id_make(BODIES - 1, 1);
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    tick_all();
    uint16_t n = 0, m = 0;
    TEST_ASSERT_TRUE(body_sync_contact_number(guest.sync, ID0, &n));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    records(&guest, &host);
    grant(&other, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    TEST_ASSERT_TRUE(body_sync_contact_number(other.sync, ID0, &m));
    b3Vec3 t = b3Body_GetPosition(other.bodies[BODIES - 1]);
    b3Body_SetTransform(other.bodies[0], (b3Vec3){t.x + 0.5f, t.y, t.z}, b3Quat_identity);
    step(&other);
    state(&other, &host);
    body_sync_contact_t c;
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, body_sync_check_contact(host.sync, OTHER, ID0, m, far_target, tick_no, &c));
    TEST_ASSERT_TRUE_MESSAGE(c.gap < 1.0f, "the owner's newest state was not measured");
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, body_sync_check_contact(host.sync, GUEST, ID0, n, far_target, tick_no, &c)); /* within the grace */
    TEST_ASSERT_TRUE_MESSAGE(c.gap > 10.0f, "the past owner was measured where the next one flies it");
    for (int i = 0; i < 70; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_CONTACT_STALE, body_sync_check_contact(host.sync, GUEST, ID0, n, far_target, tick_no, &c),
                              "a voluntary end counted past its grace");
    TEST_ASSERT_TRUE(isinf(c.gap));
}

/* A guest's claim names a slot the host bound again since: the old generation and the new
   body are both STALE, as is everything the host cannot judge, and nothing is measured. */
static void test_a_contact_of_a_rebound_slot_is_stale(void) {
    tick_all();
    body_sync_id_t old = body_sync_id_make(5, 1), fresh = body_sync_id_make(5, 2), target = body_sync_id_make(6, 1);
    grant(&guest, old, BODY_SYNC_HOLD_UNTIL_SETTLED);
    uint16_t n = 0;
    TEST_ASSERT_TRUE(body_sync_contact_number(guest.sync, old, &n));
    body_sync_contact_t c;
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, body_sync_check_contact(host.sync, GUEST, old, n, target, tick_no, &c));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(host.sync, old));
    body_sync_bind_t bind = {.body = host.bodies[5], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST, .number = n};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(host.sync, fresh, &bind));
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, body_sync_check_contact(host.sync, GUEST, old, n, target, tick_no, &c));
    TEST_ASSERT_TRUE(isinf(c.gap) && c.reach == 0.0f && c.approach_max == 0.0f);
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, body_sync_check_contact(host.sync, GUEST, fresh, n, target, tick_no, &c));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, old));
    records(&guest, &host); /* the release names the old generation: stale, ends nothing */
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, body_sync_check_contact(host.sync, GUEST, old, n, target, tick_no, &c));
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, body_sync_check_contact(host.sync, GUEST, fresh, n, target, tick_no, &c));
    /* what the host cannot judge either */
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    TEST_ASSERT_TRUE(body_sync_contact_number(guest.sync, ID0, &n));
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, body_sync_check_contact(host.sync, GUEST, ID0, n, target, tick_no, NULL));
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, body_sync_check_contact(host.sync, GUEST, ID0, n, ID0, tick_no, &c));                    /* itself */
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, body_sync_check_contact(host.sync, GUEST, ID0, n, old, tick_no, &c));                    /* gone */
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, body_sync_check_contact(host.sync, GUEST, ID0, n, body_sync_id_make(0xFFFF, 1), tick_no, &c));
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, body_sync_check_contact(host.sync, OTHER, ID0, n, target, tick_no, &c));                 /* not its */
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, body_sync_check_contact(host.sync, 200, ID0, n, target, tick_no, &c));                   /* no seat */
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, body_sync_check_contact(guest.sync, GUEST, ID0, n, target, tick_no, &c));                /* host only */
}

static float apart_from(b3BodyId body, b3Vec3 q) {
    b3Vec3 p = b3Body_GetPosition(body);
    return sqrtf((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) + (p.z - q.z) * (p.z - q.z));
}

/* A recall mid-flight: the host takes the body back and puts it home, and that placement stays
   on the host and reaches the guest; the take-over from the owner's newest state comes first. */
static void test_a_recall_keeps_what_the_host_does_after_it(void) {
    b3Vec3 home = b3Body_GetPosition(host.bodies[0]);
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_SETTLED);
    tick_all();
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){0.0f, 5.0f, -6.0f}); /* no body lies at negative z */
    for (int i = 0; i < 8; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(apart_from(host.bodies[0], home) > 0.5f, "the host never showed the flight");
    /* Her newest states reach the host late, all at once: the copy trails them, so the take-over
       jumps to the newest and smooths that jump into the render offset. */
    for (int i = 0; i < 4; i++) {
        tick_no++;
        step(&host);
        step(&guest);
        step(&other);
    }
    state(&guest, &host);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    b3Body_SetTransform(host.bodies[0], home, b3Quat_identity);
    b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){0.0f, 0.0f, 0.0f});
    b3Body_SetAngularVelocity(host.bodies[0], (b3Vec3){0.0f, 0.0f, 0.0f});
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_teleported(host.sync, ID0));
    tick_all();
    /* Drawn home at once: the take-over's smoothing went with the teleport. */
    float offset[3], turn[4];
    TEST_ASSERT_TRUE(body_sync_render_offset(host.sync, ID0, offset, turn));
    b3Vec3 p = b3Body_GetPosition(host.bodies[0]);
    float dx = p.x + offset[0] - home.x, dy = p.y + offset[1] - home.y, dz = p.z + offset[2] - home.z;
    TEST_ASSERT_TRUE_MESSAGE(apart_from(host.bodies[0], home) < 0.01f && sqrtf(dx * dx + dy * dy + dz * dz) < 0.01f,
                             "the host draws the recalled body off home");
    TEST_ASSERT_EQUAL(BODY_SYNC_UNKNOWN, body_sync_teleported(host.sync, body_sync_id_make(0, 9)));
    for (int i = 0; i < 89; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_INVALID, body_sync_teleported(guest.sync, ID0)); /* a copy's pose is the host's */
    TEST_ASSERT_TRUE_MESSAGE(apart_from(host.bodies[0], home) < 0.01f, "the next apply undid the host's placement");
    TEST_ASSERT_TRUE_MESSAGE(apart_from(guest.bodies[0], home) < 0.02f, "the guest does not show the body home");
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, ID0));
}

/* The host removes a guest's body and binds a new one in its slot under the very seat and number
   the old one had: only the generation tells the guest's late bytes apart, and they are stale. */
static void test_a_guests_old_generation_is_stale_after_the_host_rebinds(void) {
    body_sync_id_t old = ID0, fresh = body_sync_id_make(0, 2);
    tick_all();
    grant(&guest, old, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    body_sync_authority_t was, now;
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, old, &was));
    TEST_ASSERT_EQUAL_UINT8(GUEST, was.seat);
    b3Body_SetTransform(guest.bodies[0], (b3Vec3){0.0f, 3.0f, -4.0f}, b3Quat_identity);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){0.0f, 0.0f, -4.0f}); /* due at once on a budgeted sender too */
    body_sync_collect(guest.sync, tick_no);
    uint32_t old_size = 0;
    TEST_ASSERT_TRUE(body_sync_write_state(guest.sync, BODY_SYNC_SEAT_HOST, packet, CAPACITY, &old_size));
    uint8_t late[CAPACITY];
    memcpy(late, packet, old_size);
    uint32_t late_tick = ++tick_no;
    uint32_t first = old_size;
    while (body_sync_write_state(guest.sync, BODY_SYNC_SEAT_HOST, packet, CAPACITY, &old_size)) {
    }
#ifdef SEAM_REAL
    old_size = first;
#else
    (void)first;
    old_size = STUB_HEADER_BYTES + STUB_BODY_BYTES;
#endif
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(host.sync, old));
    body_sync_bind_t bind = {.body = host.bodies[0], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = GUEST, .number = was.number};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(host.sync, fresh, &bind));
    b3Vec3 before = b3Body_GetPosition(host.bodies[0]);
    body_sync_traffic_t t0, t1, t2;
    body_sync_traffic(host.sync, GUEST, &t0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(host.sync, GUEST, late_tick, late, old_size));
    body_sync_traffic(host.sync, GUEST, &t1);
    TEST_ASSERT_TRUE_MESSAGE(t1.stale > t0.stale, "a state of the old generation was not stale");
    TEST_ASSERT_EQUAL_UINT32(t0.rejected, t1.rejected);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, old));
    records(&guest, &host);
    body_sync_traffic(host.sync, GUEST, &t2);
    TEST_ASSERT_TRUE_MESSAGE(t2.stale > t1.stale, "a release of the old generation was not stale");
    TEST_ASSERT_TRUE(body_sync_authority(host.sync, fresh, &now));
    TEST_ASSERT_EQUAL_UINT8(GUEST, now.seat);
    TEST_ASSERT_EQUAL_UINT16(was.number, now.number);
    step(&host);
    TEST_ASSERT_TRUE_MESSAGE(apart_from(host.bodies[0], before) < 0.01f, "the new body took the old one's state");
}

/* Only an ended ownership's bytes count as the old owner's, per id: the guest's state sent twice
   (an older sample of her ownership) is stale and not counted; her states after a recall and after
   a removal are, the removed id's through its unbind; another body's and another seat's stay 0. */
static void test_old_owner_drops_count_an_ended_ownership_per_id(void) {
    body_sync_id_t gone = body_sync_id_make(1, 1);
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    grant(&guest, gone, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    uint8_t sent[CAPACITY];
    for (int k = 0; k < 3; k++) {
        if (k == 1) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
        } else if (k == 2) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(host.sync, gone));
        }
        for (int b = 0; b < 2; b++) { /* moved and moving: due at once on a budgeted sender too */
            b3Body_SetTransform(guest.bodies[b], (b3Vec3){(float)b, 3.0f, -4.0f - (float)k}, b3Quat_identity);
            b3Body_SetLinearVelocity(guest.bodies[b], (b3Vec3){0.0f, 0.0f, -4.0f});
        }
        uint32_t at = ++tick_no, size = 0, ignored = 0;
        body_sync_collect(guest.sync, at);
        TEST_ASSERT_TRUE(body_sync_write_state(guest.sync, BODY_SYNC_SEAT_HOST, sent, CAPACITY, &size));
        while (body_sync_write_state(guest.sync, BODY_SYNC_SEAT_HOST, packet, CAPACITY, &ignored)) {
        }
        body_sync_traffic_t t0, t1;
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(host.sync, GUEST, at, sent, size));
        if (k == 0) {
            body_sync_traffic(host.sync, GUEST, &t0);
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_receive_state(host.sync, GUEST, at, sent, size));
            body_sync_traffic(host.sync, GUEST, &t1);
            TEST_ASSERT_TRUE_MESSAGE(t1.stale > t0.stale, "a state sent twice was not stale");
            TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, body_sync_old_owner_drops(host.sync, ID0, GUEST), "an older sample counted as the old owner's");
            TEST_ASSERT_EQUAL_UINT32(0, body_sync_old_owner_drops(host.sync, gone, GUEST));
        }
    }
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(2, body_sync_old_owner_drops(host.sync, ID0, GUEST), "her states after the recall were not the old owner's");
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(1, body_sync_old_owner_drops(host.sync, gone, GUEST), "her state of the removed id was not the old owner's");
    TEST_ASSERT_EQUAL_UINT32(0, body_sync_old_owner_drops(host.sync, ID0, OTHER));
    TEST_ASSERT_EQUAL_UINT32(0, body_sync_old_owner_drops(host.sync, body_sync_id_make(2, 1), GUEST));
    TEST_ASSERT_EQUAL_UINT32(0, body_sync_old_owner_drops(host.sync, body_sync_id_make(0, 2), GUEST)); /* not this generation */
    /* Her release under the recalled number is the old owner's record. */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    records(&guest, &host);
    TEST_ASSERT_EQUAL_UINT32(3, body_sync_old_owner_drops(host.sync, ID0, GUEST));
    /* The slot bound again starts over. */
    body_sync_bind_t bind = {.body = host.bodies[1], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(host.sync, body_sync_id_make(1, 2), &bind));
    TEST_ASSERT_EQUAL_UINT32(0, body_sync_old_owner_drops(host.sync, body_sync_id_make(1, 2), GUEST));
    TEST_ASSERT_EQUAL_UINT32(0, body_sync_old_owner_drops(host.sync, gone, GUEST));
}

/* The host refuses a generation equal modulo 16 to one it unbound from the slot, for the evidence
   cap and the longest playback delay: on the real seam's 4-bit wire the old body's late bytes
   would read as the new one's. Another generation binds at once, and a guest follows its host. */
static void test_the_host_quarantines_an_aliasing_generation(void) {
    tick_all();
    const uint32_t quarantine = sync_policy_rebind_ticks(60);
    body_sync_id_t old = body_sync_id_make(3, 1), alias = body_sync_id_make(3, 17), next = body_sync_id_make(3, 2);
    body_sync_bind_t bind = {.body = host.bodies[3], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    side_t *sides[] = {&host, &guest, &other};
    for (int k = 0; k < 3; k++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(sides[k]->sync, old));
    }
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_TAKEN, body_sync_bind(host.sync, alias, &bind), "the host bound an aliasing generation at once");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(host.sync, next, &bind));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(host.sync, next));
    for (uint32_t i = 0; i + 1u < quarantine; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_TAKEN, body_sync_bind(host.sync, alias, &bind), "the quarantine ended early");
    tick_all();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(host.sync, alias, &bind));
    bind.body = guest.bodies[3];
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_OK, body_sync_bind(guest.sync, alias, &bind), "a guest refused the host's bind");
}

/* A recall in the tick the host granted the guest's claim, before the apply that would make the
   body a copy: it stays home and the host's, in the motion the host gave it, not in the motion and
   velocities of the guest's states from her ownership before. */
static void test_a_recall_in_the_tick_of_a_grant_keeps_the_hosts_body(void) {
    b3Vec3 home = b3Body_GetPosition(host.bodies[0]);
    tick_all();
    grant(&guest, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE);
    tick_all();
    b3Body_SetMotionLocks(guest.bodies[0], ANGULAR_LOCKED);
    b3Body_SetLinearVelocity(guest.bodies[0], (b3Vec3){0.0f, 6.0f, -8.0f});
    for (int i = 0; i < 4; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_release(guest.sync, ID0));
    for (int i = 0; i < 6; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE(body_sync_is_local(host.sync, ID0));
    const b3MotionLocks free_locks = {0};
    b3Body_SetMotionLocks(host.bodies[0], free_locks);
    b3Body_SetTransform(host.bodies[0], home, b3Quat_identity);
    b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){0.0f, 0.0f, 0.0f});
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_claim(guest.sync, ID0, BODY_SYNC_HOLD_UNTIL_RELEASE));
    records(&guest, &host);
    body_sync_claim_event_t c;
    TEST_ASSERT_TRUE(body_sync_poll_claim(host.sync, &c));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_answer(host.sync, &c, true));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(host.sync, ID0, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    b3Body_SetTransform(host.bodies[0], home, b3Quat_identity);
    b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){0.0f, 0.0f, 0.0f});
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_teleported(host.sync, ID0));
    for (int i = 0; i < 30; i++) {
        tick_all();
    }
    TEST_ASSERT_TRUE_MESSAGE(body_sync_is_local(host.sync, ID0), "the recalled body is not the host's");
    TEST_ASSERT_TRUE_MESSAGE(apart_from(host.bodies[0], home) < 0.01f, "the recalled body left home");
    b3MotionLocks locks = b3Body_GetMotionLocks(host.bodies[0]);
    TEST_ASSERT_FALSE_MESSAGE(locks.angularX || locks.angularY || locks.angularZ, "the recall took an older owner's locks");
    TEST_ASSERT_EQUAL(b3_dynamicBody, b3Body_GetType(host.bodies[0]));
    TEST_ASSERT_FALSE(body_sync_is_local(guest.sync, ID0));
}

/* A pool that recycles one slot every 10 ticks over 40 rising generations: each next generation
   binds at once, since the one equal to it modulo 16 went 160 ticks ago, while the generation equal
   modulo 16 to the one just unbound is refused. Only an aliasing generation waits. */
static void test_a_fast_pool_binds_every_next_generation(void) {
    tick_all();
    side_t *sides[] = {&host, &guest, &other};
    for (int k = 0; k < 3; k++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(sides[k]->sync, body_sync_id_make(4, 1)));
    }
    body_sync_bind_t bind = {.body = host.bodies[4], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(host.sync, body_sync_id_make(4, 2), &bind));
    for (uint32_t g = 2; g < 42; g++) {
        for (int i = 0; i < 10; i++) {
            tick_all();
        }
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_unbind(host.sync, body_sync_id_make(4, g)));
        TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_TAKEN, body_sync_bind(host.sync, body_sync_id_make(4, g + 16u), &bind),
                                  "an aliasing generation bound at once");
        TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_OK, body_sync_bind(host.sync, body_sync_id_make(4, g + 1u), &bind),
                                  "the pool's next generation was refused");
    }
}

/* A packet of the seam's smallest budget carries a moving body, headers included: a pace at its
   floor still sends state. Written tick after tick at that size, every moving body goes out in
   turn. */
static void test_the_smallest_budget_carries_a_body_and_every_body_takes_its_turn(void) {
    tick_all();
    tick_all();
    const uint32_t least = body_sync_state_budget_min(host.sync);
    TEST_ASSERT_TRUE(least >= 64 && least <= CAPACITY);
    for (int b = 0; b < 4; b++) {
        b3Body_SetLinearVelocity(host.bodies[b], (b3Vec3){3.0f, 0.0f, 0.0f});
    }
    uint32_t written = 0;
    for (int t = 0; t < 40; t++) {
        tick_no++;
        step(&host);
        uint32_t size = 0;
        if (body_sync_write_state(host.sync, GUEST, packet, least, &size)) {
            TEST_ASSERT_TRUE(size <= least);
            written++;
        }
        for (int b = 0; b < 4; b++) {
            b3Body_SetLinearVelocity(host.bodies[b], (b3Vec3){3.0f, 0.0f, 0.0f});
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(written >= 20, "the smallest budget writes no state");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_every_body_reaches_the_guest_within_the_packet_limit);
    RUN_TEST(test_the_smallest_budget_carries_a_body_and_every_body_takes_its_turn);
    RUN_TEST(test_copy_is_driven_over_one_step);
    RUN_TEST(test_an_older_state_is_stale);
    RUN_TEST(test_claims_answers_and_holds);
    RUN_TEST(test_a_state_beside_the_grant_is_never_played_after_the_return);
    RUN_TEST(test_a_release_crossing_the_grant_stays_with_the_host);
    RUN_TEST(test_a_released_claim_is_withdrawn);
    RUN_TEST(test_the_owner_keeps_its_hold_through_the_grant);
    RUN_TEST(test_the_host_does_not_echo_a_guests_bodies);
    RUN_TEST(test_the_line_follows_a_clock_that_falls_behind);
    RUN_TEST(test_writes_stay_within_the_limits);
    RUN_TEST(test_new_owners_start_without_the_old_carrier);
    RUN_TEST(test_a_stale_release_does_not_undo_a_forced_move);
    RUN_TEST(test_a_forced_move_lands_after_an_answer);
    RUN_TEST(test_a_release_that_returns_the_body_withdraws_the_claim_too);
    RUN_TEST(test_an_answer_counts_only_for_its_claim);
    RUN_TEST(test_answer_refuses_claims_no_longer_pending);
    RUN_TEST(test_claim_sequences_skip_zero_at_the_wrap);
    RUN_TEST(test_authority_moves_only_by_newer_announcements);
    RUN_TEST(test_only_the_newest_claim_counts);
    RUN_TEST(test_every_claim_is_polled);
    RUN_TEST(test_forced_moves_keep_the_velocity);
    RUN_TEST(test_a_pose_of_an_old_grant_is_rejected);
    RUN_TEST(test_flags_and_holder_move_with_authority_and_the_hold_sets_the_type);
    RUN_TEST(test_a_revoke_seen_by_state_first_clears_the_holder);
    RUN_TEST(test_a_settled_hold_ends_at_the_first_contact);
    RUN_TEST(test_a_settled_hold_ends_at_rest);
    RUN_TEST(test_stale_generations_left_seats_and_refusals);
    RUN_TEST(test_queues_never_drop);
    RUN_TEST(test_receive_fuzz);
    RUN_TEST(test_locks_follow_the_last_owner_on_a_grant);
    RUN_TEST(test_locks_follow_the_last_owner_when_a_settled_hold_returns);
    RUN_TEST(test_locks_follow_the_last_owner_when_its_seat_leaves);
    RUN_TEST(test_locks_follow_the_last_owner_on_a_forced_move);
    RUN_TEST(test_no_copy_goes_back_to_an_old_owners_pose);
    RUN_TEST(test_a_state_from_before_a_guests_own_take_plays_nothing_after_it);
    RUN_TEST(test_a_handover_carries_flags_and_locks);
    RUN_TEST(test_a_grant_of_the_hosts_body_carries_the_hosts_flags);
    RUN_TEST(test_a_grant_as_an_unclaimable_hold_is_refused);
    RUN_TEST(test_characters_past_the_agent_rings_are_counted);
    RUN_TEST(test_a_late_packet_changes_nothing);
    RUN_TEST(test_a_copy_stops_without_news_and_after_a_jump);
    RUN_TEST(test_a_settled_hold_ignores_its_last_holder);
    RUN_TEST(test_a_rejoined_guest_with_new_ticks_is_heard);
    RUN_TEST(test_a_claimants_carry_stays_kinematic_and_takes_the_hosts_locks);
    RUN_TEST(test_a_take_back_from_a_carry_starts_at_rest);
    RUN_TEST(test_a_base_motion_travels_and_outlives_every_move);
    RUN_TEST(test_the_hosts_release_lets_go_of_a_carried_body);
    RUN_TEST(test_a_refused_claim_keeps_the_owners_base);
    RUN_TEST(test_a_base_heard_while_a_claim_waits_survives_its_refusal);
    RUN_TEST(test_a_forced_move_to_the_owner_starts_with_no_holder);
    RUN_TEST(test_a_bound_interaction_body_counts_for_its_owner);
    RUN_TEST(test_a_late_joiner_takes_its_table_whole_or_not_at_all);
    RUN_TEST(test_a_table_the_seam_cannot_bind_changes_nothing);
    RUN_TEST(test_a_rotation_off_a_unit_within_the_tolerance_is_normalised);
    RUN_TEST(test_a_table_written_is_a_table_checked);
    RUN_TEST(test_a_holder_is_another_bound_body_and_never_a_loop);
    RUN_TEST(test_unbinding_a_carrier_lets_go_by_the_rule);
    RUN_TEST(test_letting_go_takes_the_base_at_once);
    RUN_TEST(test_a_copy_reads_hold_and_holder_from_its_owner);
    RUN_TEST(test_a_slot_bound_again_starts_over);
    RUN_TEST(test_a_grant_carries_the_hosts_change_of_that_tick);
    RUN_TEST(test_a_claimant_keeps_its_own_flag_bits_only);
    RUN_TEST(test_data_travels_and_a_light_copy_lets_the_own_character_pass);
    RUN_TEST(test_mask_bits_are_taken_and_given_back_exactly);
    RUN_TEST(test_destroy_gives_the_mask_bits_back);
    RUN_TEST(test_bind_refuses_too_many_shapes);
    RUN_TEST(test_a_contact_claim_counts_after_its_release);
    RUN_TEST(test_an_ended_flight_is_measured_where_its_seat_left_it);
    RUN_TEST(test_a_contact_of_a_rebound_slot_is_stale);
    RUN_TEST(test_a_recall_keeps_what_the_host_does_after_it);
    RUN_TEST(test_a_guests_old_generation_is_stale_after_the_host_rebinds);
    RUN_TEST(test_old_owner_drops_count_an_ended_ownership_per_id);
    RUN_TEST(test_the_host_quarantines_an_aliasing_generation);
    RUN_TEST(test_a_fast_pool_binds_every_next_generation);
    RUN_TEST(test_a_recall_in_the_tick_of_a_grant_keeps_the_hosts_body);
    return UNITY_END();
}
