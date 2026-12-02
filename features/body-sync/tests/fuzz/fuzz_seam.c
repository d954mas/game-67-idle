/* The seam's two receive calls (body_sync_receive_state, body_sync_receive_record) on real Box3D
   worlds, built once against the real seam and once against the stub. A host and one guest
   bind the same few bodies (a character of the guest's among them) and play honest ticks
   between the hostile bytes, so the bytes meet bodies in every authority state: claimed, held,
   in flight, handed back. Each receive answers OK or FORMAT and never hands Box3D anything it
   asserts on, and every body keeps an owner inside the session and a hold it names.

   Input: one byte of setup (bit 0: authority follows interaction), then steps, each an
   operation byte, a two-byte size (little-endian, at most the link's 1200 bytes) and that many
   bytes:
     0 guest receives a state from the host    1 guest receives a record from the host
     2 host receives a state from the guest    3 host receives a record from the guest
     4 an honest tick                          5 an honest action: the guest claims, releases or
                                                 takes, the host answers or assigns
   For 0..3 the payload leads with the sender's tick stamp: with bit 7 of the operation byte,
   four bytes of it whole (a stamp anywhere on the 32-bit circle); without, one signed byte that
   moves it from the receiver's tick (-128..127). */

#include <box3d/box3d.h>

#include "features/body_sync/body_sync.h"
#include "fuzz_common.h"
#include "stub_wire.h"

/* LINK_MAX: net-link's unreliable message limit, the most a state packet holds; records are far shorter. */
enum { SEATS = 3, GUEST = 1, BODIES = 8, CHARACTER = BODIES - 1, PACKET = 16000, STEPS_MAX = 256, LINK_MAX = 1200 };
#define CAT_CHARACTER (1ull << 5)

typedef struct side {
    b3WorldId world;
    b3BodyId bodies[BODIES];
    body_sync_t *sync;
    uint8_t seat;
} side_t;

static side_t host, guest;
static uint8_t packet[PACKET];
static uint32_t numbers[2];
static uint32_t tick_no;

static int abort_on_assert(const char *condition, const char *file, int line) {
    fprintf(stderr, "Box3D assert: %s (%s:%d)\n", condition, file, line);
    abort();
}

static body_sync_config_t config_for(b3WorldId world, uint8_t seat, bool interaction) {
    return (body_sync_config_t){.world = world,
                                .seat = seat,
                                .seats = SEATS,
                                .tick_hz = 60,
                                .bounds_min = {-100.0f, -20.0f, -100.0f},
                                .bounds_max = {100.0f, 60.0f, 100.0f},
                                .max_speed = 100.0f,
                                .max_spin = 200.0f,
                                .state_budget = PACKET,
                                .delay_min = 1,
                                .delay_max = 1,
                                .character_category = CAT_CHARACTER,
                                .light_mass_max = interaction ? 50.0f : 0.0f,
                                .authority = interaction ? BODY_SYNC_AUTHORITY_INTERACTION : BODY_SYNC_AUTHORITY_HOST};
}

static bool build(side_t *s, uint8_t seat, bool interaction) {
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
    body_sync_config_t config = config_for(s->world, seat, interaction);
    s->sync = body_sync_create(&config);
    if (!s->sync) {
        return false;
    }
    for (uint32_t i = 0; i < BODIES; i++) {
        b3BodyDef d = b3DefaultBodyDef();
        d.type = b3_dynamicBody;
        d.position = (b3Vec3){(float)i * 0.6f, 0.2f + (float)(i % 2) * 0.5f, 0.0f};
        s->bodies[i] = b3CreateBody(s->world, &d);
        b3CreateHullShape(s->bodies[i], &shape, &cube.base);
        body_sync_bind_t bind = {.body = s->bodies[i],
                                 .body_class = i == CHARACTER ? BODY_SYNC_CLASS_CHARACTER : i == 1 ? BODY_SYNC_CLASS_HEAVY : BODY_SYNC_CLASS_LIGHT,
                                 .authority = i == CHARACTER ? GUEST : BODY_SYNC_SEAT_HOST};
        FUZZ_CHECK(body_sync_bind(s->sync, body_sync_id_make(i, 1), &bind) == BODY_SYNC_OK);
    }
    return true;
}

static void destroy(side_t *s) {
    body_sync_destroy(s->sync);
    b3DestroyWorld(s->world);
    s->sync = NULL;
}

static void step(side_t *s) {
    body_sync_set_peer_tick(s->sync, s == &host ? GUEST : BODY_SYNC_SEAT_HOST, (double)tick_no);
    body_sync_apply(s->sync, tick_no);
    b3World_Step(s->world, 1.0f / 60.0f, 4);
    body_sync_collect(s->sync, tick_no);
}

static void expect_ok_or_format(body_sync_result_t r) { FUZZ_CHECK(r == BODY_SYNC_OK || r == BODY_SYNC_FORMAT); }

/* Honest traffic one way; `keep` collects what went for the seeds. */
typedef void (*keep_fn)(uint8_t op, const uint8_t *bytes, uint32_t size);

static void states(side_t *from, side_t *to, keep_fn keep) {
    uint32_t size = 0;
    uint8_t seat = to->seat, from_seat = from->seat;
    for (int guard = 0; guard < 16 && body_sync_write_state(from->sync, seat, packet, PACKET, &size); guard++) {
        if (keep) {
            keep(to == &guest ? 0 : 2, packet, size);
        }
        /* Hostile bytes accepted earlier may leave the honest side out of step: FORMAT is then a
           refusal, not a fault. */
        expect_ok_or_format(body_sync_receive_state(to->sync, from_seat, tick_no, packet, size));
        uint32_t n = numbers[seat == BODY_SYNC_SEAT_HOST ? 1 : 0]++;
        body_sync_state_sent(from->sync, seat, n);
        body_sync_resolve(from->sync, seat, n, true);
    }
}

static void records(side_t *from, side_t *to, keep_fn keep) {
    uint32_t size = 0;
    for (int guard = 0; guard < 512 && body_sync_peek_record(from->sync, to->seat, packet, PACKET, &size); guard++) {
        if (keep) {
            keep(to == &guest ? 1 : 3, packet, size);
        }
        expect_ok_or_format(body_sync_receive_record(to->sync, from->seat, tick_no, packet, size));
        body_sync_pop_record(from->sync, to->seat);
    }
}

static void honest_tick(keep_fn keep) {
    tick_no++;
    step(&host);
    step(&guest);
    states(&host, &guest, keep);
    states(&guest, &host, keep);
    records(&host, &guest, keep);
    records(&guest, &host, keep);
}

static void honest_action(uint8_t what, uint8_t which) {
    body_sync_id_t id = body_sync_id_make(which % BODIES, 1);
    switch (what % 6) {
    case 0:
        body_sync_claim(guest.sync, id, (body_sync_hold_t)(which / BODIES % 3));
        break;
    case 1:
        body_sync_release(guest.sync, id);
        break;
    case 2: {
        body_sync_claim_event_t c;
        while (body_sync_poll_claim(host.sync, &c)) {
            body_sync_answer(host.sync, &c, (which & 1u) != 0);
        }
        break;
    }
    case 3:
        body_sync_assign(host.sync, id, (uint8_t)(which / BODIES % SEATS), (body_sync_hold_t)(which / 32 % 3));
        break;
    case 4:
        b3Body_SetLinearVelocity(guest.bodies[which % BODIES], (b3Vec3){3.0f, 2.0f, 0.0f});
        b3Body_SetLinearVelocity(host.bodies[which % BODIES], (b3Vec3){-2.0f, 3.0f, 1.0f});
        break;
    default:
        body_sync_set_holder(host.sync, id, (which & 1u) ? body_sync_id_make(CHARACTER, 1) : BODY_SYNC_ID_NONE);
        break;
    }
}

static bool open_pair(bool interaction) {
    tick_no = 100;
    numbers[0] = numbers[1] = 0;
    if (!build(&host, BODY_SYNC_SEAT_HOST, interaction)) {
        return false;
    }
    if (!build(&guest, GUEST, interaction)) {
        destroy(&host);
        return false;
    }
    body_sync_seat_joined(host.sync, GUEST);
    body_sync_seat_joined(guest.sync, BODY_SYNC_SEAT_HOST);
    return true;
}

static void close_pair(void) {
    destroy(&guest);
    destroy(&host);
}

static uint8_t seed_bytes[1 << 16];
static uint32_t seed_size;
static uint32_t seed_ops;

static void seed_step(uint8_t op, const uint8_t *bytes, uint32_t size) {
    if (size + 1 > LINK_MAX || seed_size + 4 + size > sizeof(seed_bytes)) {
        return;
    }
    seed_bytes[seed_size++] = op;
    seed_bytes[seed_size++] = (uint8_t)(size + 1);
    seed_bytes[seed_size++] = (uint8_t)((size + 1) >> 8);
    seed_bytes[seed_size++] = 0; /* the stamp as sent */
    if (size > 0) {
        memcpy(seed_bytes + seed_size, bytes, size);
    }
    seed_size += size;
}

static void keep_step(uint8_t op, const uint8_t *bytes, uint32_t size) {
    if (seed_ops < 6) {
        seed_step(op, bytes, size);
        seed_ops++;
    }
}

/* Stub state packets of up to every body, a duplicate among them: what the stub's honest
   traffic carries once all eight move, which an honest run of a few ticks rarely shows. */
static void write_stub_state_seeds(uint32_t *index) {
    static const stub_limits_t limits = {{-100.0f, -20.0f, -100.0f}, {100.0f, 60.0f, 100.0f}, 100.0f, 200.0f};
    uint8_t packet[STUB_HEADER_BYTES + (BODIES + 1) * STUB_BODY_BYTES];
    uint64_t rng = 0x5EED0007;
    for (uint32_t count = 1; count <= BODIES + 1; count++) {
        seed_size = 0;
        seed_bytes[seed_size++] = (uint8_t)(count & 1u);
        stub_wire_put_header(packet, (uint16_t)count);
        for (uint32_t i = 0; i < count; i++) {
            /* An even count and the ninth end on body 0 again: a duplicate. */
            uint32_t slot = i < BODIES && !(count % 2 == 0 && i == count - 1) ? i : 0;
            stub_body_state_t b;
            memset(&b, 0, sizeof(b));
            b.id = body_sync_id_make(slot, 1);
            b.seat = slot == CHARACTER ? GUEST : BODY_SYNC_SEAT_HOST;
            b.number = (uint16_t)(fuzz_rand(&rng) % 3);
            b.hold = (uint8_t)(fuzz_rand(&rng) % (STUB_HOLD_MAX + 1));
            for (int k = 0; k < 3; k++) {
                b.position[k] = k == 0 ? (float)slot * 0.6f : k == 1 ? 0.2f : 0.0f; /* where it was bound */
                b.velocity[k] = (fuzz_unit(&rng) - 0.5f) * 4.0f;
            }
            fuzz_quat(&rng, b.rotation);
            FUZZ_CHECK(stub_wire_limit(&limits, &b));
            stub_wire_put_body(packet + STUB_HEADER_BYTES + i * STUB_BODY_BYTES, &b);
        }
        seed_step(4, NULL, 0);
        seed_step(0, packet, STUB_HEADER_BYTES + count * STUB_BODY_BYTES);
        seed_step(4, NULL, 0);
        seed_step(2, packet, STUB_HEADER_BYTES + count * STUB_BODY_BYTES);
        seed_step(4, NULL, 0);
        fuzz_seed_write(SEAM_NAME, (*index)++, seed_bytes, seed_size);
    }
}

static void write_seeds(void) {
    uint32_t index = 0;
    for (int interaction = 0; interaction < 2; interaction++) {
        static const uint8_t actions[][2] = {{0, 2}, {2, 1}, {4, 2}, {0, 3 + BODIES}, {2, 0}, {1, 2}, {3, 4 + BODIES}, {5, 5}};
        for (uint32_t scenario = 0; scenario < 8; scenario++) {
            FUZZ_CHECK(open_pair(interaction != 0));
            for (int t = 0; t < 3; t++) {
                honest_tick(NULL);
            }
            for (uint32_t a = 0; a <= scenario; a++) {
                honest_action(actions[a][0], actions[a][1]);
                honest_tick(NULL);
            }
            seed_size = 0;
            seed_ops = 0;
            seed_bytes[seed_size++] = (uint8_t)interaction;
            honest_action(actions[scenario][0], actions[scenario][1]);
            honest_tick(keep_step);
            honest_tick(keep_step);
            close_pair();
            if (seed_ops) {
                fuzz_seed_write(SEAM_NAME, index++, seed_bytes, seed_size);
            }
        }
    }
    if (strcmp(SEAM_NAME, "seam_stub") == 0) {
        write_stub_state_seeds(&index);
    }
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    b3SetAssertFcn(abort_on_assert);
    if (fuzz_seed_dir()) {
        write_seeds();
        exit(0);
    }
    return 0;
}

/* Every bound body's authority as each side states it: a seat in the session, a hold it names. */
static void check_authority(const side_t *s) {
    for (uint32_t i = 0; i < BODIES; i++) {
        body_sync_authority_t a;
        if (body_sync_authority(s->sync, body_sync_id_make(i, 1), &a)) {
            FUZZ_CHECK(a.seat < SEATS && (uint32_t)a.hold <= BODY_SYNC_HOLD_UNTIL_REST);
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 1) {
        return 0;
    }
    FUZZ_CHECK(open_pair((data[0] & 1u) != 0));
    honest_tick(NULL);
    size_t at = 1;
    for (uint32_t steps = 0; steps < STEPS_MAX && at + 3 <= size; steps++) {
        uint8_t code = data[at];
        uint8_t op = code % 6;
        uint32_t n = (uint32_t)(data[at + 1] | (data[at + 2] << 8)) % (LINK_MAX + 1u);
        at += 3;
        if (n > size - at) {
            n = (uint32_t)(size - at);
        }
        const uint8_t *bytes = data + at;
        at += n;
        uint32_t stamp = tick_no;
        if (op <= 3) {
            if ((code & 0x80u) && n >= 4) {
                stamp = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
                bytes += 4;
                n -= 4;
            } else if (n > 0) {
                stamp = tick_no + (uint32_t)(int32_t)(int8_t)bytes[0];
                bytes++;
                n--;
            }
        }
        switch (op) {
        case 0:
            expect_ok_or_format(body_sync_receive_state(guest.sync, BODY_SYNC_SEAT_HOST, stamp, bytes, n));
            break;
        case 1:
            expect_ok_or_format(body_sync_receive_record(guest.sync, BODY_SYNC_SEAT_HOST, stamp, bytes, n));
            break;
        case 2:
            expect_ok_or_format(body_sync_receive_state(host.sync, GUEST, stamp, bytes, n));
            break;
        case 3:
            expect_ok_or_format(body_sync_receive_record(host.sync, GUEST, stamp, bytes, n));
            break;
        case 4:
            honest_tick(NULL);
            break;
        default:
            honest_action(n > 0 ? bytes[0] : 0, n > 1 ? bytes[1] : 0);
            break;
        }
        check_authority(&host);
        check_authority(&guest);
    }
    honest_tick(NULL);
    check_authority(&host);
    check_authority(&guest);
    close_pair();
    return 0;
}
