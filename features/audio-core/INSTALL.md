# Audio Core Install

This is an in-place module. Resolve `GAME_REPO_ROOT` once, then reference
`${GAME_REPO_ROOT}/features/audio-core`; this is valid for templates, public
games, and `games/private/<id>`. Record the exact `feature.json.version` validated.

## CMake wiring

Define `AUDIO_CORE_DIR`, `AUDIO_CORE_INC`, `AUDIO_CORE_SRC`,
`AUDIO_CORE_VENDOR`, and `AUDIO_CORE_WEB`. Compile these common sources:

```cmake
${AUDIO_CORE_SRC}/audio.c
${AUDIO_CORE_SRC}/audio_resource.c
```

On native Windows/Linux also compile:

```cmake
${AUDIO_CORE_SRC}/audio_backend_miniaudio.c
${AUDIO_CORE_SRC}/audio_miniaudio_impl.c
```

Linux additionally needs threads, `${CMAKE_DL_LIBS}`, and `m`. On Emscripten
compile `audio_backend_web.c` and link
`--js-library ${AUDIO_CORE_WEB}/audio_web.library.js`. The web backend compiles
miniaudio's decoder into its own translation unit for streamed clips, so it
needs no other source.

Put `${AUDIO_CORE_INC}` before the game `src` include directory so a stale
local copy cannot shadow the shared public header.

For native development recording only, define `AUDIO_CORE_CAPTURE_ENABLED=1`
on the audio library and its consuming host. Include `features/audio/capture.h`.
Start the encoder first, then `audio_capture_begin`; drain with
`audio_capture_read` on the main thread before presenting a recorded frame.
At stop, call `audio_capture_end`, drain the tail, then close the encoder.
Check every lifecycle result and `audio_capture_failed`. Use a presentation
timestamp matching the drained PCM and validate drift. Do not compile this flag
into production or web builds.

For PCM the game produces itself (a remote voice), define
`AUDIO_CORE_FEED_ENABLED=1` on the audio library and its consuming host and
include `features/audio/feed.h`. Open a feed per source after `audio_init`
with its start and cap in 48 kHz frames, write mono int16 from the game thread
every frame, and close it when the source goes. Native only: a web build must
not define the flag. Link a thread library only if your own tests need one.

For microphone input define `AUDIO_CORE_MIC_ENABLED=1` on the audio library
and its consuming host and include `features/audio/mic.h`. After `audio_init`,
open the device when the player means to be heard and close it when not; read
mono int16 48 kHz frames on the game thread every frame and drain the tail
after close. Native only: a web build must not define the flag.

A take on a game clock (MANUAL time) uses `audio_capture_begin_lockstep`
instead: call `audio_capture_render` once per game step for exactly the frames
that step covers, then `audio_capture_end`. No tail drain is needed.

## Game-owned integration

1. Add audio files to the game's asset tree with license/provenance metadata.
   Encode MP3 with its Xing/LAME header (`ffmpeg -write_xing 1`): both backends
   read the encoder delay and padding from that header and trim them. A file
   encoded without one carries about 25 ms of encoder silence that nothing can
   remove: the cue fires late and a loop gaps. ffmpeg writes the header by
   seeking back, so encode to a file: an MP3 written to a pipe has none.
   Open music with `audio_clip_stream` and short cues with `audio_clip_load`.
2. Add short cues to `game.ntpack` and music to a separate `music.ntpack`,
   as `NT_ASSET_BLOB` under codec-neutral IDs. The game starts the engine
   blob pool (link `nt_blob`) and registers its adapters before it mounts a pack:
   `nt_blob_init(n)` and `nt_resource_register_type(NT_ASSET_BLOB,
   &(nt_resource_type_desc_t){.activate = nt_blob_activate, .deactivate =
   nt_blob_deactivate})`; `nt_blob_shutdown()` follows `nt_resource_shutdown()`.
   `audio_clip_stream` changes
   decoding, not network delivery: music inside the core pack still delays
   startup. The blank template automatically packs authored tracks under
   `assets/audio/music/`; its README documents generated IDs and opt-in delivery.
3. Add source files to the pack target's `DEPENDS` list.
4. Regenerate the game's asset hashes before compiling code that uses them.
5. Keep cue/music enums and the hash-to-cue mapping in game code.
6. Call init/update/shutdown from the game shell, forward persisted mix values,
   platform pause/resume, and a real browser input gesture.
7. Permit the music request only after the first complete playable frame was
   presented (`swap_buffers` completed). Do not request its BLOB at audio init
   or include it in startup readiness. Load it in the background when music is
   wanted; request the track BLOB and stream it once the music pack is ready.
   A slow or failed request must leave gameplay and core cues working. Keep
   engine HTTP retries with backoff; after a terminal error, provide an
   explicit retry, such as switching music off and on. Stop audio before
   unmounting the music pack, including a pending request during shutdown.

The feature-test consumer reference is `ai_studio/feature_testing/consumer/src/game_audio.c`.

## Validation

With the template build configured, run:

```powershell
cmake --build ai_studio/feature_testing/consumer/build/feature-verify --target test_audio_core `
  test_audio_resource test_audio_backend_native test_game_audio
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify `
  -R "test_audio_core|test_audio_resource|test_audio_backend_native|test_game_audio|test_audio_web_library" `
  --output-on-failure
node --test features/audio-core/tests/test_audio_web_library.mjs
```

For a compatibility claim, also build and test the consumer's real native and
Emscripten targets. These commands validate the current checkout; the metadata
contract does not certify unfinished T0393 work or untested platforms.

## Uninstall

Remove the module sources/include directory and web link option from CMake,
remove the game catalog lifecycle calls, and remove only the game audio blobs
that have no other consumer. No save migration is required because audio-core
owns no persisted state.
