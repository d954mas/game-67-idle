/* A session under a peer that speaks the wire itself, on the in-process network: either a host
   with an attacking guest beside an honest one, or a guest whose host attacks. The session
   reads every packet through its own parser and state (handshake, seats, acknowledgements,
   baseline assembly), so this reaches what coop_wire_parse lets through. A shadow of each
   honest session's seats checks the promises coop_session.h makes whatever arrives: a seat
   inside the session, sizes within the link's and the baseline limit, a WELCOME seat in
   1..seats-1 before anything else, SEAT_JOINED before anything from that seat and SEAT_LEFT its
   last event, nothing after CLOSED. What an honest side sends carries a count: an honest
   seat's records arrive once and in order, its states never twice, each with the bytes sent,
   and the attacker never closes the honest guest or takes the honest guest's seat away.

   Input: one byte of setup (bit 0: the attacker is the host), then steps of an operation byte
   and, for a send, a two-byte size (little-endian, at most what the link carries) and that
   many bytes:
     op % 4 == 0..1  the attacker sends the bytes on lane op >> 2 & 3 (reliable: op bit 4); lane 3
                     is the sessions' one extra lane, passed through as EXTRA from a seated peer
     op % 4 == 2     a tick of 1/60 s: everyone polls, the sessions send, the network moves
     op % 4 == 3     the honest sessions send a record, a state and (host) a baseline */

#include "features/coop_net/coop_session.h"
#include "features/net_link/net_link_sim.h"
#include "coop_hold.h"
#include "coop_wire.h"
#include "fuzz_common.h"

enum { SEATS = 3, BUILD = 5, BASELINE_MAX = 4096, STEPS_MAX = 192, ATTACKER_ID = 900, HONEST_ID = 901, HOST_ID = 100 };
/* An honest payload: a count, a mark, then bytes made from the count. */
enum { MARK = 0xC5, HONEST_HEAD = 5, PAYLOAD_MAX = 64, SENDS_MAX = 4096 };
/* Setup byte: bit 0 the attacker hosts; bits 1-2 the honest guest's path (clean, loss, loss with
   jitter, loss with jitter and delay); bit 3 a small reliable limit, so baselines go in pieces. */
enum { SETUP_ATTACKER_HOSTS = 1, SETUP_PATH_SHIFT = 1, SETUP_SMALL_LINK = 8, SMALL_RELIABLE = 600, BASELINES_MAX = 256,
       HONEST_HOLD = 4 * STEPS_MAX * (PAYLOAD_MAX + 2 * COOP_HOLD_ENTRY_BYTES) };
static const uint8_t WORLD_KEY[] = {'k', 'e', 'y', 1};

typedef struct attacker {
    net_link_t *link;
    net_link_peer_t peer;
    bool connected, disconnected;
} attacker_t;

/* What one honest session has seen, seat by seat. */
typedef struct watch {
    bool closed, welcomed;
    uint8_t own;               /* this side's seat once known */
    bool joined[COOP_SEATS_MAX];
    bool honest[COOP_SEATS_MAX]; /* the seat speaks with honest_send's bytes */
    uint32_t next_record[COOP_SEATS_MAX];
    uint32_t last_baseline; /* guest: the number of the honest host's last baseline it got */
    uint8_t states_seen[COOP_SEATS_MAX][SENDS_MAX / 8];
} watch_t;

typedef struct run {
    net_link_sim_t *sim;
    bool attacker_hosts;
    attacker_t attacker;
    net_link_t *host_link, *guest_link;
    coop_session_t *host, *guest; /* the honest sessions: the host or its honest guest, and the attacked guest */
    watch_t watch[2];             /* of host, of guest */
    /* honest sends taken, per sender and seat: records and states counted apart */
    uint32_t records_sent[2][COOP_SEATS_MAX], states_sent[2][COOP_SEATS_MAX];
    /* The honest host's baselines taken per seat, numbered from 1: the records sent before each. */
    uint32_t baselines[COOP_SEATS_MAX];
    uint32_t cut_of[COOP_SEATS_MAX][BASELINES_MAX + 1];
    double now;
} run_t;

/* An honest baseline: its number, four bytes, then this. */
static uint8_t baseline[BASELINE_MAX];
static uint8_t baseline_out[BASELINE_MAX];

static void honest_bytes(uint8_t *bytes, uint32_t count, uint32_t size) {
    for (uint32_t i = 0; i < size; i++) {
        bytes[i] = i < 4 ? (uint8_t)(count >> (8 * i)) : i == 4 ? (uint8_t)MARK : (uint8_t)(count * 7u + i);
    }
}

/* The count an honest payload carries, after checking every byte is the one sent with it. */
static uint32_t honest_count(const coop_event_t *e) {
    FUZZ_CHECK(e->size >= HONEST_HEAD && e->size <= PAYLOAD_MAX);
    uint32_t count = (uint32_t)e->data[0] | ((uint32_t)e->data[1] << 8) | ((uint32_t)e->data[2] << 16) | ((uint32_t)e->data[3] << 24);
    uint8_t expected[PAYLOAD_MAX];
    honest_bytes(expected, count, e->size);
    FUZZ_CHECK(memcmp(expected, e->data, e->size) == 0);
    return count;
}

static void check_event(run_t *r, int which, const coop_session_t *session, const coop_event_t *e) {
    watch_t *w = &r->watch[which];
    bool host = coop_session_is_host(session);
    FUZZ_CHECK(!w->closed);
    FUZZ_CHECK(e->type >= COOP_EVENT_WELCOME && e->type <= COOP_EVENT_EXTRA);
    uint32_t seats = coop_session_seats(session);
    FUZZ_CHECK(seats <= COOP_SEATS_MAX);
    /* The bytes are readable for their whole size. */
    uint32_t sum = 0;
    for (uint32_t i = 0; i < e->size; i++) {
        sum += e->data[i];
    }
    (void)sum;
    switch (e->type) {
    case COOP_EVENT_WELCOME:
        FUZZ_CHECK(!host && !w->welcomed);
        FUZZ_CHECK(seats >= 2 && e->seat >= 1 && e->seat < seats && e->size <= COOP_WORLD_KEY_MAX);
        w->welcomed = true;
        w->own = e->seat;
        return;
    case COOP_EVENT_CLOSED:
        FUZZ_CHECK(!host);
        /* The attacker is another guest: nothing it sends ends the honest guest's session. */
        FUZZ_CHECK(r->attacker_hosts);
        w->closed = true;
        return;
    case COOP_EVENT_JOIN_DROPPED:
        FUZZ_CHECK(host && e->seat == COOP_SEAT_NONE);
        return;
    case COOP_EVENT_BASELINE:
        FUZZ_CHECK(!host && w->welcomed && w->joined[COOP_SEAT_HOST] && e->size <= BASELINE_MAX);
        if (w->honest[COOP_SEAT_HOST]) {
            FUZZ_CHECK(e->size >= 4 && memcmp(e->data + 4, baseline + 4, e->size - 4) == 0);
            uint32_t number = (uint32_t)e->data[0] | ((uint32_t)e->data[1] << 8) | ((uint32_t)e->data[2] << 16) | ((uint32_t)e->data[3] << 24);
            /* Each baseline at most once, in order; one skipped was replaced by this one. */
            FUZZ_CHECK(number > w->last_baseline && number <= r->baselines[w->own]);
            /* Every record before the oldest cut not out yet came, and none after it: the
               records between that cut and this one's are inside this baseline. */
            FUZZ_CHECK(w->next_record[COOP_SEAT_HOST] == r->cut_of[w->own][w->last_baseline + 1]);
            w->next_record[COOP_SEAT_HOST] = r->cut_of[w->own][number];
            w->last_baseline = number;
        }
        return;
    default:
        break;
    }
    /* SEAT_JOINED, SEAT_LEFT, STATE, RECORD, EXTRA: another seat of this session. */
    FUZZ_CHECK(host || w->welcomed);
    FUZZ_CHECK(e->seat < COOP_SEATS_MAX && e->seat < seats && e->seat != (host ? COOP_SEAT_HOST : w->own));
    uint8_t s = e->seat;
    switch (e->type) {
    case COOP_EVENT_SEAT_JOINED:
        FUZZ_CHECK(!w->joined[s]);
        w->joined[s] = true;
        w->honest[s] = host ? e->identity == HONEST_ID : (!r->attacker_hosts && s == COOP_SEAT_HOST);
        w->next_record[s] = 0;
        memset(w->states_seen[s], 0, sizeof(w->states_seen[s]));
        break;
    case COOP_EVENT_SEAT_LEFT:
        FUZZ_CHECK(w->joined[s]);
        /* A guest's session ends with the host's seat: it closes, never reports that seat left. */
        FUZZ_CHECK(host || s != COOP_SEAT_HOST);
        /* The attacker never takes the honest guest's seat away on an honest host. */
        FUZZ_CHECK(!(host && w->honest[s]));
        w->joined[s] = false;
        break;
    case COOP_EVENT_RECORD:
        FUZZ_CHECK(w->joined[s] && e->size > 0 && e->size <= coop_session_record_max(session));
        if (w->honest[s]) {
            FUZZ_CHECK(honest_count(e) == w->next_record[s]);
            w->next_record[s]++;
        }
        break;
    case COOP_EVENT_STATE:
        FUZZ_CHECK(w->joined[s] && e->size <= coop_session_state_max(session));
        if (w->honest[s]) {
            uint32_t count = honest_count(e);
            FUZZ_CHECK(count < SENDS_MAX && !(w->states_seen[s][count / 8] & (1u << (count % 8))));
            w->states_seen[s][count / 8] |= (uint8_t)(1u << (count % 8));
        }
        break;
    case COOP_EVENT_EXTRA:
        /* Only from a seated peer, on the extra lane; a guest hears only the host, once its seat
           joined. */
        FUZZ_CHECK(w->joined[s] && (host || s == COOP_SEAT_HOST) && e->lane == COOP_LANE_COUNT && e->size > 0);
        break;
    default:
        break;
    }
}

static void drain(run_t *r, int which) {
    coop_session_t *session = which == 0 ? r->host : r->guest;
    coop_event_t e;
    for (int guard = 0; guard < 4096 && coop_session_poll(session, &e); guard++) {
        check_event(r, which, session, &e);
    }
}

static void attacker_poll(attacker_t *a) {
    net_link_event_t events[16];
    uint32_t count;
    for (int guard = 0; guard < 256 && (count = net_link_poll(a->link, events, 16)) > 0; guard++) {
        for (uint32_t i = 0; i < count; i++) {
            if (events[i].type == NET_LINK_EVENT_CONNECTED && !a->connected) {
                a->connected = true;
                a->peer = events[i].peer;
            } else if (events[i].type == NET_LINK_EVENT_DISCONNECTED && events[i].peer == a->peer) {
                a->disconnected = true;
            }
        }
    }
    net_link_flush(a->link);
}

/* One honest record and state to every seat this side sends to, each with its own count; the
   count moves only when the session took the send. */
static void honest_to(run_t *r, int which, uint8_t seat, uint8_t what) {
    coop_session_t *session = which == 0 ? r->host : r->guest;
    uint8_t bytes[PAYLOAD_MAX];
    uint32_t size = HONEST_HEAD + what % (PAYLOAD_MAX - HONEST_HEAD + 1u);
    honest_bytes(bytes, r->records_sent[which][seat], size);
    if (coop_session_send_record(session, seat, bytes, size) == COOP_SEND_OK) {
        r->records_sent[which][seat]++;
    }
    if (r->states_sent[which][seat] < SENDS_MAX) {
        honest_bytes(bytes, r->states_sent[which][seat], size);
        coop_send_result_t sent = coop_session_send_state(session, seat, bytes, size, NULL);
        r->states_sent[which][seat] += sent == COOP_SEND_OK || sent == COOP_SEND_DROPPED ? 1u : 0u;
    }
}

static void honest_send(run_t *r, uint8_t what) {
    for (int which = 0; which < 2; which++) {
        coop_session_t *session = which == 0 ? r->host : r->guest;
        if (!session || r->watch[which].closed) {
            continue;
        }
        if (coop_session_is_host(session)) {
            for (uint8_t seat = 1; seat < SEATS; seat++) {
                if (coop_session_seated(session, seat)) {
                    honest_to(r, which, seat, what);
                    if ((what & 1u) && r->baselines[seat] < BASELINES_MAX) {
                        uint32_t number = r->baselines[seat] + 1;
                        uint32_t size = 1 + (uint32_t)what * 13u % BASELINE_MAX; /* 14 or more: `what` is odd */
                        memcpy(baseline_out, baseline, size);
                        for (int i = 0; i < 4; i++) {
                            baseline_out[i] = (uint8_t)(number >> (8 * i));
                        }
                        if (coop_session_send_baseline(session, seat, baseline_out, size) == COOP_SEND_OK) {
                            r->baselines[seat] = number;
                            r->cut_of[seat][number] = r->records_sent[which][seat];
                        }
                    }
                }
            }
        } else if (coop_session_seated(session, COOP_SEAT_HOST)) {
            honest_to(r, which, COOP_SEAT_HOST, what);
        }
    }
}

static void tick(run_t *r) {
    r->now += 1.0 / 60.0;
    net_link_sim_advance(r->sim, 1.0 / 60.0);
    coop_session_t *sessions[] = {r->host, r->guest};
    for (int s = 0; s < 2; s++) {
        if (sessions[s]) {
            coop_session_set_time(sessions[s], r->now);
            drain(r, s);
        }
    }
    attacker_poll(&r->attacker);
    for (int s = 0; s < 2; s++) {
        if (sessions[s]) {
            coop_session_end_tick(sessions[s]);
        }
    }
}

static bool open_run(run_t *r, uint8_t setup) {
    bool attacker_hosts = (setup & SETUP_ATTACKER_HOSTS) != 0;
    memset(r, 0, sizeof(*r));
    r->attacker_hosts = attacker_hosts;
    net_link_sim_config_t config = {.seed = 7u + setup, .max_guests = 4, .lanes = coop_session_lanes()};
    config.lanes.count = COOP_LANE_COUNT + 1;
    config.lanes.weight[COOP_LANE_COUNT] = COOP_LANE_WEIGHT_EXTRA;
    if (setup & SETUP_SMALL_LINK) {
        config.max_reliable_bytes = SMALL_RELIABLE;
    }
    r->sim = net_link_sim_create(&config);
    FUZZ_CHECK(r->sim);
    if (attacker_hosts) {
        r->attacker.link = net_link_sim_host(r->sim, HOST_ID, 4);
        r->guest_link = net_link_sim_guest(r->sim, HONEST_ID);
        FUZZ_CHECK(r->attacker.link && r->guest_link);
        coop_session_config_t g = {.link = r->guest_link, .build_key = BUILD, .extra_lanes = 1, .player_key = 3, .baseline_max = BASELINE_MAX};
        r->guest = coop_session_join(&g);
        FUZZ_CHECK(r->guest);
    } else {
        r->host_link = net_link_sim_host(r->sim, HOST_ID, 4);
        r->guest_link = net_link_sim_guest(r->sim, HONEST_ID);
        r->attacker.link = net_link_sim_guest(r->sim, ATTACKER_ID);
        FUZZ_CHECK(r->host_link && r->guest_link && r->attacker.link);
        coop_session_config_t h = {.link = r->host_link, .seats = SEATS, .build_key = BUILD, .extra_lanes = 1, .world_key = WORLD_KEY, .world_key_size = sizeof(WORLD_KEY),
                                   .baseline_max = BASELINE_MAX, .tick_hz = 60};
        r->host = coop_session_host(&h);
        /* Room for every record an honest host sends in one run, so only a defect fills it. */
        coop_session_config_t g = {.link = r->guest_link, .build_key = BUILD, .extra_lanes = 1, .player_key = 3, .baseline_max = BASELINE_MAX,
                                   .record_hold_max = HONEST_HOLD};
        r->guest = coop_session_join(&g);
        FUZZ_CHECK(r->host && r->guest);
    }
    /* Loss reorders the reliable lanes against each other (a lost packet holds its own lane
       only), so cuts and baselines meet in both orders and baselines get replaced. */
    static const net_link_conditions_t paths[4] = {
        {0},
        {.loss = 0.2F},
        {.loss = 0.2F, .jitter_ms = 40.0F},
        {.loss = 0.3F, .jitter_ms = 60.0F, .delay_ms = 30.0F, .reorder = 0.3F, .reorder_ms = 50.0F},
    };
    const net_link_conditions_t *path = &paths[(setup >> SETUP_PATH_SHIFT) & 3u];
    net_link_sim_set_conditions(r->sim, r->guest_link, NET_LINK_SIM_TO_HOST, path);
    net_link_sim_set_conditions(r->sim, r->guest_link, NET_LINK_SIM_TO_GUEST, path);
    for (int step = 0; step < 30 && !r->attacker.connected; step++) {
        tick(r);
    }
    return r->attacker.connected;
}

static void close_run(run_t *r) {
    if (r->guest) {
        coop_session_destroy(r->guest);
    }
    if (r->host) {
        coop_session_destroy(r->host);
    }
    net_link_sim_destroy(r->sim);
}

/* Seeds: what an honest peer in the attacker's place sends, recorded as send steps. */
static uint8_t seed_bytes[1 << 16];
static uint32_t seed_size;

static void seed_send(uint8_t lane, bool reliable, const uint8_t *bytes, uint32_t size) {
    if (seed_size + 3 + size > sizeof(seed_bytes)) {
        return;
    }
    seed_bytes[seed_size++] = (uint8_t)((lane << 2) | (reliable ? 0x10u : 0u));
    seed_bytes[seed_size++] = (uint8_t)size;
    seed_bytes[seed_size++] = (uint8_t)(size >> 8);
    memcpy(seed_bytes + seed_size, bytes, size);
    seed_size += size;
}

static void seed_msg(coop_wire_msg_t msg) {
    uint8_t bytes[512];
    uint8_t lane = 0;
    bool reliable = false;
    uint32_t size = coop_wire_write(&msg, bytes, sizeof(bytes));
    FUZZ_CHECK(size > 0 && coop_wire_route(msg.kind, &lane, &reliable));
    seed_send(lane, reliable, bytes, size);
}

static void seed_tick(uint32_t count) {
    for (uint32_t i = 0; i < count && seed_size < sizeof(seed_bytes); i++) {
        seed_bytes[seed_size++] = 2;
    }
}

static void write_seeds(void) {
    static const uint8_t payload[40] = {9, 8, 7, 6, 5, 4, 3, 2, 1};
    uint32_t index = 0;
    /* An honest host sending records and baselines on each path setup, no attack. */
    static const uint8_t setups[] = {0, 2, 4, 6, 8, 14};
    for (uint32_t s = 0; s < sizeof(setups); s++) {
        seed_size = 0;
        seed_bytes[seed_size++] = setups[s];
        seed_tick(20);
        for (uint32_t k = 0; k < 40; k++) {
            seed_bytes[seed_size++] = 3;
            seed_bytes[seed_size++] = (uint8_t)(7 + 16 * (k % 4)); /* odd: a baseline too */
            seed_tick(1 + k % 3);
        }
        seed_tick(30);
        fuzz_seed_write("coop_session", index++, seed_bytes, seed_size);
    }
    for (uint32_t s = 0; s < 6; s++) {
        seed_size = 0;
        seed_bytes[seed_size++] = 0;
        seed_tick(2);
        seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_HELLO, .protocol = COOP_SESSION_PROTOCOL, .build_key = BUILD, .player_key = 50 + s,
                                   .baseline_max = s % 2 ? BASELINE_MAX : 0, .bytes = s % 3 ? WORLD_KEY : NULL, .size = s % 3 ? sizeof(WORLD_KEY) : 0});
        seed_tick(3);
        for (uint32_t k = 0; k <= s; k++) {
            seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_RECORD, .tick = 10 + k, .bytes = payload, .size = 1 + k * 5});
            seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_STATE, .number = (uint32_t)k, .tick = 10 + k, .has_ack = k > 0, .ack = 0, .ack_mask = 0, .bytes = payload,
                                       .size = k * 3});
            seed_bytes[seed_size++] = 3;
            seed_tick(1);
        }
        fuzz_seed_write("coop_session", index++, seed_bytes, seed_size);
    }
    for (uint32_t s = 0; s < 6; s++) {
        seed_size = 0;
        seed_bytes[seed_size++] = 1;
        seed_tick(4);
        seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_WELCOME, .seat = 1, .seats = SEATS, .tick_hz = 60, .tick = 500, .bytes = WORLD_KEY, .size = sizeof(WORLD_KEY)});
        seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_JOINED, .seat = 0, .identity = HOST_ID});
        if (s % 2) {
            seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_JOINED, .seat = 2, .identity = 77});
        }
        seed_tick(2);
        uint32_t total = 20 + s * 30;
        if (s % 3 != 2) {
            seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_CUT});
        }
        seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_BASELINE_FIRST, .tick = 501, .total = total, .bytes = payload, .size = 20});
        for (uint32_t at = 20; at < total; at += 30) {
            seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_BASELINE_PIECE, .bytes = payload, .size = total - at < 30 ? total - at : 30});
        }
        seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_RECORD, .tick = 502, .bytes = payload, .size = 6});
        seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_STATE, .number = 1, .tick = 502, .bytes = payload, .size = 8});
        if (s >= 3) {
            seed_msg((coop_wire_msg_t){.kind = COOP_WIRE_LEFT, .seat = 2, .reason = 1});
        }
        seed_bytes[seed_size++] = 3;
        seed_tick(3);
        fuzz_seed_write("coop_session", index++, seed_bytes, seed_size);
    }
}

int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
    for (uint32_t i = 0; i < BASELINE_MAX; i++) {
        baseline[i] = (uint8_t)(i * 31u);
    }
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
    static run_t r;
    if (!open_run(&r, data[0])) {
        close_run(&r);
        return 0;
    }
    size_t at = 1;
    for (uint32_t steps = 0; steps < STEPS_MAX && at < size; steps++) {
        uint8_t op = data[at++];
        switch (op % 4) {
        case 0:
        case 1: {
            if (at + 2 > size) {
                at = size;
                break;
            }
            uint32_t n = (uint32_t)(data[at] | (data[at + 1] << 8));
            at += 2;
            bool reliable = (op & 0x10u) != 0;
            uint32_t cap = reliable ? net_link_max_reliable(r.attacker.link) : net_link_max_unreliable(r.attacker.link);
            n %= cap + 1u;
            if (n > size - at) {
                n = (uint32_t)(size - at);
            }
            uint8_t lane = (uint8_t)((op >> 2) & 3u);
            if (n > 0 && !r.attacker.disconnected) {
                net_link_send(r.attacker.link, r.attacker.peer, lane, reliable ? NET_LINK_SEND_RELIABLE : NET_LINK_SEND_UNRELIABLE, data + at, n);
            }
            at += n;
            break;
        }
        case 2:
            tick(&r);
            break;
        default:
            honest_send(&r, (uint8_t)(at < size ? data[at] : 0));
            break;
        }
    }
    for (int i = 0; i < 3; i++) {
        tick(&r);
    }
    close_run(&r);
    return 0;
}
