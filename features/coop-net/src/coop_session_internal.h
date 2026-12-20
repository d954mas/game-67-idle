#ifndef FEATURES_COOP_NET_COOP_SESSION_INTERNAL_H
#define FEATURES_COOP_NET_COOP_SESSION_INTERNAL_H

#include "features/coop_net/coop_session.h"

#include "coop_acks.h"
#include "coop_hold.h"
#include "coop_pending.h"
#include "coop_slots.h"
#include "coop_wire.h"

enum {
    COOP_LINK_BATCH = 32,
    /* The queue reads a link event only when it is empty (coop_session_poll). One link event
       raises at most COOP_SEATS_MAX events: a takeover is SEAT_LEFT and SEAT_JOINED of its
       seat, and its notices can close each of the six other guests with STALLED once. Poll
       hands one out before the game can act, and the game's calls (kick, a guest's handshake
       timeout) raise at most one SEAT_LEFT per guest still seated; seats refill only from link
       events. A takeover with k stalls leaves k + 1 queued and 7 - k seated: COOP_SEATS_MAX at
       most. A guest raises at most one event per link event, and CLOSED; the records it held
       come out of the hold one per poll, never through the queue. Twice that, for room. A
       waiting peer ends at most once (JOIN_DROPPED) and the table refills only from link events,
       so a set_time that times the whole table out adds COOP_PENDING_MAX more at most. */
    COOP_EVENT_QUEUE = 2 * COOP_SEATS_MAX + COOP_PENDING_MAX,
    /* Baseline bytes a host keeps queued on the link per guest, so a baseline never takes the
       queue room records need. */
    COOP_BASELINE_IN_FLIGHT = 65536,
};
#define COOP_HANDSHAKE_TIMEOUT_DEFAULT_S 5.0
/* Reliable bytes a path keeps free of the game's records and baseline pieces, for the session's
   own messages: a welcome with the largest world key, a JOINED and a LEFT notice for every other
   seat (a takeover cascade), a baseline's cut, all twice for a transport's framing. Only a guest
   that stopped reading ever fills it, and then a notice that does not fit closes it STALLED. */
/* Session messages one path holds while its link has no room for them, sent in order before
   anything later on that path: a welcome and the roster (COOP_SEATS_MAX), a cut, and two notices
   (a LEFT and a JOINED) for each change of another seat while the guest cannot take them. Only
   a guest that stopped reading fills it; past it, that guest is closed STALLED. */
enum {
    COOP_OUTBOX_MAX = 2 * COOP_SEATS_MAX + 16,
    /* The largest session message: a hello or a welcome with the largest world key. */
    COOP_OUTBOX_ENTRY_MAX = (COOP_WIRE_HELLO_BYTES > COOP_WIRE_WELCOME_BYTES ? COOP_WIRE_HELLO_BYTES : COOP_WIRE_WELCOME_BYTES) + COOP_WORLD_KEY_MAX,
};
typedef struct coop_outbox_entry {
    uint8_t lane;
    uint16_t size;
    uint8_t bytes[COOP_OUTBOX_ENTRY_MAX];
} coop_outbox_entry_t;
#define COOP_SESSION_RESERVE \
    (2U * (COOP_WIRE_WELCOME_BYTES + COOP_WORLD_KEY_MAX + 2U * COOP_SEATS_MAX * COOP_WIRE_JOINED_BYTES + COOP_WIRE_CUT_BYTES))
/* A side that went longer than this between two set_time calls measured its own stall:
   round-trip samples taken right after are skipped. A slow tick rate widens it to 3 ticks. */
#define COOP_RTT_GAP_S 0.05

/* One path, host to guest. On the host seat[i] is guest i; on a guest seat[0] is the host and
   the other seats hold only who sits there. */
typedef struct coop_seat {
    bool seated;
    /* Host: nobody sits here, but the seat waits for the player of `identity` and `player_key`. */
    bool kept;
    net_link_peer_t peer;
    uint64_t identity;
    uint64_t player_key;
    coop_send_window_t send;
    coop_recv_window_t recv;
    coop_rtt_t rtt;
    bool state_this_tick; /* a state packet of the game's went on this path this tick */
    uint32_t idle;        /* ticks since this side last sent a state packet on this path */
    double state_sent_s;  /* when it last did: a heartbeat goes at least every COOP_HEARTBEAT_S */
    /* The tick, plus one, in which the link refused an overdue state: the rest of that tick goes
       by the usual order. */
    uint32_t overdue_refused_tick;
    coop_slots_t slots; /* who takes this path's next message slot */
    uint32_t state_sent;
    uint32_t state_received;
    uint32_t state_stale;
    uint32_t state_flooded;
    /* State packets this path may still deliver: state_per_tick_max a tick of this side's time,
       kept up to COOP_STATE_BURST_TICKS ticks of it, or to what one gap between set_time calls
       brought. */
    double state_credit;
    /* Watching the peer since the seat was taken (coop_seat_watch): when it was last heard, and
       when its game last acknowledged a newer state packet of this side's. A session
       acknowledges a packet only once its poll took it, so that is the game reading, whatever
       its transport acknowledged into a receive buffer. */
    bool watched;
    bool greeted; /* the welcome and the roster are with the link: the handshake no longer goes first */
    uint8_t greeting; /* the welcome and roster entries still at the front of the outbox */
    double heard_s;
    double acked_s;
    /* The newest state packet of this side's the peer acknowledged, whatever the fate window
       still remembers. */
    bool ack_known;
    uint32_t ack_newest;
    coop_outbox_entry_t outbox[COOP_OUTBOX_MAX];
    uint8_t outbox_head;
    uint8_t outbox_count;
    /* Bytes handed to the link for this path and taken from it, per lane, session headers in. */
    uint64_t sent_bytes[COOP_LANE_COUNT];
    uint64_t received_bytes[COOP_LANE_COUNT];
    /* Host: what this guest accepts and the baseline cut for it. */
    uint32_t accept_baseline;
    uint8_t *baseline;
    bool baseline_busy;
    uint32_t baseline_size;
    uint32_t baseline_sent;
    uint32_t baseline_tick;
} coop_seat_t;

typedef enum coop_guest_phase {
    COOP_GUEST_CONNECTING = 0,
    COOP_GUEST_GREETING, /* hello sent, no welcome yet */
    COOP_GUEST_SEATED,
    COOP_GUEST_CLOSED,
} coop_guest_phase_t;

struct coop_session {
    net_link_t *link;
    bool host;
    uint8_t seats;
    uint64_t build_key;
    uint64_t player_key;
    uint8_t world_key[COOP_WORLD_KEY_MAX];
    uint32_t world_key_size;
    uint32_t baseline_max;
    double handshake_timeout_s;
    uint32_t tick_hz;
    uint32_t tick;
    double now_s;
    bool drained;        /* a poll has emptied the queue */
    double drained_s;    /* when the last poll did */
    bool rtt_samples_ok; /* false right after a long gap since that poll */
    uint32_t idle_ticks; /* asked for: an empty state packet goes on a path idle this many ticks, within coop_session_idle_limit */
    bool time_set;      /* set_time was called once: the first call refills no allowance */
    bool judged;        /* the paths were judged once; judged_s is when */
    double judged_s;
    double silence_timeout_s;
    uint32_t state_per_tick_max;
    bool open;
    bool keep_seats;
    uint8_t extra_lanes; /* config.extra_lanes: lanes COOP_LANE_COUNT.. carry the game's own traffic */
    uint8_t *scratch;
    uint32_t scratch_size;
    uint32_t reliable_max; /* the link's reliable limit, capped at COOP_RELIABLE_CAP */
    uint32_t reserve_bytes; /* COOP_SESSION_RESERVE: kept free of game sends on every path */
    uint32_t outbox_max;    /* COOP_OUTBOX_MAX */

    coop_seat_t seat[COOP_SEATS_MAX];
    coop_pending_t pending[COOP_PENDING_MAX];

    /* Guest */
    coop_guest_phase_t phase;
    uint8_t own_seat;
    uint32_t roster; /* bit per seat the host announced, its own included */
    net_link_peer_t host_peer;
    double greet_s;         /* when the hello left, and when the handshake timer started */
    double handshake_rtt_s; /* hello to welcome; negative until then */
    bool hello_waiting;     /* the link refused the hello: it is sent again each tick until the handshake deadline */
    uint8_t *baseline_in;
    bool baseline_open; /* a first piece came and the last has not */
    uint32_t baseline_total;
    uint32_t baseline_got;
    uint32_t baseline_tick;
    /* Cuts pair with baselines by their order: the k-th CUT on the records lane cuts the k-th
       baseline on its own lane. 64-bit: they never wrap. */
    uint64_t cuts_read;
    uint64_t baselines_begun;
    uint64_t baseline_whole; /* the number of the whole baseline not handed out yet; 0: none */
    uint64_t baselines_out;  /* the number of the last baseline handed out */
    /* Cuts whose span is over: their baseline went out, or the next baseline began first. */
    uint64_t cuts_done;
    /* While cuts_read > cuts_done, the host's records after the oldest open cut, and the later
       cuts, wait here; once a baseline is out, its records come out one per poll. The first
       entry is the oldest open cut's, except while those records come out. */
    coop_hold_t hold;
    bool releasing;

    /* Events for the game, in order; their data points into `batch` or `baseline_in`. */
    coop_event_t queue[COOP_EVENT_QUEUE];
    uint32_t queue_head;
    uint32_t queue_count;
    net_link_event_t batch[COOP_LINK_BATCH];
    uint32_t batch_count;
    uint32_t batch_next;
};

void coop_session_push(coop_session_t *session, const coop_event_t *event);
/* True when `event` is a message on an extra lane: the caller passes it on or drops it, and
   the session's parser never sees it. */
static inline bool coop_session_extra_lane(const coop_session_t *session, const net_link_event_t *event) {
    return event->type == NET_LINK_EVENT_MESSAGE && event->lane >= COOP_LANE_COUNT && event->lane < COOP_LANE_COUNT + session->extra_lanes;
}
/* net_link_send that counts what the link took on the path of `peer`. */
net_link_send_result_t coop_session_link_send(coop_session_t *session, net_link_peer_t peer, uint8_t lane, uint32_t flags, const void *data,
                                              uint32_t size);
/* Counts a message the link delivered from `peer`. */
void coop_session_count_in(coop_session_t *session, const net_link_event_t *event);
/* Sends one reliable session message on `path`, or holds it in the path's outbox while the link
   has no room or earlier ones wait; false only when the outbox is full. */
bool coop_session_send_session(coop_session_t *session, coop_seat_t *path, const coop_wire_msg_t *msg);
/* Sends what the outboxes hold, in order, while their links take it. */
void coop_session_flush_outboxes(coop_session_t *session, bool beat);
/* Sends one session message; false when the link did not take it. */
bool coop_session_send_wire(coop_session_t *session, net_link_peer_t peer, const coop_wire_msg_t *msg);
void coop_seat_reset(coop_seat_t *seat, uint32_t tick_hz);
/* Unreliable bytes held back to a peer past which the session sends that peer no state packet:
   two largest state packets. */
enum { COOP_STATE_QUEUE_PACKETS = 2 };
/* One state packet on a path: its acknowledgements and round-trip sample, then the packet for
   the game unless it is empty, came before or is too old to place. */
void coop_seat_take_state(coop_session_t *session, coop_seat_t *seat, const coop_wire_msg_t *msg, uint8_t seat_index);

void coop_host_handle(coop_session_t *session, const net_link_event_t *event);
void coop_host_set_time(coop_session_t *session);
/* Whether a record or a baseline piece of `size` bytes leaves the session's reserve free on the
   path to `peer`: true when the link names no capacity. */
bool coop_session_room_for(const coop_session_t *session, net_link_peer_t peer, uint32_t size);
void coop_host_end_tick(coop_session_t *session, bool judge);
/* Hands baseline pieces to the links, between the tick's due heartbeats and its idle ones. */
void coop_host_feed_baselines(coop_session_t *session);
/* States the path's outbox and heartbeat to its slot order before anyone asks it. */
void coop_seat_slots_look(const coop_session_t *session, coop_seat_t *path);
/* Sends the path's due heartbeat now when it is the state's turn: reliable work asks this first,
   so a heartbeat whose turn it is goes before the work that would take its slot. */
void coop_seat_beat_now(coop_session_t *session, coop_seat_t *path);
/* A long gap between two set_time calls, or between two judged ticks: this side's own pause. */
double coop_session_gap_max(const coop_session_t *session);
/* Silence and stalls are judged only when this tick's polls emptied the link. */
bool coop_session_heard_all(const coop_session_t *session);
/* Starts watching a path that was just seated: its silence and its reliable queue's age count
   from now, and it may deliver a burst of state packets at once. */
void coop_seat_watch(coop_session_t *session, coop_seat_t *path);
/* The longest wait between two state packets this side sends on a path: idle_ticks, within
   COOP_HEARTBEAT_S, so a peer hears it whatever this side's own timeout. */
uint32_t coop_session_idle_limit(const coop_session_t *session);
/* A path's silence, from when it was first watched; true when it passed the timeout. */
bool coop_seat_silent(coop_session_t *session, coop_seat_t *path);
/* `reason` reaches the host's game, `told` the other guests. A kick never keeps the seat. */
void coop_host_leave(coop_session_t *session, uint8_t seat, uint32_t reason, uint32_t told, bool close_link, bool kick);
bool coop_host_free_seat(coop_session_t *session, uint8_t seat);
void coop_host_destroy(coop_session_t *session);

void coop_guest_handle(coop_session_t *session, const net_link_event_t *event);
/* The next record held behind a baseline that is out; false when none is due. */
bool coop_guest_release(coop_session_t *session, coop_event_t *out);
void coop_guest_set_time(coop_session_t *session);
void coop_guest_end_tick(coop_session_t *session, bool judge);
void coop_guest_destroy(coop_session_t *session);

#endif
