#include "coop_session_internal.h"

#include <string.h>

/* The host: peers waiting for their hello, the handshake, seats, notices to the other guests
   and the baselines it cuts into pieces. */

static uint8_t seat_of_peer(const coop_session_t *session, net_link_peer_t peer) {
    for (uint8_t seat = 1; seat < session->seats; seat++) {
        if (session->seat[seat].seated && session->seat[seat].peer == peer) {
            return seat;
        }
    }
    return COOP_SEAT_NONE;
}

static int pending_of_peer(const coop_session_t *session, net_link_peer_t peer) { return coop_pending_find(session->pending, peer); }

static void drop_pending(coop_session_t *session, int slot, uint32_t reason) {
    net_link_close(session->link, session->pending[slot].peer, reason);
    session->pending[slot] = (coop_pending_t){0};
}

/* Sends `msg` to every seated guest but `except`; a guest whose queue refuses it is closed,
   since its view of the seats would differ from the host's from then on. */
static void tell_guests(coop_session_t *session, uint8_t except, const coop_wire_msg_t *msg) {
    uint32_t stalled = 0;
    for (uint8_t seat = 1; seat < session->seats; seat++) {
        if (seat != except && session->seat[seat].seated && !coop_session_send_wire(session, session->seat[seat].peer, msg)) {
            stalled |= 1U << seat;
        }
    }
    for (uint8_t seat = 1; seat < session->seats; seat++) {
        if ((stalled & (1U << seat)) && session->seat[seat].seated) {
            coop_host_leave(session, seat, COOP_CLOSE_STALLED, COOP_CLOSE_STALLED, true, false);
        }
    }
}

/* An empty seat, kept for that player when the session keeps seats; identity zero cannot be
   told from another nameless player, so it is never kept. */
static void vacate(coop_session_t *session, coop_seat_t *path, bool keep) {
    uint64_t identity = path->identity;
    uint64_t player_key = path->player_key;
    coop_seat_reset(path, session->tick_hz);
    if (keep && session->keep_seats && identity != 0) {
        path->kept = true;
        path->identity = identity;
        path->player_key = player_key;
    }
}

void coop_host_leave(coop_session_t *session, uint8_t seat, uint32_t reason, uint32_t told, bool close_link, bool kick) {
    coop_seat_t *path = &session->seat[seat];
    if (close_link) {
        net_link_close(session->link, path->peer, reason);
    }
    coop_event_t event = {.type = COOP_EVENT_SEAT_LEFT, .seat = seat, .identity = path->identity, .reason = reason};
    vacate(session, path, !kick);
    event.kept = path->kept;
    coop_session_push(session, &event);
    coop_wire_msg_t notice = {.kind = COOP_WIRE_LEFT, .seat = seat, .reason = told};
    tell_guests(session, COOP_SEAT_NONE, &notice);
}

/* What the other guests hear when a guest's own connection ends: link reasons as they are, a
   guest's own app code only when it is LEFT or a game code, since a guest could otherwise
   pass itself off as kicked or replaced. */
static uint32_t told_of(uint32_t reason) {
    bool app = reason >= NET_LINK_REASON_APP_FIRST && reason <= NET_LINK_REASON_APP_LAST;
    bool game = reason >= COOP_CLOSE_GAME_FIRST && reason <= COOP_CLOSE_GAME_LAST;
    return app && reason != COOP_CLOSE_LEFT && !game ? (uint32_t)COOP_CLOSE_LEFT : reason;
}

bool coop_host_free_seat(coop_session_t *session, uint8_t seat) {
    coop_seat_t *path = &session->seat[seat];
    if (!path->kept) {
        return false;
    }
    coop_seat_reset(path, session->tick_hz);
    return true;
}

/* The seat of this player, seated or kept. Identity zero is a transport that could not tell who
   connected: it never takes a seat over. */
static uint8_t returning_seat(const coop_session_t *session, uint64_t identity, uint64_t player_key) {
    if (identity == 0) {
        return COOP_SEAT_NONE;
    }
    for (uint8_t seat = 1; seat < session->seats; seat++) {
        const coop_seat_t *path = &session->seat[seat];
        if ((path->seated || path->kept) && path->identity == identity && path->player_key == player_key) {
            return seat;
        }
    }
    return COOP_SEAT_NONE;
}

static uint8_t open_seat(const coop_session_t *session) {
    for (uint8_t seat = 1; seat < session->seats; seat++) {
        if (!session->seat[seat].seated && !session->seat[seat].kept) {
            return seat;
        }
    }
    return COOP_SEAT_NONE;
}

/* Welcome and roster for the newcomer: false when its queue refused them. */
static bool welcome(coop_session_t *session, uint8_t seat) {
    net_link_peer_t peer = session->seat[seat].peer;
    coop_wire_msg_t msg = {
        .kind = COOP_WIRE_WELCOME,
        .seat = seat,
        .seats = session->seats,
        .tick = session->tick,
        .tick_hz = session->tick_hz,
        .bytes = session->world_key,
        .size = session->world_key_size,
    };
    if (!coop_session_send_wire(session, peer, &msg)) {
        return false;
    }
    for (uint8_t other = 0; other < session->seats; other++) {
        const coop_seat_t *path = &session->seat[other];
        if (other == seat || !path->seated) {
            continue;
        }
        coop_wire_msg_t notice = {.kind = COOP_WIRE_JOINED, .seat = other, .identity = path->identity};
        if (!coop_session_send_wire(session, peer, &notice)) {
            return false;
        }
    }
    return true;
}

static void greet(coop_session_t *session, int slot, const coop_wire_msg_t *hello) {
    coop_pending_t pending = session->pending[slot];
    if (hello->protocol != COOP_SESSION_PROTOCOL) {
        drop_pending(session, slot, COOP_CLOSE_VERSION);
        return;
    }
    if (hello->build_key != session->build_key) {
        drop_pending(session, slot, COOP_CLOSE_BUILD);
        return;
    }
    uint8_t returning = returning_seat(session, pending.identity, hello->player_key);
    if (!session->open && returning == COOP_SEAT_NONE) {
        drop_pending(session, slot, COOP_CLOSE_SHUT);
        return;
    }
    if (hello->size > 0 && (hello->size != session->world_key_size || memcmp(hello->bytes, session->world_key, hello->size) != 0)) {
        drop_pending(session, slot, COOP_CLOSE_WORLD);
        return;
    }
    uint8_t seat = returning != COOP_SEAT_NONE ? returning : open_seat(session);
    if (seat == COOP_SEAT_NONE) {
        drop_pending(session, slot, COOP_CLOSE_FULL);
        return;
    }
    session->pending[slot] = (coop_pending_t){0};
    if (returning != COOP_SEAT_NONE && session->seat[seat].seated) {
        coop_host_leave(session, seat, COOP_CLOSE_REPLACED, COOP_CLOSE_REPLACED, true, false);
    }
    coop_seat_t *path = &session->seat[seat];
    coop_seat_reset(path, session->tick_hz);
    coop_seat_watch(session, path);
    path->seated = true;
    path->peer = pending.peer;
    path->identity = pending.identity;
    path->player_key = hello->player_key;
    path->accept_baseline = hello->baseline_max;
    if (!welcome(session, seat)) {
        net_link_close(session->link, pending.peer, COOP_CLOSE_STALLED);
        /* A newcomer the game never saw keeps nothing; a returning player keeps its seat. */
        vacate(session, path, returning != COOP_SEAT_NONE);
        return;
    }
    coop_event_t event = {.type = COOP_EVENT_SEAT_JOINED, .seat = seat, .identity = path->identity, .player_key = path->player_key};
    coop_session_push(session, &event);
    coop_wire_msg_t notice = {.kind = COOP_WIRE_JOINED, .seat = seat, .identity = path->identity};
    tell_guests(session, seat, &notice);
}

/* The peer pushed out of the waiting table is closed with HANDSHAKE, so FULL only ever means
   that every seat is taken. */
static void connected(coop_session_t *session, const net_link_event_t *event) {
    if (seat_of_peer(session, event->peer) != COOP_SEAT_NONE || pending_of_peer(session, event->peer) >= 0) {
        return;
    }
    net_link_peer_t pushed = coop_pending_admit(session->pending, event->peer, event->identity, session->now_s);
    if (pushed != NET_LINK_PEER_NONE) {
        net_link_close(session->link, pushed, COOP_CLOSE_HANDSHAKE);
    }
}

static void seated_message(coop_session_t *session, uint8_t seat, const net_link_event_t *event) {
    coop_wire_msg_t msg;
    if (!coop_wire_parse(event->data, event->size, event->lane, event->reliable, false, &msg) || msg.kind == COOP_WIRE_HELLO) {
        coop_host_leave(session, seat, COOP_CLOSE_FORMAT, COOP_CLOSE_FORMAT, true, false);
        return;
    }
    if (msg.kind == COOP_WIRE_RECORD) {
        coop_event_t record = {.type = COOP_EVENT_RECORD, .seat = seat, .tick = msg.tick, .data = msg.bytes, .size = msg.size};
        coop_session_push(session, &record);
        return;
    }
    coop_seat_take_state(session, &session->seat[seat], &msg, seat);
}

void coop_host_handle(coop_session_t *session, const net_link_event_t *event) {
    uint8_t seat = seat_of_peer(session, event->peer);
    int slot = seat == COOP_SEAT_NONE ? pending_of_peer(session, event->peer) : -1;
    switch (event->type) {
    case NET_LINK_EVENT_CONNECTED:
        connected(session, event);
        return;
    case NET_LINK_EVENT_DISCONNECTED:
        if (seat != COOP_SEAT_NONE) {
            coop_host_leave(session, seat, event->reason, told_of(event->reason), false, false);
        } else if (slot >= 0) {
            session->pending[slot] = (coop_pending_t){0};
        }
        return;
    case NET_LINK_EVENT_MESSAGE:
        if (seat != COOP_SEAT_NONE) {
            coop_session_count_in(session, event);
            seated_message(session, seat, event);
        } else if (slot >= 0) {
            coop_wire_msg_t msg;
            if (!coop_wire_parse(event->data, event->size, event->lane, event->reliable, false, &msg) || msg.kind != COOP_WIRE_HELLO) {
                drop_pending(session, slot, COOP_CLOSE_FORMAT);
            } else {
                greet(session, slot, &msg);
            }
        }
        return;
    }
}

/* One look at a guest's reliable queue, when all that was handed over before is on the wire:
   it moved when it was empty at either look or when less of it is left than was handed over
   in between. A queue the guest never had a chance to take from has no age. */
static void sample_reliable(coop_session_t *session, coop_seat_t *path, bool own_gap) {
    net_link_stats_t stats;
    if (!net_link_stats(session->link, path->peer, &stats)) {
        return;
    }
    const uint64_t sent = path->sent_bytes[COOP_LANE_RECORDS] + path->sent_bytes[COOP_LANE_BASELINE];
    const uint64_t pending = stats.pending_reliable_bytes;
    const bool moved = pending == 0 || path->reliable_pending_seen == 0 || (uint64_t)path->reliable_pending_seen + (sent - path->reliable_sent_seen) > pending;
    if (own_gap || !path->reliable_sampled || moved) {
        path->reliable_moved_s = session->now_s;
    }
    path->reliable_sampled = true;
    path->reliable_pending_seen = stats.pending_reliable_bytes;
    path->reliable_sent_seen = sent;
}

void coop_host_set_time(coop_session_t *session, bool own_gap) {
    for (int slot = 0; slot < COOP_PENDING_MAX; slot++) {
        if (session->pending[slot].peer != NET_LINK_PEER_NONE && session->now_s - session->pending[slot].since_s > session->handshake_timeout_s) {
            drop_pending(session, slot, COOP_CLOSE_HANDSHAKE);
        }
    }
    for (uint8_t seat = 1; seat < session->seats; seat++) {
        coop_seat_t *path = &session->seat[seat];
        if (path->seated && path->watched) {
            sample_reliable(session, path, own_gap);
        }
    }
}

/* The byte judgement holds where the link's queue has room for three largest messages: past
   two largest short of its capacity the next record could meet FULL. */
static uint64_t stall_bytes(const coop_session_t *session) {
    const uint64_t capacity = net_link_reliable_capacity(session->link);
    const uint64_t room = 2ULL * session->reliable_max;
    return capacity >= room + session->reliable_max ? capacity - room : 0;
}

/* Hands the next pieces of a baseline to the link while it keeps little of it queued. */
static void feed_baseline(coop_session_t *session, coop_seat_t *path) {
    uint32_t piece_room = session->reliable_max;
    while (path->baseline_busy) {
        bool first = path->baseline_sent == 0;
        uint32_t header = first ? COOP_WIRE_BASELINE_FIRST_BYTES : COOP_WIRE_BASELINE_PIECE_BYTES;
        uint32_t chunk = path->baseline_size - path->baseline_sent;
        if (chunk > piece_room - header) {
            chunk = piece_room - header;
        }
        net_link_stats_t stats;
        if (!net_link_stats(session->link, path->peer, &stats)) {
            return;
        }
        /* Below the stall judgement's bytes by a largest message, so records still fit beside it. */
        uint64_t ceiling = COOP_BASELINE_IN_FLIGHT;
        const uint64_t judged = stall_bytes(session);
        if (judged > 0 && judged - session->reliable_max < ceiling) {
            ceiling = judged - session->reliable_max;
        }
        if (stats.pending_reliable_bytes > 0 && (uint64_t)stats.pending_reliable_bytes + header + chunk > ceiling) {
            return;
        }
        coop_wire_msg_t msg = {
            .kind = first ? COOP_WIRE_BASELINE_FIRST : COOP_WIRE_BASELINE_PIECE,
            .total = path->baseline_size,
            .tick = path->baseline_tick,
            .bytes = path->baseline + path->baseline_sent,
            .size = chunk,
        };
        if (!coop_session_send_wire(session, path->peer, &msg)) {
            return;
        }
        path->baseline_sent += chunk;
        if (path->baseline_sent == path->baseline_size) {
            path->baseline_busy = false;
        }
    }
}

/* A guest that takes nothing more of the reliable queue, judged on the queue as set_time saw it:
   bytes on the wire that did not move. Near the link's capacity it gets a grace of two round
   trips and a quarter second, the time an honest reader needs to acknowledge a burst, so the
   close comes before the next records meet FULL; below it, the silence timeout. */
static bool stalled(const coop_session_t *session, const coop_seat_t *path) {
    if (!path->reliable_sampled) {
        return false;
    }
    const double age = session->now_s - path->reliable_moved_s;
    const uint64_t judged = stall_bytes(session);
    const double rtt = path->rtt.samples > 0 ? path->rtt.smoothed : 0.125;
    if (judged > 0 && path->reliable_pending_seen > judged && age > 0.25 + 2.0 * rtt) {
        return true;
    }
    return age > session->silence_timeout_s;
}

/* A guest closed here never comes back to this loop: its seat is vacated at once. */
static void judge_guests(coop_session_t *session) {
    if (!coop_session_heard_all(session)) {
        return;
    }
    /* Back from a stretch it did not judge (its own stall, or polls that never emptied the
       link): what the guests could not answer meanwhile is no age of theirs. */
    double gap_max = session->tick_hz > 0 && 3.0 / (double)session->tick_hz > COOP_RTT_GAP_S ? 3.0 / (double)session->tick_hz : COOP_RTT_GAP_S;
    bool resumed = session->judged && session->now_s - session->judged_s > gap_max;
    session->judged = true;
    session->judged_s = session->now_s;
    for (uint8_t seat = 1; resumed && seat < session->seats; seat++) {
        session->seat[seat].reliable_moved_s = session->now_s;
    }
    for (uint8_t seat = 1; seat < session->seats; seat++) {
        coop_seat_t *path = &session->seat[seat];
        if (!path->seated) {
            continue;
        }
        if (coop_seat_silent(session, path)) {
            coop_host_leave(session, seat, COOP_CLOSE_TIMEOUT, COOP_CLOSE_TIMEOUT, true, false);
        } else if (stalled(session, path)) {
            coop_host_leave(session, seat, COOP_CLOSE_STALLED, COOP_CLOSE_STALLED, true, false);
        }
    }
}

void coop_host_end_tick(coop_session_t *session) {
    judge_guests(session);
    for (uint8_t seat = 1; seat < session->seats; seat++) {
        if (session->seat[seat].seated && session->seat[seat].baseline_busy) {
            feed_baseline(session, &session->seat[seat]);
        }
    }
}

void coop_host_destroy(coop_session_t *session) {
    for (uint8_t seat = 1; seat < session->seats; seat++) {
        if (session->seat[seat].seated) {
            net_link_close(session->link, session->seat[seat].peer, COOP_CLOSE_HOST_LEFT);
        }
    }
    for (int slot = 0; slot < COOP_PENDING_MAX; slot++) {
        if (session->pending[slot].peer != NET_LINK_PEER_NONE) {
            net_link_close(session->link, session->pending[slot].peer, COOP_CLOSE_HOST_LEFT);
        }
    }
}
