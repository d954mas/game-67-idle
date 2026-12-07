#include "coop_session_internal.h"

#include <string.h>

/* The guest: hello, welcome, the roster the host announces, and baselines put back together.
   The host's seat joins with the JOINED right behind the welcome on the record lane, and nothing
   of the host's reaches the game before it. Lanes do not wait for each other, so a state packet
   or a baseline may overtake that JOINED: state that early is dropped as if lost. A record or a
   CUT cannot overtake it on its own lane, so one before it is a break.

   A baseline goes out once it is whole and its CUT has been read; records read after a CUT whose
   baseline is not out yet are held, then follow it. The k-th CUT cuts the k-th baseline, both
   lanes keeping their order, so either may come first. The guest has room for one baseline:
   when the next one's first piece comes before a baseline's CUT was read, that baseline is
   replaced, and the records between its cut and the next, inside the newer one, are dropped. */

static void closed(coop_session_t *session, uint32_t reason) {
    coop_event_t event = {.type = COOP_EVENT_CLOSED, .seat = COOP_SEAT_HOST, .reason = reason};
    coop_session_push(session, &event);
    session->phase = COOP_GUEST_CLOSED;
    session->baseline_open = false;
    session->baseline_whole = 0;
    session->releasing = false;
    coop_hold_clear(&session->hold);
}

static void fatal(coop_session_t *session, uint32_t reason) {
    if (session->host_peer != NET_LINK_PEER_NONE) {
        net_link_close(session->link, session->host_peer, reason);
    }
    closed(session, reason);
}

/* The host's seat joined: its records, state and cuts may reach the game. */
static bool host_joined(const coop_session_t *session) {
    return session->phase == COOP_GUEST_SEATED && (session->roster & (1U << COOP_SEAT_HOST));
}

static bool holding(const coop_session_t *session) { return session->cuts_read > session->cuts_done; }

/* Every cut before `newer` is over: a held cut of a replaced baseline goes with its records. */
static void replace_cuts_before(coop_session_t *session, uint64_t newer) {
    uint64_t last = session->cuts_read < newer ? session->cuts_read : newer - 1;
    coop_held_t held;
    while (session->cuts_done < last && coop_hold_peek(&session->hold, &held)) {
        coop_hold_pop(&session->hold); /* the cut */
        session->cuts_done++;
        while (coop_hold_peek(&session->hold, &held) && !held.cut) {
            coop_hold_pop(&session->hold);
        }
    }
}

/* The whole baseline goes out once its CUT has been read; every older cut is over by then, so its
   own cut leads the hold. The records after it come out one per poll, up to the next cut. */
static void hand_out_baseline(coop_session_t *session) {
    uint64_t number = session->baseline_whole;
    if (number == 0 || session->cuts_read < number) {
        return;
    }
    replace_cuts_before(session, number);
    coop_hold_pop(&session->hold); /* its own cut */
    session->cuts_done = number;
    session->baseline_whole = 0;
    session->baselines_out = number;
    session->releasing = true;
    coop_event_t event = {
        .type = COOP_EVENT_BASELINE,
        .seat = COOP_SEAT_HOST,
        .tick = session->baseline_tick,
        .data = session->baseline_in,
        .size = session->baseline_total,
    };
    coop_session_push(session, &event);
}

bool coop_guest_release(coop_session_t *session, coop_event_t *out) {
    coop_held_t held;
    if (!session->releasing) {
        return false;
    }
    if (!coop_hold_peek(&session->hold, &held) || held.cut) {
        session->releasing = false; /* the next cut is open: the hold keeps the rest */
        return false;
    }
    coop_hold_pop(&session->hold);
    *out = (coop_event_t){.type = COOP_EVENT_RECORD, .seat = COOP_SEAT_HOST, .tick = held.tick, .data = held.data, .size = held.size};
    return true;
}

/* False on a protocol break. A first piece replaces every older baseline not out yet: the
   guest has room for one, and the newer one holds all the older ones did. */
static bool take_piece(coop_session_t *session, const coop_wire_msg_t *msg) {
    if (msg->kind == COOP_WIRE_BASELINE_FIRST) {
        if (session->baseline_open || msg->total > session->baseline_max) {
            return false;
        }
        session->baseline_open = true;
        session->baseline_whole = 0;
        session->baselines_begun++;
        replace_cuts_before(session, session->baselines_begun);
        session->baseline_total = msg->total;
        session->baseline_got = 0;
        session->baseline_tick = msg->tick;
    } else if (!session->baseline_open || msg->size > session->baseline_total - session->baseline_got) {
        return false;
    }
    memcpy(session->baseline_in + session->baseline_got, msg->bytes, msg->size);
    session->baseline_got += msg->size;
    if (session->baseline_got == session->baseline_total) {
        session->baseline_open = false;
        session->baseline_whole = session->baselines_begun;
        hand_out_baseline(session);
    }
    return true;
}

/* False on a protocol break, and closes with BACKLOG when the hold is full. */
static bool take_cut(coop_session_t *session) {
    if (!host_joined(session) || session->hold.cap == 0) {
        return false;
    }
    if (session->cuts_read + 1 < session->baselines_begun) {
        /* Its baseline was replaced already; every older cut is over too. */
        session->cuts_read++;
        session->cuts_done = session->cuts_read;
        return true;
    }
    if (!coop_hold_push(&session->hold, true, 0, NULL, 0)) {
        fatal(session, COOP_CLOSE_BACKLOG);
        return true;
    }
    session->cuts_read++;
    hand_out_baseline(session);
    return true;
}

static void take_record(coop_session_t *session, const coop_wire_msg_t *msg) {
    if (holding(session)) {
        if (!coop_hold_push(&session->hold, false, msg->tick, msg->bytes, msg->size)) {
            fatal(session, COOP_CLOSE_BACKLOG);
        }
        return;
    }
    if (session->cuts_read > session->baselines_out) {
        return; /* after a replaced baseline's cut: inside the newer one */
    }
    coop_event_t record = {.type = COOP_EVENT_RECORD, .seat = COOP_SEAT_HOST, .tick = msg->tick, .data = msg->bytes, .size = msg->size};
    coop_session_push(session, &record);
}

static bool take_welcome(coop_session_t *session, const coop_wire_msg_t *msg) {
    if (session->phase != COOP_GUEST_GREETING) {
        return false;
    }
    session->phase = COOP_GUEST_SEATED;
    session->own_seat = msg->seat;
    session->seats = msg->seats;
    session->tick_hz = msg->tick_hz;
    session->handshake_rtt_s = session->now_s - session->greet_s;
    coop_seat_t *path = &session->seat[COOP_SEAT_HOST];
    /* What came before the welcome from this host (a baseline's pieces or state packets that
       overtook it) was sent on the seated path, where the host counts it: keep it. */
    uint64_t received[COOP_LANE_COUNT];
    memcpy(received, path->received_bytes, sizeof(received));
    coop_seat_reset(path, msg->tick_hz);
    coop_seat_watch(session, path);
    memcpy(path->received_bytes, received, sizeof(received));
    path->seated = true;
    path->peer = session->host_peer;
    path->identity = net_link_identity(session->link, session->host_peer);
    coop_event_t event = {.type = COOP_EVENT_WELCOME, .seat = msg->seat, .tick = msg->tick, .data = msg->bytes, .size = msg->size};
    coop_session_push(session, &event);
    return true;
}

static bool take_joined(coop_session_t *session, const coop_wire_msg_t *msg) {
    uint8_t seat = msg->seat;
    if (session->phase != COOP_GUEST_SEATED || seat == session->own_seat || seat >= session->seats || (session->roster & (1U << seat))) {
        return false;
    }
    session->roster |= 1U << seat;
    coop_seat_t *path = &session->seat[seat];
    path->seated = true;
    /* The host does not know its own link identity; this side reads it from its link. */
    path->identity = seat == COOP_SEAT_HOST ? net_link_identity(session->link, session->host_peer) : msg->identity;
    coop_event_t event = {.type = COOP_EVENT_SEAT_JOINED, .seat = seat, .identity = path->identity};
    coop_session_push(session, &event);
    return true;
}

static bool take_left(coop_session_t *session, const coop_wire_msg_t *msg) {
    uint8_t seat = msg->seat;
    /* The host's seat never leaves on its own: its end closes the session. */
    if (session->phase != COOP_GUEST_SEATED || seat == COOP_SEAT_HOST || seat == session->own_seat || seat >= session->seats ||
        !(session->roster & (1U << seat))) {
        return false;
    }
    session->roster &= ~(1U << seat);
    coop_seat_t *path = &session->seat[seat];
    coop_event_t event = {.type = COOP_EVENT_SEAT_LEFT, .seat = seat, .identity = path->identity, .reason = msg->reason};
    path->seated = false;
    path->identity = 0;
    coop_session_push(session, &event);
    return true;
}

static void message(coop_session_t *session, const net_link_event_t *event) {
    coop_wire_msg_t msg;
    if (!coop_wire_parse(event->data, event->size, event->lane, event->reliable, true, &msg)) {
        fatal(session, COOP_CLOSE_FORMAT);
        return;
    }
    bool host = host_joined(session);
    bool ok = true;
    switch (msg.kind) {
    case COOP_WIRE_WELCOME: ok = take_welcome(session, &msg); break;
    case COOP_WIRE_JOINED: ok = take_joined(session, &msg); break;
    case COOP_WIRE_LEFT: ok = take_left(session, &msg); break;
    case COOP_WIRE_RECORD:
        ok = host;
        if (ok) {
            take_record(session, &msg);
        }
        break;
    case COOP_WIRE_CUT: ok = take_cut(session); break;
    case COOP_WIRE_STATE:
        if (host) {
            coop_seat_take_state(session, &session->seat[COOP_SEAT_HOST], &msg, COOP_SEAT_HOST);
        }
        break;
    case COOP_WIRE_BASELINE_FIRST:
    case COOP_WIRE_BASELINE_PIECE: ok = take_piece(session, &msg); break;
    case COOP_WIRE_HELLO: ok = false; break;
    }
    if (!ok) {
        fatal(session, COOP_CLOSE_FORMAT);
    }
}

/* False when the link refused it: it goes again each tick until the handshake deadline. */
static bool send_hello(coop_session_t *session) {
    coop_wire_msg_t hello = {
        .kind = COOP_WIRE_HELLO,
        .protocol = COOP_SESSION_PROTOCOL,
        .build_key = session->build_key,
        .player_key = session->player_key,
        .baseline_max = session->baseline_max,
        .bytes = session->world_key,
        .size = session->world_key_size,
    };
    return coop_session_send_wire(session, session->host_peer, &hello);
}

void coop_guest_handle(coop_session_t *session, const net_link_event_t *event) {
    switch (event->type) {
    case NET_LINK_EVENT_CONNECTED:
        if (session->phase != COOP_GUEST_CONNECTING) {
            return;
        }
        session->host_peer = event->peer;
        session->phase = COOP_GUEST_GREETING;
        session->greet_s = session->now_s;
        session->hello_waiting = !send_hello(session);
        return;
    case NET_LINK_EVENT_DISCONNECTED:
        if (session->phase == COOP_GUEST_CONNECTING || event->peer == session->host_peer) {
            session->host_peer = NET_LINK_PEER_NONE;
            closed(session, event->reason);
        }
        return;
    case NET_LINK_EVENT_MESSAGE:
        if (event->peer == session->host_peer && coop_session_extra_lane(session, event)) {
            /* Before the host's seat joined the game knows nobody to hear it from. */
            if (host_joined(session)) {
                coop_event_t extra = {.type = COOP_EVENT_EXTRA, .seat = COOP_SEAT_HOST, .lane = event->lane, .data = event->data, .size = event->size};
                coop_session_push(session, &extra);
            }
            return;
        }
        if (event->peer == session->host_peer) {
            /* After the message: the welcome resets the host's path, and it counts on it as the
               host counts it on its side. */
            message(session, event);
            coop_session_count_in(session, event);
        }
        return;
    }
}

void coop_guest_set_time(coop_session_t *session) {
    if (session->phase == COOP_GUEST_GREETING && session->now_s - session->greet_s > session->handshake_timeout_s) {
        fatal(session, COOP_CLOSE_HANDSHAKE);
    }
}

void coop_guest_end_tick(coop_session_t *session, bool judge) {
    if (session->phase == COOP_GUEST_GREETING && session->hello_waiting) {
        session->hello_waiting = !send_hello(session);
    }
    if (session->phase == COOP_GUEST_SEATED && judge && coop_seat_silent(session, &session->seat[COOP_SEAT_HOST])) {
        fatal(session, COOP_CLOSE_TIMEOUT);
    }
}

void coop_guest_destroy(coop_session_t *session) {
    if ((session->phase == COOP_GUEST_GREETING || session->phase == COOP_GUEST_SEATED) && session->host_peer != NET_LINK_PEER_NONE) {
        net_link_close(session->link, session->host_peer, COOP_CLOSE_LEFT);
    }
}
