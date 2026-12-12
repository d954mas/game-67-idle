#include <stdlib.h>
#include <string.h>

#include "sync_authority.h"
#include "unity.h"

/* Ownership by epoch without Box3D: what a guest does with each host state, what the host does
   with each guest record, the verdicts and forced moves, and which contact reports count. */

void setUp(void) {}
void tearDown(void) {}

enum { SEATS = 4, ME = 1, OTHER = 2, THIRD = 3, GRACE = 6 };
static sync_authority_t *host, *g[SEATS];
static char error[128];
static const body_sync_id_t A = 1u << 16, B = 2u | (1u << 16), C = 3u | (5u << 16), D = 4u | (2u << 16);

static void start(void) {
    if (!host) {
        host = calloc(1, sizeof(*host));
        for (int i = 1; i < SEATS; i++) {
            g[i] = calloc(1, sizeof(*g[i]));
        }
    }
    sync_authority_init(host, BODY_SYNC_SEAT_HOST, SEATS, error, sizeof(error));
    for (uint8_t s = 1; s < SEATS; s++) {
        sync_authority_seat_joined(host, s);
        sync_authority_init(g[s], s, SEATS, error, sizeof(error));
        sync_authority_seat_joined(g[s], BODY_SYNC_SEAT_HOST);
    }
    sync_authority_t *all[SEATS] = {host, g[1], g[2], g[3]};
    for (int i = 0; i < SEATS; i++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_bind(all[i], A, BODY_SYNC_SEAT_HOST, 0));
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_bind(all[i], D, BODY_SYNC_SEAT_HOST, 0)); /* a carrier */
    }
}

static sync_authority_body_t *on(sync_authority_t *a, body_sync_id_t id) { return sync_authority_body(a, id); }

/* A record of the body as `from` would send it: its stamp and its block. */
static sync_record_t said(sync_authority_t *from, body_sync_id_t id) {
    sync_record_t r;
    memset(&r, 0, sizeof(r));
    sync_authority_body_t *b = on(from, id);
    r.slot = (uint16_t)body_sync_id_slot(id);
    r.generation_low = (uint8_t)(body_sync_id_generation(id) & SYNC_GEN_MASK);
    sync_authority_stamp(from, b, &r.owner, &r.epoch, &r.intent);
    sync_authority_block(from, b, &r.rare);
    r.position[0] = (float)from->self;
    r.rotation[3] = 1.0f;
    return r;
}

/* The host takes a guest's record as the shell does: a state's block is noted. */
static sync_intake_t host_takes(uint8_t seat, const sync_record_t *r) {
    sync_authority_body_t *b = &host->bodies[r->slot];
    sync_intake_t in = sync_authority_intake(host, b, seat, 1, r);
    if (in == SYNC_INTAKE_STATE) {
        sync_authority_received(host, b, r->rare.hold, BODY_SYNC_ID_NONE, r->rare.flags);
    }
    return in;
}

static sync_intake_t host_hears(uint8_t seat, body_sync_id_t id) {
    sync_record_t r = said(g[seat], id);
    return host_takes(seat, &r);
}

/* A guest takes a host state as the shell does: a confirmation adopts its block. */
static sync_state_order_t guest_takes(uint8_t seat, const sync_record_t *r) {
    sync_authority_body_t *b = &g[seat]->bodies[r->slot];
    sync_state_order_t order = sync_authority_guest_order(g[seat], b, r->owner, r->epoch);
    if (order == SYNC_ORDER_GRANTED || order == SYNC_ORDER_ASSIGNED) {
        sync_authority_adopt(g[seat], b, &r->rare, BODY_SYNC_ID_NONE, order == SYNC_ORDER_GRANTED);
    } else if (order == SYNC_ORDER_COPY) {
        sync_authority_received(g[seat], b, r->rare.hold, BODY_SYNC_ID_NONE, r->rare.flags);
    }
    return order;
}

static sync_state_order_t guest_hears(uint8_t seat, body_sync_id_t id) {
    sync_record_t r = said(host, id);
    return guest_takes(seat, &r);
}

static bool poll_one(body_sync_claim_event_t *c) { return sync_authority_poll(host, c); }

static void answer(bool granted) {
    body_sync_claim_event_t c;
    TEST_ASSERT_TRUE_MESSAGE(poll_one(&c), "no claim to answer");
    const sync_record_t *final = NULL;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_answer(host, &c, granted, &final));
}

/* g[seat] owns A, both sides agreeing, and every other guest has heard so. */
static void owned_by(uint8_t seat) {
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[seat], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(seat, A));
    answer(true);
    TEST_ASSERT_EQUAL(SYNC_ORDER_GRANTED, guest_hears(seat, A));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_STATE, host_hears(seat, A));
    for (uint8_t s = 1; s < SEATS; s++) {
        if (s != seat) {
            TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, guest_hears(s, A));
        }
    }
}

static void expect_host(uint8_t seat, uint16_t epoch, const char *what) {
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(seat, on(host, A)->seat, what);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(epoch, on(host, A)->number, what);
}

/* ---- the guest's table: (its state, a host state) -> late, copy, local, granted, assigned ---- */

typedef struct guest_row {
    const char *what;
    uint8_t seat;
    uint16_t number;
    uint8_t intent;
    uint16_t stamp;
    uint8_t owner;
    uint16_t epoch;
    sync_state_order_t order;
    bool local;
} guest_row_t;

static const guest_row_t GUEST_ROWS[] = {
    {"a copy: an older state is late", 0, 10, SYNC_INTENT_NONE, 0, 0, 9, SYNC_ORDER_LATE, false},
    {"a copy: the same state plays", 0, 10, SYNC_INTENT_NONE, 0, 0, 10, SYNC_ORDER_COPY, false},
    {"a copy: a newer state plays", 0, 10, SYNC_INTENT_NONE, 0, 0, 11, SYNC_ORDER_COPY, false},
    {"a copy: another owner at the same epoch is late", 0, 10, SYNC_INTENT_NONE, 0, OTHER, 10, SYNC_ORDER_LATE, false},
    {"a copy: a grant to another guest plays", 0, 10, SYNC_INTENT_NONE, 0, OTHER, 11, SYNC_ORDER_COPY, false},
    {"a copy: named at its own epoch is late", 0, 10, SYNC_INTENT_NONE, 0, ME, 10, SYNC_ORDER_LATE, false},
    {"a copy: assigned to it", 0, 10, SYNC_INTENT_NONE, 0, ME, 11, SYNC_ORDER_ASSIGNED, true},
    {"an owner: an older state of its own is late", ME, 10, SYNC_INTENT_NONE, 0, ME, 9, SYNC_ORDER_LATE, true},
    {"an owner: its notice", ME, 10, SYNC_INTENT_NONE, 0, ME, 10, SYNC_ORDER_LOCAL, true},
    {"an owner: a refusal to a third guest renumbers it", ME, 10, SYNC_INTENT_NONE, 0, ME, 11, SYNC_ORDER_LOCAL, true},
    {"an owner: a host state from before its grant is late", ME, 10, SYNC_INTENT_NONE, 0, 0, 10, SYNC_ORDER_LATE, true},
    {"an owner: taken back", ME, 10, SYNC_INTENT_NONE, 0, 0, 11, SYNC_ORDER_COPY, false},
    {"an owner: granted to another guest", ME, 10, SYNC_INTENT_NONE, 0, OTHER, 11, SYNC_ORDER_COPY, false},
    {"a claim: the state it claimed past is late", 0, 10, SYNC_INTENT_CLAIM, 11, 0, 10, SYNC_ORDER_LATE, true},
    {"a claim: another owner before its epoch is late", 0, 10, SYNC_INTENT_CLAIM, 11, OTHER, 10, SYNC_ORDER_LATE, true},
    {"a claim: refused", 0, 10, SYNC_INTENT_CLAIM, 11, 0, 11, SYNC_ORDER_COPY, false},
    {"a claim: lost to another guest", 0, 10, SYNC_INTENT_CLAIM, 11, OTHER, 11, SYNC_ORDER_COPY, false},
    {"a claim: granted", 0, 10, SYNC_INTENT_CLAIM, 11, ME, 11, SYNC_ORDER_GRANTED, true},
    {"a claim: granted, then renumbered", 0, 10, SYNC_INTENT_CLAIM, 11, ME, 12, SYNC_ORDER_GRANTED, true},
    {"a claim: refused, then moved on", 0, 10, SYNC_INTENT_CLAIM, 11, 0, 12, SYNC_ORDER_COPY, false},
    {"a release: its own ownership is late", ME, 10, SYNC_INTENT_RELEASE, 11, ME, 10, SYNC_ORDER_LATE, true},
    {"a release: renumbered by a refusal, it goes again", ME, 10, SYNC_INTENT_RELEASE, 11, ME, 11, SYNC_ORDER_LOCAL, true},
    {"a release: renumbered twice, it goes again", ME, 10, SYNC_INTENT_RELEASE, 11, ME, 12, SYNC_ORDER_LOCAL, true},
    {"a release: a host state from before is late", ME, 10, SYNC_INTENT_RELEASE, 11, 0, 10, SYNC_ORDER_LATE, true},
    {"a release: taken", ME, 10, SYNC_INTENT_RELEASE, 11, 0, 11, SYNC_ORDER_COPY, false},
    {"a release: lost to a third guest's claim", ME, 10, SYNC_INTENT_RELEASE, 11, OTHER, 11, SYNC_ORDER_COPY, false},
    {"a release of a claim: its claim's grant is late", 0, 10, SYNC_INTENT_RELEASE, 12, ME, 11, SYNC_ORDER_LATE, true},
    {"a release of a claim: its claim's refusal is late", 0, 10, SYNC_INTENT_RELEASE, 12, 0, 11, SYNC_ORDER_LATE, true},
    {"a release of a claim: taken", 0, 10, SYNC_INTENT_RELEASE, 12, 0, 12, SYNC_ORDER_COPY, false},
    {"a release of a claim: granted and renumbered, it goes again", 0, 10, SYNC_INTENT_RELEASE, 12, ME, 12, SYNC_ORDER_LOCAL, true},
    {"wrapped: a copy takes the epoch past 65535", 0, 65535, SYNC_INTENT_NONE, 0, 0, 0, SYNC_ORDER_COPY, false},
    {"wrapped: a claim at 0 is granted", 0, 65535, SYNC_INTENT_CLAIM, 0, ME, 0, SYNC_ORDER_GRANTED, true},
};

static void test_the_guest_table(void) {
    for (size_t i = 0; i < sizeof(GUEST_ROWS) / sizeof(GUEST_ROWS[0]); i++) {
        const guest_row_t *row = &GUEST_ROWS[i];
        start();
        sync_authority_body_t *b = on(g[ME], A);
        b->seat = row->seat;
        b->number = row->number;
        b->intent = row->intent;
        b->stamp = row->stamp;
        bool was_local = sync_authority_local(g[ME], b);
        TEST_ASSERT_EQUAL_MESSAGE(row->order, sync_authority_guest_order(g[ME], b, row->owner, row->epoch), row->what);
        TEST_ASSERT_EQUAL_MESSAGE(row->local, sync_authority_local(g[ME], b), row->what);
        if (row->order == SYNC_ORDER_LATE) {
            TEST_ASSERT_EQUAL_UINT16_MESSAGE(row->number, b->number, row->what);
            TEST_ASSERT_EQUAL_MESSAGE(was_local, sync_authority_local(g[ME], b), row->what);
            continue;
        }
        /* Anything taken is the host's newest word: its owner and epoch. */
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(row->owner, b->seat, row->what);
        TEST_ASSERT_EQUAL_UINT16_MESSAGE(row->epoch, b->number, row->what);
        if (row->intent == SYNC_INTENT_RELEASE && row->local) {
            TEST_ASSERT_EQUAL_MESSAGE(SYNC_INTENT_RELEASE, b->intent, row->what);
            TEST_ASSERT_EQUAL_UINT16_MESSAGE((uint16_t)(row->epoch + 1u), b->stamp, row->what);
        } else {
            TEST_ASSERT_EQUAL_MESSAGE(SYNC_INTENT_NONE, b->intent, row->what);
        }
    }
}

/* ---- the host's table: (its state, a guest record) -> what it takes, and where it moves ---- */

typedef struct host_row {
    const char *what;
    uint8_t owner;
    uint16_t granted, number;
    uint8_t seat;
    uint8_t record_owner;
    uint16_t epoch;
    uint8_t intent;
    sync_intake_t intake;
    uint8_t owner_after;
    uint16_t number_after;
} host_row_t;

static const host_row_t HOST_ROWS[] = {
    {"the owner: a state before its grant", ME, 5, 7, ME, ME, 4, SYNC_INTENT_NONE, SYNC_INTAKE_REJECT, ME, 7},
    {"the owner: a state at its grant", ME, 5, 7, ME, ME, 5, SYNC_INTENT_NONE, SYNC_INTAKE_STATE, ME, 7},
    {"the owner: a state at the epoch now", ME, 5, 7, ME, ME, 7, SYNC_INTENT_NONE, SYNC_INTAKE_STATE, ME, 7},
    {"the owner: a state past the host's epoch", ME, 5, 7, ME, ME, 8, SYNC_INTENT_NONE, SYNC_INTAKE_REJECT, ME, 7},
    {"the owner: its claim, granted and not yet heard", ME, 5, 7, ME, ME, 6, SYNC_INTENT_CLAIM, SYNC_INTAKE_POSE, ME, 7},
    {"the owner: a claim past a lost release", ME, 5, 7, ME, ME, 8, SYNC_INTENT_CLAIM, SYNC_INTAKE_CLAIM, ME, 7},
    {"the owner: a release at its grant is an older one", ME, 5, 7, ME, ME, 5, SYNC_INTENT_RELEASE, SYNC_INTAKE_REJECT, ME, 7},
    {"the owner: a release inside its ownership", ME, 5, 7, ME, ME, 6, SYNC_INTENT_RELEASE, SYNC_INTAKE_RELEASED, 0, 8},
    {"the owner: a release past the host's epoch", ME, 5, 7, ME, ME, 8, SYNC_INTENT_RELEASE, SYNC_INTAKE_RELEASED, 0, 8},
    {"the owner: a release further past", ME, 5, 7, ME, ME, 9, SYNC_INTENT_RELEASE, SYNC_INTAKE_RELEASED, 0, 9},
    {"the owner: a cancel of its unheard grant", ME, 7, 7, ME, ME, 8, SYNC_INTENT_CANCEL, SYNC_INTAKE_RELEASED, 0, 8},
    {"the owner: a cancel at its grant is an older one", ME, 7, 7, ME, ME, 7, SYNC_INTENT_CANCEL, SYNC_INTAKE_REJECT, ME, 7},
    {"another guest: a state", ME, 5, 7, OTHER, OTHER, 7, SYNC_INTENT_NONE, SYNC_INTAKE_REJECT, ME, 7},
    {"another guest: a claim at the epoch now", ME, 5, 7, OTHER, OTHER, 7, SYNC_INTENT_CLAIM, SYNC_INTAKE_REJECT, ME, 7},
    {"another guest: a claim past it", ME, 5, 7, OTHER, OTHER, 8, SYNC_INTENT_CLAIM, SYNC_INTAKE_CLAIM, ME, 7},
    {"another guest: a cancel of a claim past it", ME, 5, 7, OTHER, OTHER, 8, SYNC_INTENT_CANCEL, SYNC_INTAKE_CLAIM, ME, 7},
    {"another guest: a cancel of an older claim", ME, 5, 7, OTHER, OTHER, 7, SYNC_INTENT_CANCEL, SYNC_INTAKE_REJECT, ME, 7},
    {"another guest: a release of what it never owned", ME, 5, 7, OTHER, OTHER, 8, SYNC_INTENT_RELEASE, SYNC_INTAKE_REJECT, ME, 7},
    {"a record naming another seat than its sender", ME, 5, 7, OTHER, ME, 7, SYNC_INTENT_NONE, SYNC_INTAKE_REJECT, ME, 7},
    {"the host's own: a guest's state", 0, 7, 7, ME, ME, 7, SYNC_INTENT_NONE, SYNC_INTAKE_REJECT, 0, 7},
    {"the host's own: a claim at its epoch", 0, 7, 7, ME, ME, 7, SYNC_INTENT_CLAIM, SYNC_INTAKE_REJECT, 0, 7},
    {"the host's own: a claim past it", 0, 7, 7, ME, ME, 8, SYNC_INTENT_CLAIM, SYNC_INTAKE_CLAIM, 0, 7},
    {"the host's own: a claim and cancel past it", 0, 7, 7, ME, ME, 9, SYNC_INTENT_CANCEL, SYNC_INTAKE_CLAIM, 0, 7},
    {"wrapped: the owner's state across 0", ME, 65534, 1, ME, ME, 0, SYNC_INTENT_NONE, SYNC_INTAKE_STATE, ME, 1},
};

static void test_the_host_table(void) {
    for (size_t i = 0; i < sizeof(HOST_ROWS) / sizeof(HOST_ROWS[0]); i++) {
        const host_row_t *row = &HOST_ROWS[i];
        start();
        sync_authority_body_t *b = on(host, A);
        b->seat = row->owner;
        b->granted = row->granted;
        b->number = row->number;
        sync_record_t r = said(host, A);
        r.owner = row->record_owner;
        r.epoch = row->epoch;
        r.intent = row->intent;
        TEST_ASSERT_EQUAL_MESSAGE(row->intake, host_takes(row->seat, &r), row->what);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(row->owner_after, b->seat, row->what);
        TEST_ASSERT_EQUAL_UINT16_MESSAGE(row->number_after, b->number, row->what);
        body_sync_claim_event_t c;
        TEST_ASSERT_EQUAL_MESSAGE(row->intake == SYNC_INTAKE_CLAIM, poll_one(&c), row->what);
        if (row->intake == SYNC_INTAKE_CLAIM) {
            TEST_ASSERT_EQUAL_UINT16_MESSAGE(row->epoch, c.epoch, row->what);
            TEST_ASSERT_EQUAL_MESSAGE(row->intent == SYNC_INTENT_CANCEL, c.release, row->what);
        }
    }
}

/* ---- verdicts and moves, both sides ---- */

/* Every verdict moves the epoch to the claim's: granted to the claimant, refused to the owner. */
static void test_a_grant_and_a_refusal_move_the_epoch(void) {
    start();
    owned_by(ME);
    expect_host(ME, 1, "a grant moves to the claimant at the claim's epoch");
    TEST_ASSERT_TRUE(sync_authority_local(g[ME], on(g[ME], A)));
    TEST_ASSERT_FALSE_MESSAGE(on(host, A)->notice, "the owner heard on her epoch is still owed the notice");
    start();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
    answer(false);
    expect_host(0, 1, "a refusal keeps the owner under the claim's epoch");
    TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, guest_hears(ME, A));
    TEST_ASSERT_FALSE(sync_authority_local(g[ME], on(g[ME], A)));
}

/* A refusal of a third guest renumbers the carrier's ownership: her states before she hears of it
   still count, the body never freezes, and once she hears it she stamps the new epoch. */
static void test_a_refusal_to_a_third_guest_keeps_the_carrier(void) {
    start();
    owned_by(ME);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[OTHER], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(OTHER, A));
    answer(false);
    expect_host(ME, 2, "the refusal left the carrier");
    TEST_ASSERT_TRUE(on(host, A)->notice);
    for (int k = 0; k < 3; k++) {
        TEST_ASSERT_EQUAL_MESSAGE(SYNC_INTAKE_STATE, host_hears(ME, A), "the carrier's records were refused after a third guest's refusal");
    }
    TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, guest_hears(OTHER, A));
    TEST_ASSERT_EQUAL(SYNC_ORDER_LOCAL, guest_hears(ME, A));
    TEST_ASSERT_EQUAL_UINT16(2, on(g[ME], A)->number);
    TEST_ASSERT_EQUAL(SYNC_INTAKE_STATE, host_hears(ME, A));
    TEST_ASSERT_FALSE_MESSAGE(on(host, A)->notice, "the notice outlived the carrier's new epoch");
    uint16_t epoch = 0;
    TEST_ASSERT_TRUE(sync_authority_contact_epoch(g[ME], on(g[ME], A), &epoch));
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, sync_authority_check_contact(host, ME, A, epoch, GRACE));
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, sync_authority_check_contact(host, ME, A, 1, GRACE));
}

/* A grant to a third guest ends the carrier's ownership at once: her later states are refused,
   and she yields to the new owner. */
static void test_a_grant_to_a_third_guest_ends_the_carrier(void) {
    start();
    owned_by(ME);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[OTHER], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(OTHER, A));
    answer(true);
    expect_host(OTHER, 2, "granted to the third guest");
    TEST_ASSERT_EQUAL(SYNC_INTAKE_REJECT, host_hears(ME, A));
    TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, guest_hears(ME, A));
    TEST_ASSERT_EQUAL(SYNC_ORDER_GRANTED, guest_hears(OTHER, A));
    TEST_ASSERT_FALSE(sync_authority_local(g[ME], on(g[ME], A)));
}

/* A release ends at the host on the release's epoch; a guest sends it until it hears so. */
static void test_a_release_reaches_the_host(void) {
    start();
    owned_by(ME);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_release(g[ME], A));
    TEST_ASSERT_TRUE(sync_authority_urgent(g[ME], on(g[ME], A)));
    TEST_ASSERT_EQUAL(SYNC_ORDER_LATE, guest_hears(ME, A)); /* a notice from before */
    TEST_ASSERT_EQUAL(SYNC_INTAKE_RELEASED, host_hears(ME, A));
    expect_host(0, 2, "a release");
    TEST_ASSERT_TRUE(sync_authority_local(host, on(host, A)));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_REJECT, host_hears(ME, A)); /* the release again: already taken */
    TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, guest_hears(ME, A));
    TEST_ASSERT_FALSE(sync_authority_local(g[ME], on(g[ME], A)));
    TEST_ASSERT_FALSE(sync_authority_urgent(g[ME], on(g[ME], A)));
}

/* A claim and a release before the verdict: whichever of them the host hears, the body ends at
   (HOST, e + 2), from the claimant's final state when only the release came. */
static void test_a_claim_and_a_release_before_the_verdict(void) {
    for (int heard_claim = 0; heard_claim < 2; heard_claim++) {
        start();
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
        sync_record_t claim = said(g[ME], A);
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_release(g[ME], A));
        sync_record_t release = said(g[ME], A);
        TEST_ASSERT_EQUAL_UINT16(1, claim.epoch);
        TEST_ASSERT_EQUAL_UINT16(2, release.epoch);
        TEST_ASSERT_EQUAL(SYNC_INTENT_CANCEL, release.intent);
        if (heard_claim) {
            TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_takes(ME, &claim));
            answer(true);
            TEST_ASSERT_EQUAL(SYNC_ORDER_LATE, guest_hears(ME, A)); /* the grant: her release goes on */
            TEST_ASSERT_EQUAL(SYNC_INTAKE_RELEASED, host_takes(ME, &release));
        } else {
            TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_takes(ME, &release));
            TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_takes(ME, &release)); /* repeated: one claim */
            body_sync_claim_event_t c, again;
            TEST_ASSERT_TRUE(poll_one(&c));
            TEST_ASSERT_FALSE(poll_one(&again));
            TEST_ASSERT_TRUE(c.release);
            const sync_record_t *final = NULL;
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_answer(host, &c, true, &final));
            TEST_ASSERT_NOT_NULL_MESSAGE(final, "a granted release carries no final state");
            TEST_ASSERT_TRUE_MESSAGE(final->position[0] == (float)ME, "the final state is not the claimant's");
        }
        expect_host(0, 2, "a claim and a release");
        TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, guest_hears(ME, A));
        TEST_ASSERT_FALSE(sync_authority_local(g[ME], on(g[ME], A)));
    }
}

/* Claimed again while its release waits: the claim takes the epoch past the release. */
static void test_a_claim_after_a_release_claims_past_it(void) {
    start();
    owned_by(ME);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_release(g[ME], A));
    sync_record_t release = said(g[ME], A);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    sync_record_t claim = said(g[ME], A);
    TEST_ASSERT_TRUE(claim.epoch == (uint16_t)(release.epoch + 1u) && claim.intent == SYNC_INTENT_CLAIM);
    /* The release was lost: the claim of its owner past it is a claim. */
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_takes(ME, &claim));
    answer(true);
    expect_host(ME, claim.epoch, "the re-claim");
    TEST_ASSERT_EQUAL(SYNC_ORDER_GRANTED, guest_hears(ME, A));
    /* Or it came first: the body went to the host and the claim takes it back. */
    start();
    owned_by(ME);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_release(g[ME], A));
    release = said(g[ME], A);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    claim = said(g[ME], A);
    TEST_ASSERT_EQUAL(SYNC_INTAKE_RELEASED, host_takes(ME, &release));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_takes(ME, &claim));
    answer(true);
    expect_host(ME, claim.epoch, "the re-claim after the release");
    TEST_ASSERT_EQUAL(SYNC_ORDER_GRANTED, guest_hears(ME, A));
}

/* A forced move: to a guest she takes it whole; to the owner's own seat only the epoch moves;
   to the host the owner's states stop counting. */
static void test_assign_moves_the_epoch(void) {
    start();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_assign(host, A, ME, BODY_SYNC_HOLD_UNTIL_RELEASE));
    expect_host(ME, 1, "assign to a guest");
    TEST_ASSERT_TRUE(sync_authority_urgent(host, on(host, A)));
    TEST_ASSERT_EQUAL(SYNC_ORDER_ASSIGNED, guest_hears(ME, A));
    TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, guest_hears(OTHER, A));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_STATE, host_hears(ME, A));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_assign(host, A, ME, BODY_SYNC_HOLD_UNTIL_SETTLED));
    expect_host(ME, 2, "assign to the owner's seat");
    TEST_ASSERT_EQUAL(SYNC_INTAKE_STATE, host_hears(ME, A));
    TEST_ASSERT_EQUAL(SYNC_ORDER_LOCAL, guest_hears(ME, A));
    TEST_ASSERT_EQUAL_UINT16(2, on(g[ME], A)->number);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_assign(host, A, BODY_SYNC_SEAT_HOST, BODY_SYNC_HOLD_UNTIL_RELEASE));
    expect_host(0, 3, "assign to the host");
    TEST_ASSERT_TRUE(sync_authority_local(host, on(host, A)));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_REJECT, host_hears(ME, A));
    TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, guest_hears(ME, A));
    TEST_ASSERT_FALSE(sync_authority_local(g[ME], on(g[ME], A)));
}

/* A move that reaches a pending claim's epoch first answers it: the late verdict is UNKNOWN. */
static void test_an_overtaken_claim_is_unknown(void) {
    start();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
    body_sync_claim_event_t c;
    TEST_ASSERT_TRUE(poll_one(&c));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_assign(host, A, OTHER, BODY_SYNC_HOLD_UNTIL_RELEASE));
    const sync_record_t *final = NULL;
    TEST_ASSERT_EQUAL(BODY_SYNC_UNKNOWN, sync_authority_answer(host, &c, true, &final));
    expect_host(OTHER, 1, "the assign stands");
    TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, guest_hears(ME, A)); /* the claimant yields to it */
    /* Repeated in every record, a claim is polled once and answered once. */
    start();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
    TEST_ASSERT_TRUE(poll_one(&c));
    body_sync_claim_event_t again;
    TEST_ASSERT_FALSE(poll_one(&again));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_answer(host, &c, true, &final));
    TEST_ASSERT_EQUAL(BODY_SYNC_UNKNOWN, sync_authority_answer(host, &c, false, &final));
    expect_host(ME, 1, "answered once");
}

/* A seat that leaves hands its bodies to the host still naming their carrier; its claims go. */
static void test_a_seat_leaving(void) {
    start();
    owned_by(ME);
    sync_authority_received(host, on(host, A), BODY_SYNC_HOLD_UNTIL_RELEASE, D, 4);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[OTHER], D, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(OTHER, D));
    sync_authority_seat_left(host, ME);
    sync_authority_seat_left(host, OTHER);
    expect_host(0, 2, "a seat's leave");
    TEST_ASSERT_TRUE(sync_authority_local(host, on(host, A)));
    TEST_ASSERT_EQUAL_UINT32(D, on(host, A)->holder);
    TEST_ASSERT_EQUAL_UINT8(4, on(host, A)->flags);
    body_sync_claim_event_t c;
    TEST_ASSERT_FALSE_MESSAGE(poll_one(&c), "a claim of a seat that left");
    /* Joined again, the old session's records count for nothing. */
    sync_authority_seat_joined(host, ME);
    TEST_ASSERT_EQUAL(SYNC_INTAKE_REJECT, host_hears(ME, A));
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, sync_authority_check_contact(host, ME, A, 1, GRACE));
}

/* ---- contact reports ---- */

static void test_contact_reports_by_epoch_and_grace(void) {
    start();
    owned_by(ME);
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, sync_authority_check_contact(host, ME, A, 1, GRACE));
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_CONTACT_STALE, sync_authority_check_contact(host, ME, A, 0, GRACE), "an epoch it never held");
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_CONTACT_STALE, sync_authority_check_contact(host, ME, A, 2, GRACE), "an epoch past the host's");
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_CONTACT_STALE, sync_authority_check_contact(host, OTHER, A, 1, GRACE), "another seat");
    /* Taken back: within the grace it counts, past it not. */
    host->now = 100;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(host, A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    host->now = 100 + GRACE;
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, sync_authority_check_contact(host, ME, A, 1, GRACE));
    host->now = 101 + GRACE;
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, sync_authority_check_contact(host, ME, A, 1, GRACE));
    /* However it ended: a release, a grant to another, an assign; a leave ends it at once. */
    for (int how = 0; how < 4; how++) {
        start();
        owned_by(ME);
        host->now = 50;
        if (how == 0) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_release(g[ME], A));
            TEST_ASSERT_EQUAL(SYNC_INTAKE_RELEASED, host_hears(ME, A));
        } else if (how == 1) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[OTHER], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
            TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(OTHER, A));
            answer(true);
        } else if (how == 2) {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_assign(host, A, THIRD, BODY_SYNC_HOLD_UNTIL_RELEASE));
        } else {
            sync_authority_seat_left(host, ME);
        }
        TEST_ASSERT_EQUAL(how == 3 ? BODY_SYNC_CONTACT_STALE : BODY_SYNC_CONTACT_OK, sync_authority_check_contact(host, ME, A, 1, GRACE));
        host->now = 51 + GRACE;
        TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, sync_authority_check_contact(host, ME, A, 1, GRACE));
    }
    /* A repeated join keeps the ended ownership; a join after a leave forgets it. */
    start();
    owned_by(ME);
    host->now = 10;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(host, A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    sync_authority_seat_joined(host, ME);
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, sync_authority_check_contact(host, ME, A, 1, GRACE));
    sync_authority_seat_left(host, ME);
    sync_authority_seat_joined(host, ME);
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, sync_authority_check_contact(host, ME, A, 1, GRACE));
}

/* A report waits for its claim: none while the claim is unconfirmed, then one under the granted
   epoch that the host takes, however many claim packets were lost on the way. */
static void test_a_report_after_a_lost_claim_is_judged_ok(void) {
    start();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_SETTLED));
    uint16_t epoch = 0;
    for (int lost = 0; lost < 5; lost++) {
        (void)said(g[ME], A);
        TEST_ASSERT_FALSE_MESSAGE(sync_authority_contact_epoch(g[ME], on(g[ME], A), &epoch), "a report under an unconfirmed claim");
    }
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
    answer(true);
    TEST_ASSERT_FALSE(sync_authority_contact_epoch(g[ME], on(g[ME], A), &epoch));
    TEST_ASSERT_EQUAL(SYNC_ORDER_GRANTED, guest_hears(ME, A));
    TEST_ASSERT_TRUE(sync_authority_contact_epoch(g[ME], on(g[ME], A), &epoch));
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, sync_authority_check_contact(host, ME, A, epoch, GRACE));
    /* Refused, nothing was ever reportable. */
    start();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_SETTLED));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
    answer(false);
    TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, guest_hears(ME, A));
    TEST_ASSERT_FALSE(sync_authority_contact_epoch(g[ME], on(g[ME], A), &epoch));
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, sync_authority_check_contact(host, ME, A, 1, GRACE));
}

static void test_contact_arguments_from_bytes_are_stale(void) {
    start();
    owned_by(ME);
    const body_sync_id_t ids[] = {0, A + 1u, body_sync_id_make(BODY_SYNC_BODIES_MAX - 1, 1), 0xFFFFFFFFu, body_sync_id_make(1, 2), B};
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, sync_authority_check_contact(host, ME, ids[i], 1, GRACE));
    }
    const uint8_t seats[] = {BODY_SYNC_SEAT_HOST, SEATS, 255};
    for (size_t i = 0; i < sizeof(seats); i++) {
        TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_STALE, sync_authority_check_contact(host, seats[i], A, 1, GRACE));
    }
    TEST_ASSERT_EQUAL_MESSAGE(BODY_SYNC_CONTACT_STALE, sync_authority_check_contact(g[ME], ME, A, 1, GRACE), "a guest judged a report");
}

/* ---- what a confirmation carries ---- */

/* A forced move hands over the host's flags and locks whole; a grant keeps what the claimant
   changed itself since its claim, bit by bit, and takes the rest from the notice. */
static void test_a_confirmation_keeps_the_claimants_own(void) {
    start();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_set_flags(host, A, 5));
    sync_authority_note_motion(host, on(host, A), true, 0x08);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_assign(host, A, ME, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(SYNC_ORDER_ASSIGNED, guest_hears(ME, A));
    sync_authority_body_t *gb = on(g[ME], A);
    TEST_ASSERT_EQUAL_UINT8(5, gb->flags);
    TEST_ASSERT_TRUE(gb->resume && gb->take_motion && gb->take_locks == 0x08);
    TEST_ASSERT_FALSE_MESSAGE(sync_authority_resume_kinematic(gb), "a forced move handed over the host's type");

    start();
    gb = on(g[ME], A);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    sync_authority_applied(gb, false, 0);
    sync_authority_note_motion(g[ME], gb, true, 0);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_set_flags(g[ME], A, 3));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_set_flags(host, A, 12));
    sync_authority_note_motion(host, on(host, A), false, 0x3F);
    answer(true);
    /* Her claim records after the grant: the host plays her pose, never her block. */
    TEST_ASSERT_EQUAL(SYNC_INTAKE_POSE, host_hears(ME, A));
    TEST_ASSERT_EQUAL_UINT8(12, sync_authority_flags(host, A));
    gb->take_motion = false;
    TEST_ASSERT_EQUAL(SYNC_ORDER_GRANTED, guest_hears(ME, A));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(15, gb->flags, "flags not kept bit by bit: its own 3, the host's 12");
    TEST_ASSERT_TRUE(gb->take_motion && gb->resume);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0x3F, gb->take_locks, "the claimant kept locks it never changed");
    TEST_ASSERT_FALSE_MESSAGE(sync_authority_resume_kinematic(gb), "kinematic with no holder at the grant");
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_set_holder(g[ME], A, D));
    TEST_ASSERT_TRUE_MESSAGE(sync_authority_resume_kinematic(gb), "the claimant's carry was not kept kinematic");
}

/* A confirmed owner's release carries her block, heard on her epoch before or not: a quick grab,
   edit and release keeps the edit. A claimant that lets go before she heard her grant cancels:
   the host keeps its own block and locks. */
static void test_a_release_commits_a_confirmed_owners_block(void) {
    for (int heard = 0; heard < 2; heard++) {
        start();
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_set_flags(host, A, 1));
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
        TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
        answer(true);
        TEST_ASSERT_EQUAL(SYNC_ORDER_GRANTED, guest_hears(ME, A));
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_set_flags(g[ME], A, 6));
        if (heard) {
            TEST_ASSERT_EQUAL(SYNC_INTAKE_STATE, host_hears(ME, A));
        }
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_release(g[ME], A));
        TEST_ASSERT_EQUAL(SYNC_INTENT_RELEASE, said(g[ME], A).intent);
        TEST_ASSERT_EQUAL(SYNC_INTAKE_RELEASED, host_hears(ME, A));
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(6, sync_authority_flags(host, A), "a confirmed owner's edit was lost");
    }
    start();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_set_flags(host, A, 1));
    sync_authority_note_motion(host, on(host, A), false, 0x5);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
    answer(true);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_set_flags(g[ME], A, 6));
    sync_authority_note_motion(g[ME], on(g[ME], A), false, 0x3);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_release(g[ME], A));
    TEST_ASSERT_EQUAL(SYNC_INTENT_CANCEL, said(g[ME], A).intent);
    TEST_ASSERT_EQUAL(SYNC_INTAKE_RELEASED, host_hears(ME, A));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(1, sync_authority_flags(host, A), "a claimant's block counted");
    TEST_ASSERT_TRUE(on(host, A)->take_motion);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0x5, on(host, A)->take_locks, "a claimant's locks counted");
}

/* A claim that crosses another move (her release reached the host first) reads as refused: a
   claimant still holding the grab claims once more and is granted. */
static void test_a_claim_again_after_a_crossed_move_is_granted(void) {
    start();
    owned_by(ME);
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_release(g[ME], A));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[OTHER], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_RELEASED, host_hears(ME, A));
    TEST_ASSERT_EQUAL_MESSAGE(SYNC_INTAKE_REJECT, host_hears(OTHER, A), "a claim at the release's epoch was taken");
    TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, guest_hears(OTHER, A));
    TEST_ASSERT_FALSE(sync_authority_local(g[OTHER], on(g[OTHER], A)));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[OTHER], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(OTHER, A));
    answer(true);
    expect_host(OTHER, 3, "the claim again");
    TEST_ASSERT_EQUAL(SYNC_ORDER_GRANTED, guest_hears(OTHER, A));
}

/* A flight on a claim not yet confirmed does not end, so its contact report has an epoch to wait
   for: confirmed, the report names it, and the flight ends with a release. */
static void test_a_flight_ends_only_once_its_claim_is_confirmed(void) {
    start();
    uint16_t epoch = 0;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_SETTLED));
    TEST_ASSERT_FALSE(sync_authority_contact_epoch(g[ME], on(g[ME], A), &epoch));
    TEST_ASSERT_FALSE_MESSAGE(sync_authority_settle(g[ME], A, false, true, 0), "an unconfirmed flight ended at its hit");
    TEST_ASSERT_EQUAL(SYNC_INTENT_CLAIM, said(g[ME], A).intent);
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
    answer(true);
    TEST_ASSERT_EQUAL(SYNC_ORDER_GRANTED, guest_hears(ME, A));
    TEST_ASSERT_TRUE(sync_authority_contact_epoch(g[ME], on(g[ME], A), &epoch));
    TEST_ASSERT_EQUAL_UINT16(1, epoch);
    TEST_ASSERT_TRUE(sync_authority_settle(g[ME], A, false, true, 0));
    TEST_ASSERT_EQUAL(SYNC_INTENT_RELEASE, said(g[ME], A).intent);
    TEST_ASSERT_TRUE_MESSAGE(sync_authority_contact_epoch(g[ME], on(g[ME], A), &epoch) && epoch == 1, "the release hid the flight's epoch");
    TEST_ASSERT_EQUAL(SYNC_INTAKE_RELEASED, host_hears(ME, A));
    TEST_ASSERT_EQUAL(BODY_SYNC_CONTACT_OK, sync_authority_check_contact(host, ME, A, 1, 60));
}

/* A claim again while a release waits names no epoch until the new claim is confirmed, and starts
   with nothing of its own: what it set before the release went with the release. */
static void test_a_claim_during_a_release_names_no_epoch(void) {
    start();
    owned_by(ME);
    uint16_t epoch = 0;
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_set_flags(g[ME], A, 6));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_release(g[ME], A));
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_SETTLED));
    TEST_ASSERT_FALSE_MESSAGE(sync_authority_contact_epoch(g[ME], on(g[ME], A), &epoch), "a claim named the ended ownership's epoch");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, on(g[ME], A)->flags_mine, "a claim again kept what went with the release");
    TEST_ASSERT_EQUAL(SYNC_INTENT_CLAIM, said(g[ME], A).intent);
}

/* ---- holders, routes, settling ---- */

static void test_routes(void) {
    start();
    sync_authority_seat_left(host, THIRD);
    const uint32_t slot = body_sync_id_slot(A);
    TEST_ASSERT_EQUAL_UINT8(0x6, sync_authority_route(host, slot)); /* the host's own: every joined guest */
    TEST_ASSERT_EQUAL_UINT8(0x0, sync_authority_route(host, 9));    /* unbound */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_assign(host, A, ME, BODY_SYNC_HOLD_UNTIL_RELEASE));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0x6, sync_authority_route(host, slot), "the owner is owed her notice");
    TEST_ASSERT_EQUAL(SYNC_ORDER_ASSIGNED, guest_hears(ME, A));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_STATE, host_hears(ME, A));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0x4, sync_authority_route(host, slot), "the owner heard is still sent her own body");
    TEST_ASSERT_EQUAL_UINT8(1u << BODY_SYNC_SEAT_HOST, sync_authority_route(g[ME], slot));
    TEST_ASSERT_EQUAL_UINT8(0x0, sync_authority_route(g[OTHER], slot));
    TEST_ASSERT_FALSE(sync_authority_sends_sim(host));
    TEST_ASSERT_TRUE(sync_authority_sends_sim(g[ME]));
    sync_authority_seat_left(g[ME], BODY_SYNC_SEAT_HOST);
    TEST_ASSERT_EQUAL_UINT8(0x0, sync_authority_route(g[ME], slot)); /* no host to send to */
}

static void test_a_settled_hold_ends_where_it_should(void) {
    start();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(host, A, BODY_SYNC_HOLD_UNTIL_SETTLED));
    TEST_ASSERT_FALSE(sync_authority_settle(host, A, false, false, 0));
    TEST_ASSERT_TRUE(sync_authority_settle(host, A, true, false, 0));
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(BODY_SYNC_HOLD_UNTIL_RELEASE, on(host, A)->hold, "the host did not end its settled hold");
    TEST_ASSERT_FALSE(sync_authority_settle(host, A, true, true, 0)); /* no settled hold any more */
    TEST_ASSERT_FALSE(sync_authority_settle(g[ME], A, true, true, 0)); /* not local */
    /* A guest's settled hold ends with a release to the host, once her claim is confirmed. */
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], D, BODY_SYNC_HOLD_UNTIL_SETTLED));
    TEST_ASSERT_FALSE(sync_authority_settle(g[ME], D, false, true, 0));
    TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, D));
    answer(true);
    TEST_ASSERT_EQUAL(SYNC_ORDER_GRANTED, guest_hears(ME, D));
    TEST_ASSERT_TRUE(sync_authority_settle(g[ME], D, false, true, 0));
    sync_record_t r = said(g[ME], D);
    TEST_ASSERT_EQUAL(SYNC_INTENT_RELEASE, r.intent);
}

static void test_a_holder_is_named_by_its_low_generation_bits(void) {
    start();
    TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_bind(host, C, BODY_SYNC_SEAT_HOST, 0));
    TEST_ASSERT_EQUAL_UINT32(C, sync_authority_holder_id(host, 3, 5, 4));
    TEST_ASSERT_EQUAL_UINT32(C, sync_authority_holder_id(host, 3, 5 + 16, 4)); /* only the low bits travel */
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, sync_authority_holder_id(host, 3, 6, 4));
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, sync_authority_holder_id(host, 7, 1, 4));
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, sync_authority_holder_id(host, BODY_SYNC_BODIES_MAX, 1, 4));
    TEST_ASSERT_EQUAL_UINT32(BODY_SYNC_ID_NONE, sync_authority_holder_id(host, body_sync_id_slot(B), 1, 4));
}

/* A claim taken while the copy names a carrier, and that carrier naming the body back: however the
   claim ends, no two bodies name each other and the refused carrier is counted. */
static void test_an_ended_claim_leaves_no_holder_loop(void) {
    for (int how = 0; how < 2; how++) {
        start();
        sync_authority_body_t *ga = on(g[ME], A), *gd = on(g[ME], D);
        TEST_ASSERT_TRUE(sync_authority_received(g[ME], ga, BODY_SYNC_HOLD_UNTIL_RELEASE, D, 0));
        TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_claim(g[ME], A, BODY_SYNC_HOLD_UNTIL_RELEASE));
        TEST_ASSERT_TRUE(sync_authority_received(g[ME], gd, BODY_SYNC_HOLD_UNTIL_RELEASE, A, 0));
        if (how == 0) {
            TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
            answer(false);
        } else {
            TEST_ASSERT_EQUAL(BODY_SYNC_OK, sync_authority_release(g[ME], A));
            TEST_ASSERT_EQUAL(SYNC_INTAKE_CLAIM, host_hears(ME, A));
            answer(true);
        }
        sync_record_t r = said(host, A);
        TEST_ASSERT_EQUAL(SYNC_ORDER_COPY, sync_authority_guest_order(g[ME], ga, r.owner, r.epoch));
        body_sync_authority_t of_a, of_d;
        sync_authority_describe(g[ME], ga, &of_a);
        sync_authority_describe(g[ME], gd, &of_d);
        TEST_ASSERT_FALSE_MESSAGE(of_a.holder == D && of_d.holder == A, "two bodies name each other as holder");
        TEST_ASSERT_TRUE_MESSAGE(g[ME]->holders_refused >= 1, "the refused carrier was not counted");
        sync_authority_received(g[ME], ga, BODY_SYNC_HOLD_UNTIL_RELEASE, D, 0);
        sync_authority_describe(g[ME], ga, &of_a);
        sync_authority_describe(g[ME], gd, &of_d);
        TEST_ASSERT_FALSE_MESSAGE(of_a.holder == D && of_d.holder == A, "a later state closed the loop");
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_the_guest_table);
    RUN_TEST(test_the_host_table);
    RUN_TEST(test_a_grant_and_a_refusal_move_the_epoch);
    RUN_TEST(test_a_refusal_to_a_third_guest_keeps_the_carrier);
    RUN_TEST(test_a_grant_to_a_third_guest_ends_the_carrier);
    RUN_TEST(test_a_release_reaches_the_host);
    RUN_TEST(test_a_claim_and_a_release_before_the_verdict);
    RUN_TEST(test_a_claim_after_a_release_claims_past_it);
    RUN_TEST(test_assign_moves_the_epoch);
    RUN_TEST(test_an_overtaken_claim_is_unknown);
    RUN_TEST(test_a_seat_leaving);
    RUN_TEST(test_contact_reports_by_epoch_and_grace);
    RUN_TEST(test_a_report_after_a_lost_claim_is_judged_ok);
    RUN_TEST(test_contact_arguments_from_bytes_are_stale);
    RUN_TEST(test_a_confirmation_keeps_the_claimants_own);
    RUN_TEST(test_a_release_commits_a_confirmed_owners_block);
    RUN_TEST(test_a_flight_ends_only_once_its_claim_is_confirmed);
    RUN_TEST(test_a_claim_again_after_a_crossed_move_is_granted);
    RUN_TEST(test_a_claim_during_a_release_names_no_epoch);
    RUN_TEST(test_routes);
    RUN_TEST(test_a_settled_hold_ends_where_it_should);
    RUN_TEST(test_a_holder_is_named_by_its_low_generation_bits);
    RUN_TEST(test_an_ended_claim_leaves_no_holder_loop);
    return UNITY_END();
}
