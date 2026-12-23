# Asset Intake

Asset Intake moves candidate files into the reviewed Asset Storage layout.

## Role

Intake is the front door for new local, sourced, generated, or paid assets. It
does not render previews, build engine integration artifacts, or decide final release credits.
It records provenance, applies the license decision, and writes Pack Manifest
metadata that `../catalog/` can read.

## Flow

```text
stage  ->  review  ->  accept | reject  ->  refresh index/previews
```

- `stage.mjs`: copy a file/folder into `_incoming/<source>/<slug>/` with hashes.
- `accept.mjs`: move one staged file into `packs/<pack-id>/` or
  `restricted/packs/<pack-id>/`, append/update `assets.jsonl`, then move the
  staged candidate folder to `_accepted/<source>/<slug>/` as an audit trail.
- `reject.mjs`: move a staged candidate into `_rejected/` or delete it.
- `accept_pack.mjs`: accept a whole extracted pack in one pass, for bought
  packs of hundreds of models. One record per model in the first available
  format of `--prefer` (GLB before FBX by default), one per texture, the
  folder layout kept under `files/`; `--move` avoids a second copy on disk
  and `--dry-run` reports the counts first.

`_incoming/` means "not decided yet". Asset Index may show those files as
`unregistered` so the user can see forgotten local additions. `_accepted/` and
`_rejected/` are lifecycle/audit folders, not asset sources, and are not shown
as unregistered assets.

For storage roots with retained intake audit folders, Asset Index also
suppresses `_incoming` files whose `intake.json` hash already matches a Pack
Manifest record. This keeps accepted candidates from appearing twice without
deleting external files.

## Source Layout

```text
<asset-source>/
  _incoming/
  _accepted/
  _rejected/
  packs/
    <pack-id>/
      pack.json
      assets.jsonl
      files/
      licenses/
  restricted/
    packs/
      <pack-id>/
        pack.json
        assets.jsonl
        files/
        licenses/
```

Publishable assets go under `packs/`. Paid, private, unknown-license, custom
non-publishable, and non-redistributable binaries go under `restricted/packs/`.
Restricted metadata remains visible to the index, but binaries stay under a
gitignored root for public game/template sources.

## Commands

```powershell
node ai_studio/assets/intake/stage.mjs --input <file-or-folder> --source <site-or-owner> --slug <candidate>
node ai_studio/assets/intake/accept.mjs --source <site-or-owner> --slug <candidate> --file <relative-file> --pack <pack-id> --asset-id <id> --kind <kind> --license <license>
node ai_studio/assets/intake/reject.mjs --source <site-or-owner> --slug <candidate>
```

`--source-root <asset-source>` picks another source; the default is the shared
library. Each command lists its options with `--help`. Pass the title, tags, source
page, author, license link and rights you know: `../licenses/README.md` says which
of them a release needs.

A paid or account-gated file is staged from the local copy. Record its product page,
never a private download link:

```powershell
node ai_studio/assets/intake/stage.mjs --manual --input "<local-file>" --source <source> --slug <slug> --license "<license>" --source-page-url <page-url> --publish false
```

Accept it with `--publish false`, then pull it into the game as usual.
