---
name: nt-web-portal-publish
description: "Release a web build on a browser-game portal (Yandex Games, Poki, Playgama, CrazyGames, GamePush, Pikabu, Wavedash, itch) or add a new one: build, SDK proof, store page, draft upload, moderation fixes. Not for Steam or mobile stores."
---

# NT Web Portal Publish

The order is the same for every portal; what differs is in the portal's own files. Read
only those of the portal you work on:

| What | Where |
| --- | --- |
| Requirements with sources, SDK, console, submission | `features/platform-sdk/references/portals/<portal>.md` |
| Files and markers of the archive | `features/platform-sdk/publish-targets/<portal>.json` |
| Sizes, counts and text limits of the store page | `ai_studio/store_kit/<portal>_spec.json` |
| This game's progress | `games/<id>/design/knowledge/<portal>_release_checklist.md` |

A portal without a store spec: read the numbers off its live form and never invent one.
itch has no requirements file. A new portal: `features/platform-sdk/README.md`,
"Extension points".

## Order

1. **Scope.** For a store edit or a moderation fix check the affected requirement and
   reuse the rest. A complete release accounts for every requirement in the game's
   checklist; write `UNPROVEN` where the evidence does not settle one.
2. **Build and check**, from the game root, with every test tier passed. A game with a
   release command of its own uses that one:

   ```powershell
   node tools/game.mjs package --target <portal>
   node tools/game.mjs portal-check --target <portal>
   ```

   For a complete release also run `verify --target <portal>`: it plays the packaged ZIP
   in a browser. In `portal-check` the `store` row fails until step 4 is done; run it
   again then. Only Yandex has a local `sdk` row: elsewhere prove the SDK in the portal's
   preview after the upload. Feature sources must be clean.
   When the layout or the portal is new, check the zones the portal draws over the game:
   `ai_studio/runtime_automation/responsive_viewports.py --game <id> --portal <portal>`.
3. **Playtest build**: `package --assert-text`; package the final release again without
   it. Only the lead starts Poki playtests.
4. **Store page.** Materials go to `games/<id>/release/store/<portal>/`:
   `ai_studio/store_kit/README.md`. Look at every picture; the checker does not judge.
5. **Ask the lead** before an upload, naming the portal, the game and the version. A
   request to upload is already a yes.
6. **Upload** the draft, then read back the saved fields and the automatic verdicts.
   Retry only after finding the cause.
7. **Leave to the lead**: submission, age ratings, categories, platform flags, video
   slots. Prepare the files and say where they go.

Report the paths, what was verified, the open checklist rows and what is left for the
lead. A partial check is not release readiness. When the live form disagrees with a spec, correct the spec.

## Upload

Poki and itch have command-line tools that are already signed in:

```powershell
poki versions upload --game <poki-game-id> --build-dir <unzipped-package> --dry-run
poki versions upload --game <poki-game-id> --build-dir <unzipped-package> --wait
butler push <itch.zip> <user>/<page>:<channel> --userversion <version>-<commit>
```

`<unzipped-package>` is the ZIP from `package`, unpacked; the staged `build/.../bin` is
not the release. Take the Poki game id from the game's checklist and confirm it with
`poki games get <id>`. The command creates a version without activating it. The first butler push to a
new page resets its embed options on itch: set them again.

For the other portals the requirements file says how a build is delivered. A console is
driven in the lead's Chrome: read [console-upload.md](references/console-upload.md) first.
