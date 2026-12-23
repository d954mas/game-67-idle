# Source Snapshots

Records the files of each asset source, so a refresh can tell what was added,
changed or deleted since the last index. Snapshots are generated:

```text
tmp/ai_studio/assets/snapshots/<source-id>.json
```

Tracked: asset files under the source root, `pack.json`, `assets.jsonl` and license
files. Preview folders are not tracked; they belong to `../../previews/`.

`refreshAssetIndex()` in `../index.mjs` builds the current snapshot, compares its
signature with the indexed one and skips the rebuild when they match. Any
difference rebuilds the whole index and stores the new snapshot.
