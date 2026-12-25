# Measuring game performance

Measure before you change anything: the slow part is rarely the one you expect.

1. **Make the slow moment repeatable**: a scenario or a save that opens the same scene,
   camera and window every time.
2. **Find what limits the frame.** `perf.stats` gives `cpu_ms` and `gpu_ms` of the whole
   frame. The larger one is the place to work; the other gives nothing back.
3. **Find the part.** On the GPU, the time of each pass (shadows, world, glow, UI) comes
   from the game's own command, if it has one; look in `endpoints`.
4. **Change one thing and compare** the old and the new build, release-optimized.

## Rules

- Lift the frame cap for the measurement only (`running_game(..., fps=0)`): under a cap the GPU
  lowers its clock and `gpu_ms` grows. Watch the temperature meanwhile.
- A whole-frame `gpu_ms` says nothing about one pass.
- Prove a new pass timer: skip only the draws inside it, and its time must fall to almost
  zero while the frame still does other work.
- Compare on one GPU; run A-B, then B-A, and give the spread. A repeated sample number is
  an old result, not a new one.
- `gfx.record`, `gfx.frames` and `gfx.read` list the real GL calls and upload sizes of a
  frame. Uploaded bytes are not memory bandwidth.

How to drive the game by hand: [`README.md`](README.md#a-session-of-your-own).

## Where the slowness shows

- **In Chrome only**, and the game's own CPU and GPU times do not explain it:
  [`browser_gpu_profiling.md`](browser_gpu_profiling.md).
- **On a phone**: `external/neotolis-engine/docs/perf-measurement.md`. A naive comparison
  there measures the phone's clock, not the game.
