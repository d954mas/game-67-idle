# Game State Feature

## Purpose

Typed, persistent, DevAPI-visible game state generated from a schema, with saves,
migrations and cloud synchronization. The module owns the generator and the
persistence runtime, compiled in place. A game owns its schemas, migrations,
domain hooks and composition.

`references/contract.md` holds the schema rules, the save envelope, the load and
migration lifecycle, and the DevAPI state commands. `INSTALL.md` holds the wiring.

## Public surface

Generated `GameState` files, fragment descriptors, the headers in `include/`, and
the commands in `feature.json` are public. Generator internals are not.

`game_save_new_game()` and `game_save_apply_pending_new_game()` return
`{ state_changed, persisted }`. Rebind live state whenever `state_changed` is true,
even when storage is unavailable.

## Readable save format

Release saves are UTF-8 text. They may be edited while the game is closed:

```text
NTGS 1
format=1
save_version=2
saved_at=1788012345678
save_seq=42
playtime_ms=1250
app="sample-game"
build="0"

[settings 1]
master_volume=0.8
muted=false

[game 4]
coins=1250
tutorial_done=true
```

Blank lines and lines beginning with `#` are ignored. Duplicate known fields and malformed typed
values are rejected. A well-formed number outside its schema range is pinned to the nearest
bound instead: a save edited by hand, or grown past a cap, loads with that one field capped
rather than being refused whole. Header fields are not pinned.

The full shell also loads JSON saves and runs migrations. A game built with
`GAME_SAVE_TEXT_ONLY` reads and writes only NTGS, refuses JSON and has no
migrations. Use it when every save a player can have is current NTGS, or change
`GAME_STORAGE_APP_ID` with it so every player starts fresh.

## Active playtime

Read active playtime with `game_save_playtime_ms()`. It persists with the save,
starts at zero for a save without it, and resets on New Game.
The game owns the activity gate through
`game_save_update_playtime(active)`; the shared counter reads monotonic time.
Pauses, ads, and browser lifecycle suspension close the active interval.
A custom shell calls the update once per frame and with false before its
native shutdown flush. Simulation speed never changes recorded playtime.

`game_save_validate_document_string(text, error, cap)` validates an encoded
JSON or NTGS document without publishing live state. It requires a registered
staged document validator. Text-only builds return unsupported because they
cannot stage-validate fragment input without mutation.

## Save synchronization

`game_save_cloud.h` is the optional shared runtime for the registered save.
It owns cloud retries, the exact in-flight snapshot, durable adoption, and the
last acknowledged base. The consumer's `systems/sys_cloud_save` only binds
the platform transport. Compile the shared source in place; do not copy it
into each game.

`game_save_cloud_flush` starts the first upload at once when the page is hidden.
Nothing goes up before `game_save_cloud_start`.

The game supplies its progress policy and controls startup, tick, and the
safe point where a remote save may replace live state. The policy receives
documents in their stored format -- NTGS text or JSON -- so
it must not assume JSON. `game_save_text_json_parse` (`game_save_text_json.h`)
reads either into the JSON document shape without registered fragments or
`game_state_json.c`, so it also links into the text-only shell, whose
`game_save_validate_document_string` refuses every document. It does not undo
save transforms, and an empty object is absent after the round trip. Successful adoption
returns true so the game can rebind its own world and UI. A single
`game_save_choice_t` carries automatic and player decisions. Contradictory
progress can remain a conflict for game-owned UI. No generic layer interprets
levels, currency, playtime, or content.

`game_save_sync.h` remains the smaller, transport-independent building block
for consumers with their own save shell. Its documents are opaque; the caller
supplies transport, validation, persistence, and retry scheduling. Failed or
unknown reads prohibit uploads, and only an acknowledgment advances the base
to the exact sent snapshot. `game_save_sync_decide(sync, choose, user)` is the
cloud coordinator's automatic decision for such a shell: the base settles
"remote unchanged -> upload local" and "local unchanged -> adopt remote", and a
conflict goes to the game's `choose` callback, which sees both whole documents.
The reference policy is `choose_by_progress` in `tests/test_game_state_doc.c`:
migrate both documents first, and answer `GAME_SAVE_ASK` when either is
unreadable or newer than the build, so neither is overwritten automatically.

An adoption never destroys a non-fresh local document that differs from the
remote one, whatever the base says: the sync keeps it
(`game_save_sync_displaced_document`) and refuses the next displacing adoption
until the caller has persisted it and called `game_save_sync_clear_displaced`.
`game_save_sync_adoption_displaces` names the copy before the adoption.

Device clocks never decide which copy wins. Portal stores offer no
compare-and-swap: reading before writing finds a divergence that is already there,
but two devices writing at once can still lose one write. A game that needs that
guarantee needs a backend with conditional revisions.

The registered-save coordinator keeps the live state -- unsaved changes
included -- in a ring of four slots (`cloud_sync_displaced_0..3` plus
`cloud_sync_displaced_index`) before it overwrites anything, and adopts only if
that write succeeded; otherwise it stays in conflict and retries later. A copy
identical to one already kept is not written again. `game_save_cloud_kept_count`,
`game_save_cloud_kept_read` and `game_save_cloud_restore_kept` list, read and
restore kept copies; a restore keeps the live state first, like an adoption.

## Save library

`game_save_library.h` is an optional list of named saves beside the registered
resume save: manual saves, a quick ring and an auto ring (`config`, default 1
and 3 per group). A `group` string names one playthrough; a ring rotates only
among saves of its own kind and group. The rings of all groups together are
capped (`config`'s `ring_total`, default 12): a ring save past it first deletes
the oldest ring saves of other groups, so finished playthroughs cannot fill web
storage; manual saves are never deleted. Each save is the storage slot `save-<id>`: a short `NTSAVE 1` header
(`kind`, `group`, `name`, `saved_at`, `playtime_ms`, opaque game `meta`, an optional
base64 `thumb`), a blank line, then the `game_save_export_string()` document. When a
write with a thumbnail fails, it is retried once without it. The list is a storage scan
(`game_storage_list`), newest first, of every group or of one; a save whose header cannot be read is
listed with `readable = false` and can still be deleted. Listing reads only each
slot's head (`game_storage_read_head`) and changes nothing; `newest(kind, group)`
answers a quickload past any number of newer saves, and `any()` asks whether a
save exists without reading one. `load` imports through
`game_save_import_string` (migrations run; a newer build's save is refused with
the live state untouched) and then writes the resume save. The game decides when
to save, what `meta` holds and where saving is refused. Library saves get no
`.bak`, quarantine or cloud copies. Compile `src/game_save_library.c` to use it.

## Instance documents

The registered save is one process-wide document. A process that holds many
profiles -- a room server, a solo client comparing its local and cloud copies --
uses instance documents instead, which never touch the `game_save` singleton:

- `generate_state.py --instance` generates a fragment with no process-wide
  state and no `GameSaveFragment`; it exports a `game_state_doc_fragment_t`
  descriptor over caller-owned states. Only scalar fragments qualify (the
  readable text codec), and hooks are refused, since they act on process-wide
  state. Migrations and `reserved` tombstones work as for any fragment.
- `game_state_doc.h` writes and reads a whole NTGS document over an array of
  states, with a `save_version`, a `save_id` (the profile's lineage, 16 hex
  digits) and a `rev` (its stored-write counter) in the header. A write
  validates every state first. A read requires the current `save_version` and
  fragment versions, treats a missing fragment as defaults, and refuses a
  fragment the schema lacks: only a document migration drops one.
- `game_state_doc_migrate` is pure: document steps, then each fragment's steps,
  in the order the `game_save` load path uses, on the same cJSON shapes. A
  current document, and every current fragment no document step changes, is
  copied byte for byte; a stepped fragment holding an integer of magnitude 2^53
  or more is refused rather than rounded.
- `game_save_seal.h` seals any text with ChaCha20 and HMAC-SHA256 under a
  32-byte game key, encrypt-then-MAC, with a nonce derived from the plaintext so
  one document always seals to one text. The key ships in the client: it stops
  casual reading and editing, not a determined player. The header documents the
  format a server needs to verify the tag. Nothing seals the registered save by
  accident; a caller seals explicitly. A text that fails to unseal is kept
  (quarantined) by the caller, never overwritten.

Sources: `src/game_state_doc.c` (with `game_save_text.c`, `game_state_json.c`,
cJSON) and `src/game_save_seal.c` (standalone). The feature consumer builds and runs
`tests/test_game_state_doc.c` over the fixture schemas in `tests/profile/`.

## Commands

```powershell
node ai_studio/dev_environment/python_run.mjs features/game-state/scripts/generate_state.py --schema <game>/state/game_state.schema.json --out-dir <build-local-dir>
```

Without `--out-dir` the output goes to `build/generated/game-state` of the project
that owns the schema.

## Validation

```powershell
node ai_studio/dev_environment/python_run.mjs features/game-state/scripts/run_tests.py
```

A change that may slow the generator is timed on one machine: before it with
`--update-baseline`, after it without the flag, using
`node ai_studio/dev_environment/python_run.mjs features/game-state/benchmarks/benchmark_codegen.py`.
A warm median more than 15% above `baseline.json` prints `investigate locally` and
never fails. A baseline from another Python or OS version is `incompatible` and is not
compared.

## Boundaries

- The schema is source of truth. Do not hand-edit generated `game_state.*`
  files.
- State always compiles; there is no off switch. DevAPI dispatch compiles only with
  `GAME_DEVAPI_ENABLED`, which release builds keep off.
- `game_save.c` and `game_storage.c` are platform-neutral policy. Exactly one
  save/storage backend is selected by the consumer; Emscripten and DOM access
  stay in the web adapters.
- Generated state stores and serializes data. Gameplay rules belong in domain
  actions owned by the game or template.
- Schema v2 supports one deliberately narrow depth-two `list<Object>`
  aggregate. It generates separate fixed top-level and nested pools and a
  nested JSON projection; it is not a recursive object graph facility.
- Migrations transform old JSON before parsing into current runtime structs.
  They must not call domain actions.
- Raw `game.state.*` writes are for debug/editor overrides, fixtures, and
  targeted tests. Bots and gameplay checks should prefer semantic actions.

## Extension points

Extend through game-owned schemas, migrations, hooks, and DevAPI adapters;
game-specific state policy stays outside the generator.
