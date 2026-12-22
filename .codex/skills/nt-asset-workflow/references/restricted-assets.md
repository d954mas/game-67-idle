# Licenses And Restricted Assets

Load this before accepting any license, and before moving paid, account-gated,
unknown-license or non-redistributable files.

## Decide first

Accept an asset only when its license settles commercial use, modification,
redistribution, attribution and publishing in a public repository. Being able to
download it is not permission to ship it.

- **Publishable** (CC0, OFL and compatible): binaries may be committed when the
  manifest/license record proves redistribution is allowed.
- **Restricted** (paid, commercial, custom, unknown): binaries stay out of git.
  Only metadata, license notes and reconstruction instructions are committed.

Known open licenses are decided by `ai_studio/assets/licenses/registry.mjs`.
Custom licenses are restricted by default. Mark `publish: true` only with
explicit `redistribution_allowed: true`, `commercial_use: true`,
`modification_allowed: true`, and license evidence.

The one exception is an explicit lead grant recorded in a private game's
`assets/PURCHASED_EXPORTS.md`: only that game's shipped, game-ready purchased
exports may be tracked there. Source archives and unused pack content stay out
of every repository. The grant does not make the source pack publicly
redistributable or allow promotion through a public-license-only tool.

```powershell
node ai_studio/assets/licenses/restricted_assets_guard.mjs
```

If the guard fails, resolve the license or ownership finding. Do not relabel a
restricted export as public or bypass the guard. Report a missing supported path
when the private-game grant cannot be represented.

## Credit

- UI icons: no CC-BY (game-icons.net and similar) and no agent-drawn SVG unless
  the lead explicitly allows it for that game or icon set; record the permission
  in the asset provenance. By default use ui-kit glyphs, CC0/MIT/ISC sets, or
  raster generation through `nt-asset-image-generation`.
- Other CC-BY assets may be used during development without final credit, but
  release validation must fail until the metadata records `credit_text` or
  author/credit plus the source page.
- OFL and similar notice-bearing licenses need the license URL/file and
  author/vendor before release, for the third-party notices.

## Paid files

Record the product page and the local file hash; do not store private download
links.

```powershell
node ai_studio/assets/intake/stage.mjs --manual --input "<local-file>" --source <source> --slug <slug> --license "<license>" --source-page-url <page-url> --publish false --source-root <asset-source>
```

Accept with `--publish false` or the preserved intake flag, then pull into the
game as usual. The binary lands under gitignored `assets/restricted/...`, its
metadata is committed, and build code uses the local path only when the file
exists. A restricted binary may therefore be absent from a fresh checkout.
