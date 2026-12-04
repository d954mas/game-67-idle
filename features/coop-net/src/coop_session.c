#include "coop_session_internal.h"
#include "features/coop_net/coop_pace.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <process.h>
#define coop_process_id() ((uint64_t)_getpid())
#else
#include <unistd.h>
#define coop_process_id() ((uint64_t)getpid())
#endif

/* Times past this are a caller bug; below it a double keeps a time to better than a millisecond. */
#define COOP_TIME_MAX_S 1.0e12

static uint64_t mix64(uint64_t z) {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

uint64_t coop_session_player_key(void) {
    /* Drawn once: two windows started together still differ by process id and clock. */
    static uint64_t key;
    if (key == 0) {
        struct timespec now = {0};
        (void)timespec_get(&now, TIME_UTC);
        uint64_t seed = mix64(coop_process_id() ^ mix64((uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec));
        seed ^= mix64((uint64_t)(uintptr_t)&key ^ (uint64_t)clock());
        key = seed != 0 ? seed : 1;
    }
    return key;
}

net_link_lanes_t coop_session_lanes(void) {
    net_link_lanes_t lanes = {.count = COOP_LANE_COUNT};
    /* Records and state share the wire: a burst of records ahead of it would hold every state
       packet, and with it the acknowledgements, behind the burst. Records take most of it; the
       state needs only a guaranteed trickle to carry acknowledgements and heartbeats. */
    lanes.priority[COOP_LANE_RECORDS] = 0;
    lanes.priority[COOP_LANE_STATE] = 0;
    lanes.priority[COOP_LANE_BASELINE] = 1;
    lanes.weight[COOP_LANE_RECORDS] = COOP_LANE_WEIGHT_RECORDS;
    lanes.weight[COOP_LANE_STATE] = COOP_LANE_WEIGHT_STATE;
    lanes.weight[COOP_LANE_BASELINE] = COOP_LANE_WEIGHT_BASELINE;
    return lanes;
}

uint32_t coop_session_stall_rate_min(const coop_session_t *session, const struct coop_pace *pace) {
    if (!session || !pace || pace->config.interval_max == 0) {
        return 0;
    }
    /* One cycle of the slowest pace: one paced packet, plus the heartbeats the clock inserts when
       the cycle is longer than a heartbeat, which go on whole ticks. */
    const double tick_hz = (double)pace->config.tick_hz;
    const double cycle_ticks = (double)pace->config.interval_max;
    const double beat_ticks = ceil((double)COOP_HEARTBEAT_S * tick_hz);
    const double beats = beat_ticks >= 1.0 ? floor((cycle_ticks - 1.0) / beat_ticks) : 0.0;
    const double cycle_bytes = (double)pace->config.budget_min + (double)COOP_WIRE_STATE_BYTES + beats * (double)COOP_WIRE_STATE_BYTES;
    const double state_per_s = cycle_bytes * tick_hz / cycle_ticks;
    const double paced = ceil(state_per_s * (double)(COOP_LANE_WEIGHT_STATE + COOP_LANE_WEIGHT_RECORDS) / (double)COOP_LANE_WEIGHT_STATE);
    /* A link that sends a record whole holds the state behind all of it: one largest reliable
       message a heartbeat at the records' share. */
    const double record = ceil((double)session->reliable_max / (double)COOP_HEARTBEAT_S * (double)(COOP_LANE_WEIGHT_STATE + COOP_LANE_WEIGHT_RECORDS) /
                               (double)COOP_LANE_WEIGHT_RECORDS);
    /* The state packets the queue cap admits (the cap and the one that crosses it) carry one old
       acknowledgement, and the fresh one waits behind them: they must drain within a heartbeat at
       the state's share. */
    const double held = (double)coop_session_state_queue_max(session) + (double)net_link_max_unreliable(session->link);
    const double queued = ceil(held / (double)COOP_HEARTBEAT_S * (double)(COOP_LANE_WEIGHT_STATE + COOP_LANE_WEIGHT_RECORDS) / (double)COOP_LANE_WEIGHT_STATE);
    double path = paced > record ? paced : record;
    path = queued > path ? queued : path;
    return path >= (double)UINT32_MAX ? UINT32_MAX : (uint32_t)path;
}

const char *coop_close_name(uint32_t reason) {
    switch (reason) {
    case NET_LINK_REASON_NONE: return "none";
    case NET_LINK_REASON_REMOTE_CLOSE: return "remote close";
    case NET_LINK_REASON_TIMEOUT: return "timeout";
    case NET_LINK_REASON_REFUSED: return "refused";
    case NET_LINK_REASON_UNREACHABLE: return "unreachable";
    case NET_LINK_REASON_TRANSPORT: return "transport";
    case COOP_CLOSE_LEFT: return "left";
    case COOP_CLOSE_HOST_LEFT: return "host left";
    case COOP_CLOSE_VERSION: return "other session protocol";
    case COOP_CLOSE_BUILD: return "other build";
    case COOP_CLOSE_WORLD: return "other world";
    case COOP_CLOSE_FULL: return "full";
    case COOP_CLOSE_SHUT: return "shut";
    case COOP_CLOSE_FORMAT: return "protocol break";
    case COOP_CLOSE_HANDSHAKE: return "no hello";
    case COOP_CLOSE_KICKED: return "kicked";
    case COOP_CLOSE_REPLACED: return "replaced";
    case COOP_CLOSE_STALLED: return "stalled";
    case COOP_CLOSE_BACKLOG: return "backlog";
    case COOP_CLOSE_TIMEOUT: return "timeout";
    case COOP_CLOSE_NOT_INVITED: return "not invited";
    default: break;
    }
    if (reason >= COOP_CLOSE_GAME_FIRST && reason <= COOP_CLOSE_GAME_LAST) {
        return "game";
    }
    return "unknown";
}

// #region create and destroy

void coop_seat_reset(coop_seat_t *seat, uint32_t tick_hz) {
    uint8_t *baseline = seat->baseline;
    memset(seat, 0, sizeof(*seat));
    seat->baseline = baseline;
    coop_send_window_reset(&seat->send);
    coop_recv_window_reset(&seat->recv);
    coop_rtt_reset(&seat->rtt);
    /* Give-up after two heartbeats: a game that sends a record now and then keeps its claim
       between tries. Hold limit of one: a class the link keeps refusing holds the state, and with
       it the heartbeat, back no longer than a heartbeat after the state's turn would come. */
    coop_slots_reset(&seat->slots, 2.0 * (double)COOP_HEARTBEAT_S, (double)COOP_HEARTBEAT_S);
}

const char *coop_session_config_error(const coop_session_config_t *config, bool host) {
    if (!config || !config->link) {
        return "no config or no link";
    }
    if (net_link_lane_count(config->link) != COOP_LANE_COUNT) {
        return "the link does not have the session's lanes";
    }
    if (host && (config->tick_hz < 1 || config->tick_hz > COOP_WIRE_TICK_HZ_MAX)) {
        return "tick_hz out of range";
    }
    if (host && (config->seats < 1 || config->seats > COOP_SEATS_MAX)) {
        return "seats out of range";
    }
    if (config->world_key_size > COOP_WORLD_KEY_MAX || (config->world_key_size > 0 && !config->world_key)) {
        return "world key too large or missing";
    }
    if (!isfinite(config->handshake_timeout_s) || config->handshake_timeout_s < 0.0F) {
        return "handshake_timeout_s out of range";
    }
    if (!(config->silence_timeout_s == 0.0F || (config->silence_timeout_s >= COOP_SILENCE_TIMEOUT_MIN_S && config->silence_timeout_s <= 3600.0F))) {
        return "silence_timeout_s out of range";
    }
    const float silence = config->silence_timeout_s > 0.0F ? config->silence_timeout_s : COOP_SILENCE_TIMEOUT_DEFAULT_S;
    const float link_timeout = net_link_timeout_s(config->link);
    if (link_timeout > 0.0F && !(silence < link_timeout)) {
        return "silence_timeout_s must be below the link's timeout: open the link with a longer one";
    }
    /* A hello with the largest world key and an empty state packet must fit. */
    if (net_link_max_reliable(config->link) < COOP_WIRE_HELLO_BYTES + COOP_WORLD_KEY_MAX || net_link_max_unreliable(config->link) <= COOP_WIRE_STATE_BYTES) {
        return "the link's message limits are too small";
    }
    /* A baseline piece in flight and a record beside it, with room to spare: a reliable send the
       link answers FULL closes the guest, so an honest one must never meet it. */
    const uint32_t largest = net_link_max_reliable(config->link) < COOP_RELIABLE_CAP ? net_link_max_reliable(config->link) : (uint32_t)COOP_RELIABLE_CAP;
    const uint32_t capacity = net_link_reliable_capacity(config->link);
    if (capacity > 0 && (uint64_t)capacity < 3ULL * largest) {
        return "the link's reliable capacity holds fewer than three largest messages";
    }
    if (capacity > 0 && (uint64_t)capacity < (uint64_t)COOP_SESSION_RESERVE + largest) {
        return "the link's reliable capacity holds no largest message beside the session's reserve";
    }
    return NULL;
}

static coop_session_t *create(const coop_session_config_t *config, bool host, uint32_t baseline_buffers) {
    uint64_t wanted = (uint64_t)config->baseline_max * baseline_buffers;
    if (wanted != (uint64_t)(size_t)wanted) {
        return NULL;
    }
    coop_session_t *session = calloc(1, sizeof(*session));
    if (!session) {
        return NULL;
    }
    session->link = config->link;
    session->host = host;
    session->build_key = config->build_key;
    session->world_key_size = config->world_key_size;
    if (config->world_key_size > 0) {
        memcpy(session->world_key, config->world_key, config->world_key_size);
    }
    session->baseline_max = config->baseline_max;
    session->handshake_timeout_s = config->handshake_timeout_s > 0.0F ? (double)config->handshake_timeout_s : COOP_HANDSHAKE_TIMEOUT_DEFAULT_S;
    session->tick_hz = host ? config->tick_hz : 0;
    session->tick = config->tick;
    session->rtt_samples_ok = true;
    session->idle_ticks = 1;
    session->silence_timeout_s = config->silence_timeout_s > 0.0F ? (double)config->silence_timeout_s : (double)COOP_SILENCE_TIMEOUT_DEFAULT_S;
    session->state_per_tick_max = config->state_per_tick_max > 0 ? config->state_per_tick_max : (uint32_t)COOP_STATE_PER_TICK_DEFAULT;
    session->open = true;
    session->own_seat = COOP_SEAT_NONE;
    session->handshake_rtt_s = -1.0;
    uint32_t reliable = net_link_max_reliable(config->link);
    session->reliable_max = reliable < COOP_RELIABLE_CAP ? reliable : COOP_RELIABLE_CAP;
    session->reserve_bytes = COOP_SESSION_RESERVE;
    session->outbox_max = COOP_OUTBOX_MAX;
    uint32_t unreliable = net_link_max_unreliable(config->link);
    session->scratch_size = unreliable > session->reliable_max ? unreliable : session->reliable_max;
    session->scratch = malloc(session->scratch_size);
    size_t baseline_bytes = (size_t)wanted;
    uint8_t *baselines = baseline_bytes > 0 ? malloc(baseline_bytes) : NULL;
    if (!session->scratch || (baseline_bytes > 0 && !baselines)) {
        free(session->scratch);
        free(baselines);
        free(session);
        return NULL;
    }
    for (uint32_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        coop_seat_reset(&session->seat[seat], session->tick_hz);
    }
    if (host) {
        for (uint32_t seat = 1; seat <= baseline_buffers; seat++) {
            session->seat[seat].baseline = baselines + (size_t)(seat - 1) * config->baseline_max;
        }
    } else {
        session->baseline_in = baselines;
    }
    return session;
}

coop_session_t *coop_session_host(const coop_session_config_t *config) {
    if (coop_session_config_error(config, true)) {
        return NULL;
    }
    uint32_t buffers = config->baseline_max > 0 ? config->seats - 1 : 0;
    coop_session_t *session = create(config, true, buffers);
    if (!session) {
        return NULL;
    }
    session->seats = (uint8_t)config->seats;
    session->keep_seats = config->keep_seats;
    session->seat[COOP_SEAT_HOST].seated = true;
    return session;
}

coop_session_t *coop_session_join(const coop_session_config_t *config) {
    if (coop_session_config_error(config, false)) {
        return NULL;
    }
    coop_session_t *session = create(config, false, config->baseline_max > 0 ? 1 : 0);
    if (!session) {
        return NULL;
    }
    session->player_key = config->player_key;
    if (config->baseline_max > 0) {
        /* One largest record behind the open cut's own entry. */
        uint32_t floor = coop_session_record_max(session) + 2U * COOP_HOLD_ENTRY_BYTES;
        uint32_t cap = config->record_hold_max > 0 ? config->record_hold_max : config->baseline_max;
        session->hold.cap = cap > floor ? cap : floor;
        session->hold.bytes = malloc(session->hold.cap);
        if (!session->hold.bytes) {
            free(session->baseline_in);
            free(session->scratch);
            free(session);
            return NULL;
        }
    }
    session->seats = 0;
    session->phase = COOP_GUEST_CONNECTING;
    session->seat[COOP_SEAT_HOST].seated = true;
    return session;
}

void coop_session_destroy(coop_session_t *session) {
    if (!session) {
        return;
    }
    if (session->host) {
        coop_host_destroy(session);
        free(session->seat[1].baseline);
    } else {
        coop_guest_destroy(session);
        free(session->baseline_in);
        free(session->hold.bytes);
    }
    free(session->scratch);
    free(session);
}

// #endregion

// #region seats and roles

bool coop_session_is_host(const coop_session_t *session) { return session && session->host; }

uint8_t coop_session_seat(const coop_session_t *session) {
    if (!session) {
        return COOP_SEAT_NONE;
    }
    if (session->host) {
        return COOP_SEAT_HOST;
    }
    return session->phase == COOP_GUEST_SEATED ? session->own_seat : (uint8_t)COOP_SEAT_NONE;
}

uint32_t coop_session_seats(const coop_session_t *session) { return session ? session->seats : 0; }

uint32_t coop_session_tick_hz(const coop_session_t *session) { return session ? session->tick_hz : 0; }

bool coop_session_set_world_key(coop_session_t *session, const void *world_key, uint32_t size) {
    if (!session || !session->host || size > COOP_WORLD_KEY_MAX || (size > 0 && !world_key)) {
        return false;
    }
    if (size > 0) {
        memcpy(session->world_key, world_key, size);
    }
    session->world_key_size = size;
    return true;
}

bool coop_session_seated(const coop_session_t *session, uint8_t seat) {
    if (!session || seat >= COOP_SEATS_MAX) {
        return false;
    }
    if (seat == COOP_SEAT_HOST) {
        return true;
    }
    if (!session->host && seat == session->own_seat) {
        return session->phase == COOP_GUEST_SEATED;
    }
    return session->seat[seat].seated;
}

void coop_session_set_open(coop_session_t *session, bool open) {
    if (session && session->host) {
        session->open = open;
    }
}

void coop_session_kick(coop_session_t *session, uint8_t seat, uint32_t reason) {
    if (!session || !session->host || seat == COOP_SEAT_HOST || seat >= session->seats || !session->seat[seat].seated) {
        return;
    }
    coop_host_leave(session, seat, reason, reason, true, true);
}

bool coop_session_free_seat(coop_session_t *session, uint8_t seat) {
    return session && session->host && seat != COOP_SEAT_HOST && seat < session->seats && coop_host_free_seat(session, seat);
}

bool coop_session_holds(const coop_session_t *session, uint64_t identity) {
    if (!session || !session->host || identity == 0) {
        return false;
    }
    for (uint32_t seat = 1; seat < session->seats && seat < COOP_SEATS_MAX; seat++) {
        const coop_seat_t *s = &session->seat[seat];
        if ((s->seated || s->kept) && s->identity == identity) {
            return true;
        }
    }
    return false;
}

/* The path a send or a measurement of `seat` uses, or NULL. */
static coop_seat_t *path_of(const coop_session_t *session, uint8_t seat) {
    if (session->host) {
        if (seat == COOP_SEAT_HOST || seat >= session->seats || !session->seat[seat].seated) {
            return NULL;
        }
        return (coop_seat_t *)&session->seat[seat];
    }
    if (seat != COOP_SEAT_HOST || session->phase != COOP_GUEST_SEATED) {
        return NULL;
    }
    return (coop_seat_t *)&session->seat[COOP_SEAT_HOST];
}

// #endregion

// #region time

void coop_session_set_time(coop_session_t *session, double now_s) {
    if (!session || !isfinite(now_s) || now_s > COOP_TIME_MAX_S || now_s < -COOP_TIME_MAX_S || (session->time_set && now_s < session->now_s)) {
        return;
    }
    double gap_max = COOP_RTT_GAP_S;
    if (session->tick_hz > 0 && 3.0 / (double)session->tick_hz > gap_max) {
        gap_max = 3.0 / (double)session->tick_hz;
    }
    /* Measured from the last poll that emptied the queue: a loop that keeps its clock and its
       sends going but stops reading would otherwise take its own wait for a round trip. */
    session->rtt_samples_ok = !session->drained || now_s - session->drained_s <= gap_max;
    /* The allowance of state packets grows with this side's own time: after its own stall the
       link holds that stall's packets, all of them honest, and the newest of them come last.
       The first call measures nothing: the clock's origin is any. */
    if (session->time_set) {
        double ticks = (now_s - session->now_s) * (double)(session->tick_hz > 0 ? session->tick_hz : 1U);
        double refill = fmin(ticks * (double)session->state_per_tick_max, 1.0e12);
        double burst = (double)session->state_per_tick_max * (double)COOP_STATE_BURST_TICKS;
        double most = refill > burst ? refill : burst;
        for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
            coop_seat_t *path = &session->seat[seat];
            path->state_credit = fmin(path->state_credit + refill, most);
        }
    }
    session->time_set = true;
    session->now_s = now_s;
    if (session->host) {
        coop_host_set_time(session);
    } else {
        coop_guest_set_time(session);
    }
}

uint32_t coop_session_tick(const coop_session_t *session) { return session ? session->tick : 0; }

void coop_seat_slots_look(const coop_session_t *session, coop_seat_t *path) {
    coop_slots_due(&path->slots, COOP_SLOT_SESSION, path->outbox_count > 0);
    coop_slots_due(&path->slots, COOP_SLOT_STATE, session->now_s - path->state_sent_s >= (double)COOP_HEARTBEAT_S);
    coop_slots_overdue(&path->slots, path->greeted && path->overdue_refused_tick != session->tick + 1U &&
                                         session->now_s - path->state_sent_s >= 2.0 * (double)COOP_HEARTBEAT_S);
}

uint32_t coop_session_state_queue_max(const coop_session_t *session) { return session ? COOP_STATE_QUEUE_PACKETS * net_link_max_unreliable(session->link) : 0U; }

/* Whether the link holds back the queue cap or more of unreliable bytes to `path`'s peer, read
   at each send so one tick's own packets count. A link may also count what only waits for the
   tick's flush, which a path with room sends at once: past the cap, flush and read again. */
static bool state_queue_full(coop_session_t *session, const coop_seat_t *path) {
    const uint32_t cap = coop_session_state_queue_max(session);
    net_link_stats_t link;
    if (!net_link_stats(session->link, path->peer, &link) || link.pending_unreliable_bytes < cap) {
        return false;
    }
    net_link_flush(session->link);
    return net_link_stats(session->link, path->peer, &link) && link.pending_unreliable_bytes >= cap;
}

/* The link refused `path`'s state, or the session held it for the link's queue. */
static void state_refused(const coop_session_t *session, coop_seat_t *path) {
    if (path->slots.beat_overdue) {
        path->overdue_refused_tick = session->tick + 1U;
    }
    coop_slots_full(&path->slots, COOP_SLOT_STATE);
}

/* One empty state packet on `path`, on the state's turn: it takes a number only when the link
   takes it. */
static void heartbeat(coop_session_t *session, coop_seat_t *path) {
    if (state_queue_full(session, path)) {
        state_refused(session, path);
        coop_seat_slots_look(session, path);
        return;
    }
    coop_wire_msg_t msg = {.kind = COOP_WIRE_STATE, .number = path->send.next, .tick = session->tick};
    coop_recv_window_ack(&path->recv, session->now_s, &msg.has_ack, &msg.ack, &msg.ack_mask, &msg.ack_wait);
    uint32_t size = coop_wire_write(&msg, session->scratch, session->scratch_size);
    const net_link_send_result_t result = coop_session_link_send(session, path->peer, COOP_LANE_STATE, NET_LINK_SEND_UNRELIABLE, session->scratch, size);
    if (result == NET_LINK_SEND_OK) {
        coop_send_window_push(&path->send, session->now_s);
        path->idle = 0;
        path->state_sent_s = session->now_s;
        path->state_this_tick = true; /* whoever sent it, the tick has its packet */
        coop_slots_took(&path->slots, COOP_SLOT_STATE);
    } else if (result == NET_LINK_SEND_DROPPED || result == NET_LINK_SEND_FULL) {
        state_refused(session, path);
    }
    coop_seat_slots_look(session, path);
}

void coop_seat_beat_now(coop_session_t *session, coop_seat_t *path) {
    coop_seat_slots_look(session, path);
    if (path->slots.beat_due && coop_slots_ask(&path->slots, COOP_SLOT_STATE)) {
        heartbeat(session, path);
    }
}

/* Heartbeats in two passes around the baseline pieces: one due by the clock asks for the state's
   turn first, so a long baseline never silences the path; an idle one goes last, and only when
   it would hold back no one, since it would take the message slot freed for waiting work. The
   session's own messages waiting in an outbox go before both. */
static void heartbeats_due(coop_session_t *session) {
    for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        coop_seat_t *path = path_of(session, seat);
        if (path && !path->state_this_tick) {
            coop_seat_beat_now(session, path);
        }
    }
}

static void heartbeats_idle(coop_session_t *session) {
    for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        coop_seat_t *path = path_of(session, seat);
        if (!path) {
            continue;
        }
        if (path->state_this_tick) {
            path->idle = 0;
        } else {
            path->idle++;
            coop_seat_slots_look(session, path);
            if (!path->baseline_busy && path->idle >= coop_session_idle_limit(session) && coop_slots_free(&path->slots, COOP_SLOT_STATE)) {
                heartbeat(session, path);
            }
        }
        path->state_this_tick = false;
    }
}

bool coop_session_heard_all(const coop_session_t *session) { return session->drained && session->drained_s == session->now_s; }

void coop_seat_watch(coop_session_t *session, coop_seat_t *path) {
    path->watched = true;
    path->heard_s = path->acked_s = path->state_sent_s = session->now_s;
    path->state_credit = (double)session->state_per_tick_max * (double)COOP_STATE_BURST_TICKS;
}

uint32_t coop_session_idle_limit(const coop_session_t *session) {
    if (session->tick_hz == 0) {
        return 1U;
    }
    double beat = floor((double)COOP_HEARTBEAT_S * (double)session->tick_hz);
    uint32_t most = beat < 1.0 ? 1U : beat > (double)COOP_IDLE_TICKS_MAX ? (uint32_t)COOP_IDLE_TICKS_MAX : (uint32_t)beat;
    return session->idle_ticks < most ? session->idle_ticks : most;
}

double coop_session_gap_max(const coop_session_t *session) {
    return session->tick_hz > 0 && 3.0 / (double)session->tick_hz > COOP_RTT_GAP_S ? 3.0 / (double)session->tick_hz : COOP_RTT_GAP_S;
}

/* Judging needs this tick's polls to have emptied the link. Back from a stretch longer than a
   heartbeat this side did not judge (its own pause, or polls that never emptied the link) the
   peers' clocks start over: what they could not get through meanwhile is no silence and no stall
   of theirs. Slow frames shorter than a heartbeat are judged as usual. */
static bool may_judge(coop_session_t *session) {
    if (!coop_session_heard_all(session)) {
        return false;
    }
    bool resumed = session->judged && session->now_s - session->judged_s > (double)COOP_HEARTBEAT_S;
    session->judged = true;
    session->judged_s = session->now_s;
    if (!resumed) {
        return true;
    }
    for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        coop_seat_t *path = &session->seat[seat];
        if (path->watched) {
            path->heard_s = path->acked_s = session->now_s;
        }
    }
    return false;
}

bool coop_seat_silent(coop_session_t *session, coop_seat_t *path) {
    if (!path->watched) {
        coop_seat_watch(session, path);
    }
    return session->now_s - path->heard_s > session->silence_timeout_s;
}

void coop_session_end_tick(coop_session_t *session) {
    if (!session) {
        return;
    }
    coop_session_flush_outboxes(session, true);
    /* Claims left behind end before the heartbeat is decided, so it goes in the tick that ends
       them rather than a frame later. */
    for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        coop_seat_t *path = path_of(session, seat);
        if (path) {
            coop_slots_end_tick(&path->slots, session->now_s);
        }
    }
    heartbeats_due(session);
    if (session->host) {
        coop_host_feed_baselines(session);
    }
    heartbeats_idle(session);
    const bool judge = may_judge(session);
    if (session->host) {
        coop_host_end_tick(session, judge);
    } else {
        coop_guest_end_tick(session, judge);
    }
    net_link_flush(session->link);
    session->tick++;
}

void coop_session_set_idle_ticks(coop_session_t *session, uint32_t ticks) {
    if (session) {
        session->idle_ticks = ticks < 1 ? 1 : ticks > COOP_IDLE_TICKS_MAX ? (uint32_t)COOP_IDLE_TICKS_MAX : ticks;
    }
}

// #endregion

// #region events

void coop_session_push(coop_session_t *session, const coop_event_t *event) {
    /* Never full: see COOP_EVENT_QUEUE for the bound, which test_coop_session drives. */
    if (session->queue_count >= COOP_EVENT_QUEUE) {
        return;
    }
    session->queue[(session->queue_head + session->queue_count) % COOP_EVENT_QUEUE] = *event;
    session->queue_count++;
}

bool coop_session_poll(coop_session_t *session, coop_event_t *out) {
    if (!session || !out) {
        return false;
    }
    for (;;) {
        if (session->queue_count > 0) {
            *out = session->queue[session->queue_head];
            session->queue_head = (session->queue_head + 1) % COOP_EVENT_QUEUE;
            session->queue_count--;
            return true;
        }
        if (!session->host && session->phase == COOP_GUEST_CLOSED) {
            return false;
        }
        if (!session->host && coop_guest_release(session, out)) {
            return true;
        }
        if (session->batch_next >= session->batch_count) {
            session->batch_count = net_link_poll(session->link, session->batch, COOP_LINK_BATCH);
            session->batch_next = 0;
            if (session->batch_count == 0) {
                session->drained = true;
                session->drained_s = session->now_s;
                return false;
            }
        }
        const net_link_event_t *event = &session->batch[session->batch_next++];
        if (session->host) {
            coop_host_handle(session, event);
        } else {
            coop_guest_handle(session, event);
        }
    }
}

// #endregion

// #region sending

static coop_send_result_t from_link(net_link_send_result_t result) {
    switch (result) {
    case NET_LINK_SEND_OK: return COOP_SEND_OK;
    case NET_LINK_SEND_DROPPED: return COOP_SEND_DROPPED;
    case NET_LINK_SEND_FULL: return COOP_SEND_FULL;
    case NET_LINK_SEND_TOO_LARGE: return COOP_SEND_TOO_LARGE;
    case NET_LINK_SEND_NO_PEER: return COOP_SEND_NO_SEAT;
    case NET_LINK_SEND_INVALID: return COOP_SEND_INVALID;
    }
    return COOP_SEND_INVALID;
}

static coop_seat_t *path_of_peer(coop_session_t *session, net_link_peer_t peer) {
    if (peer == NET_LINK_PEER_NONE) {
        return NULL;
    }
    if (!session->host) {
        return peer == session->host_peer ? &session->seat[COOP_SEAT_HOST] : NULL;
    }
    for (uint8_t seat = 1; seat < session->seats; seat++) {
        if (session->seat[seat].seated && session->seat[seat].peer == peer) {
            return &session->seat[seat];
        }
    }
    return NULL;
}

net_link_send_result_t coop_session_link_send(coop_session_t *session, net_link_peer_t peer, uint8_t lane, uint32_t flags, const void *data,
                                              uint32_t size) {
    net_link_send_result_t result = net_link_send(session->link, peer, lane, flags, data, size);
    coop_seat_t *path = path_of_peer(session, peer);
    if (result == NET_LINK_SEND_OK && path && lane < COOP_LANE_COUNT) {
        path->sent_bytes[lane] += size;
    }
    return result;
}

void coop_session_count_in(coop_session_t *session, const net_link_event_t *event) {
    coop_seat_t *heard = path_of_peer(session, event->peer);
    if (heard) {
        if (!heard->watched) {
            coop_seat_watch(session, heard);
        }
        heard->heard_s = session->now_s;
    }
    coop_seat_t *path = path_of_peer(session, event->peer);
    if (path && event->lane < COOP_LANE_COUNT) {
        path->received_bytes[event->lane] += event->size;
    }
}

bool coop_session_room_for(const coop_session_t *session, net_link_peer_t peer, uint32_t size) {
    const uint64_t capacity = net_link_reliable_capacity(session->link);
    net_link_stats_t stats;
    if (capacity == 0 || !net_link_stats(session->link, peer, &stats)) {
        return true;
    }
    return (uint64_t)stats.pending_reliable_bytes + size + session->reserve_bytes <= capacity;
}

bool coop_session_send_session(coop_session_t *session, coop_seat_t *path, const coop_wire_msg_t *msg) {
    uint8_t lane = 0;
    bool reliable = false;
    uint32_t size = coop_wire_write(msg, session->scratch, session->scratch_size);
    if (size == 0 || size > COOP_OUTBOX_ENTRY_MAX || !coop_wire_route(msg->kind, &lane, &reliable) || !reliable) {
        return false;
    }
    coop_seat_slots_look(session, path);
    if (path->outbox_count == 0 && coop_slots_free(&path->slots, COOP_SLOT_SESSION) &&
        coop_session_link_send(session, path->peer, lane, NET_LINK_SEND_RELIABLE, session->scratch, size) == NET_LINK_SEND_OK) {
        coop_slots_took(&path->slots, COOP_SLOT_SESSION);
        return true;
    }
    if (path->outbox_count >= session->outbox_max) {
        return false;
    }
    coop_outbox_entry_t *entry = &path->outbox[(path->outbox_head + path->outbox_count) % COOP_OUTBOX_MAX];
    entry->lane = lane;
    entry->size = (uint16_t)size;
    memcpy(entry->bytes, session->scratch, size);
    path->outbox_count++;
    return true;
}

void coop_session_flush_outboxes(coop_session_t *session, bool beat) {
    for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        coop_seat_t *path = path_of(session, seat);
        if (!path) {
            continue; /* the host's own seat, a guest's view of the others, a guest not yet seated */
        }
        coop_seat_slots_look(session, path);
        /* An overdue state has the tick's first try. Inside a game's state send the game may
           still send a state on every path this tick, and its state takes that path's turn: the
           overdue heartbeat waits for end_tick, while the outbox still waits behind it. */
        if (beat && path->slots.beat_overdue) {
            coop_seat_beat_now(session, path);
        }
        while (path->outbox_count > 0 && coop_slots_ask(&path->slots, COOP_SLOT_SESSION)) {
            const coop_outbox_entry_t *entry = &path->outbox[path->outbox_head];
            if (coop_session_link_send(session, path->peer, entry->lane, NET_LINK_SEND_RELIABLE, entry->bytes, entry->size) != NET_LINK_SEND_OK) {
                break;
            }
            path->outbox_head = (uint8_t)((path->outbox_head + 1U) % COOP_OUTBOX_MAX);
            path->outbox_count--;
            path->greeting -= path->greeting > 0 ? 1U : 0U;
            coop_slots_took(&path->slots, COOP_SLOT_SESSION);
        }
        if (path->greeting == 0) {
            path->greeted = true;
        }
    }
}

bool coop_session_send_wire(coop_session_t *session, net_link_peer_t peer, const coop_wire_msg_t *msg) {
    uint8_t lane = 0;
    bool reliable = false;
    uint32_t size = coop_wire_write(msg, session->scratch, session->scratch_size);
    if (size == 0 || !coop_wire_route(msg->kind, &lane, &reliable)) {
        return false;
    }
    return coop_session_link_send(session, peer, lane, reliable ? NET_LINK_SEND_RELIABLE : NET_LINK_SEND_UNRELIABLE, session->scratch, size) == NET_LINK_SEND_OK;
}

uint32_t coop_session_state_max(const coop_session_t *session) { return session ? net_link_max_unreliable(session->link) - COOP_WIRE_STATE_BYTES : 0; }

uint32_t coop_session_record_max(const coop_session_t *session) { return session ? session->reliable_max - COOP_WIRE_RECORD_BYTES : 0; }

coop_send_result_t coop_session_send_state(coop_session_t *session, uint8_t seat, const void *data, uint32_t size, uint32_t *number) {
    if (!session || !data || size == 0) {
        return COOP_SEND_INVALID;
    }
    coop_seat_t *path = path_of(session, seat);
    if (!path) {
        return COOP_SEND_NO_SEAT;
    }
    if (size > coop_session_state_max(session)) {
        return COOP_SEND_TOO_LARGE;
    }
    coop_session_flush_outboxes(session, false);
    coop_seat_slots_look(session, path);
    if (!coop_slots_ask(&path->slots, COOP_SLOT_STATE)) {
        return COOP_SEND_DROPPED; /* the slot order holds the state back: it is replaced every tick */
    }
    /* Asked on the overdue turn: if this state does not go, the empty heartbeat still takes the
       turn now, as end_tick would have given it first. */
    const bool overdue = path->slots.beat_overdue && !path->slots.beat_jumped;
    if (state_queue_full(session, path)) {
        if (overdue) {
            heartbeat(session, path);
        } else {
            state_refused(session, path); /* a packet queued behind more would carry a stale acknowledgement */
        }
        return COOP_SEND_DROPPED;
    }
    coop_wire_msg_t msg = {.kind = COOP_WIRE_STATE, .number = path->send.next, .tick = session->tick, .bytes = data, .size = size};
    coop_recv_window_ack(&path->recv, session->now_s, &msg.has_ack, &msg.ack, &msg.ack_mask, &msg.ack_wait);
    uint32_t wire_size = coop_wire_write(&msg, session->scratch, session->scratch_size);
    if (wire_size == 0) {
        if (overdue) {
            heartbeat(session, path);
        }
        return COOP_SEND_TOO_LARGE;
    }
    net_link_send_result_t result = coop_session_link_send(session, path->peer, COOP_LANE_STATE, NET_LINK_SEND_UNRELIABLE, session->scratch, wire_size);
    if (result == NET_LINK_SEND_OK) {
        /* Only a transmitted packet takes a number: consecutive ones are always one apart, so the
           peer's acknowledgements read by continuity. */
        uint32_t sent = coop_send_window_push(&path->send, session->now_s);
        path->state_sent++;
        path->state_this_tick = true;
        path->state_sent_s = session->now_s;
        coop_slots_took(&path->slots, COOP_SLOT_STATE);
        if (number) {
            *number = sent;
        }
    } else if (overdue) {
        heartbeat(session, path); /* an empty packet may fit where the game's did not */
    } else if (result == NET_LINK_SEND_DROPPED || result == NET_LINK_SEND_FULL) {
        state_refused(session, path);
    }
    return from_link(result);
}

coop_send_result_t coop_session_send_record(coop_session_t *session, uint8_t seat, const void *data, uint32_t size) {
    if (!session || !data || size == 0) {
        return COOP_SEND_INVALID;
    }
    coop_seat_t *path = path_of(session, seat);
    if (!path) {
        return COOP_SEND_NO_SEAT;
    }
    if (size > coop_session_record_max(session)) {
        return COOP_SEND_TOO_LARGE;
    }
    coop_slots_want(&path->slots, COOP_SLOT_RECORD);
    coop_seat_beat_now(session, path);
    if (!coop_slots_ask(&path->slots, COOP_SLOT_RECORD)) {
        return COOP_SEND_FULL; /* not its turn: it keeps its claim on the next slot */
    }
    coop_wire_msg_t msg = {.kind = COOP_WIRE_RECORD, .tick = session->tick, .bytes = data, .size = size};
    uint32_t wire_size = coop_wire_write(&msg, session->scratch, session->scratch_size);
    if (wire_size == 0) {
        coop_slots_drop(&path->slots, COOP_SLOT_RECORD);
        return COOP_SEND_TOO_LARGE;
    }
    if (!coop_session_room_for(session, path->peer, wire_size)) {
        coop_slots_drop(&path->slots, COOP_SLOT_RECORD);
        return COOP_SEND_FULL; /* into the session's reserve: short of bytes, not of a slot */
    }
    net_link_send_result_t result = coop_session_link_send(session, path->peer, COOP_LANE_RECORDS, NET_LINK_SEND_RELIABLE, session->scratch, wire_size);
    if (result == NET_LINK_SEND_OK) {
        coop_slots_took(&path->slots, COOP_SLOT_RECORD);
    } else if (result == NET_LINK_SEND_FULL) {
        coop_slots_full(&path->slots, COOP_SLOT_RECORD);
    } else {
        coop_slots_drop(&path->slots, COOP_SLOT_RECORD);
    }
    return from_link(result);
}

coop_send_result_t coop_session_send_baseline(coop_session_t *session, uint8_t seat, const void *data, uint32_t size) {
    if (!session || !session->host || !data || size == 0) {
        return COOP_SEND_INVALID;
    }
    coop_seat_t *path = path_of(session, seat);
    if (!path) {
        return COOP_SEND_NO_SEAT;
    }
    if (size > session->baseline_max || size > path->accept_baseline) {
        return COOP_SEND_TOO_LARGE;
    }
    if (path->baseline_busy) {
        return COOP_SEND_FULL;
    }
    coop_wire_msg_t cut = {.kind = COOP_WIRE_CUT};
    if (!coop_session_send_session(session, path, &cut)) {
        coop_host_leave(session, seat, COOP_CLOSE_STALLED, COOP_CLOSE_STALLED, true, false);
        return COOP_SEND_FULL;
    }
    memcpy(path->baseline, data, size);
    path->baseline_busy = true;
    path->baseline_size = size;
    path->baseline_sent = 0;
    path->baseline_tick = session->tick;
    return COOP_SEND_OK;
}

bool coop_session_baseline_progress(const coop_session_t *session, uint8_t seat, uint32_t *done, uint32_t *total) {
    if (!session || !done || !total) {
        return false;
    }
    if (session->host) {
        const coop_seat_t *path = path_of(session, seat);
        if (!path || !path->baseline_busy) {
            return false;
        }
        *done = path->baseline_sent;
        *total = path->baseline_size;
        return true;
    }
    if (seat != COOP_SEAT_HOST || session->phase == COOP_GUEST_CLOSED || !(session->baseline_open || session->baseline_whole != 0)) {
        return false;
    }
    *done = session->baseline_got;
    *total = session->baseline_total;
    return true;
}

coop_packet_fate_t coop_session_packet_fate(const coop_session_t *session, uint8_t seat, uint32_t number) {
    const coop_seat_t *path = session ? path_of(session, seat) : NULL;
    return path ? coop_send_window_fate(&path->send, number) : COOP_PACKET_LOST;
}

// #endregion

// #region measurements

bool coop_session_seat_stats(const coop_session_t *session, uint8_t seat, coop_seat_stats_t *out) {
    const coop_seat_t *path = session ? path_of(session, seat) : NULL;
    if (!path || !out) {
        return false;
    }
    bool measured = path->rtt.samples > 0;
    float rtt_ms = measured ? (float)(path->rtt.smoothed * 1000.0) : -1.0F;
    if (!measured && !session->host && session->handshake_rtt_s >= 0.0) {
        rtt_ms = (float)(session->handshake_rtt_s * 1000.0);
    }
    *out = (coop_seat_stats_t){
        .rtt_ms = rtt_ms,
        .rtt_jitter_ms = measured ? (float)(path->rtt.deviation * 1000.0) : -1.0F,
        .loss = coop_send_window_loss(&path->send),
        .state_sent = path->state_sent,
        .state_received = path->state_received,
        .state_stale = path->state_stale,
        .state_flooded = path->state_flooded,
    };
    memcpy(out->sent_bytes, path->sent_bytes, sizeof(out->sent_bytes));
    memcpy(out->received_bytes, path->received_bytes, sizeof(out->received_bytes));
    net_link_stats_t link;
    if (net_link_stats(session->link, path->peer, &link)) {
        out->reliable_queued_bytes = link.pending_reliable_bytes;
        out->unreliable_queued_bytes = link.pending_unreliable_bytes;
    }
    return true;
}

void coop_session_stats(const coop_session_t *session, coop_session_stats_t *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->seat = COOP_SEAT_NONE;
    if (!session) {
        return;
    }
    out->host = session->host;
    out->seat = coop_session_seat(session);
    out->tick = session->tick;
    for (uint8_t seat = 0; seat < COOP_SEATS_MAX; seat++) {
        out->path[seat] = coop_session_seat_stats(session, seat, &out->seats[seat]);
    }
}

net_link_peer_t coop_session_peer(const coop_session_t *session, uint8_t seat) {
    if (!session || seat >= COOP_SEATS_MAX) {
        return NET_LINK_PEER_NONE;
    }
    if (session->host) {
        return seat != COOP_SEAT_HOST && session->seat[seat].seated ? session->seat[seat].peer : NET_LINK_PEER_NONE;
    }
    bool connected = session->phase == COOP_GUEST_GREETING || session->phase == COOP_GUEST_SEATED;
    return seat == COOP_SEAT_HOST && connected ? session->host_peer : NET_LINK_PEER_NONE;
}

// #endregion

// #region state packets on one path

void coop_seat_take_state(coop_session_t *session, coop_seat_t *seat, const coop_wire_msg_t *msg, uint8_t seat_index) {
    if (seat->state_credit < 1.0) {
        if (seat->state_flooded < UINT32_MAX) {
            seat->state_flooded++;
        }
        return;
    }
    seat->state_credit -= 1.0;
    /* Only a packet newer than every earlier one of the peer's, and one the receive window takes
       by its number and its tick, speaks for the peer's acknowledgements: a reordered one carries
       an older word. */
    if (coop_recv_window_accept(&seat->recv, msg->number, msg->tick, session->now_s) != COOP_RECV_NEW) {
        seat->state_stale++;
        return;
    }
    const bool newest_from_peer = seat->recv.newest == msg->number; /* a restart by tick included */
    if (msg->has_ack && newest_from_peer) {
        /* Progress: the acknowledgement names a packet this side sent, newer than the newest
           acknowledged so far. */
        const bool sent_it = coop_send_window_sent(&seat->send, msg->ack);
        if (sent_it && (!seat->ack_known || (int32_t)(msg->ack - seat->ack_newest) > 0)) {
            seat->ack_known = true;
            seat->ack_newest = msg->ack;
            seat->acked_s = session->now_s;
        }
        double sample = coop_send_window_ack(&seat->send, msg->ack, msg->ack_mask, msg->ack_wait, session->now_s);
        if (sample >= 0.0 && session->rtt_samples_ok) {
            coop_rtt_sample(&seat->rtt, sample);
        }
    }
    if (msg->size == 0) {
        return;
    }
    seat->state_received++;
    coop_event_t event = {.type = COOP_EVENT_STATE, .seat = seat_index, .tick = msg->tick, .data = msg->bytes, .size = msg->size};
    coop_session_push(session, &event);
}

// #endregion
