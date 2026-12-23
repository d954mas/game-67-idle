# Asset Tools Library

Small Python helpers shared by asset tools.

This group is not a public workflow surface. Use it for reusable, low-level
helpers that support `tools/` commands, such as atomic writes. Domain decisions
belong in the caller module.

## Modules

- `atomic_io.py` — atomic text/JSON/file/image writes (tmp file + `replace`).
- `color.py` — the one shared colour primitive: `key_distance` (Chebyshev distance to
  the key) and `estimate_border_key` (the most common opaque border colour). Import it
  instead of writing another one.

## Tests

`.venv/Scripts/python.exe -m unittest ai_studio.assets.tools.lib.atomic_io_test
ai_studio.assets.tools.lib.color_test`
