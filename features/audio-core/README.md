# Audio Core

## Purpose

`audio-core` is the reusable in-place L1 playback module consumed by templates
and games. It owns handles, pools, buses, mix state, playback policy, and the
private native/web backend seam. The game owns cue/music catalogs,
codec-neutral BLOB IDs, source assets and provenance, pack registration,
persisted settings, platform lifecycle composition, and user-gesture wiring.

## Public surface

The only game-facing header is
`include/features/audio/audio.h`. It exposes lifecycle and status, loading by a
ready `NT_ASSET_BLOB` hash (decoded whole, or streamed), generation-checked
clip/voice handles, playback and stop queries, live per-voice gain and pitch,
MUSIC/SFX buses, mix controls, pause/enable state, and browser
user-gesture unlock. Its fixed limits are 64 clips and 32 voices.
Backend types, file paths, codecs, and JavaScript handles stay private.

## Native development capture

`AUDIO_CORE_CAPTURE_ENABLED=1` adds `features/audio/capture.h` to the native
miniaudio backend. Begin/read/end expose the actual post-mix float32 stereo
48 kHz stream on the main thread while the device continues normal playback.
The audio callback only mixes and copies into a fixed SPSC queue; encoding
never runs on the audio thread. Pause/disable emit silence without advancing
voices. Master and bus gains remain part of the captured samples.

Begin/end quiesce the device before changing producer state. End preserves the
queued tail for draining before the encoder closes. A full queue sets a sticky
failure; consumers must reject that take, not discard samples and claim sync.
The flag is off by default and has no web implementation. The feature supplies
PCM only; games own recorder lifecycle, presentation clock and file paths.

`audio_capture_begin_lockstep` is the offline variant for a take on a game
clock (MANUAL time). The device stops, and the main thread mixes exactly the
frames each step covers with `audio_capture_render`; the voices advance only
then, so the track follows the steps whatever the wall clock does. Unlocked
playback does not wait for the device meanwhile. `audio_capture_end` ends it
and restarts the device if playback should run.

## Native push-PCM feeds

`AUDIO_CORE_FEED_ENABLED=1` adds `features/audio/feed.h` to the native
miniaudio backend: up to `AUDIO_MAX_FEEDS` (8, overridable) mono int16 feeds
at the mixer's 48 kHz, written by the game thread and played on the audio
thread, for PCM the game makes itself, such as a remote player's voice. Each
feed is a lock-free ring of `AUDIO_FEED_FRAMES` (16384) whose start
threshold, start deadline and latency cap are the jitter buffer:

- waiting, it starts once `start_frames` are queued, or once its oldest frame
  has waited `start_frames` of output, so a spurt shorter than the threshold
  still plays at most one threshold late;
- playing, a queue past `max_frames` drops its oldest frames down to
  `start_frames`: clock drift and a burst after a stall never add latency;
- run dry, it fades out over 5 ms, counts an underrun and waits again.

Gain (0..4) and pan (-1..1, the far ear keeps 1 - |pan|) ramp across each
audio block. `audio_feed_clear` drops exactly what was written before it. A
write keeps what fits and returns the count; a caller with more keeps the
newest. Feeds mix into the master: master volume, enable and pause apply, the
music and SFX buses do not.

Every feed's sound is created at audio init, so open, write and close never
allocate; open claims a free one atomically against the audio thread, and a
handle goes stale at close and at shutdown (calls then do nothing and answer
0). Open answers `AUDIO_FEED_INVALID` with no device or every feed taken. The
flag is off by default and has no web implementation; a build without it
keeps its previous playback path.

The engine pulls a feed in reads of up to 512 frames (about 11 ms), so a start
or a cap lands on a read: a feed's latency is its queue plus up to one read.

## Native microphone

`AUDIO_CORE_MIC_ENABLED=1` adds `features/audio/mic.h` to the native miniaudio
backend: one input device at a time (the system default at open, or an entry
of `audio_mic_devices`), delivered as mono int16 at
48 kHz, the feed rate. The device thread converts, copies into a fixed
lock-free ring of `AUDIO_MIC_FRAMES` (65536, 1.37 s) and updates the meter;
it never allocates or blocks. The game thread reads whole frames
(`audio_mic_read`, `audio_mic_skip`, `audio_mic_queued`), and
`audio_mic_meter` gives the RMS of the last device block and the peak since
the previous call, both 0..1. `audio_mic_generation` moves at every open that
starts recording, so a caller can tell its own tail from a later recording.

The device runs only between `audio_mic_open` and `audio_mic_close`, so the OS
microphone indicator tells the truth. Open allocates and may take tens of
milliseconds; it empties the ring, meter and dropped count. Close keeps what
was recorded readable until the next open, for the tail. A full ring keeps
the oldest frames and counts the rest in `audio_mic_dropped`. Status codes:
`CLOSED`, `RECORDING`, `NO_DEVICE`, `DENIED` (OS privacy refusal), `LOST` (the
device stopped by itself, e.g. unplugged) and `FAILED` (no audio, or the device
would not start). Audio shutdown closes the microphone.

An open device never follows a default-device switch: miniaudio's automatic
routing is off, because it stops and restarts the device on a COM thread that
would race the game thread's status read and close. A switch applies at the
next open; an unplugged device reads `LOST`, and the caller closes and opens
again on the new default.

Native only: `mic.h` refuses an Emscripten build with the flag; a web
microphone (getUserMedia and an AudioWorklet) is not written yet. Tests use an
injected device (`audio_miniaudio_test_mic_*` in no-device builds), never a
real input. `examples/mic_check` is the hand-run check against a real
microphone; it opens the device, so no test lane builds or runs it:

```powershell
cmake -S features/audio-core/examples/mic_check -B tmp/mic_check -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_BUILD_TYPE=Release
cmake --build tmp/mic_check
tmp/mic_check/mic_check.exe --seconds 3 --wav tmp/mic_check/take.wav
```

## Streamed clips

`audio_clip_load` decodes a clip whole: right for short cues, which then start
with no work. A long track is opened with `audio_clip_stream` instead. It
decodes nothing when it opens; each voice decodes the encoded blob a little at a
time while it plays. The clip holds a copy of the encoded bytes (about 0.5 MB
for a 90 s mono MP3 at 32 kHz) where a decoded one holds the PCM (33 MB for the
same track at 48 kHz stereo). The clip shares the handle pool and every clip
and voice call. A looping voice wraps sample-exact: the loop runs in the decoder
at the source rate, ahead of the resampler, and the decoder trims the encoder
delay and padding that the MP3's Xing/LAME header declares. Pitch does not apply
to a streamed voice. A streamed voice held at gain 0 for 2 s parks: it stops
decoding but still counts as playing, and when its gain rises it goes on from
the sample it paused on. A muted bed therefore costs nothing, and it comes back
where it left off rather than where it would have been.

- Native: each voice is an `ma_sound` over its own `ma_decoder`, so miniaudio
  decodes on the audio thread. The main thread only opens the decoder when the
  voice starts.
- Web: miniaudio's MP3 decoder, built into the wasm with no device, threads
  or WAV support, decodes on the main thread in 2048-frame chunks (64 ms at
  32 kHz). A web stream is MP3 only; a WAV opened with `audio_clip_stream`
  fails there, while `audio_clip_load` still takes WAV through the browser.
  Each chunk becomes an `AudioBuffer` at the track's own rate and channel
  count, and the browser resamples it. Chunks play back to back on the
  track's own timeline (origin + frames / track rate), so rounding never adds
  up, and each carries one guard frame, the next chunk's first, so the
  browser's interpolation across a join reads the real next sample. A chunk
  ends half a context frame before the first frame the next chunk renders,
  so no frame plays twice or drops, whatever the two rates. Checked in an
  `OfflineAudioContext` in Chrome against one whole buffer, contexts at
  44.1, 48 and 96 kHz with tracks at 32, 44.1 and 48 kHz: at most 3e-8
  apart. A stream starts, or restarts after a gap, twice the context's
  output latency ahead of the clock and at least 50 ms ahead, and a restart
  or a resume fades in over 8 ms. A parked voice keeps its unplayed chunks
  and schedules them again when it resumes.

Web robustness, because a main-thread decoder only runs when the main thread
does:

- Lookahead: 3.25 s per stream voice, grown ×1.5 after each gap up to 4 s,
  so a 3 s main-thread stall plays through; the quarter second covers the
  frames on either side of it. Stop and gain act on the voice's gain
  node, so the lookahead adds no control latency. At 32 kHz mono that is
  416 KB of PCM per playing voice, 512 KB at the cap. Effects are unaffected.
- Fill: a voice up to three chunks below its lookahead is topped up at
  pace, three chunks an update at most. A bigger deficit (a start, a
  resume, a gap, a stall, a slow update rate) fills in turn, a chunk per
  voice, within 4 ms of main-thread time per update for all voices: in -O3
  wasm the first update schedules 3.25 s in 2.6 ms, so a load right after
  the music starts does not starve it. That keeps up at 60 fps, at the
  150 ms timer and at one update a second alike. One gap grows the
  lookahead once, however many updates the fill takes.
- A timer every 150 ms feeds the streams when the game loop has not called
  for 200 ms and the context runs, so music continues while frames stop but
  the page stays visible (an offscreen or throttled frame).
- Context recovery: `onstatechange` resumes a context the browser or OS
  suspended or interrupted, unless the game is hidden, paused, disabled or
  never unlocked, and retries every 2 s and on `focus` and `pageshow`. A
  context that closes or fails is replaced: effect voices and streams that
  already ended go with it, and stream voices are scheduled again on the
  new context from where they were. Repeated failures back off (0.5, 1, 2,
  4 s); past five rebuilds a minute, or when no context can be made, the
  next gesture or return to the page tries again, and until then stream
  voices wait parked.

Why this web path, measured on a game's music tracks (32 kHz mono MP3,
48 kHz context):

- `decodeAudioData` of the whole track, the path before streaming, decodes off
  the main thread but keeps 16.4 MB of PCM per 90 s track.
- The chosen path, in -O3 wasm with three beds of which one is audible and
  two parked, costs 0.008 ms per 60 Hz frame on average and 0.31 ms at most
  once filled; the first update after a start fills 3.25 s in 2.7 ms.
  It keeps 416 KB of PCM per playing voice. Played back in Chrome, it matches
  Chrome's own resampling of the whole track as one buffer to 1.7e-5 across
  every join and the loop seam, with no drift over a minute. The decoder is
  the one the native path uses.
- `MediaElementAudioSourceNode` over a Blob URL keeps no PCM, but an
  `<audio>` loop is not sample-accurate: it gaps or clicks at the seam, and the
  MP3 delay handling depends on the browser.
- An `AudioWorklet` ring buffer is sample-exact as well, but it needs a worklet
  module (a Blob URL that a portal CSP may refuse) and a message channel. It
  gains nothing over scheduled buffers at this lookahead.
- `decodeAudioData` on MP3 segments keeps the decode off the main thread. But
  each segment is primed and resampled on its own, so the joins click unless
  the frames overlap and are trimmed. That trimming depends on the browser's
  decoder.
- Games that only use `audio_clip_load()` on the web (short loops or SFX-only)
  may define `AUDIO_CORE_WEB_NO_STREAM=1` to omit `miniaudio`/`dr_mp3` from
  `audio_backend_web.c` (saving ~39 KB of linked WASM code+data; calling
  `audio_clip_stream()` then asserts in debug and returns 0 in release).

## Validation

Run the focused native, resource, web-library, and template-catalog checks in
`INSTALL.md`, then build and test the consumer's real native and Emscripten
targets. Source presence or the version string alone is not compatibility
evidence.

The real-browser proof uses an opt-in Release artifact so ordinary release
exports stay unchanged:

```powershell
cmake ... -DCMAKE_BUILD_TYPE=Release -DGAME_AUDIO_BROWSER_SMOKE=ON
$env:AUDIO_SMOKE_HEADED = "1"
$env:AUDIO_SMOKE_BROWSER_CHANNEL = "chrome"
node features/audio-core/tests/browser_smoke.mjs <artifact-bin>
```

Set `PLAYWRIGHT_MODULE` when Playwright is supplied by an agent runtime rather
than installed in the workspace. The smoke fails on decode errors, missing
gesture unlock, missing SFX/music source transitions, lifecycle failures, or
any console, page, or request error.

## Compatibility

A consumer records the exact version it validated. `feature.json.version` is mandatory SemVer:

- PATCH: compatible fixes, tests, or documentation;
- MINOR: backward-compatible additions to the public contract;
- MAJOR: breaking public API, metadata, or observable behavior changes.

The native adapter is pinned to miniaudio 0.11.25. The web adapter uses
WebAudio. Vendored version, license, source, and integrity hashes are recorded
in `vendor/miniaudio/README.md`.

## Extension points

Add game-specific catalogs, assets, settings, and lifecycle wiring in the game,
not in this module. A backend may be replaced behind `src/audio_backend.h`
without changing the public header. If a game needs incompatible playback
semantics, copy the module into that game and own the fork; do not add a
speculative shared switch.

See `INSTALL.md` for wiring, validation, and removal.

## Version history

- `1.6.0`: optional native microphone (`AUDIO_CORE_MIC_ENABLED`,
  `features/audio/mic.h`): default or listed input device, mono int16 48 kHz
  lock-free ring, read/skip/queued, RMS and peak meter, dropped count, status
  codes for no device, refusal, loss and failure; an open generation; no automatic default-device
  routing, so only the game thread tears the device down;
  `examples/mic_check` for a real device by hand. Builds without the flag are unchanged.
- `1.5.0`: optional native push-PCM feeds (`AUDIO_CORE_FEED_ENABLED`,
  `features/audio/feed.h`): fixed slots created at init, start threshold and
  deadline, latency cap keeping the newest frames, gain and pan ramps,
  underrun count. Builds without the flag are unchanged.

- `1.4.0`: `audio_capture_begin_lockstep` and `audio_capture_render` capture a
  take on a game clock: the device stops and the main thread mixes the frames
  each step covers. Realtime capture and playback are unchanged.
- `1.3.0`: optional native development PCM capture after mix gains, with a
  bounded SPSC queue, pause silence, stable tail drain and overflow reporting.
  Disabled production/web builds retain their previous playback path.
- `1.2.2`: `audio_set_mix` and `audio_voice_set_gain` skip the backend when
  the clamped value repeats the one it already has, so a game may set them
  every frame; the web bridge writes its bus nodes directly again.
- `1.2.1`: the web bridge writes a bus `AudioParam.value` only when it
  differs from the value it last wrote to that node, so an unchanged mix no
  longer costs a write every call.
- `1.2.0`: `audio_clip_stream` plays long tracks without decoding them whole
  (native: decoded on the audio thread; web: chunks scheduled from a wasm
  MP3 decoder). Native pooled voices now honour `audio_voice_set_pitch`; they
  were created with miniaudio's pitch stage disabled, so the call did nothing.
  Each play starts at pitch 1. Destroying a clip stops its voices.
- `1.1.1`: a phone's first tap unlocks the sound.
- `1.1.0`: live gain and pitch per voice.
