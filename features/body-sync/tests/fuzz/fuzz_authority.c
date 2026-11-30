/* The real seam's authority records (sync_authority_receive): claims, takes and releases a guest
   sends, the host's grants, refusals and moves, on their own without Box3D. A host and a guest
   bind the same bodies and trade honest records between the hostile ones, so the bytes meet
   pending claims, owed answers and ended ownerships. Whatever arrives, every result is one of
   the seam's and every bound body keeps a seat inside the session and a hold it names. A shadow
   of each body's owner and number checks what sync_authority.h promises: a record from seat s
   moves at most the body it names, on the host only to s or the host; the host's number rises
   on every move and never falls; after seat_left(s) s owns nothing; after expire_claims no
   guest claim waits past SYNC_POLICY_CLAIM_ANSWER_MAX_S (but behind a full queue).

   Input: one byte of setup (bit 0: authority follows interaction), then steps of an operation
   byte, a size byte and that many bytes:
     0 host receives a record from a guest seat   1 guest receives a record from the host
     2 guest claims                               3 guest releases or takes
     4 host answers every polled claim            5 host assigns, reclaims or sets a holder
     6 an honest tick, `now` first moved on by the payload's first byte: records both ways,
       claims expire
     7 a guest seat leaves or joins the host
   For 0 and 1 the payload's first byte b leads: bit 0 picks the seat (op 0: seat 1 + b % 2);
   bit 1 set, the next four bytes are the whole stamp; clear, the stamp is `now` + (b >> 2) - 32. */

#include "fuzz_common.h"
#include "stub_wire.h"
#include "sync_authority.h"
#include "sync_policy.h"

enum { SEATS = 3, GUEST = 1, BODIES = 8, TICK_HZ = 60, STEPS_MAX = 256 };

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
        FUZZ_CHECK(d.seat < SEATS && (uint32_t)d.hold <= BODY_SYNC_HOLD_UNTIL_REST);
    }
}

/* Each bound body's owner and number on one side. */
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

/* What one step did to a side's owners: `named` is the only body that may move (BODIES: none),
   and only to `to_a` or `to_b` (any seat when either is SEATS). */
static void check_moves(const owners_t *before, const owners_t *after, uint32_t named, uint8_t to_a, uint8_t to_b) {
    for (uint32_t i = 0; i < BODIES; i++) {
        if (!before->bound[i] || !after->bound[i] || before->seat[i] == after->seat[i]) {
            continue;
        }
        FUZZ_CHECK(i == named);
        FUZZ_CHECK(to_a == SEATS || to_b == SEATS || after->seat[i] == to_a || after->seat[i] == to_b);
    }
}

/* The host's number grows on every change it makes: a move raises it, nothing lowers it. */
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

/* The slot a record names, or BODIES when it does not parse. */
static uint32_t named_slot(const uint8_t *bytes, uint32_t size, bool from_host) {
    stub_record_t r;
    char why[128];
    return stub_wire_read_record(bytes, size, SEATS, from_host, &r, why, sizeof(why)) ? body_sync_id_slot(r.id) : BODIES;
}

/* A receive whose moves are checked: from a guest seat, at most the body it names, to that seat
   or the host; from the host, at most the body it names; the other side untouched. */
static body_sync_result_t receive_checked(sync_authority_t *to, uint8_t seat, uint32_t stamp, const uint8_t *bytes, uint32_t size) {
    owners_t host_before, host_after, guest_before, guest_after;
    owners_of(&host, &host_before);
    owners_of(&guest, &guest_before);
    uint32_t stale = 0;
    char why[128];
    body_sync_result_t r = sync_authority_receive(to, seat, stamp, bytes, size, &stale, why, sizeof(why));
    FUZZ_CHECK(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT);
    owners_of(&host, &host_after);
    owners_of(&guest, &guest_after);
    bool to_host = to == &host;
    uint32_t named = r == BODY_SYNC_OK ? named_slot(bytes, size, !to_host) : BODIES;
    if (to_host) {
        check_moves(&host_before, &host_after, named, seat, BODY_SYNC_SEAT_HOST);
        check_moves(&guest_before, &guest_after, BODIES, 0, 0);
    } else {
        check_moves(&guest_before, &guest_after, named, SEATS, SEATS);
        check_moves(&host_before, &host_after, BODIES, 0, 0);
    }
    return r;
}

typedef void (*keep_fn)(uint8_t op, uint8_t seat, const uint8_t *bytes, uint32_t size);

static void pipe_records(keep_fn keep) {
    uint8_t buffer[BODY_SYNC_RECORD_MAX];
    uint32_t size = 0;
    for (int guard = 0; guard < 512 && sync_authority_peek(&guest, BODY_SYNC_SEAT_HOST, buffer, sizeof(buffer), &size); guard++) {
        if (keep) {
            keep(0, GUEST, buffer, size);
        }
        receive_checked(&host, GUEST, now, buffer, size);
        sync_authority_pop(&guest, BODY_SYNC_SEAT_HOST);
    }
    for (int guard = 0; guard < 512 && sync_authority_peek(&host, GUEST, buffer, sizeof(buffer), &size); guard++) {
        if (keep) {
            keep(1, BODY_SYNC_SEAT_HOST, buffer, size);
        }
        receive_checked(&guest, BODY_SYNC_SEAT_HOST, now, buffer, size);
        sync_authority_pop(&host, GUEST);
    }
    /* Seat 2 has no endpoint here: what the host owes it is dropped. */
    for (int guard = 0; guard < 512 && sync_authority_peek(&host, 2, buffer, sizeof(buffer), &size); guard++) {
        sync_authority_pop(&host, 2);
    }
}

/* A claim the guest still waits on past the answer limit: none after expire_claims, unless its
   release found the queue to the host full. */
static void check_claims_expired(void) {
    if (guest.queue_count >= BODY_SYNC_RECORDS_QUEUED) {
        return;
    }
    const uint32_t limit = (uint32_t)ceilf(SYNC_POLICY_CLAIM_ANSWER_MAX_S * (float)TICK_HZ);
    for (uint32_t i = 0; i < BODIES; i++) {
        const sync_authority_body_t *b = sync_authority_body_const(&guest, body_sync_id_make(i, 1));
        FUZZ_CHECK(!b || !b->claim_pending || guest.now - b->claim_tick <= limit);
    }
}

static void honest_tick(keep_fn keep, uint32_t skip) {
    now += 1u + skip;
    host.now = now;
    guest.now = now;
    sync_authority_expire_claims(&guest, TICK_HZ);
    check_claims_expired();
    pipe_records(keep);
}

static void act(uint8_t op, uint8_t a, uint8_t b) {
    body_sync_id_t id = id_of(a);
    switch (op) {
    case 2:
        expect_result(sync_authority_claim(&guest, id, (body_sync_hold_t)(b % 3)));
        break;
    case 3:
        expect_result((b & 1u) ? sync_authority_take(&guest, id) : sync_authority_release(&guest, id));
        break;
    case 4: {
        body_sync_claim_event_t c;
        while (sync_authority_poll(&host, &c)) {
            uint8_t as = (b & 6u) == 0 ? (uint8_t)SYNC_AUTHORITY_AS_CLAIMED : (uint8_t)(b >> 1 & 3u);
            expect_result(sync_authority_answer(&host, &c, (b & 1u) != 0, as));
        }
        break;
    }
    case 5:
        switch (b % 3) {
        case 0:
            expect_result(sync_authority_assign(&host, id, (uint8_t)(b / 3 % (SEATS + 1)), (body_sync_hold_t)(b / 12 % 4)));
            break;
        case 1:
            expect_result(sync_authority_reclaim(&host, id));
            break;
        default:
            expect_result(sync_authority_set_holder(&host, id, (b & 8u) ? id_of((uint8_t)(a + 1)) : BODY_SYNC_ID_NONE));
            break;
        }
        break;
    default:
        if (b & 1u) {
            sync_authority_seat_left(&host, (uint8_t)(1 + a % (SEATS - 1)));
        } else {
            sync_authority_seat_joined(&host, (uint8_t)(1 + a % (SEATS - 1)));
        }
        break;
    }
}

static void open_pair(bool interaction) {
    now = 100;
    sync_authority_t *sides[] = {&host, &guest};
    for (int s = 0; s < 2; s++) {
        sync_authority_t *a = sides[s];
        sync_authority_init(a, s ? GUEST : BODY_SYNC_SEAT_HOST, SEATS, s ? guest_error : host_error, 128);
        a->rebind_ticks = sync_policy_rebind_ticks(TICK_HZ);
        a->agent_stride = sync_policy_agent_stride(TICK_HZ, SYNC_AUTHORITY_AGENT_POSES);
        a->mode = interaction ? SYNC_POLICY_INTERACTION : SYNC_POLICY_HOST;
        a->now = now;
        for (uint32_t i = 0; i < BODIES; i++) {
            uint8_t owner = i == BODIES - 1 ? GUEST : i == BODIES - 2 ? 2 : BODY_SYNC_SEAT_HOST;
            FUZZ_CHECK(sync_authority_bind(a, body_sync_id_make(i, 1), owner, 0) == BODY_SYNC_OK);
        }
    }
    FUZZ_CHECK(sync_authority_set_agent(&host, body_sync_id_make(BODIES - 1, 1), true));
    sync_authority_seat_joined(&host, GUEST);
    sync_authority_seat_joined(&host, 2);
    sync_authority_seat_joined(&guest, BODY_SYNC_SEAT_HOST);
}

static uint8_t seed_bytes[4096];
static uint32_t seed_size, seed_ops;

static void keep_step(uint8_t op, uint8_t seat, const uint8_t *bytes, uint32_t size) {
    if (size > 250 || seed_size + 4 + size > sizeof(seed_bytes) || seed_ops >= 8) {
        return;
    }
    seed_bytes[seed_size++] = op;
    seed_bytes[seed_size++] = (uint8_t)(size + 1);
    /* Seat 1 is bit 0 clear; (b >> 2) - 32 == 0 is the stamp as sent. */
    seed_bytes[seed_size++] = (uint8_t)((seat == BODY_SYNC_SEAT_HOST ? 0u : seat - 1u) | (32u << 2));
    memcpy(seed_bytes + seed_size, bytes, size);
    seed_size += size;
    seed_ops++;
}

static void write_seeds(void) {
    static const uint8_t scripts[][3] = {{2, 1, 0}, {2, 2, 1}, {3, 1, 1}, {5, 3, 3}, {5, 2, 1}, {5, 1, 2}, {2, 3, 2}, {3, 2, 0}};
    uint32_t index = 0;
    for (int interaction = 0; interaction < 2; interaction++) {
        for (uint32_t s = 0; s < 8; s++) {
            open_pair(interaction != 0);
            for (uint32_t k = 0; k < s; k++) {
                act(scripts[k][0], scripts[k][1], scripts[k][2]);
                act(4, 0, 1);
                honest_tick(NULL, 0);
            }
            seed_size = 0;
            seed_ops = 0;
            seed_bytes[seed_size++] = (uint8_t)interaction;
            act(scripts[s][0], scripts[s][1], scripts[s][2]);
            honest_tick(keep_step, 0);
            act(4, 0, s & 1u ? 1 : 0);
            honest_tick(keep_step, 0);
            /* Then a claim left unanswered past its limit: a step of 200 ticks. */
            static const uint8_t wait[] = {2, 2, 2, 0, 6, 1, 200, 6, 0};
            if (seed_ops && seed_size + sizeof(wait) <= sizeof(seed_bytes)) {
                memcpy(seed_bytes + seed_size, wait, sizeof(wait));
                seed_size += (uint32_t)sizeof(wait);
                fuzz_seed_write("authority", index++, seed_bytes, seed_size);
            }
        }
    }
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    if (fuzz_seed_dir()) {
        write_seeds();
        exit(0);
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 1) {
        return 0;
    }
    open_pair((data[0] & 1u) != 0);
    size_t at = 1;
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
            uint8_t seat = op == 0 ? GUEST : BODY_SYNC_SEAT_HOST;
            uint32_t stamp = now;
            if (n > 0) {
                uint8_t b = bytes[0];
                bytes++;
                n--;
                if (op == 0) {
                    seat = (uint8_t)(1 + (b & 1u));
                }
                if ((b & 2u) && n >= 4) {
                    stamp = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
                    bytes += 4;
                    n -= 4;
                } else {
                    stamp = now + (uint32_t)((int32_t)(b >> 2) - 32);
                }
            }
            receive_checked(op == 0 ? &host : &guest, seat, stamp, bytes, n);
        } else if (op == 6) {
            honest_tick(NULL, n > 0 ? bytes[0] : 0u);
        } else {
            act(op, n > 0 ? bytes[0] : 0, n > 1 ? bytes[1] : 0);
            if (op == 7 && (n > 1 ? bytes[1] : 0) & 1u) {
                uint8_t left = (uint8_t)(1 + (n > 0 ? bytes[0] : 0) % (SEATS - 1));
                for (uint32_t i = 0; i < BODIES; i++) {
                    const sync_authority_body_t *b = sync_authority_body_const(&host, body_sync_id_make(i, 1));
                    FUZZ_CHECK(!b || b->seat != left);
                }
            }
        }
        owners_of(&host, &host_after);
        check_host_numbers(&host_before, &host_after);
        check_bodies(&host);
        check_bodies(&guest);
    }
    honest_tick(NULL, 0);
    check_bodies(&host);
    check_bodies(&guest);
    return 0;
}
