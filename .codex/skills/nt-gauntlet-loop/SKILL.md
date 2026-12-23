---
name: nt-gauntlet-loop
description: "Run repeated building and independent criticism when the user asks for a gauntlet, reference-quality comparison, or improvement until critics approve."
---

# NT Gauntlet Loop

A builder improves the result, a separate critic judges it against a reference,
and the loop runs until the critic passes it.

## Bar

The bar is a reference someone can inspect: a shipped game, supplied images or
video, or an accepted capture. If there is none, get one before building.

## Round

1. Build, then capture the result as the player sees it. In a game use one scenario
   for every round, so the camera and the state stay the same. Tests do not replace
   seeing player-facing output.
2. Give a separate read-only critic the reference, the previous round, the last
   approved look and the current result, side by side at the same viewport,
   camera, state and scale. Leave out the builder's rationale. Without the
   previous round, a fix that breaks its neighbours goes unnoticed.
3. The critic names the winner, the largest gap, the evidence for it, and the
   smallest change likely to close it.
4. Close that gap, recapture, and get a fresh verdict. If rounds stop improving
   the result, change the approach.

When the run tests a method, prompt or skill, only the critic sees the accepted
solution: a builder that sees it copies it, and the run proves nothing.

When separately built parts come together, a critic judges the whole as well.

## Stop

Stop when critics pass every part and the whole on current evidence, when the
budget ends, or when a blocker needs the user. Stop too when the critic has not
named the new version better five rounds in a row: show the user the best
version and the gap that stays open. "Better than before" is not a
pass, and a builder never approves its own work. Report the verdicts and name
any bar that was not met.

Never invoke ultracode as part of this skill.
