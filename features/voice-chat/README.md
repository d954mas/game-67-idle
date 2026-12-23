# Voice chat

## Purpose

In-game voice between up to eight players of one room, native only. A guest
sends its voice to the host; the host forwards every speaker to everyone else
and plays them all (a star). Each remote speaker plays through its own
audio-core feed (`features/audio/feed.h`), so a speaker's queue is its jitter
buffer and its gain and pan follow the game's positions.

The feature owns the session (slots, sequence, relay, gate, tail rule, mute and
block, levels and stats), the wire format, the backend seam, a local backend
and a falloff helper. The game owns the transport, who sits in which slot,
identities, positions, settings, UI and copy. Platform backends (Steam) plug in
behind the same seam.

## Public surface

| Header | What |
|---|---|
| `include/features/voice_chat/voice_chat.h` | `voice_chat_open/close`, `peer_add/remove`, `update` (every render frame), `receive` (untrusted bytes), mic mode, push-to-talk, gate, mic test, volumes, mute, spatial gain and pan, polled status, peer status, stats. |
| `include/features/voice_chat/voice_backend.h` | `voice_backend_ops_t`: record, capture (one whole encoded packet), decode (mono 48 kHz), status, blocked, transmitting hint, destroy, and `tail_pending` for a backend whose stop tail comes late; codec ids. |
| `include/features/voice_chat/voice_backend_local.h` | PCM16 mono 48 kHz in 10 ms packets from the real microphone (`VOICE_LOCAL_MIC`, audio-core `mic.h`, open only while recording), a looped clip or pushed PCM, on a manual or wall clock; fakes no-mic, restricted and blocked. |
| `include/features/voice_chat/voice_backend_steam.h` | `voice_backend_steam_open`: Steam Voice (record, encode, decode at 48 kHz, Ignored/IgnoredFriend as blocked, `SetInGameVoiceSpeaking` as the hint); one instance per process; NULL without the SDK or before `steam_platform_ready()`. Compiled, not yet run against a live client or a microphone. |
| `include/features/voice_chat/voice_falloff.h` | `voice_falloff_eval`: distance to gain (linear in dB down to a floor) and side to pan (growing with distance, capped). |
| `voice_chat.cmake` | `voice_chat_attach(<host> [<audio_target>])`. |

Behaviour:

- **Slots** are the game's seats, 0..`VOICE_CHAT_PEERS_MAX`-1 (8). A slot's
  identity serves blocking; a new identity in a slot starts it fresh.
- **Transport**: the session calls the game's `send(to, bytes)` for each packet,
  unreliable; the game hands received bytes to `voice_chat_receive(from)`. On a
  coop session that is the extra lane (coop-net `extra_lanes`, `COOP_EVENT_EXTRA`)
  sent with `NET_LINK_SEND_NO_DELAY`.
- **Wire** (version 1, 4-byte header): version and speaker slot, codec id,
  16-bit sequence per speaker, then the backend payload of 1..1024 bytes. The
  hub stamps the speaker from the sender, never trusting the guest's own stamp,
  and forwards to every present slot but the speaker. A guest accepts packets
  only from its hub. Wrong version, codec or reserved bits, an empty slot or the
  receiver's own slot are dropped and counted (`malformed`).
- **Order**: a speaker's sequence only moves forward while present; a duplicate
  or older packet is dropped (`stale`), a forward jump is taken. There is no
  reorder window: one connection per hop does not reorder.
- **Mic**: modes OFF (default; self-mute), push-to-talk, voice-activated. The
  gate opens at its level, closes 300 ms below 0.7 of it, and sends the packet
  before the opening first; a mic-test packet never becomes that pre-roll. With
  no packets at all (Steam in silence) the gate closes and the level falls to 0
  after the same 300 ms. Starting or ending a mic test and changing the mode drop
  what the backend still holds, the pre-roll, the gate and the push-to-talk tail. A
  push-to-talk release sends the recorded tail, even of a tap released before
  its first packet; OFF, a mic test, a lost microphone or leaving the room drop
  it. A backend with `tail_pending` is read until its tail is out, one second at
  most. The platform's speaking hint follows
  `transmitting` and drops on every exit, close included. A mic test records and
  meters, never sends, and plays the own voice back only when asked.
- **Playback**: muting or a platform block drops what is queued at once and keeps
  the speaker's sequence, so an old packet never plays or relays again; the hub
  still relays a speaker it muted. A decoded block that does not fit the feed
  keeps its newest frames. Feed gain is volume x peer volume x spatial gain.
- **Memory**: one allocation at open (about 110 KiB); none after. Without an
  audio device or free feeds the session still records, sends and relays.

## Validation

```powershell
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R voice --output-on-failure
```

`tests/voice_backend_contract.{h,c}` holds the cases every backend passes; a real platform
runs them in real time. A change of the packet layout raises `VOICE_WIRE_VERSION` and
re-records the golden with
`GAME_UPDATE_GOLDENS=1 ctest --test-dir <build tree> -R voice_wire_format`.

A link that cannot carry the voice beside the game's own traffic holds the state back. Size a
room's path for about 10 KB/s more per guest downlink for two relayed Steam-sized speakers.

## Extension points

- **A platform backend** fills `voice_backend_ops_t` with a codec id from
  `VOICE_CODEC_PRIVATE_FIRST`, answers `status` and `blocked` from the
  platform's privacy rules, and runs `voice_backend_contract`. A stateful codec
  (Opus) adds per-speaker calls to the seam when it lands.
- **A platform that owns transport or mixing** needs a session-level variant
  behind the same `voice_chat.h`, not a backend.
- The game owns slots, identities, positions (through `voice_falloff_eval` or
  its own curve), settings, UI and copy.

See `INSTALL.md` for wiring.
