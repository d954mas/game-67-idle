# Features

Reusable feature modules live here as `features/<feature-id>/`; this README
also indexes template-owned feature implementations that deliberately have no
second library copy.

A feature is a game capability, not just one source file. It can include code,
assets, state schema, migrations, UI, DevAPI hooks, tests, examples, and notes.
Its owner determines installation: reusable core modules compile in place;
optional UI references copy from the integration consumer and are then game-owned;
game-specific composition stays in the game.

There is no plugin manager, install command, dependency solver, or automatic
enable/disable system here yet. Keep feature packs small enough that a human or
agent can inspect and copy them safely.

## Install And Flags

Follow the feature's `INSTALL.md`: an in-place module is compiled from this
folder, while a feature-pointer is copied from its template owner. Generated
files should be reproducible from the owning source, either in the build
directory or as explicitly checked-in generated outputs when a project chooses
that policy.

Every feature must include an install manual. Use `INSTALL.md` for the concrete
copy/build/enable/verify/uninstall steps. Keep high-level purpose and ownership
in `README.md`; keep exact integration commands in `INSTALL.md`.

Feature runtime flags use `FEATURE_<FEATURE_ID_UPPER_SNAKE>`, for example
`FEATURE_GAME_STATE`. Dev-only integrations stay behind their own global guard,
for example generated state DevAPI code compiles only under
`FEATURE_GAME_STATE && GAME_DEVAPI_ENABLED`.

## Suggested Shape

```text
features/<feature-id>/
  README.md        what it does, how to copy it, dependencies, origin
  INSTALL.md       exact install, enable/disable, verify, uninstall steps
  feature.json     optional metadata when the feature needs it
  src/             code to copy into the game or template
  assets/          source assets or packed asset inputs
  state/           schemas, migrations, or seed state
  tests/           focused validation or smoke tests
  example/         tiny runnable example when useful
```

Only add the folders a feature actually needs.

## Categories: module vs feature-pointer vs game code

Three categories of code live in or are pointed at from this folder:

- **In-place module** (`features/<id>-core/`, `features/game-state/`) — one
  copy of the source lives here; every consuming template/game compiles it
  IN-PLACE against its own generated headers and content. Consumers first
  resolve `GAME_REPO_ROOT`, then use `${GAME_REPO_ROOT}/features/<id>-core`;
  this works for templates, public games, and `games/private/<id>`. Shared; edits are
  under test discipline (every consumer's tests must stay green).
- **Feature-pointer** (`ai_studio/feature_testing/consumer/src/features/<id>/`, single copy,
  copy-then-own) — the integration consumer is the source of truth. A game takes
  a reference explicitly; the blank starter does not copy it.
- **Game code** (in the template or a specific `games/<id>`) — content/
  config, seed data, closed verb/reason lists, save-history migrations,
  composition. Never promoted to a shared copy; it encodes one game's
  specifics.

**Decisive rule (primary test = byte-invariance of the `.c`, not consumer
count):** would this piece of `.c` be byte-IDENTICAL in a second game, with
that game customizing it ONLY through data/config? YES -> **in-place
module**. How many consumers exist RIGHT NOW is not the deciding factor —
`game-state`, `items-core`, and `progression-core` each have exactly ONE
consumer today (the template) and are still modules, because their `.c` is
proven invariant. "One consumer" alone is never grounds for keeping
something a feature-pointer.

**Feature-pointer** applies when the `.c` is NOT yet proven invariant, OR
there is high "repaint" pressure — UI/taste code every game is expected to
edit directly, not just configure (`settings`, `resource_panel`).

**Game code** applies when the piece encodes THIS game specifically — its
seed, its verb vocabulary, its save history, its composition.

### Backdoor: forking a module

A game with genuinely different semantics (e.g. a different ownership model
than `items-core` assumes) is not expected to get a speculative switch added
to the shared module for it. Instead it copies the module's `src/`+`include/`
out into its own tree (copy-then-own, same escape hatch `settings`/
`resource_panel` already use) and owns that fork going forward. No code in
the shared module exists to support this — it stays a documented
possibility, not a feature.

## feature.json fields

`feature.json` (schema `ai_studio.feature.v1`) описывает переиспользуемую фичу.
Идентичность фичи = строковый `id` (= имя папки); НИКАКИХ числовых id-диапазонов
(нет поля `state_id_range` — идентичность стейта = имя JSON-ключа фрагмента).

Поля:

- `schema` — всегда `ai_studio.feature.v1`.
- `id` — строковый id (= имя папки, `[a-z_][a-z0-9_]*`), C-префикс символов.
- `title`, `summary`, `kind` — человекочитаемая метаинформация.
- `status` — `reusable` | `opt-in` | `specified`. Статус описывает готовность
  библиотеки, а не обязательность установки. `game-dependencies.json` перечисляет
  только модули, которые действительно использует данный шаблон; он может выбрать
  готовый `reusable` или `opt-in` модуль. `specified` — пока только спека,
  ее нельзя объявить runtime-зависимостью. Новая готовая фича не добавляется
  автоматически в пустой стартовый шаблон.
- `layer` — `L0` | `L1` | `L2` (слой; include-и строго вниз).
- `provides` — список публичных API-имён/возможностей, которые фича даёт
  фичам выше (напр. геттеры/операции её публичного хедера).
- `registers` — список точек шелла, куда фича добавляет ОДНУ строку
  (фазы `game_features.c`, сейв-фрагмент, DevAPI-команды), чтобы установка
  сводилась к append.
- `assets_tag` — значение тега `feature=<id>` в `assets.jsonl` игры (как
  ассеты фичи помечаются в общем `assets/`-дереве).
- `art_needs` — список деклараций арта `{slot, kind, hint}`: `slot` — роль
  (icon/panel/…), `kind` — тип (sprite/atlas-region/…), `hint` — подсказка
  подбора/генерации. Фича берёт арт ТОЛЬКО как хендлы в конфиге, с graceful-
  фолбэком; `build_packs.c` остаётся кодом игры (фича в паки не пишет).
- `dependencies`, `flags`, `commands`, `manuals`, `outputs`, `test_consumer`
  — как прежде (движок/тулинг/инсталл/генвыходы/проверочная привязка к consumer).

## Current Packs

- `game-recording/` (`L0`, opt-in): Windows native development recording of
  presented frames and the actual audio-core mix. Shared `game.record.*`
  lifecycle, bounded clock drift and failure reporting. See
  `game-recording/README.md` and `game-recording/INSTALL.md`.

- `limb-ik/` (`L1`, opt-in): header-only planar two-link solver. The consumer
  owns rigs, animation and rendering. See `limb-ik/README.md` and
  `limb-ik/INSTALL.md`.

- `online-room/` (`L1`, opt-in): the C half of the room-metaserver contract:
  tickets, the profile store and status calls, the client's entry ladder and
  account calls. See `online-room/README.md` and `online-room/INSTALL.md`.
- `metaserver/` (`L1`, opt-in): Go library for a room-based game's online back
  end (identity, room registry, entry tickets, profiles, operator console). A
  game's `metaserver/` module calls `metaserver.Main` with its routes and
  `admin.Main` with its brand; `metaserver/backup/` is its database's backup
  image. See `metaserver/README.md` and
  `metaserver/INSTALL.md`.

- `box3d/` (`L1`, opt-in): pinned MIT 3D rigid-body physics, shared in-place
  through `box3d_enable(target)` for native and WASM. Games own their worlds,
  shapes, timing and collision rules. See `box3d/README.md` and `box3d/INSTALL.md`.

- `navigation/` (`L1`, opt-in): pinned Zlib 3D tiled NavMesh runtime (Detour
  query core + `DetourPathCorridor` splice, `-fno-exceptions -fno-rtti`) and
  host-only Recast baker behind a pure C11 API (`navigation/nav.h`,
  `navigation/nav_bake.h`). Worlds are immutable; games own gate masks, party AI,
  formations and line-of-sight. See `navigation/README.md` and `navigation/INSTALL.md`.

- `game-state/`: schema-first generated GameState, save/load contract,
  migrations, and DevAPI state adapters. It is consumed in place by
  templates/games.
- `items-core/` (`L1`): typed compact item catalog + ownership
  model (`items_add`/`items_remove`/`items_move`/`items_count`/
  `items_can_afford`/purse/unique instances) + isolated Lua evaluation,
  normalized Snapshot, compact runtime package, and focused semantic CLI. In-place module, same
  shape as `game-state/` (`${GAME_REPO_ROOT}/features/items-core`). The
  consuming template/game owns its
  Lua manifest/modules (`items.lua.json` + `design/items/*.lua`), release
  history (`content/items.lock.json`), its state schema
  (`state/items.schema.json`), and a small game-owned "items corner"
  (`ai_studio/feature_testing/consumer/src/features/items/`: `reason_tags.h` + the
  `items_bootstrap.c`'s `items_on_new_game` seed — see that folder's own
  `README.md`). Reference: `items-core/README.md` + `items-core/INSTALL.md`.
- `progression-core/` (`L2`, depends on `items-core`): level/xp tracks
  (manual/auto/threshold modes), T5 tick caps, lazy allocation, plus curve
  codegen (`generate_progression_tracks.py`). In-place module, consumed the
  same way via `${GAME_REPO_ROOT}/features/progression-core`. Unlike items, progression
  has no game-owned C corner. The consuming template/game owns its track
  declarations (`studio.tracks` in its items Lua), its state schema
  (`state/progression.schema.json`), and its own composition (e.g. the
  template's `src/ui/demo_hud.c` idle-income binding). Reference:
  `progression-core/README.md` + `progression-core/INSTALL.md`.
- `game-events/` (`L0`): reusable in-place event/analytics spine. Owns
  `game_events`, event descriptor/rendering contracts, DevAPI tail
  (`game.events.tail`), and the local `game_analytics` NDJSON writer. Higher
  features emit through this pack; analytics subscribes to it. Reference:
  `game-events/README.md` + `game-events/INSTALL.md`.
- `audio-core/` (`L1`, `1.6.0`): versioned fixed-pool playback contract with
  generation-safe clip/voice handles, streamed long tracks, native miniaudio
  and browser WebAudio backends. Games own cue/music catalogs, source assets, codec-neutral BLOB IDs,
  settings and lifecycle composition. Its contract version records the public
  API; compatibility still requires the owning validation commands. Reference:
  `audio-core/README.md` + `audio-core/INSTALL.md`.
- `startup-pack/` (`L1`) loads the required web pack with ten attempts and restores background retries after the first playable frame. See [installation](startup-pack/INSTALL.md).
- `scenes-core/` (`L1`, `0.3.0`): reusable singleton scene history,
  scene-owned lifecycle/preload, modal/input/UI policy, strict
  `game.scene.*` automation, and an agent scaffold. The default template owns
  its root/settings catalog. Reference: `scenes-core/README.md`, `scenes-core/INSTALL.md`, and
  `scenes-core/IMPLEMENTATION-PLAN.md`.
- `ui-kit/` (`L1`, `2.0.0`): the studio interface system. Owns opt-in
  viewport-relative sizing and the compatible legacy CSS canvas rule,
  the authored unit for type and touch targets, the token
  sheet and the slice9 art generator that reads it, the theme, and the widget
  layer every screen composes. Tokens are the seam: `ui_tokens_studio_default()`
  is the look a new prototype wears, and a game with its own face passes its own
  `ui_tokens_t` and regenerates its art from the matching sheet. The consumer
  keeps what only it can know: its pack builder, its generated asset ids, and
  the one file that binds them (`src/ui/theme.c`). Reference:
  `ui-kit/README.md` + `ui-kit/INSTALL.md`.
- `test-goldens/` (`L0`, `1.0.0`): record-or-compare value banks for tests. A
  watched number -- a layout digest, a balance total, a budget size -- lives in
  a text bank beside the test and is re-recorded with one command, so an
  intended design change costs a diff instead of hand-edited test source.
  Reference: `test-goldens/README.md` + `test-goldens/INSTALL.md`.
- `shadow-cascades/` (`L0`, `0.1.0`): pure math of a directional sun's cascaded
  shadow maps (texel-snapped cascade fitting), frustum planes and the caster
  volume of a camera slice. The game owns the depth atlas, the passes and the
  knobs (cascade count, splits, resolution, PCF margin). Reference:
  `shadow-cascades/README.md` + `shadow-cascades/INSTALL.md`.
- [Character controls](character-controls/README.md) maps keyboard and touch
  input to camera-relative motion and scales look deltas by sensitivity.
  Bindings, camera limits and action execution belong to the game.
- [Garment cloth](garment-cloth/README.md) (`L0`, `9.1.0`) simulates an
  authored triangle proxy with XPBD stretch and signed bending, skeletal
  motion limits and capsule contacts. [Install and cook a mesh](garment-cloth/INSTALL.md).
- [Net bits](net-bits/README.md) (`L0`, `0.1.0`, opt-in): a bit-level codec
  for game state from untrusted peers: whole numbers in a range, reals on a
  grid within half a step, smallest-three rotations with a stated error bound,
  and record tables whose hash names the wire format for a session handshake.
  [Install](net-bits/INSTALL.md).
- [Net link](net-link/README.md) (`L0`, `0.6.0`, opt-in): a message transport
  contract shaped like `ISteamNetworkingSockets` (peers, lanes, reliable and
  unreliable sends, close reasons, stats), a seeded in-process network
  simulator with per-direction delay, jitter, loss, duplicates, reorder, rate
  and cuts, a capture file for any transport, and a contract suite a new
  transport runs unchanged. [Install](net-link/INSTALL.md).
- [Steam platform](steam-platform/README.md) (`L0`, `0.11.0`, opt-in): the
  process's connection to Steam behind a pure C header: start with an optional
  restart through Steam, a per-frame pump with manual callback dispatch, an
  overlay event and the overlay call, the signed-in SteamID, and native
  extension callbacks and asynchronous results. Its second
  target, `steam_net_link`, is a `net-link` transport on Steam's networking
  sockets in IP mode or P2P by authenticated SteamID, built where `net-link` is
  added first. Builds without the Steamworks SDK (`STEAMWORKS_SDK_DIR`, never
  in git) and runs without a Steam client, both as silent solo.
  [Install](steam-platform/INSTALL.md).
- [Coop net](coop-net/README.md) (`L1`, `0.17.0`, opt-in, depends on
  `net-link` and `net-bits`): a co-op session on any link: seats and a
  handshake that refuses another protocol, build or world with a reason, seats
  kept for a returning player at the game's choice,
  numbered state packets with a 32-bit acknowledgement mask and packet fates,
  reliable records stamped with the tick, baselines on a low-priority lane
  with the host's records kept on their side of its cut,
  RTT and per-peer tick estimates. The game owns the loop; peer bytes are
  untrusted. [Install](coop-net/INSTALL.md).
- [Steam coop lobby](steam-coop-lobby/README.md) (`L2`, `0.1.0`, opt-in,
  depends on `steam-platform` and `coop-net`): coop-net's lobby flow on a Steam
  lobby. The binding makes the lobby calls and hands the game `HOSTING`,
  `DIAL`, `IN_ROOM`, `ENDED` and join requests; the game opens the link and the
  session. A lobby event never ends a seated run; lobby data names no address,
  and two windows on one PC meet over 127.0.0.1 only behind `--dial-local`.
  [Install](steam-coop-lobby/INSTALL.md).
- [Body sync](body-sync/README.md) (`L2`, `0.27.2`, opt-in, depends on `box3d`,
  `net-bits` and `coop-net`): the seam through which one endpoint's Box3D bodies become
  bytes and back (ids with generations, optimistic claims answered by the
  host, holders, settled holds, cue ids that play each one-shot event once per
  endpoint): a budgeted bit-packed sender on `net-bits`
  with priorities and acknowledged rest poses, a playback receiver on per-owner
  clocks with a render offset, and a naive stub baseline; and the network-physics
  stand: up to four worlds in one process over `net_link_sim`, scenes as data,
  text scenarios of actions and network conditions, metrics as JSON and
  end-of-run invariants. [Install](body-sync/INSTALL.md).
- [Voice chat](voice-chat/README.md) (`L2`, `0.2.1`, opt-in, native only, depends
  on `audio-core` feeds and microphone; on a coop session, `coop-net` extra lanes and `net-link`
  `NO_DELAY`): in-game voice for up to eight players in a host-relayed star over a
  transport the game supplies. Session core with gate, push-to-talk tail, mute,
  block and polled status; 4-byte wire; a platform backend seam with a contract
  suite; a local PCM backend; a falloff helper. [Install](voice-chat/INSTALL.md).
- `shader-programs/` (`L0`, `0.1.0`): one linked program per vertex/fragment
  shader-resource pair, shared by the materials made through it, linked when
  both stages are ready and relinked after a context loss. Reference:
  `shader-programs/README.md` + `shader-programs/INSTALL.md`.

## Optional reference examples

`settings` and `resource_panel` do NOT have a library copy under `features/`.
Their single source of truth is the live implementation in the independent
feature-test consumer at `ai_studio/feature_testing/consumer/src/features/<id>/`,
which ships with tests and a real consumer. Entries are pointers, not copies:

- **settings** (`L2`) — settings screen + persisted settings fragment.
  Reference: `ai_studio/feature_testing/consumer/src/features/settings/` (`settings.c/.h`,
  `settings_screen.c`) + `ai_studio/feature_testing/consumer/state/settings.schema.json`.
- **resource_panel** (`L2`, UI widget) — generic counter/bar HUD driven by
  game-supplied entries/getters; zero items/progression coupling. Reference:
  `ai_studio/feature_testing/consumer/src/features/resource_panel/` (`resource_panel.c/.h`,
  `README.md`, `feature.json`).

The game-owned portions of items and progression remain in the feature-test
consumer; a new game starts without them:

- **items** — game corner `ai_studio/feature_testing/consumer/src/features/items/`
  (`reason_tags.h` + `items_bootstrap.c`'s `items_on_new_game` seed, plus its
  own `README.md`) + catalog `ai_studio/feature_testing/consumer/items.lua.json` and
  `design/items/*.lua`, `content/items.lock.json` + state
  `ai_studio/feature_testing/consumer/state/items.schema.json` + the template's own
  package-backed integration tests `ai_studio/feature_testing/consumer/tests/test_items_fragment.c`
  and `test_template_composition.c` (+ focused Items fixtures).
- **progression** — no game-side C corner at all (see
  `progression-core/README.md` "No game-owned C hooks") — just the track
  declarations in `ai_studio/feature_testing/consumer/design/items/tracks.lua` + state
  `ai_studio/feature_testing/consumer/state/progression.schema.json` + the demo composition
  `ai_studio/feature_testing/consumer/src/ui/demo_hud.c` + the template's own content-coupled
  integration tests `ai_studio/feature_testing/consumer/tests/test_progression.c`,
  `test_progression_catalog.c`, `test_progression_curve.c`.
- `platform-sdk/` (`L1`): in-place platform SDK facade for commercial web
  builds. Targets are `local`, `itch`, `poki`, `yandex`, `playgama`, and
  `crazygames`; SDK adapters are `mock`, `poki`, `yandex`, `playgama`, and
  `crazygames`. The canonical descriptors live in `platform-sdk/publish-targets/targets.json`. `local` and `itch`
  both use `mock` because `mock` is an SDK adapter, not a target, and itch has
  no mandatory runtime game SDK. Web builds stage only the selected adapter as
  `platform-sdk-adapter.js`; release packaging embeds the selected SDK modules
  into `game.js`. The pack also owns target manifest inspection and local NDJSON
  scorecards.

### Ownership model

- Single source of truth for `settings`/`resource_panel` =
  `ai_studio/feature_testing/consumer` (live reference implementation with
  tests and a real consumer). There is
  deliberately no library copy of these two features, so there is no duplicate
  implementation to keep in sync.
- A brand-new game gets the blank foundation only. To exercise these examples,
  run `node ai_studio/feature_testing/run.mjs`.
- Moving `settings`/`resource_panel` into an existing game, or into a second
  template, is copy-then-own straight from the consumer reference above — that
  copy then belongs to its new project (see Rules).
- Promote a feature-pointer into `features/<id>/` or `features/<id>-core/`
  only once its `.c` is proven byte-identical across a real second
  consumer/divergence test.

## Rules

- A feature must be self-contained enough to copy without guessing hidden files.
- `README.md` is required for each feature folder.
- `INSTALL.md` is required for each feature folder, even when the install is
  only "already installed by this template".
- List dependencies explicitly: engine APIs, template systems, other features,
  assets, state keys, build changes, and runtime hooks.
- Do not reach into a specific game's globals. Use the game/template's public
  world, state, and system boundaries.
- After copying a feature into `games/<game-id>/` or `templates/<template-id>/`,
  that project owns its copy and may edit it freely.
- Promote useful local improvements back here only after they are generalized.

## Later

A future architecture pass can add installer scripts, dependency checks, preview
examples, or richer enable/disable tooling. Until then, install manuals are the
contract that keeps feature packs copyable.
