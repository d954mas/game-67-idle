# License System

The license system protects the public git repository from private, paid,
unknown-license, or non-redistributable asset binaries, and keeps enough
metadata to generate credits/notices later.

## Decision Rule

Accept an asset only when its license settles commercial use, modification,
redistribution, attribution and publishing in a public repository. Being able to
download a file is not permission to ship it.

- **Publishable** (CC0, OFL and the other open licenses in `registry.mjs`): the
  binary may be committed when its metadata proves redistribution is allowed.
- **Restricted** (paid, private, unknown and, by default, custom): the binary stays
  under a gitignored `assets/restricted/`. Only metadata, license notes and
  reconstruction notes are committed. Build code uses the local path only when the
  file exists, because a fresh checkout does not have it.

Private game repositories have a separate [storage rule](../external_game_workfiles.md#git-boundary).
Record the lead's grant for shipping exports in `assets/PURCHASED_EXPORTS.md`.
Check the license for each required source before storing it in the game's
private LFS. The export grant alone does not cover the source pack. Neither
private storage nor that grant authorizes public promotion.

A custom license becomes publishable only with `publish: true`,
`redistribution_allowed: true`, `commercial_use: true`, `modification_allowed: true`
and license evidence (`license_url` or `license_file`). A paid, private or
non-redistributable license stays restricted even when a caller asks to publish.
`license_url` is an absolute HTTP(S) URL. Evidence inside the repository goes into
`license_file`; the integrity core confines that path to the repository and requires
a tracked file or an `evidence_files` entry in the tracked binary inventory.

Missing credit or notice data does not block development, but it blocks a release:

- CC-BY needs `credit_text` or an author, plus `source_page`;
- OFL and code-style licenses need the author or vendor plus the license URL or file,
  for the third-party notices;
- CC0 needs no credit, but keeps its provenance.

Every manifested asset keeps:

- `license`, `license_url` or `license_file`, and `license_kind`;
- `publish`, `redistribution_allowed`, `commercial_use` and `modification_allowed`;
- `attribution_required`, `notice_required`, and `credit_text` when needed;
- `origin`, `source_page`, `author_vendor`, integrity and source id.

## Scope

The guard checks every git-tracked file whose extension is in `BINARY_EXTENSIONS`
(`../manifests/integrity.mjs`), including
game/template product assets, AI Studio fonts, generated outputs, and test
fixtures. It also classifies gitlink boundaries without descending into them.
It does not scan private libraries for compliance; it prevents restricted or
unaccounted binaries from entering this public repo.

## Files

- `registry.mjs`: canonical license decision and validation registry.
- `restricted.mjs`: shared helper surface for publishability, restricted-root
  routing, attribution/notice checks, and binary asset classification.
- `restricted_assets_guard.mjs`: the command over the Pack Manifest integrity core.

## Commands

```powershell
node ai_studio/assets/licenses/restricted_assets_guard.mjs
node ai_studio/assets/licenses/restricted_assets_guard.mjs --scope templates/template/assets
node ai_studio/assets/licenses/restricted_assets_guard.mjs --json
node --test ai_studio/assets/licenses/restricted_assets_guard.test.mjs
```

The guard is release-strict by default. It fails closed on git setup errors
(exit 2), missing or unexpected inventory entries, malformed or conflicting
metadata, unsafe/case-colliding paths, unverified hashes, unknown provenance or
origin, and non-publishable licenses. Text output is capped; use `--scope` for a
small owner-specific report or `--json` for stable machine output. Scope is a
validated repository-relative inventory/source path; escaping or unmatched
scopes are setup errors with exit 2. Unknown or malformed CLI arguments also
fail with exit 2 instead of being ignored.

When it fails, resolve the license or ownership finding. Do not relabel a restricted
file as public.
