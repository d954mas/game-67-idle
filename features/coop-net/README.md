# Coop net

## Purpose

A co-op session on any `net-link` transport: who sits where, whether two
builds may play together, and three kinds of traffic between the host and each
guest. The host is seat 0; a guest talks to the host only, and what one guest
must know about another the game forwards through the host.

The session knows no world, no physics and no input. Every payload is the
game's bytes; `body-sync` and the game put their records in them. The game owns
the loop: nothing calls back, and nothing is allocated after the session is
created.

Bytes from a peer are untrusted. A packet the session cannot parse, or one that
breaks its rules, closes that peer with `COOP_CLOSE_FORMAT`. It never asserts on
peer data and never reads outside a packet. The session's own framing is
written and read with `net-bits`, so every refusal follows one rule set.

Depends on `net-link` (public) and `net-bits` (private) only.

## Public surface

`features/coop_net/coop_session.h`, `features/coop_net/coop_lobby.h` for the
way in through a lobby, and, for recordings,
`features/coop_net/coop_capture_report.h`; their comments are the contract.
The headers are C11 and carry `extern "C"` guards, so C++ includes them
directly.

| Group | Calls |
|---|---|
| Create | `coop_session_lanes` (open the link with these, then any `config.extra_lanes`), `coop_session_host`, `coop_session_join`, `coop_session_destroy`; `coop_session_stall_rate_min` (the slowest path a paced sender's stall guarantee holds on) |
| Measurements | `coop_session_seat_stats`, `coop_session_stats`, `coop_session_stats_format`, `coop_session_peer`; `coop_capture_report_read` and `_format` in `coop_capture_report.h` |
| Seats | `coop_session_is_host`, `_seat`, `_seats`, `_tick_hz`, `_seated`, `_set_open`, `_kick`, `_free_seat`, `_holds`, `_set_world_key` (host) |
| Time | `coop_session_set_time`, `_tick`, `_end_tick`, `_set_idle_ticks` |
| Events | `coop_session_poll`: `WELCOME`, `SEAT_JOINED`, `SEAT_LEFT`, `CLOSED`, `STATE`, `RECORD`, `BASELINE` (records keep their side of its cut), `EXTRA` (a message on an extra lane, with its `lane`), `JOIN_DROPPED` (host: a connected peer refused or lost before it took a seat, with its identity and reason) |
| Sending | `coop_session_send_state` (unreliable, numbered), `_send_record` (reliable, ordered), `_send_baseline` (host), `_baseline_progress`, `_state_max`, `_record_max`, `_packet_fate` |
| Measures | `coop_session_seat_stats` (RTT, its deviation, loss, counters), `coop_session_peer` (for `net_link_stats`) |
| Reasons | `COOP_CLOSE_*` app codes, `coop_close_name` |
| Lobby | `coop_lobby_card_write`, `_card_check`, `coop_lobby_admit`, `coop_lobby_flow_*`, `COOP_LOBBY_END_*`, `COOP_LOBBY_REDIAL_S`, `coop_lobby_end_name` |

| Lane | Kind | Carries | Priority when the path is short of room |
|---|---|---|---|
| 0 `COOP_LANE_STATE` | unreliable | state packets, the common traffic: Steam adds a small overhead to every message on a lane other than 0 | first, sharing it with records: weight 1 (`COOP_LANE_WEIGHT_STATE`) |
| 1 `COOP_LANE_RECORDS` | reliable | handshake, seat notices, records, baseline cuts | first, sharing it with state: weight 7 (`COOP_LANE_WEIGHT_RECORDS`) |
| 2 `COOP_LANE_BASELINE` | reliable | baseline pieces | last |
| 3.. extra (`config.extra_lanes`) | the game's | the game's own traffic beside the session (voice); the session never sends or reads it | first, weight 1 each (`COOP_LANE_WEIGHT_EXTRA`) |

State and records share the wire because a burst of records ahead of the state
would hold every state packet, and with it every acknowledgement, behind the
whole burst: a burst longer on the wire than the timeout would close a guest
that reads. By bytes, records take seven parts of a short path and the state
one: enough for acknowledgements and heartbeats, while records keep most of
the wire.

Extra lanes. A game that needs traffic of its own on the session's connection
(voice) sets `config.extra_lanes` (0 by default, at most `NET_LINK_LANES_MAX -
COOP_LANE_COUNT`) and opens its link with `coop_session_lanes()` followed by
that many lanes at priority 0 and weight `COOP_LANE_WEIGHT_EXTRA`; the link must
have exactly that many lanes. It sends on them with `net_link_send` to
`coop_session_peer(seat)` and reads them as `COOP_EVENT_EXTRA {seat, lane, data,
size}`, one event per message:

- the host passes on messages from seated guests only; a peer still greeting,
  or anyone without a seat, is dropped silently, never closed;
- a guest passes on the host's only once the host's seat joined, so an extra
  message never overtakes `WELCOME` or the host's `SEAT_JOINED`; it is never
  held behind a baseline;
- extra traffic never counts as hearing from the peer: a peer whose session
  stopped while its extra lane talks on still times out;
- a lane past `COOP_LANE_COUNT + extra_lanes` still breaks the protocol
  (`FORMAT`);
- `coop_session_stall_rate_min` counts each extra lane's weight in the shared
  priority-0 total, as if all of them were busy;
- both sides must agree on the count: fold it into `build_key`.

The bytes are the game's and untrusted. With `extra_lanes` at 0 nothing on the
wire or in the session changes.

Results a caller can rely on:

- `STATE` packets may be missing and out of order, never twice. `RECORD`s of one
  seat come once and in the order sent. `SEAT_JOINED` precedes anything from a
  seat and `SEAT_LEFT` is its last event. On a guest, every host record sent
  before a baseline comes before its `BASELINE` and every later one after it.
- Event `data` stays readable until the next `coop_session_poll`.
- Send results: `INVALID` for no bytes or a call the role lacks; `NO_SEAT` for
  an empty seat, the host's own seat as a target, a guest's seat other than 0,
  or a guest not yet welcomed; `TOO_LARGE` past the limits (a record and a
  baseline piece never exceed `COOP_RELIABLE_CAP`, 16 KiB, whatever the link
  allows; a baseline never exceeds either side's `baseline_max`); `FULL` and
  `DROPPED` as the link says. Only a transmitted state packet takes a number
  (written on `OK` only), so consecutive transmitted packets are one apart and
  the peer's acknowledgements read by continuity. A state send also answers
  `DROPPED` while the session's own messages wait, or while a record or a
  baseline piece served before the state waits for the path's next message
  slot; the held state then waits its turn in turn.
- Each side's tick is its own count from `config.tick`, never adjusted;
  `WELCOME` reports the host's tick only as information.

What two builds share: they must step at the same `tick_hz` and read each
other's record tables and baselines; fold all of it, with the content, into
`build_key`. `seats` is the host's alone. Each side's `baseline_max` is its own:
a guest's travels in its hello and the host refuses a larger baseline for it.

## The tick a game writes

```c
coop_session_set_time(session, now_s);            /* the game's clock, never going back */
coop_event_t event;
while (coop_session_poll(session, &event)) {
    /* WELCOME, SEAT_JOINED, SEAT_LEFT, CLOSED, STATE, RECORD, BASELINE */
}
step_world();
for each seat the game sends to:
    coop_session_send_state(session, seat, bytes, size, &number); /* as often as the game likes */
    coop_session_send_record(session, seat, bytes, size);         /* when something must arrive */
coop_session_end_tick(session);  /* empty state packet to every seat idle too long, flush, tick + 1 */
```

Nothing a game sends leaves before `coop_session_end_tick`. The session sends
its own handshake and notices from inside `poll`; a refusal or a kick goes out
at once through `net_link_close`. Because `end_tick` sends an empty state
packet to every seated path this side sent no state packet on for the idle
ticks, acknowledgements, fates and round-trip samples flow whatever the game
sends; the receiver delivers no event for an empty packet. The idle ticks are 1
by default (every tick) and the game's to change with
`coop_session_set_idle_ticks`, 1..16: a game on a weak channel that sends every
other tick sets 2 and the session adds nothing. The bound keeps the peer's
packets since the last acknowledgement, even two a tick, within the 33 one
acknowledgement names; the longer the wait, the fewer acknowledgements name each
packet (at 16 and 5% loss about one delivered packet in 200 reads `LOST`).

The loop must poll every tick for the round-trip measure to hold: a sample
taken in a poll that came more than 50 ms (or three ticks) after the last poll
that emptied the queue is skipped, since that side measured its own wait.

## Wire format

Bit order is net-bits': the first bit is the low bit of byte 0, a value of
several bits goes low bits first. Every packet starts with a 4-bit kind. Fields
are listed in order with their width in bits; `int[a..b]` is a net-bits whole
number in that range (`value - a` in `net_bits_width(b - a + 1)` bits). After the
fields come zero bits to the next byte boundary, then the kind's bytes. 64-bit
values go as two 32-bit halves, low half first.

| Kind | Lane | From | Fields after the kind | Header bytes | Then |
|---|---|---|---|---|---|
| 1 HELLO | 1 | guest | magic 32 = `0x504F4F43`, protocol 16, build_key 64, player_key 64, baseline_max 32, world key size `int[0..256]` 9 | 28 | world key, exactly its size |
| 2 WELCOME | 1 | host | seat `int[0..7]` 3, seats `int[1..8]` 3, host tick 32, tick_hz 16, world key size `int[0..256]` 9 | 9 | the host's world key |
| 3 JOINED | 1 | host | seat `int[0..7]` 3, identity 64 | 9 | nothing |
| 4 LEFT | 1 | host | seat `int[0..7]` 3, reason 32 | 5 | nothing |
| 5 RECORD | 1 | both | sender tick 32 | 5 | payload, 1 byte or more |
| 6 STATE | 0 | both | number 32, sender tick 32, has_ack 1, ack 32, ack mask 32, ack wait 16 | 19 | payload; none in the session's empty packet |
| 7 BASELINE_FIRST | 2 | host | total bytes 32, host tick 32 | 9 | first piece, 1..total bytes |
| 8 BASELINE_PIECE | 2 | host | none | 1 | next piece, 1 byte or more |
| 9 CUT | 1 | host | none | 1 | nothing |

The magic is "COOP" as little-endian bytes (`43 4F 4F 50`), but it sits
behind the 4-bit kind, so on the wire every byte of it is shifted by four bits:
a HELLO of protocol 4 starts `31 F4 F4 04 45` (kind 1 in the low nibble of byte
0 and the magic's low nibble above it; the magic's top nibble and the
protocol's low nibble in byte 4). Lanes 1 and 2 are reliable, lane 0
unreliable.

A packet is malformed (the peer is closed with `FORMAT`) when: the kind is 0 or
past 9; it came on another lane or with the other reliability; it came from the
wrong side (a guest sending kinds 2-4 or 7-9, a host sending 1); a field is out
of its range or a read runs past the end; a padding bit is set; JOINED, LEFT or
CUT has bytes after its header; a world key's bytes differ in count from its size;
a payload is empty (STATE excepted). Field rules: HELLO's magic must match;
WELCOME needs `seats >= 2`, `1 <= seat < seats`, `tick_hz >= 1`; LEFT never
names seat 0; STATE with `has_ack = 0` carries zero ack, mask and wait;
BASELINE_FIRST needs `total >= 1` and a piece no larger than `total`.

Kind, magic and protocol are the frozen prefix of every protocol version: a
HELLO whose protocol is not `COOP_SESSION_PROTOCOL` is read no further and
refused with `VERSION`.

Rules of the session on top of a well-formed packet, also `FORMAT`:

- Host: a peer's first packet is a HELLO; a seated peer never sends one again.
- Guest: lane 1 opens with exactly one WELCOME; JOINED names a seat below
  `seats` that is not the guest's own and was not announced; LEFT names an
  announced seat other than the host's (its end closes the session); RECORD only after the host's seat joined (the JOINED of seat
  0, which an honest host sends right behind the welcome on the same lane); CUT
  only then too, and only to a guest whose `baseline_max` is not zero. A
  BASELINE_FIRST while a baseline is open, a total above the guest's
  `baseline_max`, a PIECE with no baseline open or past the total.
- Lanes do not wait for each other, so a STATE or a baseline may overtake the
  welcome and the host's JOINED. A STATE before the host's seat joined is
  dropped as if lost; a baseline is put together and waits for its CUT, which
  comes behind that JOINED, so `SEAT_JOINED` of seat 0 precedes everything of
  the host's.

`test_coop_net_wire_format` (core) guards this layout: it writes every kind
with each field at its legal maximum and again with distinct middle values,
each acknowledgement mask bit alone, and a HELLO of another protocol; the
parser reads every packet back, and an FNV-1a 64 digest of the bytes and the
fields read is kept in `tests/goldens/wire_format.golden`
under `coop_session_v<COOP_SESSION_PROTOCOL>`. A layout change under the same
protocol fails and names the constant to bump; after the bump, re-record with
`GAME_UPDATE_GOLDENS=1 ctest --test-dir <build tree> -R wire_format` and drop the old key.

## Handshake

1. The guest's link reports `CONNECTED`; the guest sends HELLO and starts its
   handshake timer.
2. The host keeps peers that connected and have sent no valid hello in a table
   of 32, one entry per connection, so two windows of one account wait side by
   side. One non-zero identity holds at most 4 entries: past that its own oldest
   is closed with `HANDSHAKE`, never another's. With the table full, the oldest
   waiting peer is closed with `HANDSHAKE` and the newcomer takes its place;
   `FULL` means only that every seat is taken. What remains: a storm of
   connections with fresh identities, arriving faster than the table turns over,
   can still push an honest peer out before its hello lands (on Steam that needs
   that many accounts).
3. On the HELLO the host checks, in this order, and closes the peer with the
   first reason that applies: protocol (`VERSION`), build key (`BUILD`), open
   flag (`SHUT`, unless the hello's link identity and player key match a seated
   player or a kept seat), world key when the guest sent one (`WORLD`, byte
   comparison with the host's current key), a seat (`FULL`). The seat is the
   one of that same non-zero identity and player key, seated (a takeover: the
   old connection is closed with `REPLACED`, the host reports `SEAT_LEFT` and
   the other guests get LEFT) or kept, else the lowest seat neither taken nor
   kept. Identity zero never takes a seat over. A takeover and a kept seat
   trust the link identity: safe where the transport authenticates it (Steam),
   not where a client names its own (another client can claim the seat).
4. Accepted: WELCOME to the newcomer, then one JOINED per other occupied seat,
   the host's included (its identity travels as zero; the guest reads the
   host's identity from its own link). Every other guest gets JOINED for the
   newcomer; the host reports `SEAT_JOINED` with the player key. Guests are not
   told each other's player keys and read 0.
5. A refused guest reads the reason as `CLOSED`. A guest that gets no WELCOME
   within `handshake_timeout_s` closes with `HANDSHAKE`. The host's game gets
   `JOIN_DROPPED` with the peer's identity and the reason for every connected
   peer that ends without a seat: each refusal above, `HANDSHAKE` (no hello in
   time, or pushed out of the table), `STALLED` (its welcome did not fit) or the
   link's own close, so a refused join leaves a trace on the host too.
6. A seat that ends is reported to the host's game as `SEAT_LEFT` with its
   reason and announced to the other guests as LEFT. A guest's own close code
   is relayed as LEFT unless it is LEFT or a game code (a guest cannot pass
   itself off as kicked); link reasons (`TIMEOUT`, ...) and the host's own
   closes (kick, `FORMAT`, `STALLED`, `REPLACED`) are relayed as they are.
   `coop_session_destroy` closes with `HOST_LEFT` or `LEFT` through
   `net_link_close`, which lingers, and never destroys the link.
7. When a session message (a welcome, the roster, a notice) does not fit a
   guest's reliable queue, that guest is closed with `STALLED`: its view of the
   seats would differ from the host's from then on.

## Lobby: card, admission, flow

`coop_lobby.h` is the way into a session through a lobby service. It names no
service and no transport: the caller makes every lobby call and every dial,
feeds the answers in, and does the one action each call returns (`CREATE`,
`WRITE_CARD`, `ENTER`, `DIAL`, `LEAVE`). On Steam the binding is its own
feature, `features/steam-coop-lobby`: it makes the `steam_lobby.h` calls and
hands the game `DIAL` to the lobby's owner over P2P; its `steam_coop_lobby_live`
runs this flow end to end on one account. No game drives the flow yet:
a private co-op game lands an invite in its game loop, and the friend check (a
second account on a VM) is T0044.

- **Card.** The host writes `p<COOP_SESSION_PROTOCOL>.b<build_key in 16
  lowercase hex>` under the lobby key `coop`. A guest checks it before it dials:
  another protocol reads `VERSION` (the protocol is read first and alone, so a
  later card format still reads `VERSION`), another build key `BUILD`, anything
  that does not parse `FORMAT`, a value the binding refused (`NULL`) `FORMAT`
  too. One spelling per card; at most 29 characters. The check reads up to
  `COOP_LOBBY_CARD_READ_MAX` (256) bytes and the protocol before the length, so
  a later protocol's longer card still reads `VERSION`. Lobby data is
  untrusted: the card only spares a dial that would be refused, and the
  handshake still decides.
- **Admission.** `coop_lobby_admit(host, id, members, count)` admits a current
  lobby member, or a player whose seat the host's session holds
  (`coop_session_holds`: seated, or kept with `keep_seats`). A seat is held
  from the moment its player is seated until the game frees it or the session
  ends: a seated player who leaves the lobby can come back, and admission alone
  remembers nothing, so a member the session then refuses (`FULL`, `BUILD`)
  is a stranger once it leaves the lobby. Anyone else, and identity 0, is
  refused with `NOT_INVITED` (1015). The host's transport calls it before it
  accepts a connection (`steam_net_link_config_t.admit` on Steam), so the
  session never sees a stranger; the refused guest reads 1015 as its link's
  close reason.
- **Flow.** Host: `IDLE -> CREATING -> HOSTING`, ended by its own leave
  (`HOST_LEFT`) or by the service dropping its lobby (`KICKED`). Guest: `IDLE ->
  ENTERING -> CHECKING -> DIALING -> SEATING -> IN_ROOM`; the session's WELCOME
  seats it from `DIALING` or `SEATING`. A start while a flow runs is ignored: a
  join request in the middle of a run is the game's to show. No host migration:
  an unseated guest whose host is no longer the lobby's owner, or left the
  lobby, ends with `HOST_LEFT`, and so does one that finds itself the owner on
  entering (the host left as it came in) unless `dial_own_lobby` is set, which
  only development runs of one account do. A lobby call the service refuses at
  once goes back in as `coop_lobby_flow_refused` and ends the flow with the end
  its answer would have had.
- **A lobby event never ends a seated run.** A seated guest (`IN_ROOM`) ignores
  `KICKED`, an owner change and a member's leave: only its session's close or
  its own leave ends it, and a host that really left closes the session with
  `HOST_LEFT` anyway. When its host is no longer in the lobby, a seated guest
  gets `ACT_LEAVE_LOBBY`: it leaves the lobby and plays on. Steam would make a
  guest the owner, and an invite or "Join Game" would then dial a player who
  hosts nothing. A host's session is never the flow's: `LEAVE` tells a
  host to leave the lobby, not to end its run, so a host `KICKED` from its lobby
  keeps playing with its seated guests (their seats are the session's) and may
  host a new lobby for anyone new.
- **Lobby ids.** Every service answer and event fed in names its lobby
  (`created` brings it), and one about another lobby, or before the flow has
  one, is ignored: what a left lobby queued never reaches the next flow.
- **Admission grace.** A host's service may learn of a new member after that
  member's dial reaches the host and refuse it with `NOT_INVITED`. For
  `admit_grace_s` (5 s) after entering, a guest refused that way while dialing
  waits `COOP_LOBBY_REDIAL_S` (0.5 s) and gets `DIAL` again from
  `coop_lobby_flow_update`; the caller destroys the refused link and session
  first. After the grace, or for any other end, the flow ends. The race needs
  two accounts and is proven by the pure tests only until the two-account run.

| End | Code | When |
|---|---|---|
| `COOP_LOBBY_END_CREATE_FAILED` | 3001 | the service made no lobby |
| `COOP_LOBBY_END_FULL` | 3002 | no room in the lobby |
| `COOP_LOBBY_END_GONE` | 3003 | the lobby no longer exists, or has no owner |
| `COOP_LOBBY_END_DENIED` | 3004 | banned, blocked, limited account |
| `COOP_LOBBY_END_ENTER_FAILED` | 3005 | the service failed for a reason of its own |
| `COOP_LOBBY_END_NO_CARD` | 3006 | no card within `card_timeout_s` (5 s) |
| `COOP_LOBBY_END_TIMEOUT` | 3007 | no create or enter answer within `service_timeout_s` (20 s) |
| `COOP_LOBBY_END_KICKED` | 3008 | the service removed this player from the lobby: a host (its run goes on) or an unseated guest (on Steam, `LobbyKicked_t` names a lost connection) |
| `VERSION`, `BUILD`, `FORMAT` | 1003, 1004, 1008 | the card, before any dial |
| `HOST_LEFT` | 1002 | the host ended the run; before the seat, the host left the lobby or lost its ownership, or this player entered as the owner |
| `NOT_INVITED` | 1015 | the host's admission refused this player (after the admission grace, while dialing) |
| link and session reasons | as they came | `UNREACHABLE`, `TIMEOUT`, `FULL`, ... after the dial |

## Silence, stalls and floods

Each side judges its paths at `end_tick`, and only when that tick's polls
emptied the link, so its own stall never reads as the peer's silence:

- **Silence.** A seated peer heard from for none of `silence_timeout_s`
  (default 45 s) is closed with `TIMEOUT` (1014); a host keeps the seat as for
  any end but a kick, and a guest gets `CLOSED`. Every seated side sends a
  state packet at least every idle ticks, so silence is a stopped process or a
  dead path. 45 s: a stall of 30 s (a minimised window, a debugger, a hung
  driver; the stand's edge_minimize scenarios) resumes in its seat with its
  catch-up to spare, one of a minute does not hold the others' world. A link that names its own timeout
  (`net_link_timeout_s`: Steam's `timeout_s`, 60 s by default) must have a
  longer one, or `coop_session_host` and `coop_session_join` refuse the config
  (`coop_session_config_error` says why), since the link would end every seat
  first with its own `TIMEOUT`; with a link that cannot tell, keep it longer
  all the same. Steam notices silence only while reliable data waits, and its
  networking thread may answer for a process whose game loop stopped, so the
  session's own judgement is the one that holds on every transport. Every seated side
  sends a state packet at least every `COOP_HEARTBEAT_S` (1 s) of its clock,
  whatever its idle ticks and frame rate, so a peer's judgement never depends on this side's timeout and
  none travels in the handshake; `silence_timeout_s` is at least
  `COOP_SILENCE_TIMEOUT_MIN_S` (5 s, five heartbeats). After this side's own
  pause, or a stretch of polls that never emptied the link, longer than a
  heartbeat, its silence and stall clocks start over.
- **Stall.** A host closes with `STALLED` (the seat kept as for any end but a
  kick) a guest whose game acknowledged no newer state packet of the host's for
  `silence_timeout_s`, this tick's acknowledgements included, judged on the
  newest packet it acknowledged, whatever the fate window still remembers. An
  acknowledgement counts only if it names a number the host sent on that path
  (from 0 to its newest, compared unsigned).
  A session acknowledges a packet only once its poll took it, so this is the game
  reading, whatever its transport acknowledged into a receive buffer (Steam
  does, while the game does not poll). The host sends a state packet at least
  every heartbeat, so a reading guest acknowledges within about a second; a
  path that delivers none for the timeout counts as stalled, unplayable all
  the same. Under a sustained record burst the state lane gets
  `COOP_LANE_WEIGHT_STATE` parts of `COOP_LANE_WEIGHT_STATE +
  COOP_LANE_WEIGHT_RECORDS` of the path, so the guarantee holds for a sender
  paced by `coop_pace` only on a path of at least
  `coop_session_stall_rate_min(session, pace)`, the largest of three terms. The
  pace term: the slowest pace's cycle, budget_min + `COOP_WIRE_STATE_BYTES`
  every interval_max ticks with the heartbeats inside it, over the state's
  share (today 1 of 8): 19 920 B/s for a 64-byte floor at 60 Hz and interval 2.
  The record term: one largest reliable message (the session's record cap, at
  most `COOP_RELIABLE_CAP`) every `COOP_HEARTBEAT_S` over the records' share
  (7 of 8), since a link that sends a record whole holds the state behind all
  of it: 18 725 B/s at the full cap. The queue term: the state packets the
  queue cap admits (`coop_session_state_queue_max` and the one that crosses
  it) carry one old acknowledgement and must drain within a heartbeat at the
  state's share: 28 800 B/s for 1200-byte unreliable messages, which rules
  over both others at those settings. Below it even the slowest pace queues, its acknowledgements go
  stale, and a burst longer than the timeout can close an honest peer
  `STALLED`. A state packet also waits behind no more than two largest state
  packets: while the link holds back that many unreliable bytes to the peer
  (`net_link_stats` pending unreliable bytes, read at each send, so one tick's
  own packets count), `coop_session_send_state` answers `DROPPED` and a
  heartbeat waits, so an acknowledgement is never seconds stale behind its own
  queue. A link that counts what only waits for the tick's flush is flushed and
  read again past the cap, so a link with no rate limit holds back nothing and
  nothing changes.
- **Full.** The session's own reliable messages (welcome and roster, seat
  notices, a baseline's cut) never close anyone on `FULL`: one the link cannot
  take waits in the path's outbox and goes, in order, before anything later on
  that path, state packets and heartbeats included (a state send answers
  `DROPPED` meanwhile), retried at every `end_tick`. The session's own messages in an outbox take
  a path's message slots first, with one exception once the welcome and the roster are with the
  link, whatever notices still wait behind them: a state whose last transmission is two
  `COOP_HEARTBEAT_S` old is overdue and takes the next free slot ahead of everything, the outbox,
  the turn holder and the rank, but never two slots in a row. It has the first try of each
  tick: once the link refuses it (or the queue cap above holds it), the rest of that tick goes
  by the usual order, and the precedence returns next tick. So a heartbeat leaves within two
  heartbeats and one slot release however many notices or holders wait, and a link that frees a
  slot only every two heartbeats still carries other work between heartbeats. The game's state
  on an overdue path takes that path's turn: a state send never sends an empty heartbeat ahead
  of it, on that path or any other, and those wait for `end_tick`. When the link or the queue
  cap refuses the game's state on the overdue turn, the empty heartbeat goes at once instead,
  as it may fit where the game's did not. Only paths go anywhere: the host's own seat and a
  guest's view of the other guests send nothing. The outbox keeps
  its order, and records still wait behind it. Then three classes take turns
  (`src/coop_slots.c`): the state, records and baseline pieces. The state is
  one class whether the game's state or an empty heartbeat: a state packet is
  a heartbeat, and a heartbeat due by the clock (`COOP_HEARTBEAT_S`) is demand
  of the state's, sent on its turn from `end_tick` or from a record's or a
  piece's call. A class waits when it was held back or the link refused it (a
  state send held back answers `DROPPED`, a record `FULL`). The three rank by
  when they last transmitted: the first that waits holds the turn and keeps it
  until it transmits, however long the link takes to free a slot, so none is
  passed over twice in a row while it waits, whatever order the game calls them
  in. Only a transmission moves the order; a refusal says nothing about whether
  a slot was free, since the link frees one only once the peer has read what
  came before. A holder that has not transmitted for two ticks and a heartbeat
  of time passes its turn at the end of the next tick, keeping its claim,
  whatever held it back (the link, the outbox or the order), so a class the
  link keeps refusing or the outbox keeps waiting holds the others, and the
  heartbeat with them, back no longer than that; the tick between gives a
  holder that asks every tick the slot that frees as it reaches the limit. The three classes take turns, so a state packet may wait for two
  others: a link that frees fewer than three message slots a heartbeat
  (`COOP_HEARTBEAT_S`) cannot carry the heartbeat and is outside this
  contract; there the turns can also fall out of step with the link. A refusal by the session's own
  byte reserve claims nothing; a claim
  the game does not retry for two ticks and two heartbeats of time is given
  up, before the tick's heartbeat is decided. A guest's hello the link
  refuses goes again each tick until the handshake deadline. The outbox holds `COOP_OUTBOX_MAX`
  messages (24 at 8 seats): a welcome and the roster, a cut, and a LEFT and a
  JOINED for several changes of other seats while the guest cannot take them;
  only a guest that stopped reading fills it, and then it is closed `STALLED`.
  Every path also keeps `COOP_SESSION_RESERVE` reliable bytes free of the
  game's sends. A record while the outbox is not empty, one that would take
  the reserve, or one the link refuses is answered `COOP_SEND_FULL` and not
  sent; nothing closes and the game decides. Baseline pieces wait the same
  way, behind their cut. A link whose reliable capacity is known and holds
  fewer than three largest messages, or no largest message beside the
  reserve, is refused at create. The only closes are the acknowledgement
  deadline (`STALLED`), silence (`TIMEOUT`) and a full outbox.
- **Flood.** A path delivers at most `state_per_tick_max` state packets a tick
  (default 33, all an acknowledgement can name) on this side's clock, empty
  ones included; unused allowance carries over for `COOP_STATE_BURST_TICKS`
  ticks, or for one whole gap between `set_time` calls, so the packets that
  waited out this side's own stall all arrive; a seat starts with the burst,
  and the first `set_time` grants nothing for the clock's origin. The rest is dropped unread and
  counted in `state_flooded`; nobody is closed for it.

## Pacing a weak channel

`coop_pace.h` is a plain-data helper beside the session, one path per seat:
the game feeds it `coop_session_stats` once a tick and asks, per seat,
`coop_pace_due` (does this tick send a state packet) and `coop_pace_budget`
(how many bytes it may take), and gives `coop_pace_idle_ticks` to
`coop_session_set_idle_ticks`. The signal is the link's unreliable queue on
the path over the state rate handed to it: past three ticks to drain, the
channel carries less than is sent. It steps down at most once per hold (four
ticks or two of the least round trips seen, since the queue it answers inflates
the current one): the interval 1 -> `interval_max` (2: 30 packets a
second at 60 Hz), then the budget x0.7 to `budget_min`. It steps up one step
per clear time of a clear queue; each step up is a probe until the next, and a
full queue before then, however late, doubles the clear time (2 s to 32 s), so
a channel at the edge is probed ever more rarely. Only a queue empty for 32 s
returns the clear time to 2 s, and forgets the last probe with it. `coop_pace_annotate` writes each
path's interval and budget into the stats, and the overlay prints them (the
compact line only when the interval is not 1). Any sender may use it or
replace it: the session never reads it.

## Finding what a channel carries

Steam sends at a fixed rate whatever the channel, so on a narrow one the queue
stands in a router where nothing on this side sees it. `coop_rate.h` finds the
rate, one path per seat: the game feeds `coop_rate_update` the wire's round
trip, the bytes handed to the link and still queued there, and the state packets
that arrived and were lost (`coop_seat_stats_t`), and gives the answer to
`net_link_set_rate`. The queue then stands in the link, where lanes share it by
weight and `coop_pace` and the state queue cap see it.

The round trip over the least of the last 15 to 30 seconds is time spent in
queues. Over 60 ms twice in a row, or with 15 % loss, the rate falls to what the path
was measured to carry; under 30 ms it climbs, fast while the traffic uses it and
slowly while it does not. Loss after a second of silence is a peer that froze
and does not count; a round trip that four cuts did not shorten is a new route. Guests who
share the host's connection see the same queue and converge on equal shares.
Plain data like `coop_pace`: a room on a local network needs neither.

## Kept seats

A host created with `keep_seats` keeps a guest's seat for its player when the
guest's path ends for any reason but `coop_session_kick`: the end of the link
(`TIMEOUT`, ...), the guest's own leave, `FORMAT`, `STALLED`, `REPLACED`. The
player is the seat's non-zero link identity with its player key; identity zero
is never kept. `SEAT_LEFT` is still reported (with `kept` set) and the other
guests still get LEFT: the game drops the player's character and load. While
kept, the seat reads not seated and sends to it answer `NO_SEAT`; nobody else
is seated there (a newcomer finding only kept seats gets `FULL`); the player
coming back is seated there with the usual WELCOME, roster and `SEAT_JOINED`,
even while the host is shut. A seat stays kept, with no timer, until the game
calls `coop_session_free_seat` (true when the seat was kept) or the session
ends: how long a run waits for a player is the game's policy. Keeping off is a
free seat once its player left. A kept seat trusts the link identity like a
takeover.

Two windows of one account have one link identity (Steam's SteamID over the IP
link with `local_without_proof`); the player key tells them apart. The game
passes the same key on every join of one instance, so a reconnect, a relaunch
after a crash included, finds its seat: the dev launch of several windows passes
each its window index. Zero keys the seat by the link identity alone, the right
choice for one window per account.

## Acknowledgements and packet fates

Per seat and direction, the receiver keeps the newest state number it got, `R`,
and a 32-bit mask: bit `i` set when `R - 1 - i` arrived. Numbers are 32 bits
(`a` is newer when `(int32_t)(a - b) > 0`), which is exact while a path sends
fewer than 2^31 packets: twelve days at 2000 a second. A
packet is taken when it is newer than `R` (the mask shifts), or within the 32
before `R` and not yet in the mask. `R` itself or a packet with its bit set is a
duplicate, and one more than 32 behind `R` cannot be placed: both are dropped
and counted in `state_stale`.

Every state packet carries the sender's tick, and the receiver keeps the newest
tick of any packet it took (compared as a signed 32-bit difference). A packet it
cannot place by its number restarts the window only when its tick is newer than
that: after a long one-way silence the sender's numbers may have come round, and
its fresh packets would otherwise read as old. A packet ahead by its number but
stamped before that tick is a copy from more than 2^15 packets ago and is
dropped. A late copy always carries an old tick, so the network can never make a
packet come twice, whatever the send rate; a peer back from a long freeze
carries newer ticks and is taken at once. The promise is against the network: a
peer that forges its own stamps only disturbs its own path.

Every state packet carries `has_ack`, `ack = R`, the mask, and the ack wait: how
long `R` waited on this side before this packet left, in quarter milliseconds,
`0xFFFF` when it does not fit (no round-trip sample then).

The sender keeps the fate of its last `COOP_FATE_WINDOW` (256) packets. Only a
packet of the peer's newer than every earlier one, and one the receive window
takes by its number and its tick, carries acknowledgements that count: a
reordered packet carries an older word. On an acknowledgement that names a
packet it sent within that window:

- `ack` and every packet named in the mask become `ARRIVED`, if still
  `PENDING`;
- the newest `ack` seen only moves forward (one that aged out of the window
  counts as none); every `PENDING` packet more than 32 behind it becomes
  `LOST`. A reordered, older acknowledgement could still name such a packet;
  calling it `LOST` errs on the safe side;
- a packet that ages out of the window answers `LOST`.

`ARRIVED` and `LOST` are final. A bit is set only for a packet handed to the
other side's game (or an empty one taken by its session), so `ARRIVED` is never
wrong; a delivered packet whose every acknowledgement was lost reads `LOST`,
the safe direction. So does each packet beyond the newest 33 that a receiver
took in one poll (after a stall): one redundant resend. `loss` in the seat stats
is lost over resolved packets in the window, the session's empty ones too.

## Round trip

The first acknowledgement that names packet `p` as its `ack` gives one sample:
`now - sent_at(p) - ack_wait`. Smoothing is RFC 6298's: the first sample sets
`rtt = s`, `dev = s / 2`; then `dev = 3/4 dev + 1/4 |rtt - s|` and
`rtt = 7/8 rtt + 1/8 s`. Time is only what `coop_session_set_time` gave. What
the estimate reads:

- Each one-way delay rounds up to the next poll of the side it reaches, so the
  estimate reads up to about two frames above the path: a 50 ms path at 60 Hz
  reads 66.7 ms.
- Under jitter, samples come only from packets that became the newest, which
  are the early ones, so the estimate can read a few ms under the path's mean.
- A side whose poll came more than 50 ms (or three ticks at a slow tick rate)
  after its last poll that emptied the queue measured its own stall: samples
  taken in that poll are skipped.
- A guest reports its hello-to-welcome round trip until its first state
  sample.

## Baselines

`coop_session_send_baseline` copies the bytes into the seat's buffer (taken at
create: `baseline_max` per guest seat on the host, one on a guest). Each
`end_tick` hands the next pieces, each at most `COOP_RELIABLE_CAP` with its
header (less on a link with a smaller reliable limit), to the link while it
keeps less than 64 KiB of reliable bytes queued for that guest (always at least
one piece). The baseline has left when the last piece is handed over; until then
a second one returns `FULL`. A seat that leaves drops its baseline in flight.
The guest puts the pieces together in its own buffer and hands out one
`BASELINE` event with the host tick of the send. `coop_session_baseline_progress`
reports bytes handed over (host) or received (guest).

`coop_session_send_baseline` cuts the baseline: it sends a CUT on the records
lane at once, ordered with the records, and refuses the baseline whole (`FULL`)
when that lane has no room for it. Records sent before the call are inside the
baseline; records sent after it apply on top of it. The bytes travel on their
own lane, so records overtake them; the guest puts the order back:

- The k-th CUT on the records lane cuts the k-th baseline on the baseline lane;
  both lanes keep their order, so either may arrive first.
- From the moment the guest reads a CUT whose baseline is not out yet, it holds
  every later host record (and any later CUT) in arrival order.
- A baseline goes out as `BASELINE` once it is whole and its CUT has been read;
  the records held behind its CUT follow it, one per poll, up to the next open
  CUT. The game sees the records before the cut, `BASELINE`, the records after
  it; it counts nothing.
- The guest has room for one baseline. A baseline is replaced when the next
  baseline's first piece arrives before its own CUT was read (a game sending
  baselines back to back on a lossy path), whether it was whole or not: the
  records between the two cuts are inside the newer one and are dropped as they
  come, never held, so they cannot fill the hold.
- The hold is bounded: `record_hold_max` bytes (zero: `baseline_max`; never
  less than one CUT and one largest record behind it), each record or CUT held
  costing 9 bytes more.
  Past it the guest closes with `BACKLOG`. A CUT whose baseline never comes
  ends there, or at the game's own limit for a join with no baseline: the
  session never times a join out. A baseline whose CUT never comes is never
  handed out.

Seat notices are not held: `SEAT_JOINED` and `SEAT_LEFT` reach the game when
they arrive. Between WELCOME and BASELINE, state packets describe a world the
guest does not hold yet.

## Measurements for an overlay

`coop_session_stats` reads every path at once into plain data: round trip and
its deviation, loss, the link's reliable and unreliable queues
(`net_link_stats`), the state packet counts, and the bytes the session handed
to the link and took from it per lane (`sent_bytes`, `received_bytes`, its own
headers and empty packets included, counting from the moment the seat is
taken). `coop_session_stats_format` turns one snapshot into labelled lines
(`coop_session_stats_format_compact`: one line a path, for a corner of the screen);
given an earlier snapshot and the seconds between them it prints bytes per
second (kilobytes, one decimal) instead of totals, and a seat whose counters started over prints totals
rather than a negative rate. It is pure, so a game's overlay and a DevAPI
command print the same text: the command samples twice (or keeps the overlay's
earlier sample) and prints the formatter's output.

## Traffic from a recording

A net-link capture (`net_link_capture.h`) attached to every endpoint's link,
tagged with the endpoint's seat (host 0, guest N as N), records one session.
`coop_capture_report_read` (`coop_capture_report.h`) turns it into each
endpoint's bytes per second up and down, mean over the recording and worst
over a window, per lane; `coop_capture_report_format` prints it, and the
`coop_capture_report <capture> [window_s]` tool does both. The capture is
untrusted input, damaged in two ways. A record the link's format allows but
the session does not (a tag past the seats, a stamp past 2^51 microseconds)
is refused, counted, and the read goes on; a lane past the session's three is
a game's extra lane, counted per lane like the others and printed when it
carried bytes. A
record the link's reader refuses (cut short, a time going back, a lane past
`NET_LINK_LANES_MAX`) ends the read with `cut`; what came before it stands.
Windows run from 0.001 s to 3600 s in whole microseconds, and records fall
into them by their integer stamps.

## Memory

All of it is taken in `coop_session_host` / `coop_session_join`: about 26 KB of
fixed state for 8 seats (2.6 KB per seat, mostly the fate window, and the
table of 32 waiting peers), one scratch
buffer of the larger of the state limit and `COOP_RELIABLE_CAP`, the
baseline buffers above, and on a guest that takes baselines the record hold.

## Validation

These suites run on `net_link_sim` in virtual time (`test_coop_lobby` is pure but for its admission cases), label `core`:

- `test_coop_wire`: every kind round trips; header sizes against their bits;
  every truncation, wrong lane, reliability and direction, trailing byte, set
  padding bit and field rule is refused; the empty state packet is accepted;
  another protocol's HELLO is read to its number only; 40 000 seeded buffers
  with guard bytes and exact-size heap copies.
- `test_coop_session`: four seats and the roster on every side, a fifth guest
  refused with `FULL`; `BUILD`, `WORLD`, `VERSION` (hand-built HELLO), a guest
  with no world key gets the host's byte for byte, a new world key; takeover,
  identity zero never taking over, kick with a game code, shut host with a
  returning player; host and guest destroy, link timeout, handshake timeout on
  both sides, a guest that cannot connect; waiting peers, the table alone (full,
  a repeated identity, identity zero) and two nameless guests in one tick;
  kept seats (a timeout keeps the seat, a stranger gets `FULL`, the player
  returns to it, a shut host still seats it, free releases it, a kick, keeping
  off and identity zero keep nothing);
  `STALLED` for a notice and for a welcome; the event queue at its worst case (a
  takeover whose notices stall six guests, then a kick while they are handed
  out; every seat kicked between two polls; a stall cascade; a full link batch);
  a baseline whose cut finds no room is refused whole; the
  leave-code relay; time that goes back; nothing leaves
  without `end_tick`; exact size limits; one baseline at a time and the guest's
  limit; role and argument errors; configs out of range; every close name.
- `test_coop_traffic`: receive and send windows (the stamp rule for a restart,
  several packets a tick, a long one-way silence),
  loss over resolved packets, RTT smoothing, the clock alone (best per bucket,
  pause, wrap); 13 000 records once and in order at 5% loss with jitter,
  duplicates and reorder, three seats, both ways; 70 500 state packets across
  the 32-bit wrap where every `ARRIVED` was delivered, every delivered one ends
  `ARRIVED`, no fate flips; fates that resolve with a game that sends no state;
  a `DROPPED` packet that takes no number; no packet twice on a network with
  30% duplicates, reorder by 2.5 s and a host that pauses; a receiver frozen
  past 33000 packets that takes fresh packets at once; idle ticks that leave
  the packet rate to the game; RTT within its band on six path
  settings, with a side that steps ten times a second and at a 10 Hz tick rate;
  the handshake seed; a stalled side and a loop that stops reading; a 150 KB baseline whole under loss and a rate limit
  behind records; a 500 KB baseline on Steam-sized link limits with records
  flowing; records sent before and after a baseline's cut keep their side of it
  though the later ones overtake it, and progress; a baseline of a leaving seat
  dropped.
- `test_coop_extra_lanes`: messages on an extra lane pass both ways between
  seated peers, byte for byte with their lane; a peer still greeting is
  dropped, not closed, and heard once seated; a guest drops the host's extra
  messages until the host's seat joined, and gets one ahead of a record held
  behind a baseline; a guest whose session stopped while its extra lane talks
  on is closed `TIMEOUT` or `STALLED`, its `heard_s` never moving; a lane past
  the extra ones closes with `FORMAT` on both roles; the capture report counts
  the extra lane and prints it; the stall rate grows by the extra weight;
  configs whose lanes do not match `extra_lanes` are refused.
- `test_coop_hostile`: a raw link throws garbage, cut packets and well-formed
  illegal ones at a host (before and after its handshake) and at a guest (from
  a raw host link); each offender is closed with `FORMAT`, the session goes on
  and the seats that behave keep their traffic; a peer that replays its numbers
  and stamps is heard once, and a forged stamp is one more state; CUT before the host's seat joined, on the wrong lane or to a guest
  that takes no baselines closes with `FORMAT`; two cuts back to back each keep
  their records; a baseline ahead of its cut waits for it and a newer one
  replaces it; a cut with no baseline, or cuts alone, fill the hold and close
  with `BACKLOG`, no later record reaching the game.
- `test_coop_lobby`: cards read back as their build; another protocol reads
  `VERSION` whatever follows and however long; every one-byte change and every
  cut of a card is refused; the check stops at its read cap. Admission: members
  only, admission alone holds nothing, a seated player is held through a drop
  with `keep_seats` until freed, a member the session refused for want of room
  is not, and without `keep_seats` a departed player is not. The flow: host and
  guest paths, a host whose lobby the service dropped, events of another lobby
  ignored, an owner that is this player, every enter answer, the card before
  any dial, a missing card, a `NOT_INVITED` redialed inside the grace and final
  after it, the host leaving an unseated guest and a seated one only through its
  session, KICKED, an owner change and a member's leave each and together at a
  seated guest (which leaves the lobby only) and a host, a refused service call, ends passed through, configs
  out of range and defaults inside them, every name. Every flow test names its
  timeouts in one explicit config; none leans on a default.

`node features/validate_contracts.mjs` checks this contract.

## Fuzzing

`tests/fuzz/` holds libFuzzer harnesses for the session's parsing of a peer's
packets: a CMake project of its own for clang on Linux (WSL works), which no
consumer adds. Every library is built under ASan and UBSan (float division by
zero included) with `-fno-sanitize-recover=all`, so undefined behaviour aborts
like a crash; it refuses a `CMAKE_BUILD_TYPE`, which would define `NDEBUG` and
drop the asserts. A harness started with `FUZZ_SEED_DIR` set writes packets from
the real writers there and exits; that seeds its corpus.

```sh
cmake -S features/coop-net/tests/fuzz -B ~/g67-fuzz/coop-net -G Ninja -DCMAKE_C_COMPILER=clang
cmake --build ~/g67-fuzz/coop-net
mkdir -p corpus/fuzz_coop_wire
FUZZ_SEED_DIR=corpus/fuzz_coop_wire ~/g67-fuzz/coop-net/fuzz_coop_wire
~/g67-fuzz/coop-net/fuzz_coop_wire -max_total_time=600 -rss_limit_mb=2048 corpus/fuzz_coop_wire
```

- `fuzz_coop_wire`: `coop_wire_parse` on any lane, reliability and direction; an
  accepted packet came on its kind's lane and reliability, in a direction its
  kind may go (from the host anything but HELLO, from a guest HELLO, RECORD and
  STATE), and written again is the same bytes (a hello of another protocol is
  read no further than its number).
- `fuzz_coop_session`: a raw peer attacks a host (beside an honest guest) or a
  guest, with messages up to the link's size, mixed with honest ticks and
  sends; the first byte also picks the honest guest's path (clean, or loss with
  jitter, delay and reorder, which meets cuts and baselines in both orders and
  replaces baselines) and the link's reliable limit (baselines in one piece or
  several). The sessions run with one extra lane (lane 3), so the attacker's
  sends on it reach the session as `EXTRA`, which the shadow accepts only from
  a seated peer (on a guest, only the host once its seat joined). A shadow of every seat holds the session to `coop_session.h`: seats
  and sizes in range, WELCOME first with a seat in 1..seats-1, SEAT_JOINED
  before anything from a seat and SEAT_LEFT its last, nothing after CLOSED, an
  honest seat's records once and in order and its states never twice, each
  with the bytes sent; each honest baseline once, in order, carrying its
  number, with every record before the oldest cut not out yet and none after
  it delivered before it (records skipped only between the cuts of a replaced
  baseline and its replacement); and no attack that closes the honest guest or
  unseats it. A planted drop of a record before a cut fails the shadow within
  ten runs.

## Compatibility

`feature.json.version` is exact SemVer. A PATCH fixes behaviour to match this
contract without changing a byte on the wire. A MINOR adds calls, events at the
end, close codes or config fields whose zero keeps the old behaviour. A MAJOR
changes the wire (any layout above, the kind codes, the lanes, the frozen HELLO
prefix, the ack rule), the meaning of an event, a result or a close code, or a
call. A change to the wire also raises `COOP_SESSION_PROTOCOL`, so builds on
different protocols refuse each other with `VERSION`.

## Extension points

A game chooses the transport, the lobby service (through `coop_lobby.h`), the seats, whether and how long seats are kept, its close codes
(`COOP_CLOSE_GAME_FIRST..LAST`), the build key (content hash mixed with its
net-bits table hashes and tick rate), the world key, the baseline size, the
handshake timeout and the extra lanes for its own traffic, and decides what to forward between guests, what to put in
each state packet and what to do with a fate. Install: [INSTALL.md](INSTALL.md).
