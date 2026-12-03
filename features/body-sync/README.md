# Body sync

## Purpose

Two things for co-op physics on Box3D, both without any game in them:

- **The sync seam** (`body_sync`): the narrow interface through which one
  endpoint's bodies are written to bytes and applied from bytes. Bodies carry
  network ids with a generation, an authority (the seat that simulates them)
  with a number that grows on every change, an optional holder and a few state
  bits. The game moves the bytes, usually over `coop-net`, and keeps the
  policy: what may be grabbed, who wins a dispute. One bit-packed state
  packet per tick and seat under a byte budget, bodies picked by priority,
  rest poses and rare fields held until acknowledged, and a receiver that
  plays copies on a timeline (see "The real seam" below). Authority is the
  host's: optimistic claims, each with the claimant's sequence, answered one
  by one by the host.
- **The stand** (`body_sync_stand`): a host and up to three guests in one
  process, each with its own Box3D world built from one scene, its own seam and
  its own `coop-net` session, joined by a seeded `net_link_sim`. A text
  scenario schedules player actions and network conditions; the run writes
  metrics as JSON and checks invariants at its end. Without a window it runs in
  CTest; a drawer (a window, a game's own target) walks one endpoint's bodies
  through the stand's view calls.

Worlds step at 1/60 s with 4 sub-steps and gravity 12 m/s², single-threaded.
The network runs on virtual time and the host's random draws come from the
seed, so one scenario with one seed on one build gives byte-equal metrics, in
one process or in two.

## Public surface

| Header | What it gives |
|---|---|
| `features/body_sync/body_sync.h` | The seam: `create` with the box and speeds a peer's numbers must stay in, seats joined and left, `bind`/`unbind` an id to a `b3BodyId` with its starting authority, number, hold, holder and flags, a late joiner's table (`table_write` on the host, `table_apply` on the joiner), authority (`claim`, `release`, `poll_claim`, `answer`, `assign`, `set_holder`, `set_flags`, `set_base_motion`), the host's gate on contact claims (`check_contact`, with the claimant's `contact_number`), the tick (`receive_state`, `receive_record`, `apply`, `collect`, `write_state`, `state_sent`, `unresolved`/`resolve`, `peek_record`/`pop_record`), `render_offset`, `traffic` by kind, `meets_characters`, `lost_take` and `round_trip`. Includes Box3D. |
| `features/body_sync/body_sync_types.h` | The seam's plain numbers and types without Box3D. |
| `features/body_sync/body_sync_table.h` | A late joiner's table as bytes with no Box3D: its entry (id, owner, number, hold, holder, flags, base type, source, pose and velocities), `encode`, the joiner's limits, and `check`, which refuses the whole table on any field out of place before any of it is applied. |
| `features/body_sync/body_sync_cues.h` | Cue ids for one-shot events and the intents that cause them: `init`, `make` (an id a seat makes and plays at once), `take` (PLAY, OWN, SEEN, REFUSED, CAPPED or FAR for a cue from the wire), `relay_tick` (the host's tick for a cue it relays), `hold`, `release`, `due` and `held` (a cue waiting for its picture), `reset` (a seat that joined again or left). Pure data; the caller that plays cues links target `body_sync_cues`. |
| `features/body_sync/body_sync_scene.h` | Scenes as C data: body descriptors (shape, size, mass or density, friction, restitution, linear and angular damping, pose, motion, role, flags, model tag, routes, breakable templates), player spawns, the character's tuning, `validate`, the 8-scene catalog and lookup in it or in a caller's table. |
| `features/body_sync/body_sync_scenario.h` | The scenario grammar (top comment), the parsed struct, `parse` and `load`, which refuse with a line and a reason. |
| `features/body_sync/body_sync_metrics.h` | Metric definitions and names, the report structs, schema `body_sync.metrics.v2`. |
| `features/body_sync/body_sync_stand.h` | `create`, `tick`, `run`, `report`, world hashes, the view a drawer walks (`body_count`, `body`: shape, size, drawn pose, model tag, flags, a character's activity), JSON, `print_report` (the command line's text report), the host rules, the checks and `body_sync_stand_main`. |

What a caller of the seam relies on:

- An endpoint that becomes local for a body continues it from the newest state
  it received: pose, velocities, motion locks, flags and hold are the last
  owner's. A claim, a grant and a forced move start with no holder; only a seat
  that left hands its bodies back still naming their carrier. The owner changes
  a body's motion type through Box3D; the seam reads it at collect and sends it,
  so its copies show it.
- A holder is always another bound body, and no chain of holders closes:
  `set_holder` and `bind` refuse an unbound id, another generation of a bound
  slot, the body itself and a loop (INVALID). A state or record received that
  names a body its own holder is malformed and refused whole (FORMAT, counted
  `refused`); a holder received that is not bound here or closes a loop in this
  side's view is an ordering effect, reads as none and is counted `stale`.
  Unbinding a body lets go of everything that names it, on every side: what this
  side simulates takes the motion rule below at once, and a carry that turns
  dynamic so starts at rest. Letting go (`set_holder` to none, or the host's
  `release`) takes the rule at once too.
- The motion type follows the hold, never the last owner, as NGO's
  NetworkRigidbody, Roblox's network ownership and Fusion do it. Whenever an
  endpoint gains or keeps authority (a claim, its grant, a take-back, a
  release, a claim's timeout, a seat's leave, a forced move), the seam sets a
  held body kinematic, driven by its holder, and any other its base type: the
  type it was bound with (bind a body as authored, so it is dynamic unless it is
  a mover that stays kinematic) until its owner sets another with
  `body_sync_set_base_motion` (a route mannequin knocked over is dynamic from
  then on). The base travels with the body's motion and in every authority
  record, so whoever simulates the body next keeps it. A received current type
  was the last owner's hold: adopted by a new owner without that holder, a carry
  would hang kinematic with nothing to move it, for good. A type set through
  Box3D alone on a body nobody holds lasts until its next move, or until its holder lets go. A body that resumes free from a copy its owner drove
  kinematic (a carry) starts at rest at the newest pose received: the
  velocity it carried was its driver's, and no throw let it go. One function
  holds the rule for both implementations (`sync_authority_resume_kinematic`),
  and the stand's `one_owner` checks it at every move of authority.
- A claim is told apart by its sequence. The host polls every claim once,
  answers it with `body_sync_answer` (granted with the claim's hold, or
  refused; UNKNOWN means the claim is gone and the event is dropped), and moves
  a body without a claim with `body_sync_assign`; a move to the host's own seat
  takes over within the call, so what the host does to the body next (a recall
  puts it home at rest) is never undone by the next apply; one granted away in the same
  tick, never a copy yet, goes on as the host simulates it. Only the claimant's newest
  claim of a body counts; a released claim is withdrawn; a release that crosses
  a grant leaves the body with the host; a release older than a forced move is
  stale. Matching relies on seam records arriving reliably and in order; a
  claim whose sequence is not ahead of the seat's last claim is a copy, dropped
  as stale and never polled again. A claim unanswered for 3 s ends as refused
  (the claimant releases the body).
- Every endpoint creates its seam with the same box and speeds (the caller's
  handshake checks that). What the seam writes is clamped into them, so an
  honest body never closes a session; a body leaving the box is the game's
  event to handle.
- The tick order is: peer ticks, receive, apply, the game's actions, the step,
  the game's contact judging, collect (which ends settled holds), sends.
- While a body is a copy the seam owns its type, transform, velocity and
  motion locks: a copy is unlocked, so a rotation-locked body (a character)
  still turns to its owner's rotation.
- How a copy is held and how a body's class is honoured are the seam's.

The stand's headers name no Box3D type: a drawer or a game's scene table needs
no physics headers. The parts of the stand that need no physics (scenes as
data, the catalog, the scenario parser, the action schedule, the host rules'
verdicts, the stand's records, metric arithmetic and JSON) are the separate
library `body_sync_stand_logic` and are tested alone.

Scene catalog: `floor_wall`, `stack10`, `pile60`, `cabinet_mug`, `mannequin`
(one standing, one walking a route), `two_chars_item`, `four_chars_item` (a
thrower and two catchers either side of the box's line), `breakables` (glass,
a crate with contents), `load300` (300 bodies, four players), `dummy_wall`
(a wall and a standing dummy to throw at), `walker_lane` (a mannequin walking
across a thrower's line), `glass_door` (glass and a heavy door, both broken by
an impact claim), `mug_tables` (three light tables and a mug for each, to throw
into them).

The test character mirrors a game's mechanics: a dynamic capsule moved by
setting its velocity, rotation locked, its facing written into its rotation
as a yaw (so it travels with the pose) and its activity into the seam flags'
bits 1..3 (bit 0 is the knock); carrying makes the body kinematic with
collision mask 0 and teleports it to the hold point each step (`hold_forward`
ahead, or farther for a body deep enough to reach her, its near face
`hold_gap` out of her capsule; a stand rule, not the game's, whose heavy hold
sits inside her capsule: a body let go never starts inside its holder); a
throw makes it dynamic again with a settled hold, a light body on a ballistic
arc onto the point, a heavy one (flagged heavy or of `heavy_mass` kg, the
game's class; a grabbable body states its mass) turned to the point with her
and sent along that facing from its hold point at the game's heavy speed
(`heavy_throw_speed` to
`heavy_throw_speed_max` on the floor plane, a throw naming a speed outside
fails) plus `heavy_throw_lift` up; a punch is a cone
test in front, with no physics shape. Host rules stand in for a game's: first
grab claim wins, the loser is refused; a hit claim knocks a mannequin down,
breaks a breakable or pushes an item; an impact of a flying body breaks a
breakable at its `break_speed` and fells a standing mannequin at its
`fall_speed` (5 m/s by default: past a punched item's push, under a throw);
breaking removes the body and spawns its contents and debris from the host's
random draws; what a player who left carried falls where it is.

## The real seam

Six parts decide; the Box3D shell (`src/body_sync_real.c`) only reads bodies,
calls them and moves bodies as they say. None of the parts includes Box3D
(`body_sync_types.h` holds the seam's plain types), so their tests run alone.

- **Codec** (`sync_codec`): record tables on `net-bits`, ranges from the
  seam's limits, precisions fixed. A packet is a run of records, each after a
  1 "more" bit, then a 0 and zero padding; the session's own prefix carries
  the packet number, tick and acknowledgements, so the seam adds no header.
- **Sender** (`sync_sender`): per seat, priorities, the budget, what was sent
  and acknowledged.
- **Receiver** (`sync_receiver`): the newest record per body, newest wins per
  sender tick: what a take-over continues from and what the host relays. A
  copy record has no velocities: a body taken over from a copy continues with
  a velocity estimated from its last two poses.
- **Playback** (`sync_playback`): where each copy is drawn and how it is held;
  see "Playback" below.
- **Policy** (`sync_policy`): every handover the caller does not ask for (a
  flight's end); see "Authority".
- **Authority** (`sync_authority`): claims, answers, releases, forced moves,
  the reliable records; also where each body's state goes and in which record
  kind, when a settled hold ends and what a holder names.

The shell decides nothing that needs no Box3D; the seam suite
(`test_body_sync_seam.c`) runs it over bytes.

One record, bits:

| Part | Fields | Range and precision |
|---|---|---|
| head | slot 10, generation 4, moved 1, sim 1, rest 1, rare 1, relayed 1 | slot below 1024 |
| stamp (moved only) | ownership number 16 | the body's authority number when the state was taken, by which a guest orders records across owners; absent, 0 |
| origin (relayed only) | owner seat 2, age 6 | host ticks since the host took the owner's state, 0..63 |
| copy pose | position x y z, rotation | 1/512 m over the limits' box; smallest three at 9 bits |
| sim pose | position x y z, rotation | 1/4096 m over the box; smallest three at 15 bits |
| motion (sim, not at rest) | velocity, spin | 1/32 m/s in ±max_speed; 1/16 rad/s in ±max_spin |
| rare (when its bit is set) | 5-bit group mask, then the groups present | |
| - motion | kinematic 1, base kinematic 1, locks 6 | |
| - flags | the caller's 4 bits | |
| - authority | seat 2, number 16, hold 2 | |
| - holder | present 1, slot 10, generation 4 | |
| - data | size 4, then that many bytes | 0..8 bytes, the caller's |

On the stand's limits (box 80 x 65 x 80 m, 100 m/s, 200 rad/s) a copy is 96
bits, a moving sim record 201, a rest record 123, a relayed record 8 more,
every rare group 52 more and the data group 4 plus 8 a byte.

Two endpoints must share three byte layouts: these state records
(`SYNC_PROTOCOL`), the reliable records (`STUB_RECORD_FORMAT`) and the late
joiner's table (`BODY_SYNC_TABLE_VERSION`), and the config both ends must agree
on: `tick_hz`, the authority mode, the box, `max_speed` and `max_spin`.
`body_sync_config_key(config)` mixes all of them; a game folds it into coop's
`build_key` beside its own record tables, so builds that disagree are refused
at the handshake with BUILD before any state (the stand does). Changing any one
field changes the key (`test_body_sync_config_key`, a real handshake per field).

`test_body_sync_wire_format` (core) guards each layout by an FNV-1a 64 digest
in `tests/goldens/wire_format.golden` keyed `body_sync_state_v<SYNC_PROTOCOL>`,
`body_sync_records_v<STUB_RECORD_FORMAT>`
and `body_sync_table_v<BODY_SYNC_TABLE_VERSION>`. Its samples are legal and
read back by the format's own reader, and the digest covers the bytes and then
the fields read back (floats by their bits, so a grid moved by a fraction of a
step shows). They put each field at its legal maximum and at distinct middle
values and at fine values (low mantissa bits set, every rotation selector),
walk every flag and lock bit and every boolean alone, reach the largest
legal count (1024 bodies, 1024 table entries), and pack state records three to
a packet, so records start and end mid-byte; a rest and a holder group naming
none are among them. A layout change under the same version fails
and names the constant to bump; after the bump, re-record with
`GAME_UPDATE_GOLDENS=1 ctest --test-dir <build tree> -R wire_format` and drop the old key.
The generation goes as its low **4 bits**: a stale record whose generation
matches modulo 16 reads as current; records are newest-wins per sender, so
only a pose sent before a respawn and read after it could pass. The host
closes that gap with a quarantine: `body_sync_bind` refuses (TAKEN) a
generation equal modulo 16 to one it unbound from the slot less than
`SYNC_POLICY_EVIDENCE_AGE_MAX_S` and the longest playback delay ago (75 ticks
at 60 Hz), on both implementations; another generation binds at once, and
guests bind as the host tells them. On TAKEN a game binds the slot's next
generation (a projectile or debris pool that raises the generation on every
reuse never meets the quarantine, however fast it recycles) or takes another
free slot. A record the old owner sent before she
heard of the unbind arrives within that on a path whose round trip is inside
the evidence cap; one later still can read as the new body's. The number does
not rise across a rebind instead: every endpoint binds the number it is given,
and a guest's copy takes a pose without asking its number. The grids hold while every coordinate of the box is below 2048 m in
magnitude (a float cannot keep 1/4096 m apart past it), max_speed below
262144 m/s and max_spin below 524288 rad/s; `body_sync_create` refuses limits
past them. A position grid ends at its last point inside the box and a
velocity grid has no point past its limit; the writer keeps a velocity or spin
vector no longer than its limit on the grid, and a reader refuses a longer one,
so nothing decoded lies outside the limits. Decoded and encoded again,
positions, velocities and rare groups give the same bits and a rotation the same
rotation within its step (near a tie of its two largest components the dropped
one may change). A packet of the end bit alone is legal and empty.

Which record: a guest sends what it simulates as sim records (the host may
take any of them back at any tick, with velocities); the host sends each
guest every body that guest does not simulate as copy records, relaying other
guests' bodies from what it decoded. A rest pose goes out as the precise
record (sim at rest, no velocities) both ways: it is what the worlds agree on
and where a new owner starts. Every record carries the body's authority
number it was taken under (the ownership stamp). The host takes a guest's poses
only from the owner and under the current number, in that guest's tick order,
which only a taken pose moves: a late packet is stale, and a tick the clock
refuses shuts out none after it. A guest orders the host's records by the same
number against the one authority it holds of the body, whatever moved it last
(a stamp, an announcement, a grant, the table): an older number, or another
owner under the same one, is late; a newer one names the owner on the spot. The
reliable records that move
authority (a grant, a forced move, a release) carry the body's flags, motion
type and locks, so a handover never waits for the state that would carry
them; a new owner that changed them itself since its claim keeps its own.

Priority, per seat: each tick `acc += rate`; a body is due at `acc >= 1` and
a sent body's `acc` goes to 0. A packet takes, within min(budget, capacity):
characters, every packet; bodies unsent for 30 ticks or more, oldest first;
due bodies by `acc`. A record that does not fit is left out whole and counted
(`deferred`); nothing is split.

| Body | rate |
|---|---|
| held, flying (hold until settled), just hit (speed changed by 1 m/s in a tick), or a rare group unacknowledged | 1 |
| any other awake body | 0.25 + 0.75 min(1, (abs(v) + 0.25 m abs(w)) / 2 m/s) |
| asleep, its rest pose not acknowledged | 0.5 |
| asleep and acknowledged | 0, not sent until it wakes |

Asleep means at rest: Box3D keeps a body asleep while the game moves it by
transform (a carried body, kinematic, set to its hold point every tick), so
the seam counts a sleeping body as awake once it leaves the pose it fell asleep
at by the stillness bounds (2 mm, 0.004 rad). Otherwise a carried body would
go out no more once its rest pose was acknowledged, and the peers would show
it left behind its carrier (`carry_gap.max` measures it).

Staleness bound: with M awake bodies and room for N records a packet after
the characters, an awake body goes at most max(4, 30 + ceil(M / N)) ticks
between two packets that carry it, overflow or not. `stale_ticks.max` and
`deferred.count` measure it in a scenario.

Acknowledgement: a packet's rest poses and rare groups are kept for 64
packets per seat under the session's 32-bit number. ARRIVED acknowledges a
rest pose while the body is still in that sleep, and a rare group while it
still has the version the packet carried; LOST, a packet never handed to the
session (no `body_sync_state_sent` before the next write) and one that leaves
the window acknowledge nothing. Numbers match exactly inside the window. "Changed" is on the wire: a body that sleeps again on
the quantized pose already acknowledged is not sent again, unless a moving
record of it went out since. A body's priority and age reset when its packet
is handed to the session, not when it is written. Without fates (no
`body_sync_resolve`) nothing is acknowledged: 200 sleeping bodies then cost
about 1 KB a tick for ever, against nothing once acknowledged.
A record whose authority number or seat changed (a claim granted, a take, a
move) carries every rare group again: the host takes a guest's state only under
the ownership it holds for her, so a group acknowledged under another (a holder
set at the grab, before the grant; a take's states, which declare the grant's
number while the body is still the host's) may never have been read there. A
change of hold alone (a throw) keeps the ownership and resends nothing more.

The budget is 1000 bytes (`state_budget`, 0 takes it), clamped by each
write's capacity. `body_sync_create` refuses a budget without room for one
widest record per seat (one character each, the rule's assumption: a game
with more characters a seat sets a budget with room for them) and one more:
the staleness bound
needs room for at least one record after the characters, and that minimum
gives it. A guest's bodies reach the other guests one tick after the host took
them, stamped with their age. One seam takes about 2.7 MB (1.4 MB of it the
playback buffer), fixed at create. The capacity a caller passes is what the transport carries
after its own prefix: `coop_session_state_max`, which is the link's
`max_unreliable` minus the session's header. The seam's reliable records go
on their own lane and are not in the budget; on the stand's heaviest scenes a
state packet and its tick's records together never passed that capacity
(`flush_over_limit` 0), which matters on a transport that splits a message
sharing a flush with others.

Measured on `pile_throw` (60 light bodies and a ball, one guest, seed 5), mean
bytes a second to the guest: copy 6 210, sim 3 387, held 0 (the only carried
body here is the guest's own, which the host does not send back), authority
843, header 117; 10.6 KB/s in one packet a tick, divergence p95 0.0126 m.

## Playback

A copy is drawn at a playback time behind its owner, from a buffer of what the
owner sent, so a late or reordered packet within the delay changes nothing
drawn, and a lost one costs at most a chord across its gap (a lost snapshot at
a sudden change of motion starts that change a tick early); a cut, a hitch or a
starved body shows as a catch-up the render offset or a dynamic hold smooths
(`src/sync_playback.h` holds every rule and constant).

- **Timelines.** One per owner seat: on a guest the host's bodies play on the
  host's, another guest's (relayed) on that guest's, so a character, what it
  carries and what it threw move together. A relayed record carries its owner
  seat and an age; its sample tick is the packet's tick less the age, the tick
  at which the owner's state lay on the host's clock line for that owner, so
  the first leg's jitter does not reach the second. A state older than 63 host
  ticks is not relayed. Only the host relays: a relayed record from a guest, or
  one naming the host or the receiving seat, is FORMAT.
- **What feeds the clock.** Only records the seam takes (a stale, rejected or
  unknown body's record moves no timeline), and on a guest the host's records of
  a body it still simulates, which are buffered for when it is a copy again: a
  claimant refused plays the owner's states from before and during its claim,
  while a body whose take was confirmed drops the snapshots from before it (it
  simulated on since) and stays where it is until the owner's next state. The
  rare groups those records carry are kept while the claim waits (its hold,
  holder, flags, motion and data, not the pose): the host counts each group a
  packet carried as known once the packet arrived and never sends it again
  unchanged, so a refused claimant dropping them would hold the groups from
  before its take, and take a body the host's agents set going again and again.
- **The clock.** One offset per timeline: each arriving sample gives
  o = sample tick - local tick. A sample above the offset raises it at once (the
  fastest path); otherwise the offset sinks 1 tick a second, never below the
  latest sample's o. The target is local + offset - the delay, 0.1 s (6 ticks at
  60 Hz). Each tick playback moves by pace,
  pace = 1 + (target - playback - 1) / 20 in [0.9, 1.25], and never passes the
  newest sample: it waits there, it never extrapolates. An underrun (playback at
  the newest sample with the target past it) forgets the offset, and the next
  sample sets it: a path that got slower (a latency rise, a sender's hitch, a cut)
  is followed from its first sample after, and the 0.9 pace rebuilds the delay in
  a second, however much slower the path got. Every well-formed sample is filed;
  a forged far tick is a forged value the clock does not defend against. Time is
  counted from each timeline's base with wrap-aware differences, so the owner's
  32-bit tick may wrap. Spans are seconds (delay 0.1 s, jump 1 s, freeze 0.133 s),
  in whole ticks of the seam's tick_hz, at least 2.
- **A new timeline.** Playback starts the delay behind its first sample and the
  copy holds its first snapshot's pose until playback reaches it. A seat that
  rejoins starts a new timeline the same way, its old snapshots forgotten (a
  seat that leaves keeps them; its clock starts over).
- **Bounds.** Playback never decreases, never passes the newest sample, and
  grows at most 1.25 a tick, except at a jump: more than a second behind its
  target it jumps forward to the target (a cut, a long hitch, a latency drop),
  says so, and drops every snapshot it jumped over but each body's newest. A body
  whose newest snapshot is 0.133 s (8 ticks at 60 Hz) behind playback freezes there until its next
  snapshot comes, then plays on.
- **The buffer.** 16 snapshots a body. Position by cubic Hermite between two sim
  snapshots (their velocities as tangents), linearly otherwise; rotation by
  normalized lerp on the shorter arc; a Hermite point stays inside the box of
  its two snapshots, so a fast body that stopped dead between them (a wall) is
  never drawn past where it stopped. A rest snapshot gives its pose to the bit.
  A full buffer drops the oldest once the next one is played, else thins its
  densest stretch, so a long delay plays coarser, never shorter. Rare groups
  (flags, motion, authority, holder, data) take effect at their snapshot's time
  and stay; a late record keeps only groups newer than those played.
- **Two ways a copy is held.** On a guest, and the host's own bodies anywhere:
  kinematic, driven to the playback pose. On the host, a guest's body that its
  owner simulates dynamically (its character, what it carries or threw): dynamic,
  its velocity the owner's plus the error closed over 3 ticks, at most 5 m/s and
  10 rad/s, so it pushes what the guest's body would push and is held by what
  would hold it; an error past 2 m is a placement. It keeps its owner's locks as
  they change (a character cannot tip over); the part of its owner's rotation
  about its locked axes is set once it is off by half a degree (a spin cannot
  turn them), and the free axes follow the spin. It is kinematic while its owner made the body
  kinematic. The correction on top of the owner's velocity lets it run about
  20 % faster than its owner while it closes an error (2.43 against 2.0 m/s
  measured); the pushes it gives match a local character's (a light box pushed
  to 4.61 m against 4.54 m, a heavy one stopping the character at 0.70 m
  against 0.69 m). A body local again continues from the newest state received;
  one already local keeps its own velocities.
- **The speed cap.** A copy is never driven faster than `max_speed` or turned
  faster than `max_spin`: a pose it cannot reach in one step (a teleport, a
  jump of the timeline, a starved body whose next snapshot is many ticks ahead)
  is a placement, and the render offset takes the move.
- **The render offset.** The drawn pose is physics plus the offset
  (`body_sync_render_offset`); physics never sees it. A placement, a take-over
  and a local body turning back into a copy hand it the jump so the drawn pose
  stays; a body that turned local keeps it until it has decayed, or until the caller
  teleports it (`body_sync_teleported` after its own `b3Body_SetTransform`: a recall
  home is drawn there at once). The side that takes a copy over from its own
  picture (a guest's claim) goes on from its drawn pose instead: the offset
  goes into the body, so nothing drawn moves and no glide goes on in a body it
  now simulates. That bake is a placement: where the drawn pose lies inside a
  body this side simulates or static geometry, the body keeps its pose and the
  offset glides out by the law. The other sides close their pictures by the
  law. One law gives the move
  back, whatever set it: each tick the offset closes a tenth of its length at
  60 Hz, never less than 2 cm, a smaller remainder whole, and never more than
  5 cm plus a tenth of what lies past 1 m (the share, the least step and the cap
  are set per second, 1 - e^(-6.32 dt), 1.2 m/s and 3 m/s, so another tick rate
  closes as fast). The cap equals the share's 5 cm at 0.5 m and holds to 1 m,
  where its growth takes over from that same 5 cm, so the step grows with the
  offset and never in a jump of its own. Its turn closes the same share about
  its own axis on the shorter arc, never less than 4 degrees. An offset up to
  1 m so steps at most 5 cm a tick, one of L past
  it 5 cm plus a tenth of L - 1 m; 1 m closes in 29 ticks, 2 m in 39 and 5 m in
  50, 0.83 s: a copy arrives slower rather than jumps. Past
  5 m the offset is cleared and the body is seen to jump: a glide of more is no
  longer read as one body moving. `catchup_ticks.max` holds the scenes to it.
- **No placement inside this side's bodies.** On the host and on a guest, a
  placement of a copy (a first one, one past the speed cap or the dynamic
  hold's 2 m, after a jump of the timeline)
  waits while its pose lies inside a body this side simulates: its own
  characters, what it owns, the game's own unbound bodies (anything not static
  that is not a copy of this seam), shape against shape deeper than Box3D's
  linear slop. Placed there, the copy would fling that body. It stays where it
  is drawn and is placed once the pose is clear, or after 60 ticks in a row
  (`SYNC_SOFT_PAUSE_MAX_TICKS`, the longest pause: the host's answer to this
  side's touch lands within it, so a pose inside this side's body for longer
  is where the owner holds the body, not this side's push seen a loop late). A
  copy never drawn has no pose to keep and is placed at once.
- **A handover between guests.** On the host, a copy that moves from one guest to
  another (a catch, `body_sync_answer`; an `assign`) plays the old owner's
  snapshots no further than the one after its playback time and holds there, frozen:
  the host shows that flight a round trip of the new owner's past where she took it,
  and the old owner's later snapshots, or a dynamic hold extrapolating them, fly it on
  further from her hand. Her first pose is a placement the render offset glides, so the
  host's picture comes to her hand instead of jumping (`catch_guest_throw_250`: up to
  4.5 m at 250 ms).
- **A flight the host plays.** On the host, a guest's throw held dynamic until it
  settles keeps to its owner's motion as played:
  - *Near the host's bodies, never faster than its owner.* Within its step's reach
    of a body the host simulates, the copy's speed, driven or coasting, is at most
    its owner's speed as played; coasting there, and when the host takes the
    flight back from the copy wherever that is, it sheds the correction it last
    carried over its owner's velocity: that is the copy catching up, which the
    host's own simulation would carry into what it strikes, while what it gained
    as it coasted (falling, a knock) stays. The correction
    steers it onto the owner's path, and speed past the owner's (playback catching
    up its clock at a pace up to 1.25, a path rejoined after lost states) would
    strike harder than the thrower's did. It bounds the speed, not the velocity
    along the contact's normal: the copy brings no more energy than the owner's
    body, though it may come in at another angle where its correction steers it.
    Away from those bodies it catches up freely. An owner that slows or rests near
    them holds its copy as slow: one left behind its owner's pose there stays
    behind until the owner's speed lets it close, or until the hold ends and the
    host's take-back places it.
  - *With no later state, on its own motion.* A flight is sent at the full rate,
    so playback held at its newest snapshot for a second tick with none after it
    (a delay of one tick meets each state as it comes), past it, or frozen, means
    its owner's next states are late or not coming (lost, a cut, the contact that
    ended it with its release not yet here): it goes on as it moves
    and meets what is in its way once, as the owner's body did. Driven, that
    snapshot's velocity set again every tick would push on through what it met;
    frozen, the pull back to the pose before the contact would. A slower body's
    states come less often, and between them it is fed forward as before; a
    handover's copy keeps the handover's rule.
  - *Taken back without its contact twice.* A flight its contact ended has its
    newest state from before the contact (the release goes out from that tick's
    collect, after the step): at the release the host takes the body back from
    that state while the copy has not played past it, and from the copy itself
    once it has.

  `mug_table_100` and `_250` hold the host to this with `expect moved ... solo`.
  A flight that coasts through a long cut
  meets whatever is in its way: in `edge_throw_cut` (3 s) it flies on into the
  wall rather than hovering where its states stopped, and `aligned_gap.p95`
  rose from 1.99 to 4.51 m over seeds 1-6, under the 10.5 m bound. `test_body_sync_real` requires
  the copy of a frozen flight to fly on.
- **Data and characters.** `body_sync_set_data` gives a local body up to 8
  opaque bytes (the stand's character activity), sent as the fifth rare group
  until acknowledged; `body_sync_data` reads them, on a copy as of its playback
  time; the handover records (grant, forced move, release) carry them as they
  carry flags. With `character_category` set, a LIGHT copy's shapes stop
  colliding with that category (this endpoint's own characters): the seam takes
  those bits off each shape once and puts back exactly the bits it took, by
  shape id, when the body is local again, unbound or the seam destroyed; the
  caller may change the rest of a copy's filters and add shapes meanwhile.
  Bind refuses a body of more than 4 shapes then. `body_sync_playback` reports the owner tick a copy shows,
  for measurement, and none while it has nothing to play.

The stand's host rule grants a guest's grab within the reach plus 1 m of slack
(`STAND_CLAIM_SLACK_M`): the host sees the claimant's character one way plus the
playback delay late, and 1 m covers 280 ms at walking speed. A game's own rule
should judge the reach at the claimant's tick instead (from the claim, or the
claimant's state at that tick), not on the host's late copy.

## Authority

The host owns every free body. A guest owns what she claims and the host
grants: a body in her hand (`BODY_SYNC_HOLD_UNTIL_RELEASE`) and, once she lets it
go, its flight (`BODY_SYNC_HOLD_UNTIL_SETTLED`). Everything else she shows
through playback. There is no other hold: a claim with a hold past
`UNTIL_SETTLED` is FORMAT, never asserted.

- **When a flight ends.** At its first contact with a body that is not
  static, when it sleeps, or after 600 ticks of flight (10 s at 60 Hz,
  `SYNC_POLICY_AGE_TICKS`): one rolling on a floor for ever goes back too.
  Ending a flight only at rest instead keeps the thrower judging contacts with
  the host's bodies, which the host meets through a copy a delay late, so one
  side no longer judges a contact (measured on the stand's random sweep: a third
  of the struck tables moved less than half as far as solo, where the first
  contact keeps them as solo to 0.1 mm).
- **A catch.** A caller's claim is the caller's to answer: `body_sync_answer`
  may grant a body another guest flies, an arbitrated end of hers (her late
  states are dropped by their number, her contact claims count within the
  grace), and `body_sync_answer_as` grants under another hold than the one
  claimed (the claimant keeps simulating under her own). The host's move to
  another guest forgets what it received (its hold, holder and pose; from a
  guest the flags and data stay the body's, from the host they are the host's
  own), and a copy shows its played flags and data only while they are its
  current owner's, so `body_sync_authority` there reads the grant's hold and no
  holder until the new owner's states come. The stand catches only a throw in
  flight: a hold until settled with no holder, under an ownership the host
  itself granted as a grab, from the thrower's release until the seam ends the
  hold at its first contact or rest. A catch is granted into her hand (until
  release) whatever hold she claimed, so a caught body is never caught back
  until thrown from a granted grab, and two catchers of one throw get it once
  (`catch_guest_throw_100`, `catch_guest_throw_250`, `catch_race`;
  `test_body_sync_claims`: a forged catcher). A game judges a later claim on
  its own record of what it granted, never on `hold` alone. The catch is judged
  on `body_sync_check_contact` of the catcher's character and the body: the gap
  within her grab (her reach less the capsule's radius) and the measure's own
  slop for its evidence.
- **The host's hold.** A guest's body is held on the host as any dynamic copy
  (owner's velocity and the closed error), and keeps `character_category`'s
  bits there, so the host's character meets it.
- **The return.** By confirmation: the owner's state is the truth, and a
  hand-over at rest moves nothing, since the receiver already holds that state.
- **A guest that leaves** hands its bodies back as any seat does (from its
  newest state, velocities included).

- **Contact claims.** The owner of a body judges its contacts and the host
  checks the claim with `body_sync_check_contact(seat, agent, number, target)`;
  the claim names `body_sync_contact_number` (the number the body's states
  declare, so a waiting take names its grant's, a take right after a release
  the host has not answered yet included; a claim that is not a take names
  none until it is granted, since the host takes none of its states before).
  The game sends its claim after that tick's seam records of the seat, on the
  same ordered lane: the contact that ends a flight sends its release first, so the host has the
  body back before it reads the claim, and a gate on "owns it now" alone would
  refuse every honest one. The host keeps, per seat and body, that seat's newest
  ended ownership: its number, how it ended, the host's tick then and the
  seat's last state the host took. The verdicts:
  - OK while the seat owns the body under the number.
  - OK within the grace after the seat's own release (a let-go, a flight's
    return) or the host's arbitration of a contest (its take-back or claim, a
    grant or take to another seat), STALE after. The guest simulates on as owner
    until it hears of the end, so its honest claims of that time land within a
    round trip of it. The grace is the evidence's span: a round trip, a
    playback delay and a tick, capped at `SYNC_POLICY_EVIDENCE_AGE_MAX_S` (1 s). Past it, the claim would credit a landing of whoever
    flies the body since.
  - REVOKED for good after a recall: `body_sync_assign` to any seat (its own
    included), the seat leaving. The recall drops the seat's late claims.
  - STALE for anything else: an old generation, a number the seat never held
    (another seat's, or the one a refused take's states declared, which the
    host's next move to that seat skips), a claim older than the seat's newest
    ended ownership, any ownership from before a seat joined again after a
    leave, a guest calling.
  The host's world comes with it, measured only on what the host itself took
  of that ownership, never on the velocity its owner declares (a guest that
  sent a faster velocity than its body showed would widen both limits). The
  host keeps the owner's last 12 taken states of each body (position, the
  sender's tick, its own), past the ownership's end until another ownership's
  states replace them. A character (`BODY_SYNC_CLASS_CHARACTER`, the claims'
  agent, sent every tick) also keeps 64 older ones of its ownership, every
  `sync_policy_agent_stride` ticks (1 at 60 Hz), so the evidence spans the
  claim's whole lag, up to `SYNC_POLICY_EVIDENCE_AGE_MAX_S`, not 200 ms of it;
  they start over with the ring (a new ownership, a teleport) and are judged by
  every rule below, a chord only between a state and the one that followed it.
  Past 16 characters on a host (`body_sync_agent_overflow` counts them), or above 252 Hz, an older contact has gaps: a
  missed effect, never a false one. A gap in them is no evidence, never a wider bound: it
  may cost an effect, never forge one. All of it stands only while the seat is
  heard within the claim's grace (a seat gone silent leaves no evidence). The
  claim names the contact's tick on the claimant's clock, the one its states
  are stamped with (a take: the take record's stamp). That tick is the
  claimant's word, so the host dates the evidence by its own ticks: a state
  counts only while the host took it at most `SYNC_POLICY_CLAIM_LAG_GRACES` (2)
  graces before it judges the claim (at most 1 s), one for the claim's own trip
  and one for the record lane resending it. Over the claims sweep the latest
  honest claim came 1.33 graces after its state (two resends at 25 % loss), a
  take 8 ticks. A state older than that is no evidence, however the claim names
  its tick: an agent that rests sends nothing, and its last states would
  otherwise stand for any contact named on them for as long as it owns. The contact lies on from
  a taken state stamped at most `SYNC_POLICY_CHORD_TICKS_MAX` (4) ticks before
  it, for the ticks between: along the step that led to that state when that
  step spans as few ticks (only the contact turns the body), or on the chord to
  the next state when the contact comes before it and they are as close. A
  contact further on from every state has no evidence; the time it may grow
  over is those ticks, never a delay. A state's span is the sender's, kept
  within the playback delay of the host's own ticks between the two: stamps far
  apart buy no time, stamps squeezed together neither speed a step up nor turn a
  gap into a chord. The gap is the agent's box from the target's at the nearest
  of these, the target where the claimant's own states, or the host at its take
  of it, put it at the contact (its states only under an ownership of it whose
  claims the seat may still make: never once the host took it back and the
  grace ran out, or recalled it). A target the host shows as it is now is put
  back along its own velocity by the time since the contact (at most the grace),
  so a body that flew into the agent's old place is judged where its path had
  it. The reach is the take slop, the target's bend off that path (sized as the
  agent's, never more than its travel at its speed now over that time, so a
  resting target gets none; a target at a claimant's own state gets that
  travel) and a bend of the agent's path of `SYNC_POLICY_CONTACT_BEND_MS2`
  (20 m/s^2): 4.4 cm over 4 ticks. The
  approach is the fastest step of those very states (the step into each, and
  the chord's) plus the target's speed, never a step elsewhere in the ring: a
  fast throw that rolls on to a slow touch claims the touch's speed. A step
  faster than the box's speed is a teleport, never capped: the states before it
  are dropped, and it starts the evidence over as a point with no step, so the
  agent is where the host shows it, with no speed and no push until its next
  step.
  With no state that close before the contact the gap is INFINITY: a throw whose every flight state
  the network lost, or that ended before the host heard of it, is a missed
  effect, never a guessed one. The seam's records carry no pose, so a release
  cannot stand in. A guest that acknowledges late raises its measured round trip:
  the cap keeps it from widening a take's or a contact's reach and the grace
  past 1 s. A seat that left gets nothing of a grace. The seam sets no
  threshold and judges no effect: the game dedupes per target effect across
  seats, not per claim key (seat, agent, number, target). After an arbitrated
  end both seats may get OK for the same contact for up to the grace (1 s at
  most), and after any end the host's own simulation may meet the same target
  again. A guest that released a body it only claimed or took cannot know the
  host's number (a withdrawal or refusal moves none, a crossed grant two) and
  names none for a re-take until it hears a newer one.

What the gate promises: a contact claim is consistent with what the
host itself saw of the claimant's agent at the named contact, its position, step
and time. It does not stop an owner that really moves its own bodies into a
target: the owner simulates them, and the host shows that motion. A gap in the evidence is a missed effect, never a false one. A finding
that breaks this is a bug; anything outside it is out of scope.

The stand plays the game's side of contact claims. The owner of a flying body
(a throw's settling hold) judges each contact with
the host's own rule (`stand_rules_impact`). The host applies its own bodies'
effects at once. A guest sends an impact record (target, agent, the agent's
`body_sync_contact_number`, the contact's approach speed, the contact's tick)
on its record lane after that tick's seam records; the parser refuses a tick
after the record's own stamp or more than `STAND_CONTACT_AGE_MAX_TICKS` (120)
before it. A body that names no number (a claim not yet
granted) sends nothing: a missed effect, never a false one. The guest sends
each key (agent, number, target) once, so a body bouncing on a target claims it
once and a new throw, under a new number, claims a target that survived again.
The host refuses a record its parser refuses (counted, dropped, the seat
stays), a key it judged before, a verdict other than OK, a gap past the
seam's reach, and a claimed speed past the approach it saw times
`STAND_IMPACT_SPEED_SCALE` (1.25) plus `STAND_IMPACT_SPEED_SLACK` (0.5 m/s).
These limits are the stand's policy, not the seam's contract. The target's
state dedupes across seats: a broken body is gone, a felled one carries the
knock flag. The host holds each seat's claims of a tick in that seat's own
queue (64), so one seat's flood costs only its own claims, and it keeps each
seat's judged keys apart. A guest sends its stand records only once its seam
records of the tick are all out, so a claim never overtakes its release. Every
claim the host parses lands in one of `claims_overflow`, `claims_repeat`,
`claims_rejected`, `claims_idle` (accepted, nothing left to do: no effect, a
push of a body the host does not simulate) and `claim_effects`, which add up to
`claims`; `claims_format` counts what the parser refused, and `claims_ended`
the claims the gate passed after the agent's ownership had ended (a flight a
heavy door ends sends its release first: `throw_glass_door`). The sweep
(`test_body_sync_claims --sweep`) throws at the glass from rest and after a
walk, in both modes: at 100 ms, 20 ms of jitter and 2 % loss, and at 150 ms,
60 ms and 10 %, every honest claim applies; at 200 ms, 80 ms and 25 % over 24
seeds, 80 of 89 apply (a contact more than 4 ticks after the last state the
host took, or a claimed speed above the steps it holds at the contact).

## Cues

A cue is a one-shot event: a punch that landed, a thrown body's contact with
an effect, the sound or spark a game plays for it. What must survive loss
(knocked, broken, held) is state and travels as state; a cue is only played.
`body_sync_cues.h` (target `body_sync_cues`, linked by the caller that plays
cues) gives each cue an id, its origin seat and that seat's own count (16
bits, never 0), and tells each endpoint whether to play one:

- The endpoint where the event happens makes the id with `body_sync_cues_make`
  at its own tick and plays the cue at once. A guest's cue is a prediction:
  it plays before the host has judged the intent it rides on.
- The id travels with the intent (the stand's hit and impact claims carry it,
  with the tick of the event) on the record lane, which keeps order. On the
  host it is the intent's id: `body_sync_cues_take` returns SEEN for a copy, and
  a copy is never judged again. Past a tick's cue cap `make` gives no id and
  the intent goes without one (the stand's cue 0, which parses): an intent is
  never dropped for its cue.
- When the host accepts the intent it sends the same id to every seated guest,
  the origin among them, with the tick moved onto the host's clock line (the
  restamp, below). The origin's `take` returns OWN on the sequence alone: its
  own cue is never played twice. Every other endpoint, the
  host included, holds the cue (`body_sync_cues_hold`) until its picture of the
  origin (that seat's playback timeline, `body_sync_seat_playback`, with or
  without a copy of its character) reaches the cue's tick on the 32-bit circle
  (`body_sync_cues_release`, `_due`), then plays it: in step with what is drawn
  and in the origin's order. An unknown picture (no state of that origin played
  yet) has nothing to wait for and
  plays the cue at once. Each origin holds at most
  `BODY_SYNC_CUE_HOLD_PER_ORIGIN` (32) cues: past it that origin's own oldest
  plays early, so one origin's flood never pushes out another's. A wait past
  the caller's limit (30 ticks in the stand, twice its longest playback delay)
  also plays early: early, counted, never dropped. That is the hold; a full out-queue
  sheds cues instead (below): dropped there, counted, and still owed, so
  `cues_once` fails on them. A cue that comes after its picture passed (the
  record lane resending a lost packet) plays at once and is measured as late
  (`cue_late_ticks`, bounded in the cue scenarios by one resend a leg). A seat
  reset drops that origin's held cues: an old session's cue never plays among
  the new one's. A cue whose tick lies far from that picture is refused by
  `take` as FAR (the far rule, below).
- A refused intent sends nothing: the origin played its prediction once and no
  one else plays it.

The window. Each endpoint keeps, per origin, the newest sequence and tick it
played. The trade: a late cue after a newer one is dropped, not played out of
order. On the host, taking a guest's cues, a cue `[1, 16384]` sequences ahead
plays; one at or up to 16383 behind is SEEN (a copy, or an older cue after a
newer one); the half of the circle between is REFUSED and moves nothing. A
guest's cue past the cap within one of the host's own ticks (she stamps her
ticks herself, so the cap counts arrivals) is CAPPED: seen, never played or
relayed, while the intent it rides is judged as one without a cue, so an honest
burst arriving at once after a resend loses cues, never intents
(`cue_capped`). Why 16384: an honest
guest is never further ahead of the host than the cues she makes while one of
her records is on its way, and an open session holds a record at most 10 s
(net-link's path timeout); `init` caps each tick at `16384 / (tick_hz x 10)`
cues (27 at 60 Hz, 1 at 1000 Hz), and the host enforces the same cap, so that
lag stays inside the window; a quarter of the circle each way keeps a refused
half between, so a corrupt sequence is never read as newer. A guest takes
relays from the host alone, on an ordered lane whose only gaps are intents the
host refused (any number of them), so there any forward distance up to half
the circle plays and the rest is SEEN. Everywhere a sequence 0, a newer
sequence at an older tick, an own sequence this endpoint never made (or beyond
the window), and a guest speaking for another seat are REFUSED. A seat that
joins again or leaves is reset (`body_sync_cues_reset`): its count starts over
with its session, so a caller also drops that seat's intents it still holds
unjudged (the stand clears its pending claims on SEAT_LEFT).

The far rule. `take` is handed the receiver's picture of the cue's origin
(`body_sync_cue_picture_t`: `body_sync_seat_playback` in whole ticks, or
unknown) and returns FAR, changing nothing, for a new cue whose tick lies
further from it than `BODY_SYNC_CUE_FAR_TICKS(tick_hz)` either way, the
distance folded onto the 32-bit circle. As its origin's newest such a tick
would refuse every later cue of that origin as older until the seat resets.
The bound: a relayed cue crosses two legs, origin to host and host to guest,
each held at most `BODY_SYNC_CUE_LAG_MAX_S` before the session closes, and the
picture plays the origin's states up to the longest playback delay
(`BODY_SYNC_CUE_DELAY_MAX_TICKS`, the seam's 60) behind them and never past the
newest. So an honest cue leads the picture by at most two legs and a delay (the
states stalled behind it) and trails it by at most two legs (the picture never
passes the cue's arrival): `2 x 10 s x tick_hz + 60` ticks, 1260 at 60 Hz and
20060 at 1000 Hz, far below 2^31. A cue the host takes from its origin crosses
one leg, inside the same bound. Own cues, copies and older cues change nothing
and are not judged by it.

The host judges a guest's claim cue against its own picture of that guest
before it takes it, so a far one is refused with its claim and never relayed.
With no picture yet (a seat that has sent no state since it joined, on the host
or on a guest just welcomed) nothing is judged: an honest first cue may come
before its origin's first state. The tick taken then orders that origin's later
cues only while it lies within the bound of a known picture: a forged far one
refuses only its own origin's cues, and only until a picture comes. The stand
counts FAR apart from REFUSED (`cue_implausible`), and `cues_once` fails on any.

The restamp. Each side counts its own ticks (coop-net), so a guest's tick means
nothing to another guest. The host's picture of a guest runs on that guest's
count, and the host judges and holds her cue on it. Every other guest's picture
of her runs on the host's clock line for her: her states are relayed to play
at packet tick - age (`sync_codec.h`). So the host relays her cue with
`body_sync_cues_relay_tick(cues, origin, line_known, line, now)`, where `line`
is `body_sync_seat_line_tick` of the cue's tick: the host tick at which that
tick's state arrived at the earliest (`now` while the seam has no line for
her). The earliest arrival is never after the actual one, so a tick past `now`
is cut to `now`: a line that has not yet followed a jump of her clock, or a
stamp she forged inside the far bound, would otherwise hold that cue and every later one of hers on every
guest. Then the relayed tick never goes before the last one relayed for that
origin, so a guest's order rule holds while the line moves. The host's own seat
is its own line (`body_sync_seat_line_tick` returns the tick itself), so its
cues go as made. The line is the least lag of the seat's last 64 state
packets, the clock window, so a clock that falls behind moves it.
`body_sync_seat_line_tick` is unknown while the seam holds no clock sample and
for a tick half the circle from the line. A guest then judges, holds and orders every relayed
cue against its picture in one count, whatever tick each seat started from.
Her own cue comes back on the host's line and is OWN on its sequence; its tick
is not judged.

The stand's out-queues put state before cues: a queue full when a removal,
spawn, verdict or claim comes sheds its oldest cue (counted in `cue_shed`, still
owed, so `cues_once` fails on a congested run), and a cue that finds a queue
full of other records is shed itself. A record other than a cue that still
does not fit is lost, counted, and fails `effects_once`.

The seam's grab claims use the same idea: the host keeps each seat's newest
claim sequence (one count across its claims and takes, sent in order and once),
and drops a claim record not ahead of it on the counter's circle as a copy, so a
copy is never polled and granted twice. A claim the host leaves unanswered
ends: after `SYNC_POLICY_CLAIM_ANSWER_MAX_S` (3 s, 180 ticks at 60 Hz: the claim
reaches the host within two graces, its trip and one resend, the answer comes
back within one more, each grace at most the 1 s evidence cap) the claimant
releases the body as refused, the same release `body_sync_release` sends (the
host withdraws the claim, or keeps the body where the release crosses its
grant), and `body_sync_traffic` counts it in `claim_timeouts`. A grab never
hangs on a lost answer; an outage longer than 3 s refuses it, and so does a
host game that defers `body_sync_answer`: a claim it answers more than 3 s
after the claim was made has already ended as refused on the claimant, and the
host's grant meets her release. A claim record naming sequence 0 is FORMAT.
The stand's `one_owner` fails on any such timeout the scenario does not
expect: a timeout passes only as the refusal of a grab the scenario names
refused (`expect result <grab> refused`, or `expect one_of refused` with its
label), matched to that grab by the tick its claim turned back into a copy. A
cut, stall or deafness that outlasts the limit no longer excuses one on its
own.

## Running the stand

The feature consumer builds the stand and its tests; run the owner command,
then a scenario with the command line it built:

```powershell
node ai_studio/feature_testing/run.mjs
ai_studio/feature_testing/consumer/build/feature-verify/_body_sync/body_sync_stand.exe features/body-sync/scenarios/two_walk.scn --out two_walk.json
ai_studio/feature_testing/consumer/build/feature-verify/_body_sync/body_sync_stand.exe features/body-sync/scenarios/two_walk.scn --net rough --out two_walk_rough.json
```

A game's own stand target links `body_sync_stand`.

`body_sync_stand <scenario> [--seed N] [--net rough] [--out metrics.json] [--no-series] [--quiet]`
prints a line per guest and per check, writes the metrics (default
`<scenario>.json` in the current folder) and exits 0 when every check passed,
1 when one failed, 2 when the input was refused, the run could not start or
the metrics could not be written. `--list-scenes` names the scenes. `--seed`
overrides the scenario's seed for sweeps. `--net rough` floors every guest path
at 75 ms each way, 10 % loss and 10 % reordering after the connect (README
"Invariants"); the metrics name the column (`net`: "rough" or "scenario").

A run has three phases. Before tick 0 every guest connects and is seated in
seat g; that is not measured. Then the scenario's items run, within 600 s of
virtual time: a schedule that cannot fit is refused. The run ends at the hard
`end`, or when every endpoint's world has been at rest for 0.5 s after the
last item ended, or when `settle` has passed without rest.

## Scenario format

One statement per line, `#` starts a comment, ASCII outside comments. The
full grammar and every range are in `body_sync_scenario.h`. In short:

```text
scenario <name>                      # required
scene <name>                         # required: a catalog scene or a caller's
seed <n>                             # default 1
guests <0..3>                        # default 1; player p belongs to endpoint p, p0 to the host
settle <time> | end <time>           # default settle 5s
rate <host|gN> <x>hz                 # that endpoint steps x times a second of virtual time; its seam keeps 60

[at <time>] <p0..p3> walk <x> <z> [speed <v>] | walk <body> [as <label>]
[at <time>] <player> grab <body> | throw <x> <y> <z> [speed <v>] | throw <body> | drop | punch [<body>] | wait <time>
[at <time>] p0 recall <body> [to <x> <y> <z>] | remove <body>   # the host's rule over a body whoever owns it
[at <time>] <player> send <n>B       # one opaque reliable record of n bytes, 4..65536
<player> <verb> <args> on <pN> <agent> contact <body> [+<time>] [as <label>]   # starts that long after pN's world sees the hit
<player> <verb> <args> on <label> [+<time>] [as <label>]               # starts that long after the earlier action starts
[at <time>] net <g1..g3> [to_host|to_guest] rtt|delay|jitter|reorder_delay <time> loss|dup|reorder <share> rate <B/s>|off
at <time> cut <guest> for <time>     # nothing passes; 10 s or more disconnects
at <time> stall <host|gN> for <time> # a long frame, then the missed ticks, 8 a frame
at <time> deaf <host|gN> for <time>  # steps and sends, reads nothing
at <time> flood <gN> for <time>      # each state packet 100 times more; the host's cap drops the rest
at <time> leave <host|gN>            # its session ends; the host's ends every guest's
at <time> join <gN>                  # a new session, world and seam, from the host's table

expect left <host|gN> [<reason>]
expect result <label> <done|granted|refused|hit|missed|rejected|failed>
expect one_of <outcome> <label> <label> ...
expect moved <body> <=|>= <length>  # the body's travel on the host, first tick to last
expect effect <body>                # a knockdown or break took the body on the host, shown once on every guest
expect held <body> <player> ...     # at one tick every endpoint shows the body in one named player's hand, and no endpoint but her own ever shows another named one holding it
expect moved <body> <=|>= solo <length>  # the body's travel on the host against the solo run's, plus or less the margin
expect moved <body> <=|>= <share> of <body>  # the body's travel on the host against a share of another's
expect pace <label>                 # a walk to a point keeps up with a local reference run
expect <metric> <=|>= <value>
```

Units are required: `250ms`, `1.5s`, `90t` (ticks), `5cm`, `0.05m`, `3deg`,
`2%`, `64KB/s`; `speed` is a bare number in m/s. A positive time that rounds
to zero ticks is refused. An action with `at` starts then and cuts off what the
player was doing; one without it starts when the player's previous action
ends. One with `on` starts that long after its event instead (0 without a
delay), as a timed one does, and an untimed action behind it waits for it: the
first tick pN's own world records a hit between the named agent, while pN
simulates it, and the named body (a player owns her character, a body in hand
and one in flight at once, so the scenario names whose contact it means), or
the start of the earlier labelled action. `on` ends the
arguments; it and `at` are refused together. An event can fire until the run
ends; one that never fired leaves its action pending. `recall` and `remove`
are the host's rule, p0's alone: a recall is
`body_sync_assign` of the body to the host, its carrier letting go, then a
placement at rest at the point or at its spawn pose (`body_sync_teleported`:
the host draws it there at once); a removal unbinds and
destroys the body on the host and tells every guest. Both are done at once. A
grab is optimistic: the action ends at once, and its label's outcome
becomes `granted` or `refused` when the host's answer arrives. A grab out of
reach fails; scenarios walk first. With `guests 0` the checks that compare a
guest are refused.

`send` puts one record of opaque game data on the reliable lane beside the
sync's: a guest's to the host, the host's to every guest seated then. Its bytes
are the family byte, the action and the sender, then a pattern the receiver
checks byte by byte; anything else is refused and closes the peer, never
asserted. The action is done when every session took the record, refused when
the session answers `TOO_LARGE` (past `coop_session_record_max`), failed
otherwise; `effects_once` then holds every taken record to arriving exactly
once where it went, unless that endpoint's session ended first, and nowhere
else.

`leave` ends an endpoint's session (`coop_session_destroy`): a guest's world
and seam stay as they were for the checks, its link goes, and what its player
waited for ends (a grab refused, a hit rejected) and what she was doing stops;
the host's leave closes every guest's session with `HOST_LEFT`, and nobody joins
after it. `join` connects a guest again, or for the first time when its first
leave or join is a join (it is away from tick 0): a new link once the network
has a place for it (the old one frees when the host has polled its leave), a
new world from the scene and a new seam with nothing bound. On its seat the host
gives her character back to her seat (`body_sync_assign`; a leave gave it to
the host) and sends its table as a coop baseline: the seam's table
(`body_sync_table_write`, `body_sync_table.h`), every body its seam has bound with
its id, owner, authority number, hold, holder, flags, base type, template (a
spawned body), pose and velocities, written only as the joiner's check takes it
(a pose clamped to the box and speeds within the limits, as a state is sent; a
holder the table would not name, or one that closes a loop, as none; a pose not
a number fails the write, and the stand ends that join with the reason). The
guest takes it with `body_sync_table_apply`, the stand giving only its world's
callbacks (seats, bounds and speeds are the seam's config): all of it or none.
The whole table is checked before any of it is applied (a size, an id, a seat,
a hold, a holder the table does not name or a loop of holders, flags, a
template, a spawn below the world's spawned slots, a pose past the scene's
bounds or limits, a scene body it lacks: refused whole, and it leaves with the
reason in its closed session); then it spawns the bodies the host made, asks
the world for every body and tests each as a bind would take it, and a spawn
that fails or a body the seam cannot bind undoes the spawns. Only then does the
world change: each body takes its base type and is bound under the host's
owner, number, hold, holder and flags (a holder before what it holds), then is
placed where the host has it, its rotation normalised for Box3D, awake with its
velocities; last, the scene bodies the host no longer has are removed. A bind
the seam still refuses there undoes every bind, type and spawn. A body in a
hand at the join is bound held and kinematic, one in flight flies under its
owner, and neither falls before its owner's first state (`seat_join_held`: its
holder cut off around the join, `join_drift.max` measures how far the joiner
draws it from the table pose until its holder's states play).
States before the table are dropped. Records before the table are dropped as
inside it: coop-net delivers the records sent before the host cut the table,
then the table, then the records after the cut, so the order alone tells them
apart. A join that holds no table in 10 s ends and the guest stays away. An
action due while its player is away starts once her world holds the table.
`expect left` takes the host too, and a reason: `left` (its own), `host_left`,
`timeout`, `stalled`, `kicked` (a kick or a protocol break).

The stand's host keeps a departed guest's seat for her (`keep_seats`, held
until the run ends), and a guest rejoins with the same link identity and
player key (100 plus her index), so a player who comes back finds her seat.
A newcomer meanwhile takes another one. Two checks read it:
`expect seat_kept gN [reason]` passes when the host reported that guest's seat
end as kept (with the reason, when one is named: `timeout` for a cut past the
link's silence limit) and every later join of her took the seat her first one
did; it fails on a host that frees the seat. `expect orphans_taken gN [n]` passes
when the guest owned at least n bodies (default 1) besides her character when her seat
ended, no host tick afterwards found one of them still named hers (the seam
hands them back inside the call that reports the end), at least one of them
was moving, in no hand, in her own world at the tick the cut began (the stand
names the first), that body ended on the host at least 5 cm from where the
takeover found it (the host simulated it on, not left frozen at her last state),
and every one of them is at rest on the host at the end. A guest who comes back is not away at the end, so
`expect left` does not apply to her; these two checks do.

`expect pace <label>` holds a walk to a point to what physics alone does with
it: once the run ends, the stand runs the same scenario, seed and modes again on
the host's world alone, every player's character local there and no network,
and compares the walk's progress (its start distance less the nearest it came)
tick by tick from its start. At every tick the walk must be no more than 0.2 m
(a walk's arrival distance) behind the reference's progress L ticks earlier,
where L is what the network may hold back of what the walker meets: two of the
run's slowest one-way paths (another guest's body crosses to the host and on to
her), her playback delay (0.1 s), and the longest cut, stall or deaf
spell. What the others do reaches her world up to L ticks late, and a body met
later is met elsewhere on her path: a guest's throw the host plays late can
leave debris in her way that the same throw on time had cleared, or line chairs
up against a wall that it would have piled over. So the reference is run with
every other player acting 0, 1, ... L ticks late, and the walk passes when it
keeps pace with one of them (`wall_plank`: a ball that clears a crate from her
lane on time, cut off long enough that she pins the crate to the wall first;
held to the on-time reference alone it fails). A runner pushing chairs into a
wall does so in the reference too; a copy that stops her where every
reference's body gave way fails. An
absolute `expect result <walk> done` stays where it is derived, a free walk.

`expect moved <body> <= solo <length>` holds the host's world to what physics
alone does with the same scenario: the stand runs `expect pace`'s reference
once, every player acting on time, and the body's travel on the host from the
first tick to the last may pass its travel there by the margin at most (`>=`:
fall short of it by the margin at most). A margin is derived from what the sync may change of the body's
motion, never measured (`mug_table_100`: a guest's mug may push a table no
farther than the same throw solo; under HOST by the copy's velocity grid and
Box3D's answer to the hit met at another fraction of a tick, 0.15-1.02 mm a
table). The whole of `scenarios/edge_throw_cut.scn`:

```text
# A guest throws, and its link is cut while the body flies.
scenario edge_throw_cut
scene floor_wall
seed 11
guests 1
settle 6s

net g1 rtt 100ms jitter 20ms loss 2%

p1 walk crate
p1 grab crate as grab
at 3s p1 throw wall speed 9 as throw
at 3050ms cut g1 for 3s

expect result grab granted
expect result throw done
```

## The viewer

`example/` holds the stand in an engine window, on debug shapes: the
"guest's view". It is never built by default and never runs in CTest; it is
skipped, with a status line, where the engine's window and renderer are
absent. In the Studio's feature consumer the program is the target
`body_sync_stand_view`, outside the default build; a game adds its own target
(INSTALL.md) and builds it with its own `node tools/game.mjs build`.

`body_sync_stand_view <scenario> [--view host|g1|g2|g3] [--ghost] [--seed N] [--frames N] [--size WxH] [--camera ex,ey,ez,tx,ty,tz[,fov]] [--record file.mp4] [--shot file.png] [--shot-tick N] [--hash-every N]`
draws one endpoint's world (default g1) from `body_sync_stand_body` alone,
with a camera that frames the scene's bodies from outside and above, or the
one `--camera` places (eye, target, vertical field of view in degrees, 50 by
default). `--size` sets the window, 800x450 by default, from 320x180 to
1920x1080; it is in points, so the framebuffer and a recording are that size
times the display's pixel ratio (1280x720 on a display at ratio 1). `--ghost` draws the host's
bodies as red outlines over a guest's view, so the copy's lag and any
divergence show. Keys: Space pauses, V cycles the view, R restarts, Esc quits;
during a recording only Esc works, so a take is one view from tick 1 to its
end. The window title names the scenario and the view; the console prints the
tick each second. A bad argument is named with what it accepts.

Pace: the stand keeps its own clock. Viewing runs the ticks the wall clock
has reached, 60 a second, several in one frame when a frame came late (a stall
over a second is dropped), and prints the measured rate after the first tick's
frame at the end; recording runs one tick per frame, as fast as the encoder
takes frames. A tick that `--hash-every` or `--shot` asks for is drawn on its
own frame either way, so its pixels, and its hash, are the same in both.

End: a run that reaches the scenario's end prints the report as the command
line does and exits as it does (0 passed, 1 a check failed, 2 refused). A run
cut short (`--frames` before the end, Esc, the window closed) prints
`cut at N ticks`, evaluates no check and exits 4; a `--shot` it never reached
says `never taken: cut at N ticks`. 3 (it wins over 4) means a
recording or a screenshot could not be written, or a full run ended before
`--shot-tick`.

Colours: dark grey static, with a light outline, and a floor shows a line every
metre over its top face, a heavier one every five; green a body this endpoint
simulates; blue a copy; yellow carried; magenta flying (thrown, its hold not
yet settled); orange knocked down; a darker shade of any of them asleep.
Characters have a white outline, items a dark one.

`--record` writes an MP4 through the engine's recorder (`nt_recorder`,
Windows Media Foundation) on the stand's own clock: one frame per tick,
whatever the machine's speed, with a silent audio track. Frames go straight to
the encoder, so no frame files are ever written. A take whose recorder started
but wrote nothing is removed; a file the recorder never opened is left alone.
The take of a cut run is kept as `<name>.partial.mp4` (an older one of that
name is replaced), so a full-length name never holds a short run. Keep
recordings outside the repository (a scratch folder). `--shot` saves one PNG
at `--shot-tick`; `--hash-every N` prints a hash of every N-th frame's pixels,
which is how two takes are compared: the pixels repeat exactly, the MP4 bytes
do not (the encoder's output differs between takes).

A game draws the same views with its models from its own target: it links
`body_sync_view` and calls `body_sync_view_main` (`example/stand_view.h`) with
its scenes and a `body_sync_view_drawer_t` of its own. The viewer owns the
window, camera, stepping and present; the drawer owns its passes, lights and
shaders between `begin_frame` and `end_frame`, and the first pass it begins
clears. `configure_gfx` edits the renderer's description before it starts;
`ready` holds tick 0, the recording and `--shot-tick` until the game's packs
are loaded (30 s at most, then the run is refused); `camera` may move the
viewer's proposal each frame, for example behind the viewed endpoint's own
character, which it is handed with the simulated seconds since the previous
frame (0 when no tick ran, so easing stops while paused); `shutdown` runs whenever `init` was called. The frame carries the view
and projection matrices and the camera's eye, target, vertical field of view,
near and far. A character's view carries its facing in its rotation and its
`activity` (idle, walk, carry, throw, punch) on every endpoint.

### The network overlay

`--net compact|full`, or the N key (off, compact, full), overlays the viewed endpoint's
network numbers: the `_compact` formatters (a line a path, then bodies and corrections) or the
full `coop_session_stats_format` and `body_sync_stats_format`, rates over the last one to two
seconds of the stand's clock. The viewer builds the text; the drawer draws it through its
`overlay` callback, in screen space inside its pass. The debug drawer writes it with the
engine's text renderer in DejaVu Sans Mono on a 60 % black panel the sprite renderer draws from a
one-pixel atlas; the font, the atlas and the shaders come from the engine's assets, packed at build time (`stand_view_pack.c`, target
`body_sync_view_text`). A drawer without `overlay` gets the text on the console once a second.
The jumps read "offset corrections (hidden)": placements the render offset hides, not jerks
the eye sees (those are the stand's `jump` metrics).

## Metrics

Per guest: divergence from the host's world per tick (max, p95, mean, the
largest rotation), jerk of the copies it draws per frame, bytes per second by
kind in both directions (the seam's `header`, `copy`, `sim`, `held`,
`authority` and the stand's `claim`, `verdict`, `spawn`, `remove`), the
link's own lagging rate estimate (`link_estimate_bytes_per_s`, not a count),
the session's RTT and loss, and the seam's refused, stale and rejected counts.
Per action: its outcome and its delay in ticks until the host's world shows
it, the host's answer reaches the actor, and the last other endpoint shows it;
a started action never seen reads -1 and fails any delay bound. Per check:
passed, value, limit and the first offender.

**Divergence includes the copy's latency.** It compares what a guest draws
with the host's physics at the same tick, so a moving body diverges by its
speed times the path's delay however good the sync is; read it as what the
player sees, not as an error of the sync. The definitions are in
`body_sync_metrics.h`.

**Same-tick divergence grows with the playback delay, by design.** A copy now
plays the delay behind its newest snapshot, so a body moving at v diverges
by v times that delay more than under the old receiver: on `two_walk` (walking
at up to 3.6 m/s, 100 ms) the p95 went from 0.24 m on a receiver that applied the
newest state to 0.58 m with playback, 0.34 m, which is 3.6 m/s over 5 or 6 ticks. It is not a regression:
the playback measures take the delay out. Per guest, for each copy its owner
sends to directly, at the owner tick P the copy shows (`body_sync_playback`):
`lag_divergence` (max, p95: the copy against the owner's own position at P),
`path_error` (max, p95: the distance to the owner's path over [P - 30, P + 30],
a cut corner free of any time shift), `step.count` (ticks where the drawn move
exceeds 1.25 times the owner's move over the same playback interval plus
1 cm, counted in body-ticks; those while the copy's render offset gives a
move back are `offset_step.count`, a slide by design), `jump.max` (the drawn
move less the owner's, largest; the tick a copy's owner changes, its drawn move
less, as a vector, the new owner's move over one owner tick at the tick it
shows, all of it when the new owner has no tick before: a flight caught moving
is no jump by its own speed), `snap.count` (drawn moves past 5 m, the
offset's reach, not counted as jumps), `stall.count` (body-ticks a copy's
playback stood still while its owner moved on from the pose it shows: an
empty buffer), `catchup_ticks.max` (the longest run of
consecutive ticks one body is drawn more than 1 cm or 2 degrees off its physics
by its render offset, on every body a guest draws and on the host's pictures of
that guest's bodies: one offset closes in at most 50 ticks, so a longer run is
placements coming again before the last one closed, and one that never ends is
the catch-up the law forbids) and `behind_ticks` (max, p95: how many
owner ticks a copy plays behind its owner's newest; a frozen or late clock shows
here). A check of a playback metric on a guest with no copy measured fails: no
sample is no evidence. Each scenario says which of its bounds are derived and
from what, and which were measured. Most of `step.count` on the real seam is a
dynamic hold on the host closing its error at its correction speed (after a cut
in `cut_short`, at a walk's start in `two_walk`). A guest's body relayed to another guest plays on
a clock the stand cannot map back and is left out of them.

**The lag-aligned gap** (`aligned_gap.max`, `.p95`) compares two pictures of one
moment while a body moves: a copy, and a predicted copy once its pull runs (the
pull steers it to the playback pose), against what its owner drew at the owner
tick the copy shows. Its bound is derived. At the apply the copy's physics lies
within 2 m of its owner's physics at that tick: a guest's soft copy is placed
past 1 m, a driven copy reaches its pose in the step or is placed, and the host's
dynamic copy of a guest's body is placed past 2 m (`SYNC_CORRECT_PLACE_M`). The
step then moves a dynamic copy with its owner's velocity plus a correction that
closes, never passes, the error, so it ends at most a tick of its owner's travel
further: the owner's speed on the wire is within max_speed, 100 m/s on the
stand, 1.67 m a tick. The copy's render offset adds at most what its own
placements carried, that 2 m and a tick again (a lost take's glide leaves the
gap), and the owner's drawn picture carries the owner's own offset (a placement
on the owner, as the host's take-over of a guest's grab, glides there as well),
at most 3.1 m, the farthest the random three-participant sweep made, measured:
10.5 m. A host-mode grab in the 100-throw sweep reached
4.79 m, a copy's 1.26 m glide against the host's own. Against the host at the
guest's moment a copy would be off by its speed times the round trip and two
delays however true it plays. Another guest's body (a relayed clock, and each
side meets that guest's motion at its own stage) is not measured.
A copy with nothing to play (one just turned back from
local, before its owner's first state since) is not measured. Same-tick divergence counts the shower's latency. `local_correction.max` is what the seam
moved a body a guest simulates beyond its own step (its move at the apply plus
its render offset's change): the thrower's own corrections, 0 by construction outside a contest; `local_turn.max` is the same of its
rotation, in degrees. A guest that threw and simulated no body has no sample
of either, and a check of them fails: a thrower simulates what it throws.
`own_ticks.max` is the other half of an own action's zero delay: the actor's
own ticks (a catch-up burst counts each) from a walk's, grab's, punch's or
throw's input until its actor's own picture shows it. A walk's character or a
thrown body shows by its drawn move in a tick: at least half the action's own
step along that step (a free step moves a body its set velocity times a tick,
and a walk's first step is never its last), and nearer that step than the move
it made the tick before the input, so a walk running on or a body carried along
is not taken for the action (a walk takes the floor plane). A grab shows the body
carried in the actor's hand: local, her character its holder and carrying, drawn
at the hold point the carry set within 1 mm and the render offset the seam glides
out of a former copy. A punch shows its swing in the activity the character
animates and sends. An input acts in its endpoint's tick before that tick's
step, and a guest's character and what she claims are hers at once, so the bound
is 0. A walk done unmoved had nowhere
to go and is not measured; one that failed unmoved (stalled against what never
yields) never showed and fails, as a run with no own action measured does.
An offset left from the body's time as a
copy only decays by the seam's law, that copy's correction ending, and is not
counted; once the seam sets the offset while the guest simulates the body,
every change counts.
A guest's claim of a copy takes over within the claim, from the pose the
claimant draws, its offset baked into the body: a placement at
the newest state, or an offset kept, would leave a glide in the offset, and the
game's carry would take that offset off the hand
(0.09 to 0.23 m on the game's `openspace_wall` and `openspace_carry`, 0.05 m on
`throw_catch`). The measure replays the seam's offset decay on the previous
tick's offset, so an offset dropped or grown counts, and it counts from the
tick a body turns local, against its pose once the tick's actions are done.
A driven body (kinematic) rests by its mean speed over 15 ticks, read from its
moves (a placement carries no velocity), a tick's move past 6.8 mm counting
whole: a copy of a still or creeping owner steps on the copy grid, 3.4 mm in a
tick (`src/stand_logic.h`).

**The hand-over jump** (`return_jump.max`, `.count`; `switch_jump.max`) is what
a picture of a body shows the tick its owner changes and after, which the
playback measures leave out: a body turning local or back into a copy has no
one owner path across that tick. Each tick it is the drawn move less, as a
vector, the move of what the picture plays: a copy's owner path when its owner
sends to it directly (at the owner change, the new owner's move over one owner
tick at the tick it shows), otherwise the body's own step. A placement the
render offset takes moves nothing drawn; the offset's glide counts tick by tick.
`return_jump` takes the largest from the tick each picture (the host's, the
thrower's, another guest's: the JSON keeps the three apart) shows the host as
the owner again, that tick counted, until the delay and a tick after the picture first plays
a host-owned state with no render offset left: its playback clock may still be
closing onto the new timeline, at most 1.25 times the owner's rate over the
delay and the tick that draws it (7 ticks at 60 Hz). A sample after several steps at once measures no move but
still opens or keeps a window. A window closed before its picture settled (the
run's end, the body gone or taken again) is unmeasured (`return_unsettled` in
the JSON) and fails a check of `return_jump.max`, as a guest with none measured
does: it may have closed before the jump showed. `switch_jump` is the host's
picture at the tick a body it simulated turns into a guest's copy (a grab); a guest with none fails a check of it.
`return_rest` derives a 1 cm bound for a return at rest.

An endpoint away at the end (its session ended, or it never joined) fails
`one_owner`, `at_rest` and `effects_once` with "gN left at tick T" (or
"host left") unless the scenario says `expect left gN`; a check never passes on
an endpoint it did not compare. A guest that joined again is compared as it is
at the end. With the host away no world is the reference: `at_rest` compares
nothing, and each guest's own `expect left` is what holds.

Network situations covered by the shipped scenarios: a same-tick grab dispute
(`grab_dispute`), a throw with the thrower's path cut in flight
(`edge_throw_cut`), a 200 ms frame on a guest and on the host (`edge_stall`),
four throws into one heap from three guests at 50, 100 and 200 ms
(`load_four`), a guest that stops reading for 3 s (`edge_deaf`), a throw at a
wall played from snapshots (`bounce_wall`), a guest's character pushing a brick
and pressing a cabinet (`char_push`), cuts of 0.5 s and 3 s
(`cut_short`, `cut_long`), a 1.5 s delay dropping to 50 ms (`latency_drop`), 200 ms hitches on a guest and on the host
(`hitch_guest`, `hitch_host`), two guests at 30 and 250 ms (`two_ping`), a
recall of a guest's body in flight and from her hands with her late states and
claim dropped (`recall_flight`, `recall_carry`), a removal of a guest's body in
flight (`remove_owned`), a guest catching another guest's throw in flight at 100
and 250 ms and two guests reaching for it at once (`catch_guest_throw_100`,
`catch_guest_throw_250`, `catch_race`; a reach that misses: `catch_miss`), a
throw at a mannequin the host walks across its line (`throw_walker`), bodies
asleep on the host taken, hit and walked through (`sleep_hit_take`), records of
the largest size the session takes each way and one byte more, refused at the
send (`record_large`), a guest joining 4 s into play onto bodies moved and
renumbered (`seat_join_late`), a guest leaving with the box in hand and again
with its throw in flight, then coming back (`seat_rejoin`), a guest cut off for
12 s in the middle of the pile of 60 light boxes with one in hand, timing out,
and coming back to the seat the host kept (`seat_rejoin_pile`), the host leaving in
the tick a guest grabs (`seat_host_leave`), a guest's and a host's window
minimised for 30 s (`edge_minimize_guest`, `edge_minimize_host`), a guest and a
host that stop reading for 10 s (`edge_deaf_long_guest`, `edge_deaf_long_host`),
and hostile bytes on every parser (seeded fuzz in the
tests). The stand never reuses a scene body's slot, so an old packet meeting a
reused slot is covered at the seam only (`test_body_sync_seam`: a guest's state and release of another generation after the
host binds the slot again under her seat and number are stale, and a
generation equal modulo 16 is refused for the quarantine). More moving bodies
than a budget allows is `load_overflow`, the 32-bit packet number's wrap is
`test_body_sync_sender`'s. Not yet covered: a
table larger than one baseline a seat may hold (a scene past about a thousand
bodies).

### Overlay numbers and the packet recording

`body_sync_stats` reads one seam's census (bodies bound, local, by owner) and
its jumps (a shown copy's physics pose moved onto a received pose by more than
1 cm or 2 degrees: count, summed and largest distance; the render offset hides
each one) with every
path's `body_sync_traffic`. `body_sync_stats_format` prints it as labelled
lines, bytes per second by kind when given an earlier sample. With
`coop_session_stats_format` it is the whole overlay text, and a game's DevAPI
command prints the same two formatters. The stand serves both snapshots per
endpoint through `body_sync_stand_net_stats`.

`body_sync_stand <scenario> --capture packets.nlcp` (config `capture`) records
every message of every endpoint's link, tagged with the endpoint; the
coop-net tool `coop_capture_report` turns it into each endpoint's mean and
worst bytes per second per lane. The seam's own kinds are in the metrics JSON
(`bytes_per_s`, mean and peak per kind).

## Invariants

Every stand run is judged by six invariants (`src/stand_invariants.h`), on top
of the scenario's own `expect` lines:

1. **finite**: no pose any endpoint reads is NaN or infinite, at any tick;
2. **one_owner**: exactly one endpoint simulates each body after settling, and
   every endpoint names the same seat for it; no body lies outside the bounds,
   hangs kinematic with no holder, stays under a seat that left or waits on a
   claim for 2 s;
3. **at_rest**: at rest, each copy lies within 1 cm and 2 degrees of its
   owner's pose;
4. **not_frozen**: a copy of a body its owner moves is never still for 2 s in a
   row, on any endpoint that does not simulate it, the host included; the
   owner is whichever endpoint simulates the body (a path cut, stalled, deaf or
   joining excuses it, and so does a handover in flight);
5. **rare**: a copy's rare block (seat, hold, holder, base type, flags, data,
   and the owner's motion locks on a dynamic copy) agrees with the host's
   within 2 s plus the path's round trip;
6. **effects_once**: no effect is applied twice and none that was due is
   missing (knocks, breaks, spawns, removals; no record lost to a full queue).

A run rests only once every body lies still and every guest names what the
host names for each body: a handover still on its way is no rest. A run with a
hard `end` that never rested fails `at_rest` (unless it is shorter than the
settle time, as a build check of a few ticks is), and its owners are judged
once the scheduled items are over by a rare window. Each checker
is a pure function of the facts the runner hands it, and `test_body_sync_logic`
drives each alone on a synthetic trace that keeps it and one that breaks it.

Every scenario runs on two network columns: its own paths
(`test_body_sync_scn_<name>`), and with every guest path at least 150 ms round
trip, 10 % loss and 10 % reordering (`--net rough`,
`test_body_sync_rough_scn_<name>`). In the clean column the scenario's
`expect` lines and the invariants decide; in the rough column only the
invariants do, since the scenario's bounds were derived for its own paths.

## Validation

`test_body_sync_cues` (core) runs the cue window alone: ids counted and the
tick cap kept for every tick rate up to 1000 Hz; the wrap; own, refused and
seen cues; the host's and a relay's window edges; a lane that doubles and
reorders plays each cue once, strictly forward; held cues due across the wrap
and in their origin's order. `test_body_sync_authority` (core) runs the
authority decisions without Box3D: claim records polled once, a claim of the
first body after 32768 claims of another answered, a claim whose answer is lost
released as refused exactly past 3 s, contact claims and the host's evidence.
`test_body_sync_policy` (core) runs the policy's flight end and a claim with an
unknown hold as FORMAT. `test_body_sync_claims` (core) floods the host's queue
to a guest with cues and hit claims, and runs a guest's catch of another
guest's throw, forged and honest; `test_body_sync_claims_loss_sweep` (slow)
repeats the catch over loss.

`test_body_sync_codec` (core) round-trips every record kind and rare mask,
refuses truncations, padding and out-of-range values, and fuzzes the reader.
`test_body_sync_playback` (core) runs the playback receiver alone over loss,
duplicates, reordering and gaps, and the render offset's cap.
`test_body_sync_sender` (core) runs the sender against a lossy pure-C peer: no
moving body starves, a packet never exceeds the capacity, the number wraps.
`test_body_sync_seam` (core) runs three seams over bytes: claims, answers,
withdrawals, forced moves, flags and holder moving with authority, settled
holds, recalls and generations. `test_body_sync_real` (core) runs three real
seams with Box3D: rest poses agree and go quiet, an old grant's pose is
rejected, both receive calls fuzzed through apply, a step and collect with
Box3D's asserts counted, a claim bakes the drawn offset, a copy is never driven
past `max_speed`, a relayed state carries its age. `test_body_sync_table`
(core) holds the late joiner's table to its check, field by field, and 20 000
tables with random bit flips are refused or taken whole.
`test_body_sync_logic` (core) parses every shipped scenario, refuses a corpus
of broken lines with their line numbers, fuzzes the parser, checks the host
rules, the stand's records, histogram quantiles, the JSON, the scene validator
and the six invariant checkers. `test_body_sync_stand` (core) builds every
catalog scene on four endpoints with equal world hashes and runs `two_walk`
twice in one process for byte-equal JSON. `test_body_sync_two_processes`
(core) runs `two_walk` in two processes and compares the files;
`test_body_sync_two_processes_<name>` (slow) does the same for the playback's
edge scenarios. `test_body_sync_free_step` (slow) steps two worlds of every
scene for 180 ticks and requires equal hashes every tick.

```powershell
node ai_studio/feature_testing/run.mjs
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R "body_sync" -L core --output-on-failure
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R "body_sync" -L slow --output-on-failure
```

The Box3D-free tests also run under ASan and UBSan with gcc and clang on Linux.

## Fuzzing

`tests/fuzz/` holds a libFuzzer harness for every parser of a peer's bytes. It is a
CMake project of its own for clang on Linux (WSL works); no consumer adds it.
Every library is built under ASan and UBSan (float division by zero included)
with `-fno-sanitize-recover=all`, so undefined behaviour aborts like a crash; it
refuses a `CMAKE_BUILD_TYPE`, which would define `NDEBUG` and drop the asserts. A
harness started with `FUZZ_SEED_DIR` set writes packets from the real encoders
there and exits; that seeds its corpus.

```sh
cmake -S features/body-sync/tests/fuzz -B ~/g67-fuzz/body-sync -G Ninja -DCMAKE_C_COMPILER=clang
cmake --build ~/g67-fuzz/body-sync
mkdir -p corpus/fuzz_sync_packet
FUZZ_SEED_DIR=corpus/fuzz_sync_packet ~/g67-fuzz/body-sync/fuzz_sync_packet
~/g67-fuzz/body-sync/fuzz_sync_packet -max_total_time=600 -rss_limit_mb=2048 corpus/fuzz_sync_packet
```

| Harness | Parser | Invariant past "no crash, no UB" |
| --- | --- | --- |
| `fuzz_sync_packet` | `sync_packet_read` | every record within the limits; written again, reads back the same records, the rotation within `net_bits_quat_error` at its width |
| `fuzz_stub_record` | `stub_wire_read_record` | written again, the same bytes; a claim's sequence never 0 |
| `fuzz_table` | `body_sync_table_check`, `body_sync_table_apply` | the verdict matches every rule `body_sync_table.h` states, read again on its own (slots, generations, a body named once, seats, holds, holders named by their whole id and no loop, flags, scene bodies the joiner has, spawns of a template above the spawn base, poses, rotations within the tolerance and speeds within the limits); a table taken encodes back to the same bytes, and the stub seam applies it into a Box3D world whole, with no assert: every body bound under its entry, rotations normalised, the scene bodies it lacks removed |
| `fuzz_stand_record` | `stand_record_decode` | every rule `stand_logic.h` states per kind; encoded again, the same bytes; a spawn's normalised rotation keeps the direction sent |
| `fuzz_cues` | `body_sync_cues_take`, `_make`, `_relay_tick`, `_hold`, `_release`, `_held` | a shadow from `body_sync_cues.h` predicts every verdict, every id made or refused, every relayed tick and every cue the hold hands back (order, early) with each origin's held cues, ticks anywhere on the 32-bit circle |
| `fuzz_authority` | `sync_authority_receive` among honest claims, answers and moves, stamps near or anywhere | a record moves at most the body it names, on the host only to its seat or the host; the host's number rises on every move; a seat that left owns nothing; no claim waits past `SYNC_POLICY_CLAIM_ANSWER_MAX_S` |
| `fuzz_seam_real` | `body_sync_receive_state` and `_record` on Box3D worlds, payloads to 1200 bytes, stamps near or anywhere | OK or FORMAT only; no Box3D assert; every body's seat and hold in range |

## Compatibility

`feature.json.version` is exact SemVer; before 1.0 a MINOR may break. A PATCH
fixes behaviour to match this contract. A MINOR adds calls, scenario
statements, metric names, catalog scenes or JSON fields with a compatible
default, or (before 1.0) changes the seam's calls, as 0.2.0 did: limits in the
config, the bind's number, claim sequences with `body_sync_answer`, and
`body_sync_assign` with a hold; 0.19.0 removed the stub seam, the second
layer, authority following interaction and the rest hold (`light_mass_max`,
`authority`, `body_sync_is_predicted`, `body_sync_implementation`, the
`UNTIL_REST` hold, the rest word and the rest record's episode stamp (state
protocol 7), the take records and counts, the planted
defects, the must-fail scenarios and the scenario words `light_mass`,
`authority`, `agree_at_rest`, `no_stuck`, `effects_once` and the `stub`,
`layer` and `interaction` bounds), judges every run by six invariants, adds
the rough network column (`--net rough`, `net` in the JSON) and renames the
JSON object `layer` to `carry`; 0.20.0 plays a fixed 0.1 s delay behind one
offset per timeline, which an underrun forgets, and replaces `body_sync_wire_key` with
`body_sync_config_key(config)`, removing `delay_min`, `delay_max`,
the set-peer-tick call, the far rule and the tick-rate fit; 0.3.0 changed what the seam promises (writes
clamped to the limits, no inherited holder, stale releases); 0.4.0 added a
body's damping, a character's facing and activity, motion locks that travel
with the state, the report printer and the viewer's drawer hook; 0.6.0 the
playback receiver: opaque data, `character_category`, `delay_min` and
`delay_max`, `body_sync_playback`, the relayed origin on the wire, the scenario
words `rate` and `expect moved`, the playback metrics and schema
`body_sync.metrics.v2`; 0.8.0 authority following interaction: `authority`
and the hold until rest (two bits on the wire), the traffic's take counts, the
scenario word `authority`, `>=` in metric checks, the CLI and viewer flag
`--authority`, `body_sync_is_pull_paused`, `aligned_gap`, `local_correction`, `local_turn` and the take counts in the
metrics; 0.9.0 a player's authority, contact claims and recall:
`body_sync_check_contact`, `body_sync_contact_number`, `body_sync_contact_t` and its verdicts, the stand's impact claims, the scenario check `expect effect` and the metric `claims_ended`, `body_sync_old_owner_drops`, `body_sync_teleported`, the host's rebind quarantine, the scenario
verbs `recall` and `remove`, the `on` trigger and `late_drops`, the scenario
check `expect moved ... solo [interaction ...]` and the scene `mug_tables`, the
metrics `return_jump` and `switch_jump`, a flight's age bound, a guest's flight on
the host driven no faster than its owner and taken back without its unheard
contact, and the catch:
`body_sync_answer_as` (a grant under another hold than the claimed one),
`body_sync_agent_overflow`, `body_sync_contact_t.slop` (a field inserted after
`reach`: a layout change), the scenario check `expect held`, the `stub <value>`
bound on drawing metrics and the scene `four_chars_item`; 0.9.2 the stand's
carry and throw as the game's: a hold point clear of the holder's capsule
(`hold_gap`), a heavy class by mass (`heavy_mass`, a grabbable body states
its mass) and the heavy throw
(`heavy_throw_speed`, `heavy_throw_speed_max`, `heavy_throw_lift`), fields
added to `body_sync_character_tuning_t` (a layout change), and `wall_plank`'s
ball at 4 kg so it stays a light throw; 0.10.0 cues: the header
`body_sync_cues.h` and its target `body_sync_cues`, which both implementations
link; the seam drops a copied claim record (a claim of a body not newer than
the seat's last one of it) as stale instead of polling it again; the stand's
hit claims carry their tick, hit and impact claims a cue id, and the host
sends cue records (`BODY_SYNC_STAND_KIND_CUE`, inserted before the count: the
per-kind byte arrays grow by one); the scenario check `expect cues_once`, the
metrics `cues_played`, `cues_expected`, `cue_echoes`, `cue_seen` and
`cue_refused` (fields added at the end of `body_sync_guest_metrics_t`), and the
scenarios `cues_relay` and `cues_refused`; 0.11.0 the host caps a guest's cues
in one of her ticks and keeps the window on guests only for what they send
(relays take any forward distance), a claim not ahead of its seat's newest is a
copy (one count per seat, not per body), a claim unanswered for
`SYNC_POLICY_CLAIM_ANSWER_MAX_S` ends as refused (`body_sync_traffic_t.claim_timeouts`,
a field added at the end), `body_sync_cue_origin_t.count` (a field added, the
`made_count` field gone: a layout change), `body_sync_cues` linked by its callers
only, the stand's out-queues shedding cues before state, intents sent without a
cue past the cap (cue 0), relayed cues held until the picture of their origin
(`body_sync_seat_playback`) and dropped with their seat's reset, the host's cue
cap counted in its own ticks (`body_sync_cues_take` takes `now`), shed cues kept
owed, a claim of sequence 0 refused, and the metrics `cues_heard`,
`cue_lead_ticks`, `cue_late_ticks` (the host's holds included), `cue_early`,
`cue_shed`, `cue_capped` and `claim_timeouts`; 0.11.1 cue ticks compared on
their 32-bit circle in `body_sync_cues_take` and `_make` (a cue stamped at the
last tick no longer refuses its origin's later ones) and the stand's guests
refusing a relayed cue further than `BODY_SYNC_CUE_LAG_MAX_S` of ticks from
their picture of its origin; 0.12.0 the far rule inside `body_sync_cues_take`
(it takes the receiver's picture of the origin, `body_sync_cue_picture_t`, and
returns the new verdict FAR), its bound two legs and a playback delay
(`BODY_SYNC_CUE_FAR_TICKS`, `body_sync_cues_t.far_ticks`, a field added), the
host judging a guest's claim cue before it relays it and relaying it on its
clock line for that guest (`body_sync_seat_line_tick`, `body_sync_cues_relay_tick`,
`body_sync_cue_origin_t.relayed_any` and `.relayed`, fields added), the stand
config's `start_tick` per endpoint, and the metric
`cue_implausible` (a field added at the end of `body_sync_guest_metrics_t`), the
relayed tick cut to the host's now and `now` without a line (`body_sync_cues_relay_tick`
takes `line_known` and `now`), the hold in the cue layer (`body_sync_cues_hold`,
`_release`, `_due`, `_held`, `body_sync_cue_held_t`, `BODY_SYNC_CUE_HOLD_PER_ORIGIN`
per origin, `body_sync_cues_t.held` and `.held_count`, fields added; a reset drops
the seat's held cues), a cue whose origin has no picture played at once, the host's
own seat its own line, `body_sync_seat_line_tick` unknown without a clock sample or
half the circle off, and the stub's line over its last 64 state packets; 0.12.1 the stand's
seat lifecycle (`leave` and `join`, a late joiner's table as a coop baseline, `expect left` of the
host and with a reason; `BODY_SYNC_NET_LEAVE`, `_JOIN`, `body_sync_left_reason_t` and
`body_sync_expect_t.reason`, added), opaque records (`send`, `BODY_SYNC_VERB_SEND`,
`body_sync_action_t.send_bytes`, added; checked by `effects_once`), `no_stuck` letting a claim
timeout pass only as a grab's refusal the scenario expects and checking the motion type at every
move of authority, the motion type following the hold instead of the last owner
(`sync_authority_resume_kinematic`; a claim on the stub takes a copy over within the call), and
nine scenarios of the edge-case catalog; 0.13.0 a body's base type
(`body_sync_set_base_motion`, `body_sync_authority_t.base_kinematic`, a field added; its bit on the
wire beside the current type, in the real seam's motion group and the stub's state flags (format
0xB8) and authority records; the real seam's protocol 4 (a rest record's episode stamp, README "The return"), and every seam record led by the format
byte 0xC2), the motion rule kinematic while held or with a kinematic base, applied at once when a
holder lets go or is unbound (a carry so freed from rest), a holder always another bound body with
no loop (`set_holder` and `bind` refuse the rest), and the stand's `no_stuck` comparing every local
body with that rule at every move of authority; the late joiner's table in the seam
(`body_sync_table.h`: `body_sync_table_encode`, `_check`, `_entry`,
`BODY_SYNC_TABLE_UNIT_TOLERANCE`; `body_sync_table_write` with its reason,
`body_sync_table_apply`, `body_sync_table_world_t` with the world's fields only), its entries
carrying hold, holder, flags and base type, written as the check takes them and applied all or
none, and `body_sync_bind_t.hold`, `.holder` and `.flags` (fields added); the metric
`join_drift.max` (`body_sync_guest_metrics_t.join_drift_max_m`, `.join_ticks`; JSON
`join_drift_max`, `join_ticks`); the stand's evidence (lost records, shed cues, every cue and claim
counter its checks read, the pause window, the guest seam's traffic, stalls and deafness) kept
across a rejoin, its held records sized from the session's largest, a player's carry dropped from
rest by the rule, a refused table's reason in the closed sessions, and the host's own leave there;
the return by confirmation (the host's rest word, seam record type 4 of 12 bytes, which an older
reader refuses as an unknown record; under interaction a body at rest set on its rest record's pose; a
copy at rest set on its owner's rest pose without a dead zone or a sweep; motion gained after a
rest no action of a player's); 0.9.1 one render offset
law for every offset, a tenth of it a tick at 60 Hz, never less than 2 cm and up to 1 m never more
than 5 cm (past 1 m 5 cm plus a tenth of the rest), set per second so another tick rate closes as
fast, with one 5 m reach (a lost take's and a handover's own reach and
their 0.15 m glide past 2 m are gone, and an offset of 2-5 m glides where it used to jump), a
body returned at rest held where it lies within the dead zone of the host's first state of it,
`snap.count` past 5 m, and the metric `catchup_ticks.max`
(`body_sync_guest_metrics_t.catchup_max_ticks`, a field inserted after `soft_places_max`: a
layout change; the JSON field `catchup_ticks_max`), no placement of a copy inside a body this side
simulates for up to 60 ticks (every placement, on the host and on a guest), the side taking a copy
over going on from the drawn pose with its offset baked in where that pose is clear, and
`jump.max` at an owner change set against the new owner's move; 0.7.0 the second layer: `light_mass_max`,
`body_sync_is_predicted`, `body_sync_is_layer_copy`, `body_sync_round_trip`,
the scenario word `light_mass`, `expect moved ...
layer <length>`, the CLI and viewer flag `--light-mass`, and the layer
metrics. A MAJOR changes a call, a struct layout, the
meaning of a result, a scenario statement or the metrics schema name.
The wire format is no compatibility promise: the codec's hash (`sync_codec_t.hash`) names the real one for a
handshake.

## Extension points

A game adds its own scenes as `body_sync_scene_entry_t` entries (a name, a
summary and a function that fills a `body_sync_scene_t`) and runs the stand
with them through `body_sync_stand_main(argc, argv, extra, count)` from its own
target; an extra scene of a catalog name replaces it. Its drawer walks
`body_sync_stand_body` for one endpoint each frame and maps `model_tag` to its
models. The character's numbers are the scene's `character` tuning. Install:
[INSTALL.md](INSTALL.md).
