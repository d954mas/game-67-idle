---
name: nt-portal-publish
description: "Prepare portal builds, SDK evidence, store assets, uploads, and moderation fixes for Yandex Games, Poki, Playgama, CrazyGames, GamePush, Pikabu, Wavedash, or itch."
---

# NT Portal Publish

Work on the requested portal and deliverable. Use current official requirements
and the live console for changing limits, review timings, and submission rules.

## Choose Scope And Sources

For a store edit or moderation fix, inspect the affected requirement and reuse
still-valid build, capture, and checklist evidence. For a complete release,
establish build/SDK readiness before producing the store set. Load the relevant
owners rather than every portal's documentation:

| What | Where |
| --- | --- |
| Requirements and official sources | `features/platform-sdk/references/portals/<portal>.md` |
| Artifact files and markers | `features/platform-sdk/publish-targets/<portal>.json` |
| Store sizes, counts, text limits | `ai_studio/store_kit/<portal>_spec.json` |
| Game-specific evidence | `games/<id>/design/knowledge/<portal>_release_checklist.md` |

Keep private game facts in the game's checklist. Record evidence for changed
requirements; a complete release needs every requirement accounted for.
Use `UNPROVEN` when available evidence cannot settle a requirement.

## Build And Verification

Use the game's own commands and release lane. Run focused checks during fixes;
complete all required test tiers and release checks before final handoff.
From the game root, the standard package and portal checks are:

```powershell
node tools/game.mjs package --target <portal>
node tools/game.mjs portal-check --target <portal>
```

Packaging checks assets, the artifact contract, and packaged browser behavior;
feature sources must be clean. Resolve source ownership before committing,
keeping unrelated changes out. For playtest packages, use `--assert-text`;
repackage the final release without it. Only the lead starts Poki playtests.
See `ai_studio/game_tools/README.md` for these contracts.

Inspect each applicable `portal-check` result: artifact, store, and SDK proof.
An unavailable local SDK probe is an evidence gap, not a passing check. Cover
portal-only behavior in the official preview/console when authorized. Prove HUD
reserved zones with `responsive_viewports.py --game <id> --portal <target>`
from `ai_studio/runtime_automation/` when the layout or target changes.

## Store And Console

- Put store materials in `games/<id>/release/store/<portal>/`; follow
  `ai_studio/store_kit/README.md` for capture and validation.
- Capture screenshots/video from the running game through its own capture bot.
  Icons/covers use game art through the asset pipeline, not screenshots.
- Produce required shapes and language variants. Switch language as a player
  does and verify it in the running game before assigning a capture to a slot.
- When a build or store set is ready, ask the lead whether to upload it, naming the
  portal, the game and the version. Upload or edit the draft after a yes; a request
  to upload is already a yes. Then read back saved fields and automatic verdicts;
  retry only after identifying and correcting the cause.
- Leave submission, age ratings, categories, platform flags, and video slots to
  the lead. Prepare the files and identify their destinations.

## Upload

Poki and itch have command-line tools that are already signed in:

```powershell
poki versions upload --game <poki-game-id> --build-dir <unpacked-build> --dry-run
poki versions upload --game <poki-game-id> --build-dir <unpacked-build> --wait
butler push <itch.zip> <user>/<page>:<channel> --userversion <version>-<commit>
```

The Poki command creates a version without activating it. The first butler push to a
new page resets its embed options on itch: set them again.

Other portals go through their console in the lead's Chrome: read
[console-upload.md](references/console-upload.md) first.

## Playgama Preferences

For the lead's games on Playgama, enable distribution to all available partner
platforms and leave partner exclusions empty. Select Plain JS for Studio HTML5
builds, including builds with a WebAssembly runtime. Verify both settings after
saving a draft.

## Invariants And Handoff

- Take dimensions and limits from cited official docs or the live form; record
  verified drift in the owning spec. Do not invent undocumented values.
- Keep rewarded offer presentation compliant with
  `features/platform-sdk/references/contract.md`. Count `offered`, `requested`,
  `watched` only after confirmed reward, `ad-<reason>`, `granted`, `grant-failed`,
  and `declined`. Show payment; failure consumes no offer, cap, or schedule.
- Inspect captures; mechanical checks do not establish visual quality.
- Report delivered paths, verification, open checklist rows, and what remains
  for the lead. Do not claim release readiness from a partial check.
