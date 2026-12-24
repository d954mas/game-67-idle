# Neotolis Cinematic

## Purpose
Native frame-indexed shots. The host owns the world. Studio owns scheduling, readback and sample markers.

## Public surface
Use nc_run with a shot and a draw callback. Source and cut intervals are half-open. Preview draws only the cut, export includes handles. Draws evaluate absolute source frames. Stateful hosts must reconstruct their input state before drawing. v1 accepts integer fps with an integral sample count per frame. A marker is metadata, not audio. Raw output is top-down RGBA8. No scene or save discovery.

## Validation
Run `node features/neotolis-cinematic/build.mjs` from Studio without any game. The calibration host compares all 48 frames across two independent exports and the 36 preview frames, including the position of a flash and marker. Compare the RGBA8 targets exactly and allow one RGB code value for display conversion. Requires FFmpeg on PATH and an interactive Windows graphics session.

## Extension points
Provide a host draw function for another shot. Keep scene dependencies, shader assets and app lifecycle in the host. The calibration host only depends on the engine and this feature.
