# Shader writing rules

For writing, changing, importing or reviewing GLSL.

- Calculate position in a local `highp vec4`. Write `gl_Position` once, as a
  whole vector, at the top level of vertex `main`.
- Never read `gl_Position`, change its components, pass it to helpers, or put
  it in macros, branches, loops or shared `.glsl` files. This avoids a known
  PowerVR compiler failure.
- Preserve precision, transform order and depth adjustments when refactoring;
  compile, link and compare output after changing calculations.

```glsl
highp vec4 position = view_proj * world * vec4(a_position, 1.0);
position.z = max(position.z, -position.w);
gl_Position = position;
```

Source: PowerVR GE8320/GM9446, [Filament #5118](https://github.com/google/filament/issues/5118),
[fix #7051](https://github.com/google/filament/pull/7051). The same cause on
BXM-8-256 remains unconfirmed.

## Checker

```powershell
node ai_studio/shaders/check_shaders.mjs [--json] <file-or-directory> [...]
```

It checks only the `gl_Position` rule: a pass does not prove valid GLSL, driver
stability or a fixed device crash. For compilation, linking and vendor metrics
use [Shader analysis](README.md).

- Accepts `.vert`, `.vs`, `.vsh`, `.glsl` and directory trees. Include every
  directory supplying shared shader sources.
- Exit codes: `0` clean, `1` violations, `2` invalid/unavailable input. An
  empty input tree fails.
- Inactive preprocessor branches are checked; macros and includes are not
  expanded. Extract embedded C/JS shader strings before checking.
- Directory scans skip `.git`, `.ai_studio`, `node_modules`, `build`, `release`,
  `tmp` and symlinks. To check generated output, name its real file.

`node tools/game.mjs test` runs it over the game and prints the count as a
warning; findings do not fail the tests. Studio verification checks
`templates`, `features` and `ai_studio/feature_testing/consumer`.

Add a check only for a documented problem or a reproducible failure, with its
reason, safe alternative and source above and regression tests for both cases.
