# Features

Reusable game modules, one folder each as `features/<id>/`. A game builds the
modules it needs from this checkout and lists them in its `dependencies.json`.

A module's `README.md` holds its contract, `INSTALL.md` its wiring, `feature.json`
its version, layer and dependencies.

## Modules

Game foundation:

- [game-state](game-state/README.md): schema-generated state, saves, migrations, cloud save and
  DevAPI state commands.
- [game-events](game-events/README.md): per-frame event log, its rendering, and local analytics.
- [items-core](items-core/README.md): items declared in Lua, a typed C catalog, containers,
  payments and upgrades.
- [progression-core](progression-core/README.md): level and XP tracks priced in items or XP.
- [scenes-core](scenes-core/README.md): screens and modals with history, loading and input ownership.
- [localization](localization/README.md): translated strings as typed C calls, plurals and number formats.
- [startup-pack](startup-pack/README.md): opens the packs of a game: a file natively, a URL with retries on the web.
- [platform-sdk](platform-sdk/README.md): portal SDKs behind one C facade: ads, login, storage,
  lifecycle, crash reports.
- [leaderboard](leaderboard/README.md): one leaderboard API over portal boards and a self-hosted service.
- [test-goldens](test-goldens/README.md): recorded values for tests, re-recorded with one command.

Interface, input and sound:

- [ui-kit](ui-kit/README.md): interface sizing, theme, generated art and widgets.
- [software-cursor](software-cursor/README.md): a themed cursor drawn by the game.
- [remote-image](remote-image/README.md): images from URLs as textures, such as player avatars.
- [character-controls](character-controls/README.md): keyboard and touch input as camera-relative motion.
- [audio-core](audio-core/README.md): clips, streamed music, PCM feeds and microphone.
- [game-recording](game-recording/README.md): MP4 recording of a native development build with its sound.

Rendering, physics and animation:

- [neotolis-cinematic](neotolis-cinematic/README.md): frame-indexed native preview and capture.
- [graphics-quality](graphics-quality/README.md): High and Low graphics, and which one a device starts on.
- [shader-programs](shader-programs/README.md): one linked GPU program per shader pair, relinked
  after context loss.
- [shadow-cascades](shadow-cascades/README.md): cascaded shadow and culling math for a directional sun.
- [box3d](box3d/README.md): 3D rigid-body physics.
- [navigation](navigation/README.md): 3D navigation meshes, baked on the host and queried in the game.
- [garment-cloth](garment-cloth/README.md): cloth on animated characters, and secondary bone motion.
- [limb-ik](limb-ik/README.md): a planar two-bone solver.

Online:

- [net-bits](net-bits/README.md): a bit-level codec for untrusted game packets.
- [net-link](net-link/README.md): the message transport contract, a network simulator and packet capture.
- [coop-net](coop-net/README.md): a co-op session of up to eight seats over any net-link transport.
- [body-sync](body-sync/README.md): Box3D bodies synchronized over coop-net, with a network-physics test stand.
- [steam-platform](steam-platform/README.md): Steam start, overlay, lobbies and a net-link transport.
- [steam-coop-lobby](steam-coop-lobby/README.md): coop-net's way in through a Steam lobby.
- [voice-chat](voice-chat/README.md): native in-game voice.
- [network-core](network-core/README.md): WebSocket server and client for authoritative rooms.
- [online-room](online-room/README.md): the C half of a room game's back end: tickets, profiles, entry.
- [metaserver](metaserver/README.md): the Go half: accounts, room registry, profiles, operator console.

`settings` and `resource_panel` are copied examples. Their source is
`ai_studio/feature_testing/consumer/src/features/<id>/`.

## Module, copied example or game code

- **Module** (`features/<id>/`): the `.c` would be byte-identical in a second
  game that customizes it through data, configuration and callbacks. The number
  of consumers today does not decide it.
- **Copied example** (in the feature consumer): every game is expected to edit
  the code itself, as with a settings screen. The copy belongs to the game.
- **Game code**: content, balance, seeds, save history and composition of one
  game.

A game that needs different semantics copies the module into its own tree and
owns that fork. The module gets no switch for it.

## Rules

- A module never reaches into a game. The game passes data, art handles and
  callbacks.
- Add a customization point only for a real consumer. When an API changes, move every
  caller in the same change; there are no compatibility adapters.
- When code is extracted from a game, private names and restricted assets never enter
  `features/`, and the origin is recorded inside the game. The game's old copy goes only
  after the module works in an isolated consumer (`games/new_game.mjs` makes one) and in
  that game.
- A module never includes a higher layer: `L0` infrastructure, `L1` foundation,
  `L2` composition.
- Every module folder has `README.md`, `INSTALL.md` and `feature.json`, and a
  line in the list above. `node features/validate_contracts.mjs` checks this.
- `README.md` has the sections Purpose, Public surface, Validation and Extension
  points. The public header holds the contract of each call; the README holds
  what a header cannot, and never repeats it. Plans, reviews, run logs and
  version history stay out: Git keeps them.

## feature.json

- `schema`: `ai_studio.feature.v1`. `id`: the folder name.
- `version`: exact SemVer. PATCH keeps the contract, MINOR adds to it, MAJOR
  breaks it. Below `1.0.0` a MINOR may break. A changed document needs no new
  version. When a version changes, every live game's `dependencies.json` moves
  with it (`node ai_studio/game_tools/live_games.mjs`).
- `status`: `reusable`, `opt-in` or `specified`. A `specified` module is only a
  design and cannot be a dependency.
- `manuals.install`: `features/<id>/INSTALL.md`. Other `manuals` name further
  contract files.
- The remaining fields describe the module to a reader: `layer`, `dependencies`,
  `provides`, `commands`, `registers`.
