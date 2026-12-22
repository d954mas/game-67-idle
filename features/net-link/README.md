# Net link

## Purpose

One endpoint of a message transport: a host that accepts peers or a guest that
reaches one host. A link moves opaque bytes on numbered lanes, reliable or
unreliable, and reports peers coming and going with a reason. Seats, sessions,
ticks and game data live in the layers above (`coop-net`, `body-sync`). The
shape is `ISteamNetworkingSockets`', so a Steam link is a thin mapping.

The feature has three parts and no dependency beyond libc:

- the contract every transport answers (`net_link.h`, `net_link_transport.h`);
- an in-process network simulator for tests and stands (`net_link_sim.h`);
- a capture file written by the front calls, so it works on any transport
  (`net_link_capture.h`).

## Public surface

| Header | What it gives |
|---|---|
| `features/net_link/net_link.h` | `net_link_send`, `poll`, `flush`, `close`, `destroy`, size limits, lane count, `stats`, `identity`, `set_rate` (how many bytes a second one path may send, zero for the transport's own; what does not fit waits in the link's queue, where the lanes share it), and `set_fake`: a development fake network (lag, loss) on a link's sends where its transport has one (the simulator adds it to that link's own paths; Steam's is the process's). Events: `CONNECTED`, `MESSAGE`, `DISCONNECTED` with a reason; each carries the peer's identity. |
| `features/net_link/net_link_transport.h` | For a transport author: embed `net_link_t` first, fill it with `net_link_init` and an ops table. The front calls check lanes, flags, empty messages, size limits and null arguments before an op runs. |
| `features/net_link/net_link_sim.h` | `net_link_sim_create` (one allocation), a host link, guest links, `advance` (time belongs to the caller), per-direction conditions, a cut, and `set_uplink`: the host's own connection, one queue every guest shares. |
| `features/net_link/net_link_capture.h` | `NLCP` file, version 1: one record per message sent or polled (time, direction, identity, tag, lane, kind, size, optional bytes) and a reader that treats the file as untrusted. |
| `tests/net_link_contract.h` | The contract suite: cases written against `net_link.h` alone, run through an environment of function pointers. A Steam link runs the same cases in real time. |

Behaviour every transport keeps:

- Reliable messages arrive once and in order inside their lane, or the peer
  disconnects; one lane never waits for another. Lanes with the same priority
  number share the path by bytes in proportion to their weights (0 counts as
  1), as Steam's lane weights do.
- `net_link_poll` may return fewer events than asked while more wait: poll
  until it returns zero.
- `net_link_close` sends what is queued for that peer. The reliable messages
  sent before it still arrive, then the other side reads the app reason
  (`1001..1999`) or `REMOTE_CLOSE`. This holds when the closing side destroys
  its link right after. The range is Steam's without its generic code 1000,
  which Steam sends for a close without a reason.
  A transport bounds how long it lingers and says what must keep running
  meanwhile (the simulator: its clock; Steam: frames before the platform stops).
- `net_link_max_unreliable` is the largest message the transport sends in one
  packet on its own. A transport that packs several messages into packets may
  still split one that shares a flush with others (Steam does), so a sender
  that cares about loss keeps its packets below the limit.
- `NET_LINK_SEND_NO_DELAY` (unreliable only; with `RELIABLE` the send is
  `INVALID`) asks for drop rather than queue: a message the path cannot carry
  soon is `DROPPED` at the send instead of waiting behind the rate, so a live
  stream (voice) never plays stale frames. Batching with the tick's other
  sends stays on. A transport without a send queue of its own ignores it.
- `net_link_destroy` does not linger for peers it was not asked to close.
- A peer handle is never handed out twice by a link; a stale or foreign handle
  gives `NO_PEER`, `false` or `0`.
- Each event carries the peer's identity. It is zero when the other side never
  answered (`UNREACHABLE`, `TIMEOUT` while connecting). `REFUSED` carries the
  host's where the transport learns it (the simulator does) and zero where a
  refusal names nobody (Steam).
- Identity is not a player. A returning guest has the same identity as before,
  and two windows of one account share one identity too (Steam IP mode on one
  PC). A session must not take identity alone as "the same player came back".

## Simulator model

What it models, per direction of each host-guest path:

- one-way delay plus an even jitter draw per packet; independent loss;
  duplicates and a reorder hold-back for unreliable packets. Each attempt's
  draws are a pure function of the seed, the path direction, the lane, the
  message's place among its lane's sends and the attempt number, so no
  priority, weight or rate moves which message is lost or how late it comes;
- reliable retransmission after `retransmit_ms` (repeatable, no backoff), with
  the receiver holding later messages of that lane only. A resend waits for
  the rate and its lane's share like a first send, ahead of its lane's newer
  messages, and is charged to that lane;
- a token bucket per direction (20 ms of the rate as burst). Waiting packets
  leave by lane priority; lanes of equal priority share the rate by bytes in
  proportion to their weights (a lane that was idle, with nothing waiting and
  no message waiting out a retransmit, joins at the least weighted service of
  the others busy; a lane waiting on a resend keeps what it was charged), and
  one lane keeps its send order;
- a cut: transmissions stop, unreliable packets are lost, reliable ones retry;
  a cut of `timeout_s` disconnects both ends with `TIMEOUT`;
- back-pressure: queues count what was sent and not yet polled; past them an
  unreliable send is `DROPPED` and a reliable one `FULL`. The reliable queue's
  size is the link's `net_link_reliable_capacity`;
- `NO_DELAY`: under a rate, a message that would wait more than
  `NET_LINK_SIM_NO_DELAY_US` (200 ms) for the rate is `DROPPED` at the send.
  The wait counts the bucket's debt and every byte not yet on the wire on
  lanes of its priority number or lower, ignoring weights (an upper bound);
- stats: `pending_reliable_bytes` is what the receiver has not polled yet,
  plus, under a rate, the part of the reliable messages that left whole whose
  time on the wire at that rate has not passed yet (falling at the rate, as a
  fragmenting transport's acknowledgements would),
  `pending_unreliable_bytes` what the rate still holds back (Steam's pending
  unreliable bytes: not yet on the wire), so it grows only on a saturated
  path.

Narrow places come in two kinds. `rate_bytes_per_s` is the link's own pacing: what it
holds is in the stats. A bottleneck (`bottleneck_bytes_per_s` of one path,
`net_link_sim_set_uplink` of the host) is a router: no stat shows its queue, the
round trip grows with it, and past its length packets are lost.

Guarantees: the same seed, calls and times give the same deliveries. Each
direction of each guest place draws from its own stream, so one guest's
conditions or traffic never change another's. Nothing moves until
`net_link_sim_advance`, and nothing leaves before `net_link_flush`. All memory
is taken at create: about 3.4 MB per guest place with the default queues.

What it does not model:

- burst loss, bandwidth on the receiving side, MTU or fragmentation, packet
  headers, acks, congestion control or Nagle. One message is one packet, and
  the rate counts payload bytes only. Retransmissions are not charged to the
  rate;
- control traffic (connect, accept, close) has the delay and waits out a cut,
  but it is never lost or jittered;
- a timeout comes only from a cut. A reliable message on a path with loss 1
  waits forever, and a close lingering on such a path keeps its guest place and
  the host's peer until the host polls a leave that never comes. A dead path in
  this simulator is a cut, not loss 1;
- a packet already on the wire when a cut starts still arrives.

Simulator rules a test may rely on, and a game must not:

- A host peer keeps its place until the host has polled its `DISCONNECTED`.
- A guest link closed before it is destroyed keeps its guest place until the
  host has polled that close; `net_link_sim_guest` skips the place until then.
- Destroying a guest link without a close drops whatever the host has not
  polled from it yet.
- The host sees `CONNECTED` one to-host delay after the guest's first flush;
  the guest sees it one to-guest delay later.

## Validation

`test_net_link_sim` runs the contract suite twice on the simulator (clean, and
40 ms delay with 25 ms jitter), then the simulator cases: lane independence,
`NO_DELAY` dropping what the rate would hold past 200 ms (and not what a lower
priority lane holds),
exactly-once reliable delivery under 30% loss with jitter, duplicates, reorder
and a cut, loss share within a band, one seed one trace, flush, delay bounds
for copies and held packets, jitter spread, rate and priority for both kinds,
back-pressure, messages that overtake the accept, a close that lingers past
destroy, cuts and timeouts, stats and handles, and the fake network on top of a
path's own conditions.
`test_net_link_capture` checks the capture against a recorded session and
refuses cut and garbage files. `test_net_link_wire_format` guards the capture
file's layout: a file with payloads and one without, each holding records with
every field at its legal maximum (the reader's largest record, 16 MiB) and with
distinct middle values, every pair of direction and reliability and a size past
16 bits. The reader reads both files back, and an FNV-1a 64 digest of the bytes
and the fields read is kept in `tests/goldens/wire_format.golden` under
`net_link_capture_v<NET_LINK_CAPTURE_VERSION>`. A layout change under the same
version fails and names the constant to bump; after the bump, re-record with
`GAME_UPDATE_GOLDENS=1 ctest --test-dir <build tree> -R wire_format` and drop the old key. All three carry the CTest label `core` in the
feature consumer, and `node features/validate_contracts.mjs` checks this
contract.

## Fuzzing

The capture reader is the one parser of foreign bytes here: a capture holds
another machine's traffic. `tests/fuzz/fuzz_capture` feeds it whole files under
libFuzzer, ASan and UBSan (float division by zero included,
`-fno-sanitize-recover=all`) and writes every record it reads again through the
capture writer; the copy must read back the same records, every field and
payload byte, the time exactly below 1e9 s (1e15 us: a time read back and
written again keeps its microsecond there) and within 2^-50 of itself past it.
It is a CMake project of its own for clang on Linux (WSL works), which no
consumer adds and which refuses a `CMAKE_BUILD_TYPE` (it would define `NDEBUG`);
`FUZZ_SEED_DIR` makes it write seed captures and exit. Its files go to `/dev/shm`
or `FUZZ_WORK_DIR`.

```sh
cmake -S features/net-link/tests/fuzz -B ~/g67-fuzz/net-link -G Ninja -DCMAKE_C_COMPILER=clang
cmake --build ~/g67-fuzz/net-link
mkdir -p corpus/fuzz_capture
FUZZ_SEED_DIR=corpus/fuzz_capture ~/g67-fuzz/net-link/fuzz_capture
~/g67-fuzz/net-link/fuzz_capture -max_total_time=600 -rss_limit_mb=2048 corpus/fuzz_capture
```

## Compatibility

`feature.json.version` is exact SemVer. A PATCH fixes behaviour to match this
contract without changing it. A MINOR adds calls, event fields at the end,
simulator conditions or capture flags with a backward-compatible default. A
MAJOR changes a call, the ops table, the event layout, the meaning of a
reason or result code, or the capture format version. The capture reader
reads version 1 only.

## Extension points

A new transport fills `net_link_ops_t` and passes `tests/net_link_contract.h`
(the static library `net_link_contract`, linked from another feature's test
unchanged) with its own environment: `step_s`, `settle_s`, `fail_s`, the shorter
`quiet_s` (what was sent has landed) and `silence_s` (nothing more comes, so it
outlasts the transport's own timers) of a real-time transport, how many guest links
it holds at once, and an optional cut hook with its timeout. A game sets the lane
count and priorities, its own close codes in the app range, queue sizes and
conditions per guest. Install: [INSTALL.md](INSTALL.md).
