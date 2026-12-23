# Asset Index

Search over the shared library, a template or a game. Each source gets one generated
SQLite database in `tmp/ai_studio/assets/index/`; the source files and their Pack Manifest
stay the truth, so a database can always be deleted.

```powershell
node ai_studio/assets/catalog/search.mjs <words> --kind <model|texture|material|audio|ui>
node ai_studio/assets/catalog/search.mjs --source-path templates/template/assets --source-type local --query "<need>" --json
```

When no asset has every word, the search returns partial matches and `match: "any"`.
`--help` lists the filters.

## Refresh

Nothing is watched. `--refresh`, or `Refresh` in the Asset Viewer, compares paths, sizes and
modification times with the last snapshot (`snapshots/`) and rebuilds the index only when
they differ. Pictures inside the packs count too; the thumbnail cache does not
(`../previews/README.md`).

A rebuild is one transaction: searches answer from the old index until it commits.
`AI_STUDIO_ASSET_INDEX_PROFILE=1` prints where a rebuild spends its time.

## Unregistered files

A file that no `assets.jsonl` row covers still appears, as `origin: unregistered`,
`license: unknown`, tag `unregistered`. This keeps forgotten files visible; it does not make
them usable.

## In code

`index.mjs` and `query.mjs` are the boundary: the viewer and tools call
`queryIndexedAssets`, `listIndexedPacks`, `resolveIndexedModel` and `refreshAssetIndex`,
and never scan a source themselves.
