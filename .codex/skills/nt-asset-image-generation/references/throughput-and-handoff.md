# Generated Sheets

`scripts/slice_pack.py` cuts a generated sheet into assets named by their axes.
It refuses a sheet whose region count differs from the planned cells, because a
merged or empty cell would silently shift every later name.

```powershell
node ai_studio/dev_environment/python_run.mjs .codex/skills/nt-asset-image-generation/scripts/slice_pack.py --jobs <jobs.json>
```

The jobs file and its cells come from `scripts/expand_jobs.py`; the format is in
`build_spec_pack_expander_2026-07-07.md`.
