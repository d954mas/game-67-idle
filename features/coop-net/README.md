# Coop net

## Purpose

A co-op session on any `net-link` transport: who sits where, whether two builds may
play together, and three kinds of traffic between the host and each guest. The host is
seat 0. A guest talks to the host only, and the host forwards what one guest must know
about another.

The session knows no world, no physics and no input: every payload is the game's bytes.
The game owns the loop. Nothing calls back, and nothing is allocated after the session
is created.

Bytes from a peer are untrusted. A packet the session cannot parse, or one that breaks
its rules, closes that peer with `COOP_CLOSE_FORMAT`.

## Public surface

The headers are the contract:

- `coop_session.h`: the session: seats, events, sends, packet fates, measurements, close
  codes.
- `coop_lobby.h`: the way in through a lobby: the host's card, admission and the flow. It
  names no lobby service; `features/steam-coop-lobby` binds it to Steam.
- `coop_pace.h`: slows a sender whose link queue grows.
- `coop_rate.h`: finds what a channel carries, for a transport that does not measure it.
- `coop_capture_report.h`: bytes per second per lane from a net-link capture. The
  `coop_capture_report <capture> [window_s]` tool prints it.

| Lane | Kind | Carries | When the path is short of room |
|---|---|---|---|
| 0 `COOP_LANE_STATE` | unreliable | state packets | first, weight 1 |
| 1 `COOP_LANE_RECORDS` | reliable | handshake, seat notices, records, baseline cuts | first, weight 7 |
| 2 `COOP_LANE_BASELINE` | reliable | baseline pieces | last |
| 3.. extra | the game's | the game's own traffic, such as voice | first, weight 1 each |

State shares the wire with records on purpose. A burst of records ahead of the state
would hold every acknowledgement behind it, and a burst longer than the timeout would
close a guest that reads.

**Extra lanes.** Set `config.extra_lanes` and open the link with `coop_session_lanes()`
followed by that many lanes at priority 0 and weight `COOP_LANE_WEIGHT_EXTRA`. Send with
`net_link_send` to `coop_session_peer(seat)`; read `COOP_EVENT_EXTRA`. Extra traffic never
counts as hearing from the peer. Both sides must agree on the count, so fold it into
`build_key`.

**What two builds share.** The same `tick_hz`, record tables, baselines and content. Fold
all of it into `build_key`. `seats` is the host's alone, and each side's `baseline_max` is
its own.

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

Nothing the game sends leaves before `coop_session_end_tick`. The empty state packets keep
acknowledgements, fates and round-trip samples flowing whatever the game sends.

The loop must poll every tick for the round-trip measure to hold: samples taken in a poll
that came more than 50 ms (or three ticks) late are skipped.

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

## Lobby

The card spares a dial that would be refused; the handshake still decides. The host's
transport calls `coop_lobby_admit` before it accepts a connection
(`steam_net_link_config_t.admit` on Steam), so the session never sees a stranger.

A lobby event never ends a seated run: a seat is the session's, not the lobby's. A seated
guest whose host left the lobby leaves it too and plays on, because the service would make
that guest the owner and send joiners to a player who hosts nothing. A host that lost its
lobby keeps its run and may open a new one. There is no host migration.

## Silence, stalls and floods

- **Silence.** A seated peer heard from for none of `silence_timeout_s` (45 s by default) is
  closed with `TIMEOUT`. 45 s lets a window minimised for 30 s come back to its seat. The
  link's own timeout must be longer, or the config is refused.
- **Stall.** The host closes a guest with `STALLED` when her game acknowledged nothing new for
  that long. A session acknowledges a packet only once its poll took it, so this means the
  game reads, not that a transport buffered.
- **Full.** The session's own reliable messages never close anyone on `FULL`. They wait in the
  path's outbox and go first, in order. After that the state, records and baseline pieces take
  turns by which transmitted longest ago (`src/coop_slots.h`). A state packet two heartbeats
  old takes the next free slot ahead of everything, so waiting messages never silence a path.
  A record that finds no room answers `COOP_SEND_FULL` and nothing closes: the game decides. A
  link that frees fewer than three message slots a heartbeat (`COOP_HEARTBEAT_S`) is outside
  this contract. Only a guest that stopped reading fills the outbox, and then it is closed
  `STALLED`.
- **Flood.** A path delivers at most `state_per_tick_max` state packets a tick. The rest is
  dropped unread and counted; nobody is closed for it.

Under a long burst of records the stall guarantee holds only for a sender paced by
`coop_pace`, on a path of at least `coop_session_stall_rate_min`.

## A weak channel

Feed `coop_pace` the session stats once a tick. Ask it per seat whether this tick sends and how
many bytes the packet may take, and give `coop_pace_idle_ticks` to
`coop_session_set_idle_ticks`.

Steam sends at a fixed rate whatever the channel, so on a narrow one the queue stands in a router
where nothing on this side sees it. `coop_rate` finds the rate from the round trip and gives it to
`net_link_set_rate`. The queue then stands in the link, where the lanes share it by weight and
`coop_pace` sees it. A room on a local network needs neither.

## Kept seats

With `keep_seats` a guest's seat stays hers when her path ends for any reason but a kick. How long
the run waits is the game's policy: the seat is kept until `coop_session_free_seat` or the end of
the session. The game drops the player's character and load on `SEAT_LEFT`.

The player is the link identity with the player key. Two windows of one account share an identity,
so pass the same `player_key` on every join of one game instance: a relaunch after a crash then
finds its seat. Zero keys the seat by the account alone, right for one window per account. A kept
seat trusts the link identity: safe on Steam, not where a client names its own.

## Baselines

`coop_session_send_baseline` cuts the world at that call. Records sent before the call are inside
the baseline, and records sent after it apply on top. The bytes travel on their own lane and
records may overtake them, so the guest's session holds the later records back until the baseline
is out. The game sees the records before the cut, `BASELINE`, then the records after it.

- The guest drops the records that come before `BASELINE`.
- The hold is bounded by `record_hold_max`; past it the guest closes with `BACKLOG`.
- Seat notices are not held.
- Between `WELCOME` and `BASELINE` state packets describe a world the guest does not hold yet.
- The session never times a join out. A guest without a baseline ends the join by its own limit.

## Validation

```powershell
cmake --build ai_studio/feature_testing/consumer/build/feature-verify --target test_coop_wire test_coop_session test_coop_traffic test_coop_hostile
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R "^test_coop" --output-on-failure
```

`tests/fuzz/` holds libFuzzer harnesses for the parser (`fuzz_coop_wire`) and the whole session
(`fuzz_coop_session`): a CMake project of its own for clang on Linux (WSL works). It refuses a
`CMAKE_BUILD_TYPE`, which would drop the asserts. With `FUZZ_SEED_DIR` set, a harness writes seed
packets and exits.

```sh
cmake -S features/coop-net/tests/fuzz -B ~/g67-fuzz/coop-net -G Ninja -DCMAKE_C_COMPILER=clang
cmake --build ~/g67-fuzz/coop-net
mkdir -p corpus/fuzz_coop_wire
FUZZ_SEED_DIR=corpus/fuzz_coop_wire ~/g67-fuzz/coop-net/fuzz_coop_wire
~/g67-fuzz/coop-net/fuzz_coop_wire -max_total_time=600 -rss_limit_mb=2048 corpus/fuzz_coop_wire
```

## Extension points

A game chooses the transport, the lobby service, the seats and how long they are kept, its close codes
(`COOP_CLOSE_GAME_FIRST..LAST`), the build key, the world key, the baseline size and its extra lanes. It
decides what to forward between guests and what to do with a packet fate.
