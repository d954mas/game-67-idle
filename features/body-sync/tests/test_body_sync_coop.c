/* The adapter between a coop session and a seam, end to end on the network simulator: the
   barrier before a joiner's baseline, the host's spawn, unbind and character records in order,
   the record queue's limits, seats by player key for two windows of one account, the claim
   rules, and the fake network showing in the seam's stats. */

#include <math.h>
#include <string.h>

#include "box3d/box3d.h"
#include "features/body_sync/body_sync_coop.h"
#include "features/net_link/net_link_sim.h"
#include "sync_coop_wire.h"
#include "unity.h"

enum { SCENE = 4, SLOTS = 16, SPAWN_BASE = 8, LOG_MAX = 512, TICKS_MAX = 600 };

typedef struct side {
    b3WorldId world;
    b3BodyId bodies[SLOTS];
    net_link_t *link;
    body_sync_coop_t *coop;
    body_sync_coop_event_type_t log[LOG_MAX];
    uint8_t log_byte[LOG_MAX]; /* RECORD: its first byte; CHARACTER: the seat */
    body_sync_id_t log_id[LOG_MAX];
    uint32_t log_count;
    char welcome_key[16]; /* the world key the WELCOME carried */
    uint64_t received_at_ready; /* the seam's bytes in from the host when READY came */
    uint32_t claims_polled; /* claims, not the releases of them */
    bool refuse_first_claim;
    bool answer_claims;
    void (*joined)(uint8_t seat); /* called at a SEAT_JOINED, before this tick's end_tick */
} side_t;

static net_link_sim_t *sim;
static side_t host, guest, other;

static void world_build(side_t *s) {
    b3WorldDef def = b3DefaultWorldDef();
    def.gravity = (b3Vec3){0.0f, -10.0f, 0.0f};
    s->world = b3CreateWorld(&def);
    b3BodyDef floor = b3DefaultBodyDef();
    floor.position = (b3Vec3){0.0f, -0.5f, 0.0f};
    b3BodyId ground = b3CreateBody(s->world, &floor);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull slab = b3MakeBoxHull(50.0f, 0.5f, 50.0f);
    b3CreateHullShape(ground, &shape, &slab.base);
    for (uint32_t i = 0; i < SCENE; i++) {
        b3BodyDef d = b3DefaultBodyDef();
        d.type = b3_dynamicBody;
        d.position = (b3Vec3){(float)i * 2.0f, 1.0f, 0.0f};
        s->bodies[i] = b3CreateBody(s->world, &d);
        b3BoxHull cube = b3MakeBoxHull(0.2f, 0.2f, 0.2f);
        b3CreateHullShape(s->bodies[i], &shape, &cube.base);
    }
}

static body_sync_id_t scene_id(void *context, uint32_t slot) {
    (void)context;
    return slot < SCENE ? body_sync_id_make(slot, 1) : BODY_SYNC_ID_NONE;
}

static b3BodyId spawn(void *context, const body_sync_table_entry_t *e) {
    side_t *s = context;
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_dynamicBody;
    d.position = (b3Vec3){e->position[0], e->position[1], e->position[2]};
    d.rotation = (b3Quat){{e->rotation[0], e->rotation[1], e->rotation[2]}, e->rotation[3]};
    b3BodyId body = b3CreateBody(s->world, &d);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull cube = b3MakeBoxHull(0.1f, 0.1f, 0.1f);
    b3CreateHullShape(body, &shape, &cube.base);
    s->bodies[body_sync_id_slot(e->id)] = body;
    return body;
}

static void remove_body(void *context, body_sync_id_t id) {
    side_t *s = context;
    uint32_t slot = body_sync_id_slot(id);
    if (slot < SLOTS && b3Body_IsValid(s->bodies[slot])) {
        b3DestroyBody(s->bodies[slot]);
        s->bodies[slot] = b3_nullBodyId;
    }
}

static bool bind_body(void *context, body_sync_id_t id, b3BodyId *body, body_sync_class_t *body_class) {
    side_t *s = context;
    uint32_t slot = body_sync_id_slot(id);
    if (slot >= SLOTS || !b3Body_IsValid(s->bodies[slot])) {
        return false;
    }
    *body = s->bodies[slot];
    *body_class = BODY_SYNC_CLASS_LIGHT;
    return true;
}

static body_sync_coop_config_t config_for(side_t *s, bool is_host) {
    body_sync_coop_config_t c = {
        .link = s->link,
        .host = is_host,
        .seats = 3,
        .build_key = 0x5EEDu,
        .world_key = "cubes",
        .world_key_size = 5,
        .seam = {.world = s->world,
                 .tick_hz = 60,
                 .bounds_min = {-60.0f, -20.0f, -60.0f},
                 .bounds_max = {60.0f, 40.0f, 60.0f},
                 .max_speed = 50.0f,
                 .max_spin = 100.0f},
        .world = {.context = s,
                  .slots = SLOTS,
                  .spawn_base = SPAWN_BASE,
                  .template_count = 1,
                  .scene_id = scene_id,
                  .spawn = spawn,
                  .remove = remove_body,
                  .bind = bind_body},
    };
    return c;
}

static void open_host(body_sync_coop_config_t *config) {
    char why[128];
    host.coop = body_sync_coop_create(config, why, sizeof(why));
    TEST_ASSERT_NOT_NULL_MESSAGE(host.coop, why);
    body_sync_t *seam = body_sync_coop_seam(host.coop);
    for (uint32_t i = 0; i < SCENE; i++) {
        body_sync_bind_t bind = {.body = host.bodies[i], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_bind(seam, body_sync_id_make(i, 1), &bind));
    }
}

static void open_guest(side_t *s, uint64_t identity, uint64_t player_key, net_link_fake_t fake) {
    s->link = net_link_sim_guest(sim, identity);
    TEST_ASSERT_NOT_NULL(s->link);
    body_sync_coop_config_t c = config_for(s, false);
    c.player_key = player_key;
    c.fake = fake;
    char why[128];
    s->coop = body_sync_coop_create(&c, why, sizeof(why));
    TEST_ASSERT_NOT_NULL_MESSAGE(s->coop, why);
}

static void close_side(side_t *s) {
    body_sync_coop_destroy(s->coop);
    s->coop = NULL;
    if (s->link) {
        net_link_destroy(s->link);
        s->link = NULL;
    }
}

static void note(side_t *s, const body_sync_coop_event_t *ev) {
    if (s->log_count < LOG_MAX) {
        s->log[s->log_count] = ev->type;
        s->log_byte[s->log_count] = ev->type == BODY_SYNC_COOP_EVENT_RECORD && ev->size > 0 ? ev->data[0] : ev->seat;
        s->log_id[s->log_count] = ev->id;
        s->log_count++;
    }
    if (ev->type == BODY_SYNC_COOP_EVENT_WELCOME && ev->data && ev->size < sizeof(s->welcome_key)) {
        memcpy(s->welcome_key, ev->data, ev->size);
        s->welcome_key[ev->size] = '\0';
    }
    if (ev->type == BODY_SYNC_COOP_EVENT_READY) {
        body_sync_traffic_t t;
        TEST_ASSERT_TRUE(body_sync_traffic(body_sync_coop_seam(s->coop), BODY_SYNC_SEAT_HOST, &t));
        s->received_at_ready = 0;
        for (int k = 0; k < BODY_SYNC_TRAFFIC_COUNT; k++) {
            s->received_at_ready += t.received_bytes[k];
        }
    }
}

static void side_tick(side_t *s) {
    if (!s->coop || !body_sync_coop_session(s->coop)) {
        return;
    }
    body_sync_coop_set_time(s->coop, net_link_sim_time(sim));
    body_sync_coop_event_t ev;
    while (body_sync_coop_poll(s->coop, &ev)) {
        note(s, &ev);
        if (ev.type == BODY_SYNC_COOP_EVENT_SEAT_JOINED && s->joined) {
            s->joined(ev.seat);
        }
    }
    if (body_sync_coop_apply(s->coop)) {
        body_sync_claim_event_t claim;
        while (s->answer_claims && body_sync_coop_poll_claim(s->coop, &claim)) {
            s->claims_polled += claim.release ? 0u : 1u;
            body_sync_coop_answer(s->coop, &claim, !(s->refuse_first_claim && s->claims_polled == 1));
        }
        b3World_Step(s->world, 1.0f / 60.0f, 4);
        body_sync_collect(body_sync_coop_seam(s->coop), body_sync_coop_tick(s->coop));
    }
    body_sync_coop_end_tick(s->coop);
}

static void run(uint32_t ticks) {
    for (uint32_t t = 0; t < ticks; t++) {
        net_link_sim_advance(sim, 1.0 / 60.0);
        side_tick(&host);
        side_tick(&guest);
        side_tick(&other);
    }
}

static void run_until_ready(side_t *s) {
    for (uint32_t t = 0; t < TICKS_MAX && !body_sync_coop_ready(s->coop); t++) {
        run(1);
    }
    TEST_ASSERT_TRUE(body_sync_coop_ready(s->coop));
}

static int32_t find(const side_t *s, body_sync_coop_event_type_t type, uint32_t from) {
    for (uint32_t i = from; i < s->log_count; i++) {
        if (s->log[i] == type) {
            return (int32_t)i;
        }
    }
    return -1;
}

static void start(uint64_t seed, bool keep_seats) {
    net_link_sim_config_t sc = {.seed = seed, .max_guests = 4, .lanes = coop_session_lanes()};
    sim = net_link_sim_create(&sc);
    TEST_ASSERT_NOT_NULL(sim);
    world_build(&host);
    world_build(&guest);
    world_build(&other);
    host.link = net_link_sim_host(sim, 1, 4);
    body_sync_coop_config_t hc = config_for(&host, true);
    hc.keep_seats = keep_seats;
    open_host(&hc);
}

void setUp(void) {
    memset(&host, 0, sizeof(host));
    memset(&guest, 0, sizeof(guest));
    memset(&other, 0, sizeof(other));
    host.answer_claims = true;
}

void tearDown(void) {
    side_t *sides[] = {&other, &guest, &host};
    for (int i = 0; i < 3; i++) {
        close_side(sides[i]);
        if (b3World_IsValid(sides[i]->world)) {
            b3DestroyWorld(sides[i]->world);
        }
    }
    net_link_sim_destroy(sim);
    sim = NULL;
}

/* A joiner's seam is empty and hears nothing until the host's world is in it; what the host made
   and sent in between is inside that baseline or behind it, never ahead. */
static void test_nothing_reaches_a_guest_before_its_baseline(void) {
    start(11, false);
    open_guest(&guest, 101, 1, (net_link_fake_t){0});
    for (uint32_t t = 0; t < TICKS_MAX && find(&host, BODY_SYNC_COOP_EVENT_SEAT_JOINED, 0) < 0; t++) {
        run(1);
    }
    TEST_ASSERT_TRUE(find(&host, BODY_SYNC_COOP_EVENT_SEAT_JOINED, 0) >= 0);
    /* Queued in the join tick, before the greeting: it lands behind the cut. */
    const uint8_t early = 0xA1;
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_QUEUED, body_sync_coop_send_record(host.coop, 1, &early, 1, 0));
    run_until_ready(&guest);
    int32_t ready = find(&guest, BODY_SYNC_COOP_EVENT_READY, 0);
    int32_t welcome = find(&guest, BODY_SYNC_COOP_EVENT_WELCOME, 0);
    TEST_ASSERT_TRUE(welcome >= 0 && welcome < ready);
    TEST_ASSERT_EQUAL_STRING("cubes", guest.welcome_key); /* the host's world key, for a guest that brought none */
    for (int32_t i = 0; i < ready; i++) {
        TEST_ASSERT_TRUE(guest.log[i] != BODY_SYNC_COOP_EVENT_RECORD && guest.log[i] != BODY_SYNC_COOP_EVENT_SPAWNED);
    }
    TEST_ASSERT_EQUAL_UINT64(0, guest.received_at_ready); /* no state reached the seam before it */
    body_sync_census_t census;
    body_sync_census(body_sync_coop_seam(guest.coop), &census);
    TEST_ASSERT_EQUAL_UINT32(SCENE, census.bound);
    run(30);
    int32_t record = find(&guest, BODY_SYNC_COOP_EVENT_RECORD, 0);
    TEST_ASSERT_TRUE(record > ready);
    TEST_ASSERT_EQUAL_HEX8(early, guest.log_byte[record]);
}

/* A body the host makes in slot `slot` from template 0, spawned through the adapter. */
static body_sync_id_t spawn_on_host(uint32_t slot) {
    body_sync_id_t made = body_sync_id_make(slot, 1);
    b3BodyDef d = b3DefaultBodyDef();
    d.type = b3_dynamicBody;
    d.position = (b3Vec3){0.0f, 2.0f, 3.0f};
    host.bodies[slot] = b3CreateBody(host.world, &d);
    b3ShapeDef shape = b3DefaultShapeDef();
    b3BoxHull cube = b3MakeBoxHull(0.1f, 0.1f, 0.1f);
    b3CreateHullShape(host.bodies[slot], &shape, &cube.base);
    body_sync_bind_t bind = {.body = host.bodies[slot], .body_class = BODY_SYNC_CLASS_LIGHT, .authority = BODY_SYNC_SEAT_HOST};
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_spawn(host.coop, made, &bind, 0));
    return made;
}

/* The host's world changes and the game's records reach a guest once each, in the order made. */
static void test_spawn_unbind_and_character_arrive_in_order(void) {
    start(12, false);
    open_guest(&guest, 101, 1, (net_link_fake_t){0});
    run_until_ready(&guest);
    uint32_t mark = guest.log_count;
    body_sync_id_t made = spawn_on_host(SPAWN_BASE);
    const uint8_t first = 1, second = 2;
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_QUEUED, body_sync_coop_send_record(host.coop, 1, &first, 1, 0));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_unbind(host.coop, body_sync_id_make(3, 1)));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_bind_character(host.coop, 1, body_sync_id_make(2, 1)));
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_QUEUED, body_sync_coop_send_record(host.coop, 1, &second, 1, 0));
    run(60);
    const body_sync_coop_event_type_t want[] = {BODY_SYNC_COOP_EVENT_SPAWNED, BODY_SYNC_COOP_EVENT_RECORD, BODY_SYNC_COOP_EVENT_UNBOUND,
                                                BODY_SYNC_COOP_EVENT_CHARACTER, BODY_SYNC_COOP_EVENT_RECORD};
    uint32_t at = mark;
    for (uint32_t k = 0; k < sizeof(want) / sizeof(want[0]); k++) {
        int32_t i = find(&guest, want[k], at);
        TEST_ASSERT_TRUE_MESSAGE(i >= 0, "an event missing or out of order");
        at = (uint32_t)i + 1u;
    }
    TEST_ASSERT_TRUE(b3Body_IsValid(body_sync_body(body_sync_coop_seam(guest.coop), made)));
    TEST_ASSERT_FALSE(b3Body_IsValid(guest.bodies[3]));
    TEST_ASSERT_EQUAL_UINT32(body_sync_id_make(2, 1), body_sync_coop_character(guest.coop, 1));
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(body_sync_coop_seam(guest.coop), body_sync_id_make(2, 1), &a));
    TEST_ASSERT_EQUAL_UINT8(1, a.seat);
    /* A later joiner hears the character too, behind its own baseline, and has the spawned body
       from the template the host spawned it from. */
    open_guest(&other, 102, 2, (net_link_fake_t){0});
    run_until_ready(&other);
    run(30);
    TEST_ASSERT_TRUE(find(&other, BODY_SYNC_COOP_EVENT_CHARACTER, 0) > find(&other, BODY_SYNC_COOP_EVENT_READY, 0));
    TEST_ASSERT_TRUE(b3Body_IsValid(body_sync_body(body_sync_coop_seam(other.coop), made)));
}

/* A full queue: a cue gives way to a record that must arrive, and nothing is reordered. */
static void test_a_full_queue_sheds_only_what_may_be_shed(void) {
    start(13, false);
    close_side(&host); /* again, with a small queue */
    host.link = net_link_sim_host(sim, 1, 4);
    body_sync_coop_config_t hc = config_for(&host, true);
    hc.record_queue_max = 3;
    open_host(&hc);
    open_guest(&guest, 101, 1, (net_link_fake_t){0});
    run_until_ready(&guest);
    const uint8_t a = 1, cue = 2, b = 3, c = 4, d = 5;
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_QUEUED, body_sync_coop_send_record(host.coop, 1, &a, 1, 0));
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_QUEUED, body_sync_coop_send_record(host.coop, 1, &cue, 1, BODY_SYNC_COOP_SHEDDABLE));
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_QUEUED, body_sync_coop_send_record(host.coop, 1, &b, 1, 0));
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_SHED, body_sync_coop_send_record(host.coop, 1, &cue, 1, BODY_SYNC_COOP_SHEDDABLE));
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_QUEUED_SHED, body_sync_coop_send_record(host.coop, 1, &c, 1, 0));
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_FULL, body_sync_coop_send_record(host.coop, 1, &d, 1, 0));
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_TOO_LARGE, body_sync_coop_send_record(host.coop, 1, &d, body_sync_coop_record_max(host.coop) + 1u, 0));
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_NO_SEAT, body_sync_coop_send_record(host.coop, 2, &d, 1, 0));
    uint32_t mark = guest.log_count;
    run(30);
    const uint8_t want[] = {a, b, c};
    uint32_t at = mark;
    for (uint32_t k = 0; k < 3; k++) {
        int32_t i = find(&guest, BODY_SYNC_COOP_EVENT_RECORD, at);
        TEST_ASSERT_TRUE(i >= 0);
        TEST_ASSERT_EQUAL_HEX8(want[k], guest.log_byte[i]);
        at = (uint32_t)i + 1u;
    }
    TEST_ASSERT_TRUE(find(&guest, BODY_SYNC_COOP_EVENT_RECORD, at) < 0);
    body_sync_coop_seat_stats_t stats;
    TEST_ASSERT_TRUE(body_sync_coop_stats(host.coop, 1, &stats));
    TEST_ASSERT_EQUAL_UINT32(2, stats.records_shed);
    TEST_ASSERT_EQUAL_UINT32(1, stats.records_full);
}

static uint8_t seat_of(const side_t *s) { return coop_session_seat(body_sync_coop_session(s->coop)); }

/* Two windows of one account (one link identity) are two players: each its own seat, and each
   back in it after a reconnect, told apart by the player key alone. */
static void test_two_windows_of_one_account_keep_their_seats(void) {
    start(14, true);
    open_guest(&guest, 7, 1, (net_link_fake_t){0});
    open_guest(&other, 7, 2, (net_link_fake_t){0});
    run_until_ready(&guest);
    run_until_ready(&other);
    const uint8_t first = seat_of(&guest), second = seat_of(&other);
    TEST_ASSERT_TRUE(first != second && first != BODY_SYNC_SEAT_HOST && second != BODY_SYNC_SEAT_HOST);
    close_side(&guest);
    close_side(&other);
    run(60);
    /* Back in the other order: the seats follow the keys, not the order of arrival. */
    memset(other.log, 0, sizeof(other.log));
    other.log_count = guest.log_count = 0;
    open_guest(&other, 7, 2, (net_link_fake_t){0});
    run(5);
    open_guest(&guest, 7, 1, (net_link_fake_t){0});
    run_until_ready(&other);
    run_until_ready(&guest);
    TEST_ASSERT_EQUAL_UINT8(first, seat_of(&guest));
    TEST_ASSERT_EQUAL_UINT8(second, seat_of(&other));
}

/* With no key the link identity alone keys the seat: a window that crashed and started again
   under its account finds its seat, at once or after the others came back first. */
static void test_a_relaunch_with_no_player_key_gets_its_seat_back(void) {
    start(21, true);
    open_guest(&guest, 101, 0, (net_link_fake_t){0});
    open_guest(&other, 102, 0, (net_link_fake_t){0});
    run_until_ready(&guest);
    run_until_ready(&other);
    const uint8_t first = seat_of(&guest), second = seat_of(&other);
    TEST_ASSERT_TRUE(first != second);
    close_side(&guest); /* a crash: the new process connects before the host heard the old one go */
    open_guest(&guest, 101, 0, (net_link_fake_t){0});
    run_until_ready(&guest);
    TEST_ASSERT_EQUAL_UINT8(first, seat_of(&guest));
    close_side(&guest);
    close_side(&other);
    run(60);
    open_guest(&other, 102, 0, (net_link_fake_t){0});
    run(5);
    open_guest(&guest, 101, 0, (net_link_fake_t){0});
    run_until_ready(&other);
    run_until_ready(&guest);
    TEST_ASSERT_EQUAL_UINT8(first, seat_of(&guest));
    TEST_ASSERT_EQUAL_UINT8(second, seat_of(&other));
}

/* Seats are the session's, not the order the windows opened in: each window plays its own seat's
   character and takes the records sent to its seat alone. */
static void test_seats_follow_the_session_not_the_window_order(void) {
    start(22, false);
    open_guest(&other, 102, 2, (net_link_fake_t){0});
    run_until_ready(&other);
    open_guest(&guest, 101, 1, (net_link_fake_t){0});
    run_until_ready(&guest);
    const uint8_t g = seat_of(&guest), o = seat_of(&other);
    TEST_ASSERT_EQUAL_UINT8(2, g);
    TEST_ASSERT_EQUAL_UINT8(1, o);
    const body_sync_id_t mine = body_sync_id_make(1, 1), theirs = body_sync_id_make(2, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_bind_character(host.coop, g, mine));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_bind_character(host.coop, o, theirs));
    const uint8_t to_g = 0xB1, to_o = 0xB2;
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_QUEUED, body_sync_coop_send_record(host.coop, g, &to_g, 1, 0));
    TEST_ASSERT_EQUAL(BODY_SYNC_COOP_QUEUED, body_sync_coop_send_record(host.coop, o, &to_o, 1, 0));
    run(30);
    const side_t *sides[] = {&guest, &other};
    const uint8_t seats[] = {g, o}, wanted[] = {to_g, to_o};
    const body_sync_id_t own[] = {mine, theirs};
    for (int k = 0; k < 2; k++) {
        TEST_ASSERT_EQUAL_UINT32(own[k], body_sync_coop_character(sides[k]->coop, seats[k]));
        body_sync_authority_t a;
        TEST_ASSERT_TRUE(body_sync_authority(body_sync_coop_seam(sides[k]->coop), own[k], &a));
        TEST_ASSERT_EQUAL_UINT8(seats[k], a.seat);
        TEST_ASSERT_TRUE(body_sync_is_local(body_sync_coop_seam(sides[k]->coop), own[k]));
        int32_t records = 0;
        for (int32_t i = find(sides[k], BODY_SYNC_COOP_EVENT_RECORD, 0); i >= 0; i = find(sides[k], BODY_SYNC_COOP_EVENT_RECORD, (uint32_t)i + 1u)) {
            TEST_ASSERT_EQUAL_HEX8(wanted[k], sides[k]->log_byte[i]);
            records++;
        }
        TEST_ASSERT_EQUAL_INT32(1, records);
    }
}

static body_sync_id_t stale;
static void unbind_stale(uint8_t seat) {
    (void)seat;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_unbind(host.coop, stale));
}
static void kick_stale_owner(uint8_t seat) {
    if (seat != 1) {
        coop_session_kick(body_sync_coop_session(host.coop), 1, COOP_CLOSE_GAME_FIRST);
    }
}

/* Seat 1's character goes in the tick another seat joins, before its baseline is cut: the
   joiner hears the characters as they are at its cut, never the one gone. */
static void joiner_after(uint64_t seed, void (*joined)(uint8_t seat)) {
    start(seed, false);
    open_guest(&guest, 101, 1, (net_link_fake_t){0});
    run_until_ready(&guest);
    const body_sync_id_t kept = body_sync_id_make(0, 1);
    stale = body_sync_id_make(1, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_bind_character(host.coop, BODY_SYNC_SEAT_HOST, kept));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_bind_character(host.coop, 1, stale));
    run(10);
    host.joined = joined;
    open_guest(&other, 102, 2, (net_link_fake_t){0});
    run_until_ready(&other);
    run(30);
    TEST_ASSERT_EQUAL_UINT32(kept, body_sync_coop_character(other.coop, BODY_SYNC_SEAT_HOST));
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, body_sync_coop_character(other.coop, 1));
    int32_t ready = find(&other, BODY_SYNC_COOP_EVENT_READY, 0), named = find(&other, BODY_SYNC_COOP_EVENT_CHARACTER, 0);
    TEST_ASSERT_TRUE(named > ready);
    for (uint32_t i = 0; i < other.log_count; i++) {
        TEST_ASSERT_FALSE_MESSAGE(other.log[i] == BODY_SYNC_COOP_EVENT_CHARACTER && other.log_id[i] == stale, "the joiner heard a character gone at its cut");
    }
}

static void test_a_character_unbound_as_a_seat_joins_never_reaches_it(void) { joiner_after(23, unbind_stale); }
static void test_a_character_whose_owner_left_as_a_seat_joins_never_reaches_it(void) { joiner_after(24, kick_stale_owner); }

/* Records the session cannot take at once wait and leave over later ticks in the order made,
   each once. */
static void test_records_a_full_session_holds_leave_in_order_across_ticks(void) {
    start(25, false);
    open_guest(&guest, 101, 1, (net_link_fake_t){0});
    run_until_ready(&guest);
    /* A slow path: the link's queue to the guest fills, and the session refuses past it. */
    const net_link_conditions_t slow = {.rate_bytes_per_s = 200000};
    net_link_sim_set_conditions(sim, guest.link, NET_LINK_SIM_TO_GUEST, &slow);
    static uint8_t big[COOP_RELIABLE_CAP];
    const uint32_t max = body_sync_coop_record_max(host.coop);
    TEST_ASSERT_TRUE(max <= sizeof(big));
    uint32_t made = 0;
    bool held = false;
    for (uint32_t t = 0; t < 8; t++) {
        for (int k = 0; k < 3; k++) {
            memset(big, (int)made, max);
            made += body_sync_coop_send_record(host.coop, 1, big, max, 0) == BODY_SYNC_COOP_QUEUED ? 1u : 0u;
        }
        run(1);
        body_sync_coop_seat_stats_t stats;
        TEST_ASSERT_TRUE(body_sync_coop_stats(host.coop, 1, &stats));
        held = held || stats.records_queued > 0;
    }
    run(240);
    TEST_ASSERT_TRUE_MESSAGE(held, "the session took every record at once: nothing waited");
    uint32_t at = 0;
    for (uint32_t k = 0; k < made; k++) {
        int32_t i = find(&guest, BODY_SYNC_COOP_EVENT_RECORD, at);
        TEST_ASSERT_TRUE_MESSAGE(i >= 0, "a record missing");
        TEST_ASSERT_EQUAL_HEX8((uint8_t)k, guest.log_byte[i]);
        at = (uint32_t)i + 1u;
    }
    TEST_ASSERT_TRUE(find(&guest, BODY_SYNC_COOP_EVENT_RECORD, at) < 0);
}

/* The game filled the seat's queue with records it may not drop: the host's spawn and unbind
   still go behind them, and the seat stays. */
static void test_world_changes_pass_a_queue_the_game_filled(void) {
    start(26, false);
    open_guest(&guest, 101, 1, (net_link_fake_t){0});
    run_until_ready(&guest);
    static uint8_t big[COOP_RELIABLE_CAP];
    const uint32_t max = body_sync_coop_record_max(host.coop);
    uint32_t queued = 0;
    while (queued < 64 && body_sync_coop_send_record(host.coop, 1, big, max, 0) == BODY_SYNC_COOP_QUEUED) {
        queued++;
    }
    TEST_ASSERT_TRUE(queued > 0 && queued < 64);
    const body_sync_id_t made = spawn_on_host(SPAWN_BASE);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_unbind(host.coop, body_sync_id_make(3, 1)));
    run(240);
    TEST_ASSERT_TRUE(body_sync_coop_ready(guest.coop));
    TEST_ASSERT_TRUE(find(&guest, BODY_SYNC_COOP_EVENT_SPAWNED, 0) >= 0);
    TEST_ASSERT_TRUE(find(&guest, BODY_SYNC_COOP_EVENT_UNBOUND, 0) >= 0);
    TEST_ASSERT_TRUE(b3Body_IsValid(body_sync_body(body_sync_coop_seam(guest.coop), made)));
}

/* A spawn whose rotation the check lets be off unit reaches the world a unit: Box3D asserts on
   less. */
static void test_a_nearly_unit_spawn_rotation_lands_a_unit(void) {
    body_sync_table_entry_t e = {.id = body_sync_id_make(SPAWN_BASE, 1), .position = {0.0f, 1.0f, 0.0f}, .rotation = {0.0f, 0.0f, 0.0f, 1.0005f}};
    uint8_t bytes[SYNC_COOP_SEAM_MAX];
    const uint32_t size = sync_coop_write_spawn(&e, bytes, sizeof(bytes));
    TEST_ASSERT_TRUE(size > 0);
    const body_sync_table_limits_t limits = {.seats = 3,
                                             .bounds_min = {-60.0f, -20.0f, -60.0f},
                                             .bounds_max = {60.0f, 40.0f, 60.0f},
                                             .max_speed = 50.0f,
                                             .max_spin = 100.0f,
                                             .slots = SLOTS,
                                             .spawn_base = SPAWN_BASE,
                                             .template_count = 1,
                                             .scene_id = scene_id};
    sync_coop_seam_t r;
    char why[96];
    TEST_ASSERT_TRUE_MESSAGE(sync_coop_read_seam(bytes, size, &limits, &r, why, sizeof(why)), why);
    const float *q = r.entry.rotation;
    TEST_ASSERT_TRUE(fabsf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3] - 1.0f) <= 1e-6f);
}

/* A grab the host refuses once is claimed once more and holds; a claim the host's game leaves
   unanswered gets the default at end_tick. */
static void test_a_lost_grab_is_claimed_once_more(void) {
    start(15, false);
    host.refuse_first_claim = true;
    open_guest(&guest, 101, 1, (net_link_fake_t){0});
    run_until_ready(&guest);
    body_sync_id_t id = body_sync_id_make(1, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_claim(guest.coop, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    run(90);
    TEST_ASSERT_EQUAL_UINT32(2, host.claims_polled);
    uint16_t epoch;
    TEST_ASSERT_TRUE(body_sync_contact_epoch(body_sync_coop_seam(guest.coop), id, &epoch));
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(body_sync_coop_seam(host.coop), id, &a));
    TEST_ASSERT_EQUAL_UINT8(1, a.seat);
}

/* A held grab whose claim a host move crosses is claimed once more as it was held: the guest's
   body kinematic in her hand, and everyone names her hand its holder once the claim stands. */
static void test_a_held_grab_crossed_by_a_move_stays_held(void) {
    start(27, false);
    open_guest(&guest, 101, 1, (net_link_fake_t){0});
    open_guest(&other, 102, 2, (net_link_fake_t){0});
    run_until_ready(&guest);
    run_until_ready(&other);
    run(10);
    body_sync_t *mine = body_sync_coop_seam(guest.coop);
    const body_sync_id_t id = body_sync_id_make(1, 1), hand = body_sync_id_make(0, 1);
    /* The grab as a game makes it: claim, then holder and type. */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_claim(guest.coop, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_set_holder(mine, id, hand));
    b3Body_SetType(guest.bodies[1], b3_kinematicBody);
    /* The host moves it in the same tick: its epoch reaches the claim's, which yields. */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_assign(body_sync_coop_seam(host.coop), id, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    run(120);
    /* One claim made, and the moves alone would leave it the host's: hers now is the claim made
       once more. */
    uint16_t epoch;
    TEST_ASSERT_TRUE(body_sync_contact_epoch(mine, id, &epoch));
    TEST_ASSERT_TRUE(body_sync_is_local(mine, id));
    TEST_ASSERT_EQUAL(b3_kinematicBody, b3Body_GetType(guest.bodies[1]));
    const side_t *sides[] = {&guest, &host, &other};
    for (int k = 0; k < 3; k++) {
        body_sync_authority_t a;
        TEST_ASSERT_TRUE(body_sync_authority(body_sync_coop_seam(sides[k]->coop), id, &a));
        TEST_ASSERT_EQUAL_UINT8(1, a.seat);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(hand, a.holder, "a side does not name the hand the holder");
    }
}

/* A grab let go through the adapter before its answer is forgotten: refused, it is not claimed
   again, and the body stays the host's. */
static void test_a_released_grab_is_not_claimed_again(void) {
    start(28, false);
    host.refuse_first_claim = true;
    open_guest(&guest, 101, 1, (net_link_fake_t){0});
    run_until_ready(&guest);
    const body_sync_id_t id = body_sync_id_make(1, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_claim(guest.coop, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    run(1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_release(guest.coop, id));
    run(90);
    TEST_ASSERT_EQUAL_UINT32(1, host.claims_polled);
    TEST_ASSERT_FALSE(body_sync_is_local(body_sync_coop_seam(guest.coop), id));
    body_sync_authority_t a;
    TEST_ASSERT_TRUE(body_sync_authority(body_sync_coop_seam(host.coop), id, &a));
    TEST_ASSERT_EQUAL_UINT8(BODY_SYNC_SEAT_HOST, a.seat);
}

static void test_an_unanswered_claim_gets_the_default(void) {
    start(16, false);
    host.answer_claims = false;
    open_guest(&guest, 101, 1, (net_link_fake_t){0});
    run_until_ready(&guest);
    body_sync_id_t id = body_sync_id_make(2, 1);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, body_sync_coop_claim(guest.coop, id, BODY_SYNC_HOLD_UNTIL_RELEASE));
    run(90);
    body_sync_coop_seat_stats_t stats;
    TEST_ASSERT_TRUE(body_sync_coop_stats(host.coop, 1, &stats));
    TEST_ASSERT_EQUAL_UINT32(1, stats.claims_defaulted);
    uint16_t epoch;
    TEST_ASSERT_TRUE(body_sync_contact_epoch(body_sync_coop_seam(guest.coop), id, &epoch));
}

/* The host's path to its guest as its seam measured it, `ticks` after the join. */
static body_sync_traffic_t path_after(uint64_t seed, net_link_fake_t fake, uint32_t ticks) {
    start(seed, false);
    close_side(&host);
    host.link = net_link_sim_host(sim, 1, 4);
    body_sync_coop_config_t hc = config_for(&host, true);
    hc.fake = fake;
    open_host(&hc);
    open_guest(&guest, 101, 1, fake);
    run_until_ready(&guest);
    for (uint32_t t = 0; t < ticks; t++) {
        /* Keeps the host's bodies moving, so it has states to send every tick. */
        b3Body_SetLinearVelocity(host.bodies[0], (b3Vec3){0.0f, 3.0f, (t / 30u) % 2u ? 1.0f : -1.0f});
        run(1);
    }
    body_sync_stats_t stats;
    body_sync_stats(body_sync_coop_seam(host.coop), &stats);
    body_sync_traffic_t out = stats.traffic[1];
    tearDown();
    setUp();
    return out;
}

static void test_fake_lag_and_loss_show_in_the_seams_stats(void) {
    body_sync_traffic_t clean = path_after(17, (net_link_fake_t){0}, 240);
    body_sync_traffic_t faked = path_after(17, (net_link_fake_t){.lag_ms = 100.0f, .loss = 0.2f}, 240);
    TEST_ASSERT_TRUE(clean.packets_sent > 0 && faked.packets_sent > 0);
    TEST_ASSERT_EQUAL_UINT32(0, clean.packets_lost);
    TEST_ASSERT_TRUE(faked.packets_lost > 0);
    /* 100 ms each way is 12 ticks at 60 Hz on top of the clean path. */
    TEST_ASSERT_TRUE(faked.round_trip_ticks > clean.round_trip_ticks + 6.0f);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_nothing_reaches_a_guest_before_its_baseline);
    RUN_TEST(test_spawn_unbind_and_character_arrive_in_order);
    RUN_TEST(test_a_full_queue_sheds_only_what_may_be_shed);
    RUN_TEST(test_two_windows_of_one_account_keep_their_seats);
    RUN_TEST(test_a_relaunch_with_no_player_key_gets_its_seat_back);
    RUN_TEST(test_seats_follow_the_session_not_the_window_order);
    RUN_TEST(test_a_character_unbound_as_a_seat_joins_never_reaches_it);
    RUN_TEST(test_a_character_whose_owner_left_as_a_seat_joins_never_reaches_it);
    RUN_TEST(test_records_a_full_session_holds_leave_in_order_across_ticks);
    RUN_TEST(test_world_changes_pass_a_queue_the_game_filled);
    RUN_TEST(test_a_nearly_unit_spawn_rotation_lands_a_unit);
    RUN_TEST(test_a_lost_grab_is_claimed_once_more);
    RUN_TEST(test_a_held_grab_crossed_by_a_move_stays_held);
    RUN_TEST(test_a_released_grab_is_not_claimed_again);
    RUN_TEST(test_an_unanswered_claim_gets_the_default);
    RUN_TEST(test_fake_lag_and_loss_show_in_the_seams_stats);
    return UNITY_END();
}
