#ifndef FEATURES_COOP_NET_COOP_SESSION_H
#define FEATURES_COOP_NET_COOP_SESSION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "features/net_link/net_link.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A co-op session: who sits where, whether two builds may play together, and three kinds of
   traffic between the host and each guest. It knows no world and no physics: every payload is
   the game's bytes. It rides any net_link, so the transport is the game's choice.

   The host is seat 0 and every guest talks to the host only; what one guest must know about
   another, the host forwards.

   The game owns the loop and calls, each tick: coop_session_set_time, coop_session_poll until
   it returns false, its own step, the sends, coop_session_end_tick. Nothing calls back and
   nothing is allocated after the session is created.

   Bytes from a peer are untrusted. A packet the session cannot parse, or one that breaks its
   rules, closes that peer with COOP_CLOSE_FORMAT; it never asserts and never reads outside
   the packet. */

typedef struct coop_session coop_session_t;

enum {
    COOP_SESSION_PROTOCOL = 4, /* of the session's own packets; another number is refused with VERSION */
    COOP_SEATS_MAX = 8,
    COOP_SEAT_HOST = 0,
    COOP_SEAT_NONE = 0xFF,
    COOP_WORLD_KEY_MAX = 256, /* bytes */
    /* State packets per seat whose fate the session keeps: about 4 s at 60 a second, so a
       slow path still sees its acknowledgements before a packet ages out. */
    COOP_FATE_WINDOW = 256,
    /* The largest reliable message the session sends, whatever the link allows: a record and
       a baseline piece never take more of a queue than this. */
    COOP_RELIABLE_CAP = 16384,
    /* The longest a path may go without a state packet from this side; see
       coop_session_set_idle_ticks. */
    COOP_IDLE_TICKS_MAX = 16,
    /* The default of config.state_per_tick_max: an acknowledgement names at most 33 packets,
       so a peer that sends more a tick gains nothing but LOST fates. */
    COOP_STATE_PER_TICK_DEFAULT = 33,
    /* Ticks of config.state_per_tick_max a path may deliver at once, for packets that bunch on
       a jittery path or wait out a frame of this side's. */
    COOP_STATE_BURST_TICKS = 2,
};
/* The default of config.silence_timeout_s, seconds: a stalled process (a debugger, a hung
   driver, a minimised window that stops the loop) of 30 s comes back to its seat with its
   catch-up to spare, one of a minute does not hold the others' world hostage. */
#define COOP_SILENCE_TIMEOUT_DEFAULT_S 45.0f
/* The longest a seated side goes without sending a state packet on a path, whatever its idle
   ticks: one second, so a peer's silence judgement never depends on this side's own timeout
   or tick rate, and at 60 Hz idle ticks up to 16 still apply. It holds on a link that frees at
   least three message slots a heartbeat: the state takes turns with records and baseline
   pieces (README, "Full"); a slower link is outside the contract. */
#define COOP_HEARTBEAT_S 1.0f
/* The shortest silence_timeout_s: five heartbeats, so a lost one or two never read as silence. */
#define COOP_SILENCE_TIMEOUT_MIN_S 5.0f

/* The lanes a session needs from its link, in this order: open the link with these. State is
   lane 0, the cheapest lane on Steam, since it is the common traffic. When the path is short
   of room records and state share it by bytes, COOP_LANE_WEIGHT_RECORDS parts to
   COOP_LANE_WEIGHT_STATE, and baselines wait. */
enum {
    COOP_LANE_STATE = 0,    /* unreliable: state packets */
    COOP_LANE_RECORDS = 1,  /* reliable: handshake, notices, records */
    COOP_LANE_BASELINE = 2, /* reliable, behind the others */
    COOP_LANE_COUNT = 3,
};
enum {
    COOP_LANE_WEIGHT_STATE = 1,
    COOP_LANE_WEIGHT_RECORDS = 7,
    COOP_LANE_WEIGHT_BASELINE = 1,
    /* Each of config.extra_lanes: the game's own traffic beside the session's (voice). */
    COOP_LANE_WEIGHT_EXTRA = 1,
};
/* The session's lanes. A game with config.extra_lanes appends them after these, each at
   priority 0 and weight COOP_LANE_WEIGHT_EXTRA: coop_session_stall_rate_min counts them so. */
net_link_lanes_t coop_session_lanes(void);

struct coop_pace;
/* The slowest path, in bytes a second, on which a sustained record burst leaves a state sender
   paced by `pace` (initialised by coop_pace_init) its stall guarantee. The larger of two: the
   state lane's share, COOP_LANE_WEIGHT_STATE of COOP_LANE_WEIGHT_STATE + COOP_LANE_WEIGHT_RECORDS
   + COOP_LANE_WEIGHT_EXTRA per extra lane (all at priority 0, all assumed busy),
   must carry the pace's slowest state, (budget_min + the state header) bytes every interval_max
   ticks with the heartbeats inside it; and the records' share must carry the session's largest
   reliable message (at most COOP_RELIABLE_CAP) within COOP_HEARTBEAT_S, since a link that sends
   a record whole holds the state behind it; and the state's share must drain within
   COOP_HEARTBEAT_S what the state queue cap admits, the cap and the packet that crosses it, all
   carrying one old acknowledgement. 0 for a NULL session or pace. */
uint32_t coop_session_stall_rate_min(const coop_session_t *session, const struct coop_pace *pace);
/* Unreliable bytes the link may hold back to one peer before a state send is dropped: two of the
   link's largest unreliable messages. */
uint32_t coop_session_state_queue_max(const coop_session_t *session);

/* Why a seat or the whole session ended. The values are app codes of net_link, so the other
   side reads the same number. A game closes with codes of its own from COOP_CLOSE_GAME_FIRST. */
enum {
    COOP_CLOSE_LEFT = 1001,      /* the player left */
    COOP_CLOSE_HOST_LEFT = 1002, /* the host ended the session */
    COOP_CLOSE_VERSION = 1003,   /* the two builds speak different session protocols */
    COOP_CLOSE_BUILD = 1004,     /* the build keys differ: other content or other record tables */
    COOP_CLOSE_WORLD = 1005,     /* the guest holds another world than the host runs */
    COOP_CLOSE_FULL = 1006,      /* every seat is taken */
    COOP_CLOSE_SHUT = 1007,      /* the host takes no new players now */
    COOP_CLOSE_FORMAT = 1008,    /* a packet broke the protocol */
    COOP_CLOSE_HANDSHAKE = 1009, /* connected, but no valid hello in time, or a newer connection took its place */
    COOP_CLOSE_KICKED = 1010,
    COOP_CLOSE_REPLACED = 1011, /* the same player connected again and took the seat over */
    /* The peer's game stopped reading: it acknowledged no newer state packet for
       config.silence_timeout_s, or the session's messages waiting for its link filled the
       path's outbox (only a guest that stopped reading fills it). */
    COOP_CLOSE_STALLED = 1012,
    COOP_CLOSE_BACKLOG = 1013,  /* guest: the records held behind a baseline passed config.record_hold_max */
    COOP_CLOSE_TIMEOUT = 1014,  /* nothing came from the peer for config.silence_timeout_s */
    /* The host admits members of its lobby and players already admitted in this run; anyone
       else is refused before the session sees it (coop_lobby_admit, sent by the transport). */
    COOP_CLOSE_NOT_INVITED = 1015,
    COOP_CLOSE_GAME_FIRST = 1500,
    COOP_CLOSE_GAME_LAST = 1999,
};
/* A short English name for logs; "unknown" for a code it does not know. Link reasons
   (timeout, unreachable, ...) are named too. */
const char *coop_close_name(uint32_t reason);

/* Two builds that play together must step at the same tick_hz and read each other's record
   tables and baselines: fold all of that into build_key. `seats` is the host's alone, and each
   side's baseline_max is respected by the other. */
typedef struct coop_session_config {
    /* The link this session uses. It must have the lanes of coop_session_lanes. The session
       never destroys it: destroy the session first, then the link. */
    net_link_t *link;
    /* Seats of the session, the host's included: 1..COOP_SEATS_MAX. Host only. */
    uint32_t seats;
    /* One number for everything two builds must share to play together: content, the tables
       of every record the game sends, the tick rate. A guest with another key is refused with
       BUILD. */
    uint64_t build_key;
    /* What tells this player's game from another instance with the same link identity (two
       windows of one account), the same on every join of this instance so a reconnect finds its
       seat. Zero: the link identity alone keys the seat. The host reports it with the seat.
       Guest only. */
    uint64_t player_key;
    /* The world this side holds, as the game's own bytes; the host's is sent to a guest with
       its welcome. A guest that passes none takes the host's; a guest that passes one is
       refused with WORLD when it is not byte-equal to the host's. */
    const void *world_key;
    uint32_t world_key_size;
    /* The largest baseline the game will send (host) or accept (guest), in bytes. A guest's
       value travels in its hello; the host refuses a larger baseline for it with TOO_LARGE.
       Zero: no baselines. */
    uint32_t baseline_max;
    /* Bytes of the host's records a guest holds back between a baseline's cut and the baseline
       (see COOP_EVENT_BASELINE); each record or cut held costs 9 more. Past it the guest closes
       with BACKLOG. Zero: baseline_max. Never less than the cut and one largest record behind
       it. Guest only. */
    uint32_t record_hold_max;
    /* A connected peer that has not sent a valid hello after this long is closed with
       HANDSHAKE; a guest not welcomed in this time closes with HANDSHAKE. Zero: 5 seconds. */
    float handshake_timeout_s;
    /* Ticks per second of the game's fixed step, 1..65535; it reaches every guest with the
       welcome. Host only. */
    uint32_t tick_hz;
    /* This side's tick when the session starts, so that it continues the game's own count. */
    uint32_t tick;
    /* A seat whose player is gone stays that player's until coop_session_free_seat or the end
       of the session; see coop_session_free_seat. False: a seat is free once its player left.
       Host only. */
    bool keep_seats;
    /* A seated peer this side heard nothing from for this long is closed with TIMEOUT (a host
       keeps the seat as for any end but a kick); a host also closes with STALLED a guest that
       acknowledged no newer state packet of the host's for this long: a session acknowledges a
       packet only once its poll took it, so this is the guest's game reading, whatever its
       transport acknowledged into a buffer. The host sends one at least every heartbeat, so a
       reading guest acknowledges within about a second; a path that delivers none for the
       timeout counts as stalled, unplayable all the same. Judged at end_tick, only when this tick's polls emptied the
       link; after this side's own pause or a stretch of polls that never emptied it, longer
       than a heartbeat, both clocks start over. Every seated side sends a state packet at least
       every COOP_HEARTBEAT_S of its clock whatever its idle ticks and frame rate, so silence means a stopped process or a dead
       path, and no timeout travels in the handshake. A link that names its own timeout
       (net_link_timeout_s: a Steam link's timeout_s, 60 s by default) must have a longer one,
       or the session is refused, since the link would end every seat first with its own
       TIMEOUT; with a link that cannot tell, keep it longer all the same. Zero:
       COOP_SILENCE_TIMEOUT_DEFAULT_S; COOP_SILENCE_TIMEOUT_MIN_S..3600 otherwise. */
    float silence_timeout_s;
    /* State packets per tick a peer's path delivers to this side's game on average, empty ones
       included, the ticks counted on this side's clock at tick_hz; unused, up to
       COOP_STATE_BURST_TICKS ticks of it carry over, or all of one gap between set_time calls,
       so this side's own stall drops none of what waited. The rest is dropped unread
       and counted (coop_seat_stats_t.state_flooded), so a peer that sends as fast as its link
       allows raises a bounded number of events and is never closed for it. Zero:
       COOP_STATE_PER_TICK_DEFAULT. */
    uint32_t state_per_tick_max;
    /* Lanes of the game's own after the session's, 0..NET_LINK_LANES_MAX - COOP_LANE_COUNT: the
       link has COOP_LANE_COUNT + extra_lanes lanes. The session never sends on them; what
       arrives on them comes out as COOP_EVENT_EXTRA from a seated peer and is otherwise dropped
       silently. They never count as hearing from the peer: liveness stays the session's own
       traffic. Both sides must agree, so fold the count into build_key. */
    uint32_t extra_lanes;
} coop_session_config_t;

/* NULL when the config is valid for that role, else a short English reason: what
   coop_session_host and coop_session_join refuse before they try for memory. Among them: a link
   whose reliable capacity (net_link_reliable_capacity) is known and holds fewer than three
   largest messages, since a send the link answers FULL closes the guest, and a link timeout
   (net_link_timeout_s) not longer than silence_timeout_s. */
const char *coop_session_config_error(const coop_session_config_t *config, bool host);

/* NULL when coop_session_config_error names a reason or memory is short. */
coop_session_t *coop_session_host(const coop_session_config_t *config);

/* The guest's link must already be connecting to the host; the session greets the host when
   the link reports the connection. */
coop_session_t *coop_session_join(const coop_session_config_t *config);

/* A host closes every guest with HOST_LEFT, a guest leaves with LEFT; both let the close
   reach the other side. The link stays the caller's. */
void coop_session_destroy(coop_session_t *session);

bool coop_session_is_host(const coop_session_t *session);
/* This side's seat: COOP_SEAT_HOST on the host, COOP_SEAT_NONE on a guest not yet welcomed. */
uint8_t coop_session_seat(const coop_session_t *session);
/* The host's seats and tick rate; on a guest, 0 before the welcome. */
uint32_t coop_session_seats(const coop_session_t *session);
uint32_t coop_session_tick_hz(const coop_session_t *session);

/* The host's world changed (a run began, the players went back to the base): guests welcomed
   from now on receive this key. Host only. */
bool coop_session_set_world_key(coop_session_t *session, const void *world_key, uint32_t size);

/* True when a player sits in `seat`; the host's seat is always taken. On a guest it follows
   the SEAT_JOINED and SEAT_LEFT events polled so far. */
bool coop_session_seated(const coop_session_t *session, uint8_t seat);

/* A shut host refuses new players with SHUT; players already seated stay. Host only. */
void coop_session_set_open(coop_session_t *session, bool open);

/* Closes one guest with `reason`: a COOP_CLOSE code or a game code. Host only. The host gets
   SEAT_LEFT for it on a later poll. A kicked player's seat is never kept. */
void coop_session_kick(coop_session_t *session, uint8_t seat, uint32_t reason);

/* With config.keep_seats, a guest's seat that ends for any reason but a kick stays kept for
   that player: the same non-zero link identity with the same player key. SEAT_LEFT still
   reports the end (with `kept` set), coop_session_seated reads false, and sends to it answer
   NO_SEAT, but no one else is seated there (a newcomer finding only kept seats is refused with
   FULL) and the player returning is seated there even while the host is shut, with SEAT_JOINED
   as usual. Identity zero is never kept. The seat stays kept until this call or the end of the
   session; the policy (how long, whether the run still has room for the player) is the game's.
   Like a takeover, keeping trusts the link identity: where a client names its own (not Steam),
   another client can claim a kept seat. True when `seat` was kept and is now free. Host only. */
bool coop_session_free_seat(coop_session_t *session, uint8_t seat);

/* True when a seat of this host is seated or kept for the non-zero link `identity`: whether a
   player of that identity holds a place in the run. False on a guest and for identity zero. */
bool coop_session_holds(const coop_session_t *session, uint64_t identity);

/* ---- time ---- */

/* The game's clock, in seconds; any origin, negative included, never going back: an earlier
   time, or one beyond 1e12 s either way, is ignored. Call before polling. */
void coop_session_set_time(coop_session_t *session, double now_s);

/* This side's own tick: it starts at config.tick, steps once per coop_session_end_tick, is
   never adjusted, and stamps everything sent. */
uint32_t coop_session_tick(const coop_session_t *session);

/* Sends what the tick produced and steps the tick by one. A seated path that got no state
   packet from this side for the idle ticks gets an empty one (a numbered header, no payload),
   so acknowledgements flow whatever the game sends; the other side delivers no event for it.
   Then the link's flush. */
void coop_session_end_tick(coop_session_t *session);

/* How many ticks a path may go without a state packet before end_tick sends an empty one:
   1 (the default) is every tick; a game on a weak channel that sends every other tick sets 2
   and the session adds nothing. Clamped to 1..COOP_IDLE_TICKS_MAX: acknowledgements must come
   often enough that the peer's packets since the last one, even two a tick, stay within the
   33 one acknowledgement names. The longer the wait, the fewer acknowledgements name each
   packet: at 16 and 5% loss about one delivered packet in 200 reads LOST. */
void coop_session_set_idle_ticks(coop_session_t *session, uint32_t ticks);


/* ---- events ---- */

typedef enum coop_event_type {
    /* Guest: the host seated this player. `seat` is its seat, `tick` the host's tick at the
       welcome (information: this side's tick is its own), `data` the host's world key. */
    COOP_EVENT_WELCOME = 1,
    /* A player took `seat`. The host gets it for each guest; a guest gets it for every other
       player, the host and those seated before it included, the host's first: right after
       WELCOME and before any record, state or baseline of the host's. A seat is returned to the same
       link identity with the same player key: a player who is still seated and connects
       again takes its seat over (the host closes the old connection with REPLACED and reports
       SEAT_LEFT, then SEAT_JOINED), and a player whose seat is kept (config.keep_seats) gets it
       back. That is safe where the transport authenticates identities (Steam) and not where a
       client names its own, where a connection can also claim a kept seat; identity zero never
       takes a seat over and is never kept. */
    COOP_EVENT_SEAT_JOINED,
    /* The player of `seat` is gone; `reason` says why. A guest's own close code reaches the
       host's game as sent and the other guests as LEFT, unless it is LEFT or a game code. */
    COOP_EVENT_SEAT_LEFT,
    /* Guest: the session is over for this side; `reason` says why. Nothing follows. */
    COOP_EVENT_CLOSED,
    /* One state packet from `seat`, stamped with the sender's `tick`. Packets may be missing
       and may come out of order; a packet never comes twice. The promise is against the
       network: a peer that forges its own stamps only disturbs its own path. */
    COOP_EVENT_STATE,
    /* One reliable record from `seat`, stamped with the sender's `tick`. Records of one seat
       come once and in the order sent. */
    COOP_EVENT_RECORD,
    /* Guest: a whole baseline from the host, stamped with the host's `tick` when it was sent.
       The host's records keep the order of the cut: every RECORD before BASELINE was sent
       before coop_session_send_baseline and is already inside it; every later one was sent
       after and applies on top of it, in order. The session holds the later records back while
       the baseline travels, up to config.record_hold_max, and closes with BACKLOG past it. The
       session never times a join out: a host may hold its baseline forever, so the game must
       end a join that has no baseline within its own limit. Between WELCOME and BASELINE, state
       packets describe a world this side does not hold yet. The guest has room for one
       baseline: when the next baseline's first piece arrives before a baseline's cut was read,
       the next one replaces it, and the records between the two cuts, inside the newer one,
       are dropped as they come, never held. */
    COOP_EVENT_BASELINE,
    /* One message on an extra lane (config.extra_lanes), as the link delivered it: `lane`,
       `data` and `size`. The host gets it from seated guests only; a guest gets it from the host
       only once the host's seat joined, so it never overtakes WELCOME or the host's SEAT_JOINED,
       and it bypasses the hold behind a baseline. `seat` is the sender's. The bytes are the
       game's and untrusted; the session never reads them. */
    COOP_EVENT_EXTRA,
    /* Host: a connected peer is gone without ever taking a seat; `seat` is COOP_SEAT_NONE,
       `identity` its link identity, `reason` the host's refusal (VERSION, BUILD, SHUT, WORLD,
       FULL, FORMAT, HANDSHAKE, STALLED) or the link's own close. Information only: the session
       already closed the peer, and nothing else of it ever reaches the game. */
    COOP_EVENT_JOIN_DROPPED,
} coop_event_type_t;

typedef struct coop_event {
    coop_event_type_t type;
    uint8_t seat;
    uint64_t identity;   /* SEAT_JOINED, SEAT_LEFT, JOIN_DROPPED: the link identity of the player */
    uint64_t player_key; /* SEAT_JOINED on the host; a guest is not told others' keys and reads 0 */
    uint32_t reason;     /* SEAT_LEFT, CLOSED, JOIN_DROPPED */
    uint32_t tick;       /* WELCOME, STATE, RECORD, BASELINE */
    const uint8_t *data; /* readable until the next coop_session_poll */
    uint32_t size;
    bool kept;           /* SEAT_LEFT on the host: the seat is kept for this player, see coop_session_free_seat */
    uint8_t lane;        /* EXTRA */
} coop_event_t;

/* The next event, or false when none waits. A seat's events come in the order they happened;
   SEAT_JOINED precedes anything from that seat and SEAT_LEFT is its last. */
bool coop_session_poll(coop_session_t *session, coop_event_t *out);

/* ---- sending ---- */

typedef enum coop_send_result {
    COOP_SEND_OK = 0,
    COOP_SEND_DROPPED,   /* state, and the path had no room: gone, never sent, no number */
    COOP_SEND_FULL,      /* reliable, and the path has no room now: not taken, nothing closes */
    COOP_SEND_TOO_LARGE, /* over coop_session_state_max, _record_max, or the baseline_max of either side */
    COOP_SEND_NO_SEAT,   /* nobody sits there, or a guest addressed a seat other than the host */
    COOP_SEND_INVALID,   /* no bytes, or a call the role does not have */
} coop_send_result_t;

/* The largest payload of one state packet and of one record on this session's link; a record
   also stays under COOP_RELIABLE_CAP. */
uint32_t coop_session_state_max(const coop_session_t *session);
uint32_t coop_session_record_max(const coop_session_t *session);

/* One state packet to `seat`, unreliable. The session prefixes its number, its tick and the
   acknowledgements of the packets received from that seat. Only a transmitted packet takes a
   number: on COOP_SEND_OK `number`, when not NULL, gets it for coop_session_packet_fate; on any
   other result it is left as it was. DROPPED also when the session's own messages, or a record
   or baseline piece the link refused, wait for the path's next message slot, and while the link
   holds back two largest state packets' worth of unreliable bytes to that peer, read at each
   send, so a fresh acknowledgement waits behind at most that. The stall guarantee
   under a sustained record burst holds for a sender paced by coop_pace on a path of at least
   coop_session_stall_rate_min: below it the state's share cannot carry even the slowest pace, its
   acknowledgements go stale, and a burst longer than the timeout can close an honest peer
   STALLED whatever the pacing. */
coop_send_result_t coop_session_send_state(coop_session_t *session, uint8_t seat, const void *data, uint32_t size, uint32_t *number);

/* One reliable record to `seat`, stamped with this side's tick. A heartbeat due on that path
   goes first, in this call. FULL when that heartbeat cannot go, when the session's own messages
   wait for the path's link (they go first, in order), when the record would take the
   session's reserve (COOP_SESSION_RESERVE bytes), or when the link refused it: not sent, nothing
   closes, and the game decides (wait, merge, kick). */
coop_send_result_t coop_session_send_record(coop_session_t *session, uint8_t seat, const void *data, uint32_t size);

/* A baseline to one guest: the whole world as the game packs it, cut at this call. A small
   cut message goes on the records lane at once, so the guest learns which records the baseline
   holds; the bytes follow on the low-priority lane in pieces of at most COOP_RELIABLE_CAP and
   reach the guest's game whole. One baseline per guest at a time; a second call before the
   first has left returns FULL, as does a records lane with no room for the cut (nothing is
   sent then). Host only. */
coop_send_result_t coop_session_send_baseline(coop_session_t *session, uint8_t seat, const void *data, uint32_t size);

/* A baseline on its way: on the host, bytes of `seat`'s baseline handed to the link so far;
   on a guest (seat COOP_SEAT_HOST), bytes received of the one arriving. False when none is in
   flight. */
bool coop_session_baseline_progress(const coop_session_t *session, uint8_t seat, uint32_t *done, uint32_t *total);

/* What became of a state packet sent to `seat`. Numbers are 32 bits; the session knows
   the fate of the last COOP_FATE_WINDOW packets it sent to a seat, older ones answer LOST:
   read a fate before it ages out. A packet is LOST once the peer acknowledged a packet more
   than 32 newer without it; ARRIVED and LOST are final. A receiver that takes more than 33
   packets in one poll acknowledges only the newest 33: the rest read LOST though they arrived,
   the safe direction (one redundant resend). */
typedef enum coop_packet_fate {
    COOP_PACKET_PENDING = 0, /* sent, no word yet */
    COOP_PACKET_ARRIVED,     /* the other side acknowledged it */
    COOP_PACKET_LOST,        /* never acknowledged while the session could still tell */
} coop_packet_fate_t;
coop_packet_fate_t coop_session_packet_fate(const coop_session_t *session, uint8_t seat, uint32_t number);

/* ---- measurements ---- */

/* What the session measured on the path to one seat. Unknown values are negative. */
typedef struct coop_seat_stats {
    /* Smoothed round trip, from acknowledged state packets. A guest reports its hello-to-
       welcome round trip until the first state sample. Samples taken right after a poll that
       came long after the last one that emptied the queue are skipped: that side measured its
       own wait. */
    float rtt_ms;
    float rtt_jitter_ms; /* smoothed deviation of the samples */
    float loss;          /* share of recent state packets never acknowledged, the session's empty ones too, 0..1 */
    float ping_ms;       /* the link's own round trip, without what waits in its queue (net_link_stats) */
    /* What became of this side's state packets since the seat was taken, the empty ones too. */
    uint32_t state_arrived;
    uint32_t state_lost;
    uint32_t state_sent;     /* the game's state packets; the session's empty ones are not counted */
    uint32_t state_received; /* the game's state packets delivered */
    uint32_t state_stale;    /* any state packet received again or too old to place: dropped */
    uint32_t state_flooded;  /* state packets past config.state_per_tick_max: dropped unread */
    /* Bytes this side handed to the link for the seat and took from it since the seat was
       taken, per lane (COOP_LANE_*), the session's own headers and empty packets included:
       what the path carries above the transport's framing. Counters start over when the seat
       is taken again. */
    uint64_t sent_bytes[COOP_LANE_COUNT];
    uint64_t received_bytes[COOP_LANE_COUNT];
    /* The link's queue to the seat (net_link_stats): reliable bytes taken and not yet
       acknowledged, unreliable ones not yet sent. Zero when the link cannot tell. */
    uint32_t reliable_queued_bytes;
    uint32_t unreliable_queued_bytes;
    /* The sender's pace on this path, when the game paces it (coop_pace_annotate): ticks between
       state packets and bytes a packet may take. Zero: not paced. */
    uint32_t pace_interval;
    uint32_t pace_budget;
} coop_seat_stats_t;

/* False when nobody sits in `seat`. A guest asks about COOP_SEAT_HOST. */
bool coop_session_seat_stats(const coop_session_t *session, uint8_t seat, coop_seat_stats_t *out);

/* Every path's stats at one moment: what an overlay or a debug command shows. Plain data, so a
   game samples it once a frame or once a second and keeps an earlier copy for rates. */
typedef struct coop_session_stats {
    bool host;
    uint8_t seat; /* this side's; COOP_SEAT_NONE on a guest not yet welcomed */
    uint32_t tick;
    bool path[COOP_SEATS_MAX]; /* a path to that seat: each seated guest on the host, the host on a guest */
    coop_seat_stats_t seats[COOP_SEATS_MAX];
} coop_session_stats_t;
void coop_session_stats(const coop_session_t *session, coop_session_stats_t *out);

/* The stats as labelled text lines, one path per group, for an overlay or a debug command:
   round trip and its deviation, loss, the link's queues, bytes per second up and down by lane,
   state packet counts. Rates are the change from `before` over `dt_s` seconds; without
   `before`, or for a seat whose counters started over since, the line shows totals instead.
   Pure: no session needed. Writes at most `capacity` bytes, NUL included, and returns the
   length written, as snprintf truncates. */
uint32_t coop_session_stats_format(char *out, uint32_t capacity, const coop_session_stats_t *now, const coop_session_stats_t *before,
                                   double dt_s);
/* The same in one line a path, for a corner of the screen: round trip, loss, kilobytes per second
   down and up (bytes when there is no earlier sample) and the reliable queue. */
uint32_t coop_session_stats_format_compact(char *out, uint32_t capacity, const coop_session_stats_t *now, const coop_session_stats_t *before,
                                           double dt_s);

/* The link peer behind a seat, for net_link_stats; NET_LINK_PEER_NONE when nobody sits there. */
net_link_peer_t coop_session_peer(const coop_session_t *session, uint8_t seat);

#ifdef __cplusplus
}
#endif

#endif
