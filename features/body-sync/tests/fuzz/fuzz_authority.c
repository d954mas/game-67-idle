/* The real seam's ownership by epoch (sync_authority_intake, sync_authority_guest_order), on its
   own without Box3D or a wire. A host and a guest bind the same bodies; honest ticks carry each
   side's stamps to the other, between hostile records the host takes from a guest seat and
   hostile states the guest takes from the host. Whatever arrives, every result is one of the
   seam's and every bound body keeps a seat inside the session and a hold it names. A shadow of
   each body's owner and epoch checks what sync_authority.h promises: a guest's record moves at
   most the body it names, and only to the host; the host's epoch rises on every move and never
   falls; after seat_left(s) s owns nothing. An input with no hostile record or state also
   settles: once every claim is answered and the stamps have crossed, the guest simulates
   exactly the bodies the host says it owns, at the host's epoch.

   Input: one byte of setup (reserved, ignored), then steps of an operation byte, a size byte
   and that many bytes:
     0 host takes a record from a guest seat     1 guest takes a host state
     2 guest claims                              3 guest releases
     4 host answers every polled claim           5 host assigns or sets a holder
     6 an honest tick, `now` first moved on by the payload's first byte
     7 a guest seat leaves or joins the host
   For 0 and 1 the payload is: body, owner, intent, then the epoch as an offset from the side's
   own epoch of the body (one byte, signed), or whole (two more bytes) when bit 7 of the intent
   byte is set; the record comes from seat 1 + (body >> 7). */

#include "fuzz_common.h"
#include "sync_authority.h"
#include "sync_policy.h"

enum { SEATS = 3, GUEST = 1, BODIES = 8, TICK_HZ = 60, STEPS_MAX = 256, SETTLE_ROUNDS = 6 };

static sync_authority_t host, guest;
static char host_error[128], guest_error[128];
static uint32_t now;

static body_sync_id_t id_of(uint8_t which) { return body_sync_id_make(which % BODIES, 1); }

static void expect_result(body_sync_result_t r) { FUZZ_CHECK(r <= BODY_SYNC_FORMAT); }

static void check_bodies(const sync_authority_t *a) {
    for (uint32_t i = 0; i < BODIES; i++) {
        const sync_authority_body_t *b = sync_authority_body_const(a, body_sync_id_make(i, 1));
        if (!b) {
            continue;
        }
        body_sync_authority_t d;
        sync_authority_describe(a, b, &d);
        FUZZ_CHECK(d.seat < SEATS && (uint32_t)d.hold <= BODY_SYNC_HOLD_UNTIL_SETTLED);
    }
}

/* Each bound body's owner and epoch on one side. */
typedef struct owners {
    bool bound[BODIES];
    uint8_t seat[BODIES];
    uint16_t number[BODIES];
} owners_t;

static void owners_of(const sync_authority_t *a, owners_t *o) {
    for (uint32_t i = 0; i < BODIES; i++) {
        const sync_authority_body_t *b = sync_authority_body_const(a, body_sync_id_make(i, 1));
        o->bound[i] = b != NULL;
        o->seat[i] = b ? b->seat : 0;
        o->number[i] = b ? b->number : 0;
    }
}

/* The host's epoch grows on every change it makes: a move raises it, nothing lowers it. */
static void check_host_numbers(const owners_t *before, const owners_t *after) {
    for (uint32_t i = 0; i < BODIES; i++) {
        if (!before->bound[i] || !after->bound[i]) {
            continue;
        }
        int16_t grew = (int16_t)(uint16_t)(after->number[i] - before->number[i]);
        FUZZ_CHECK(grew >= 0);
        FUZZ_CHECK(before->seat[i] == after->seat[i] || grew > 0);
    }
}

/* A record of body `slot` as `from` stamps it, its block `from`'s own. */
static sync_record_t record_of(const sync_authority_t *from, const sync_authority_body_t *b, uint32_t slot) {
    sync_record_t r;
    memset(&r, 0, sizeof(r));
    r.slot = (uint16_t)slot;
    r.generation_low = 1;
    r.rotation[3] = 1.0f;
    sync_authority_stamp(from, b, &r.owner, &r.epoch, &r.intent);
    sync_authority_block(from, b, &r.rare);
    return r;
}

/* A guest's record moves at most the body it names, and only to the host. */
static void host_takes(uint8_t seat, const sync_record_t *r) {
    sync_authority_body_t *b = sync_authority_body(&host, body_sync_id_make(r->slot, 1));
    if (!b || !host.joined[seat]) {
        return;
    }
    owners_t before, after;
    owners_of(&host, &before);
    sync_intake_t intake = sync_authority_intake(&host, b, seat, now, r);
    FUZZ_CHECK((uint32_t)intake <= SYNC_INTAKE_CLAIM);
    owners_of(&host, &after);
    for (uint32_t i = 0; i < BODIES; i++) {
        if (before.bound[i] && after.bound[i] && before.seat[i] != after.seat[i]) {
            FUZZ_CHECK(i == r->slot && after.seat[i] == BODY_SYNC_SEAT_HOST);
        }
    }
}

/* A host state moves nothing on the host. */
static void guest_takes(const sync_record_t *r) {
    sync_authority_body_t *b = sync_authority_body(&guest, body_sync_id_make(r->slot, 1));
    if (!b) {
        return;
    }
    owners_t before, after;
    owners_of(&host, &before);
    sync_state_order_t order = sync_authority_guest_order(&guest, b, r->owner, r->epoch);
    FUZZ_CHECK((uint32_t)order <= SYNC_ORDER_ASSIGNED);
    if (order == SYNC_ORDER_GRANTED || order == SYNC_ORDER_ASSIGNED) {
        sync_authority_adopt(&guest, b, &r->rare, BODY_SYNC_ID_NONE, order == SYNC_ORDER_GRANTED);
    }
    owners_of(&host, &after);
    FUZZ_CHECK(memcmp(&before, &after, sizeof(before)) == 0);
}

/* Every local body of the guest's to the host, then every body of the host's to the guest. */
static void honest_tick(uint32_t skip) {
    now += 1u + skip;
    host.now = now;
    guest.now = now;
    for (uint32_t i = 0; i < BODIES; i++) {
        const sync_authority_body_t *b = sync_authority_body_const(&guest, body_sync_id_make(i, 1));
        if (b && sync_authority_local(&guest, b)) {
            sync_record_t r = record_of(&guest, b, i);
            host_takes(GUEST, &r);
        }
    }
    if (!host.joined[GUEST]) {
        return;
    }
    for (uint32_t i = 0; i < BODIES; i++) {
        const sync_authority_body_t *b = sync_authority_body_const(&host, body_sync_id_make(i, 1));
        if (b) {
            sync_record_t r = record_of(&host, b, i);
            guest_takes(&r);
        }
    }
}

static void answer_all(bool granted) {
    body_sync_claim_event_t c;
    for (int guard = 0; guard < 64 && sync_authority_poll(&host, &c); guard++) {
        const sync_record_t *commit = NULL;
        expect_result(sync_authority_answer(&host, &c, granted, &commit));
    }
}

static void act(uint8_t op, uint8_t a, uint8_t b) {
    body_sync_id_t id = id_of(a);
    switch (op) {
    case 2:
        expect_result(sync_authority_claim(&guest, id, (body_sync_hold_t)(b % 3)));
        break;
    case 3:
        expect_result(sync_authority_release(&guest, id));
        break;
    case 4:
        answer_all((b & 1u) != 0);
        break;
    case 5:
        if (b % 2 == 0) {
            expect_result(sync_authority_assign(&host, id, (uint8_t)(b / 2 % (SEATS + 1)), (body_sync_hold_t)(b / 8 % 3)));
        } else {
            expect_result(sync_authority_set_holder(&host, id, (b & 8u) ? id_of((uint8_t)(a + 1)) : BODY_SYNC_ID_NONE));
        }
        break;
    default: {
        uint8_t seat = (uint8_t)(1 + a % (SEATS - 1));
        if (b & 1u) {
            sync_authority_seat_left(&host, seat);
            for (uint32_t i = 0; i < BODIES; i++) {
                const sync_authority_body_t *body = sync_authority_body_const(&host, body_sync_id_make(i, 1));
                FUZZ_CHECK(!body || body->seat != seat);
            }
        } else {
            sync_authority_seat_joined(&host, seat);
        }
        break;
    }
    }
}

/* A hostile record or state from the payload: body, owner, intent, epoch. */
static void forge(uint8_t op, const uint8_t *bytes, uint32_t n) {
    if (n < 4) {
        return;
    }
    sync_authority_t *to = op == 0 ? &host : &guest;
    uint32_t slot = bytes[0] % BODIES;
    const sync_authority_body_t *b = sync_authority_body_const(to, body_sync_id_make(slot, 1));
    if (!b) {
        return;
    }
    sync_record_t r = record_of(to, b, slot);
    r.owner = (uint8_t)(bytes[1] % SEATS);
    r.intent = (uint8_t)(bytes[2] % SYNC_INTENT_COUNT); /* the codec refuses the fourth */
    r.epoch = (bytes[2] & 0x80u) && n >= 5 ? (uint16_t)(bytes[3] | bytes[4] << 8) : (uint16_t)(b->number + (int8_t)bytes[3]);
    if (op == 0) {
        host_takes((uint8_t)(1 + (bytes[0] >> 7)), &r);
    } else {
        guest_takes(&r);
    }
}

/* With every claim answered and the stamps crossed, the guest simulates what the host says it
   owns, at the host's epoch. */
static void check_settled(void) {
    sync_authority_seat_joined(&host, GUEST);
    for (int round = 0; round < SETTLE_ROUNDS; round++) {
        honest_tick(0);
        answer_all(false);
    }
    honest_tick(0);
    for (uint32_t i = 0; i < BODIES; i++) {
        const sync_authority_body_t *h = sync_authority_body_const(&host, body_sync_id_make(i, 1));
        const sync_authority_body_t *g = sync_authority_body_const(&guest, body_sync_id_make(i, 1));
        if (!h || !g) {
            continue;
        }
        FUZZ_CHECK(sync_authority_local(&guest, g) == (h->seat == GUEST));
        FUZZ_CHECK(g->intent == SYNC_INTENT_NONE && g->number == h->number);
    }
}

static void open_pair(void) {
    now = 100;
    sync_authority_t *sides[] = {&host, &guest};
    for (int s = 0; s < 2; s++) {
        sync_authority_t *a = sides[s];
        sync_authority_init(a, s ? GUEST : BODY_SYNC_SEAT_HOST, SEATS, s ? guest_error : host_error, 128);
        a->rebind_ticks = sync_policy_rebind_ticks(TICK_HZ);
        a->now = now;
        for (uint32_t i = 0; i < BODIES; i++) {
            uint8_t owner = i == BODIES - 1 ? GUEST : i == BODIES - 2 ? 2 : BODY_SYNC_SEAT_HOST;
            FUZZ_CHECK(sync_authority_bind(a, body_sync_id_make(i, 1), owner, 0) == BODY_SYNC_OK);
        }
    }
    sync_authority_seat_joined(&host, GUEST);
    sync_authority_seat_joined(&host, 2);
    sync_authority_seat_joined(&guest, BODY_SYNC_SEAT_HOST);
}

/* Claims granted and refused, a release before the verdict, an assign over a waiting claim, a
   leave and a join, and a record or state forged next to them. */
static const uint8_t SEEDS[][24] = {
    {0, 2, 2, 1, 0, 6, 0, 4, 1, 1, 6, 0, 3, 1, 1, 6, 0},
    {0, 2, 2, 2, 0, 3, 1, 2, 6, 0, 4, 1, 1, 6, 0},
    {0, 2, 2, 3, 0, 6, 0, 4, 1, 0, 6, 0, 2, 2, 3, 0},
    {0, 2, 2, 4, 0, 5, 2, 4, 2, 6, 0, 4, 1, 1, 6, 0},
    {0, 2, 2, 1, 0, 6, 0, 4, 1, 1, 7, 2, 0, 1, 6, 0},
    {0, 0, 4, 7, 1, 2, 1, 6, 0, 4, 1, 1, 6, 0},
    {0, 1, 4, 7, 1, 0, 1, 6, 0},
    {0, 0, 5, 3, 1, 0x82, 0xff, 0x7f, 6, 0},
};
static const uint8_t SEED_SIZES[] = {17, 15, 16, 16, 16, 14, 9, 10};

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    if (fuzz_seed_dir()) {
        for (uint32_t s = 0; s < sizeof(SEED_SIZES); s++) {
            fuzz_seed_write("authority", s, SEEDS[s], SEED_SIZES[s]);
        }
        exit(0);
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 1) {
        return 0;
    }
    open_pair();
    size_t at = 1;
    bool forged = false;
    owners_t host_before, host_after;
    for (uint32_t steps = 0; steps < STEPS_MAX && at + 2 <= size; steps++) {
        uint8_t op = data[at] % 8;
        uint32_t n = data[at + 1];
        at += 2;
        if (n > size - at) {
            n = (uint32_t)(size - at);
        }
        const uint8_t *bytes = data + at;
        at += n;
        owners_of(&host, &host_before);
        if (op <= 1) {
            forge(op, bytes, n);
            forged = true;
        } else if (op == 6) {
            honest_tick(n > 0 ? bytes[0] : 0u);
        } else {
            act(op, n > 0 ? bytes[0] : 0, n > 1 ? bytes[1] : 0);
        }
        owners_of(&host, &host_after);
        check_host_numbers(&host_before, &host_after);
        check_bodies(&host);
        check_bodies(&guest);
    }
    if (!forged) {
        check_settled();
    }
    check_bodies(&host);
    check_bodies(&guest);
    return 0;
}
