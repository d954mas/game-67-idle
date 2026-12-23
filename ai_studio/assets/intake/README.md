# Asset Intake

Brings a found, bought, generated or own file into an asset source with its license and
provenance recorded. To put it into a game, pull it afterwards
(`../gallery/README.md#commands`).

```powershell
node ai_studio/assets/intake/stage.mjs --input <file-or-folder> --source <site-or-owner> --slug <candidate>
node ai_studio/assets/intake/accept.mjs --source <site-or-owner> --slug <candidate> --file <relative-file> --pack <pack-id> --asset-id <id> --kind <kind> --license <license>
node ai_studio/assets/intake/reject.mjs --source <site-or-owner> --slug <candidate>
```

- `stage` copies the candidate into `_incoming/` with hashes: not decided yet.
- `accept` moves one file into the pack, writes its `assets.jsonl` row and keeps the staged
  folder in `_accepted/` as the audit trail.
- `reject` moves the candidate into `_rejected/` or deletes it.
- `accept_pack.mjs` takes a whole extracted pack of many files in one pass: one record per
  model, in the first format of `--prefer` (GLB before FBX), and one per texture. `--move`
  avoids a second copy on disk; start with `--dry-run`.

`--source-root <asset-source>` picks another source; the default is the shared
library. Each command lists its options with `--help`. Pass the title, tags, source
page, author, license link and rights you know: `../licenses/README.md` says which
of them a release needs.

Publishable assets go under `packs/`. Paid, private, unknown-license and other
non-redistributable ones go under `restricted/packs/`: the index still shows them, and
their binaries stay in a gitignored folder. Pack layout: `../manifests/README.md`.

A paid or account-gated file is staged from the local copy. Record its product page,
never a private download link:

```powershell
node ai_studio/assets/intake/stage.mjs --manual --input "<local-file>" --source <source> --slug <slug> --license "<license>" --source-page-url <page-url> --publish false
```

Accept it with `--publish false`, then pull it into the game as usual.
