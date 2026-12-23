# Platform SDK Wrapper Contract

What the calls in `features/platform_sdk/platform_sdk.h` mean, and what every
adapter must keep. Targets and their adapters are listed in
`publish-targets/targets.json`.

## Game-Facing API

JavaScript is a selected web backend only. It loads/calls the chosen portal SDK
adapter and returns SDK outcomes; it does not own gameplay guards, first-input
state, event emission, reward policy, or pause/resume dedupe.

Async C callbacks use the standard `callback + userdata` shape. `userdata` is
opaque caller-owned context, not a platform account/player user.

The platform-specific backend is installed through `platform_sdk_set_backend()`.
Web builds call `platform_sdk_install_web_backend()` so the C facade can invoke
the selected JavaScript backend; mobile or desktop builds can install a native
backend with the same semantics.

Use the runtime capability for gameplay/UI decisions. For example, a Telegram
link should be visible when `externalLinksAllowed` is true (`local`, `itch`),
and hidden when the target policy forbids external links (`poki`, `yandex`, and
any other restricted portal). Use `platform_sdk_target()` only when the behavior
is truly target-specific and cannot be expressed as a capability.

`platform_sdk_gameplay_start()` must not reach the selected platform backend
before the first real player input. The game/engine calls
`platform_sdk_mark_input()` when a trusted input edge is consumed. Until
`platform_sdk_has_input()` is true, `platform_sdk_gameplay_start()` returns
`started=false` with `PLATFORM_SDK_RESULT_WAITING_FOR_INPUT`, may warn in
debug/dev builds, and does not call the backend.

First input is only a precondition, not proof that gameplay is active. The game
owns the active-gameplay state machine:

- `platform_sdk_game_ready()` may run when the first interactive menu is
  visible.
- `platform_sdk_gameplay_start()` is called only after first input and when the
  player enters an active gameplay state.
- `platform_sdk_gameplay_stop()` is called when gameplay is interrupted or left, including
  settings, menus, shops, dialogs, game over screens, and ad opportunities.
- Returning from an ad or modal may call `platform_sdk_gameplay_start()` again
  only if the game is returning to active gameplay.

After the first successful start, `hasGameplayStarted()` stays true;
`gameplayActive` tracks the current start/stop interval.

### Player identity and login

Only Yandex has a login a game can open: its leaderboard writes and the player's own
row need one. The GamePush and Pikabu adapters can open a dialog too, but
`auth_supported` is false there, so `platform_sdk_login()` answers `UNSUPPORTED`
unless the build defines `PLATFORM_SDK_AUTH_SUPPORTED=1`. The Poki, Playgama,
CrazyGames and Wavedash adapters and the `itch` mock answer `login()` with
`unsupported`; Wavedash signs the player in before the game starts, so identity is
read and never requested. The `local` mock signs in a fake player so the flow can
be walked without a portal.

- `platform_sdk_capabilities().auth_supported` is what the build promises;
  `platform_sdk_auth_supported()` is that minus a portal that answered a login
  request with `unsupported`, which latches for the session like a withdrawn
  rewarded. A login button asks the function, not the capability.
- `platform_sdk_login()` is valid only from a player gesture. The facade's
  proxy for a gesture is the first-input latch: before
  `platform_sdk_mark_input()` it answers `WAITING_FOR_INPUT` and never reaches
  the backend, exactly as `platform_sdk_gameplay_start()` does. While a dialog
  is open a second call answers `BUSY`; an authorized player answers
  `ALREADY_ACTIVE` because there is nothing left to open.
- A declined dialog is a normal outcome, not an error: the player stays
  anonymous, nothing is shown, nothing is logged above debug level, and the
  next gesture may open the dialog again.
- `platform_sdk_player_name()` and `platform_sdk_player_avatar_url()` are `""`
  until the portal supplies them. An anonymous Yandex player has an id and
  nothing else; a guest profile handed over as unauthorized is still shown as
  anonymous.
- A player who arrives already signed in is published by the backend right
  after init through `platform_sdk_backend_set_player()`; no dialog opens.
- There is no logout. Yandex has no such call, a portal account outlives the
  game session, and no seam in the C API, the adapter contract or the event
  bridge implies one.

Backends implement `login` in the vtable and settle it with
`platform_sdk_backend_complete_login()`, whose accepted result carries the
identity the portal now reports. Web adapters expose `login()` resolving
`{ supported, authorized, reason, name, avatarUrl }` with `reason` one of
`accepted | declined | unsupported | not_ready | failed`, and `getPlayer()`
resolving `{ authorized, name, avatarUrl }`.

### Leaderboards

The portal's own board is the leaderboard wherever one exists, and the pack
that consumes it (`features/leaderboard`) never writes JavaScript: every
portal call is a C entry point here, an `EM_JS` bridge function, an adapter
method, and a completion. A board is named by the id its portal console
knows; nothing in this pack knows what the score measures.

- Capabilities (`can_read`, `can_write`, `needs_login`, `native_popup`) are
  answered live and never cached by the facade: a Playgama host decides its
  board type at run time, and a Yandex write depends on a login the player may
  complete mid-session. Before the SDK is ready every answer is "nothing",
  which withdraws nothing.
- `submit` and `fetch` answer `OK` when a request started; it then settles
  through the one registered listener with a status in the leaderboard
  vocabulary: `OK | UNSUPPORTED | NEEDS_LOGIN | RATE_LIMITED | FAILED`.
  `NOT_READY`, `UNSUPPORTED` (no board API on this portal, or an empty id) and
  `DESTROYED` mean nothing started and nothing will follow. `open` is fire and
  forget.
- Replacing or clearing the leaderboard listener invalidates outstanding web
  requests. Their late success or failure is dropped before dispatch or page
  staging, so a new leaderboard session cannot inherit an old completion.
- Only an explicit portal signal becomes a refusal. An unauthorized Yandex
  write is `NEEDS_LOGIN`, never `UNSUPPORTED`; a board the console does not
  have (`not found`) is `UNSUPPORTED`; everything else is `FAILED`. Getting
  the first of these wrong withdraws a board the player was allowed to read.
- The adapters enforce the portal's own quotas so no caller schedules around
  them (`portals/yandex.md`, 1.9).
- `scope` is passed through untouched. The portals serve one all-time board
  per id; the consumer keeps other scopes off the portal.
- A fetched page carries up to `PLATFORM_SDK_LEADERBOARD_TOP_MAX` top rows and
  `PLATFORM_SDK_LEADERBOARD_AROUND_MAX` neighbourhood rows including the player,
  each with value, rank, a
  `you` flag, name, avatar URL and the game's own `extra` payload as the
  portal stored it. Strings are borrowed for the completion call. A payload or
  URL longer than the bridge buffers is dropped whole, never cut.

Backends implement `leaderboard_caps`, `leaderboard_submit`,
`leaderboard_fetch` and `leaderboard_open` in the vtable and settle with
`platform_sdk_backend_complete_leaderboard_submit/fetch()`. Async backends
capture `platform_sdk_backend_leaderboard_generation()` when starting and
discard a completion if it changed; listener replacement and SDK teardown
advance that generation. Web adapters
expose `leaderboardCaps(boardId)` (synchronous,
`{ canRead, canWrite, needsLogin, nativePopup }`), `submitScore(boardId, scope,
value, extra)`, `fetchEntries(boardId, scope)` and `showLeaderboard(boardId)`,
each resolving `{ status }` with `status` one of
`ok | unsupported | needs_login | rate_limited | failed`; a fetch adds
`top`, `around` (rows `{ value, rank, you, name, avatarUrl, extra }`) and
`player` (`{ rank, value }` or `null`). The adapter converts a portal's rejection
into `failed` at the vendor boundary. A fault in first-party result processing
rejects instead and must not invoke a fallback C completion.

## Build Inclusion Rule

Only the selected SDK adapter may be in a release build. A build that ships every
adapter and picks one at run time also ships unused SDK URLs, policy code and
portal branches.

- The target is chosen at build time (`GAME_PUBLISH_TARGET`). The adapter follows
  from it.
- The runtime identity only reports the build's choice.
- An adapter has no side effects at import. It loads the portal script when it is
  constructed.
- Mock helpers go only into `local`, `itch`, debug and test builds.
- The debug panel is C UI under `GAME_PLATFORM_SDK_DEBUG_UI`. It is off in
  Release and is never staged as web JavaScript.
- Artifact inspection fails when a build contains markers of another adapter.

## Required Semantics

- `platform_sdk_init()` is the one-shot boot barrier, not a readiness getter. A
  web backend loads asynchronously: the call returns
  `PLATFORM_SDK_RESULT_NOT_READY` until the backend completes it with
  `platform_sdk_backend_complete_init()`. When the portal SDK is blocked or
  absent, the adapter's `ready()` decides. Poki, GamePush and Pikabu answer true
  and turn their calls into no-ops. Yandex, Playgama, CrazyGames and Wavedash
  answer false, and the facade moves to `PLATFORM_SDK_BOOT_FAILED` with no
  retry. Yandex, Playgama and CrazyGames have no init timeout: a vendor `init()`
  that hangs leaves the facade initializing. The game's own loading screen lifts in
  both cases, and the game runs without portal calls.
- `platform_sdk_game_loading_progress(progress01)` is a monotonic, clamped
  `0..1` loading signal. It is allowed before SDK init has completed so the web
  shell can show boot progress while the selected portal SDK and game runtime
  load in parallel. It may forward to portal APIs such as Poki
  `gameLoadingProgress`, but it is not a game event and must not emit
  `game.loading_progress`.
- `platform_sdk_game_loading_finished()` hides the web loading screen on its first
  call, whatever the SDK's state, and returns `PLATFORM_SDK_RESULT_NOT_READY` until
  the SDK answers; repeat it each frame until it returns OK. A game that must wait
  for a cloud save calls it only after that wait, with a time limit of its own.
- The portal's part of it is one-shot. It emits
  `game.loading_finished` through `features/game-events`, and calls the selected
  backend's loading-finished hook at most once per wrapper instance. Web games
  should call it only after the initial required assets are ready and at least
  one playable frame has been presented behind the loading overlay; do not hide
  the HTML loading screen directly from `onRuntimeInitialized`.
- `platform_sdk_game_ready()` is also one-shot and is only for portals with a
  distinct game-ready SDK call, such as Playgama `game_ready`; it does not emit
  an analytics event.
- Unsupported ad operations return `{ supported: false, shown: false,
  reason: "unsupported" }`. Storage operations return explicit `unavailable`
  outcomes; no-op promises must never acknowledge a storage write.
- Pause/resume listeners report changes in the effective break state. An ad
  operation, a visible ad overlay and a portal pause are independent reasons;
  completing one operation never clears another reason. Async backend ad
  completions must carry the request id captured at dispatch.
- Portal sound switches (`platform_sdk_sound_t`: all, music, sfx) exist only
  where the portal keeps the player's mute state itself (GamePush). The
  adapter reports them through `lifecycle.sound(index, muted)` and exposes
  `soundSwitches()` / `setSoundMuted(index, muted)`; every other adapter
  answers `false` and ignores the call. A game's volume control pulled to zero
  flips the switch instead of storing a zero, and a muted channel is shown and
  mixed as silent while the stored volume is kept for the unmute.
- Web crash delivery belongs to the shared `web/runtime-diagnostics.js` source.
  The engine owns its single journal and raw record; game code supplies the build
  identity and bounded context. `errorSink()` returns an object with
  `captureError(error)` when ready, or `null`. Poki owns readiness and pacing;
  other adapters keep console delivery. SDK handoff is not delivery acknowledgement.
- Rewarded ads grant rewards only when the SDK confirms reward completion:
  Poki returns a success boolean, Yandex uses `onRewarded`, Playgama uses the
  `rewarded` state.
- Count a rewarded offer by its steps: `offered`, `requested`, `watched` only after the
  confirmed reward, `ad-<reason>`, `granted`, `grant-failed` and `declined`. A failure
  uses up no offer, cap or schedule.
- A rewarded call-to-action is a button of its own: **blue** (Poki's ad rule,
  applied on every portal so one build serves all) with an ad mark (a
  video/play icon or an AD label), so the player knows a video is coming
  before the tap. Once the reward is paid the
  button disappears and the reward is shown being paid (the prize visibly
  changes, not only a number under it). A portal that answers a rewarded
  request with `supported: false` gets no second offer that session.
- Analytics subscribes to the event stream. Do not emit events merely to say
  that analytics forwarding happened. If an adapter forwards selected game
  events to a portal API such as Poki `measure`, that forwarding is an adapter
  sink detail, not a new `track`/`measure` event. `track()`/`measure()` are not
  public game-facing event APIs. The separate internal
  `platform_sdk_measure.h` header exists only for a typed-event bridge; it
  accepts three non-empty lowercase stable tokens of at most 32 characters.
- `local` and `itch` targets must work without network access through the
  `mock` SDK adapter.
- Platform adapter code may dynamically load SDK scripts, but script loading is
  owned by adapters, not by template HTML injection.
- `platform_sdk_external_links_allowed()` is the UI gate for
  creator/community links. Do not scatter portal-name checks through game UI
  code.

## Platform SDK Event Bridge

The C platform SDK facade should emit only events that represent SDK lifecycle
calls or ad flows. Runtime callbacks such as pause/resume/audio/visibility are
API signals to the game, not analytics events by default.

Event payloads stay semantic and compact. Do not duplicate runtime identity
fields such as `target`, `platformSdk`, or `source` into every event; the game
can read them through `platform_sdk_target()`, `platform_sdk_current()`, and
`platform_sdk_capabilities()`, and analytics exports may store them once in
session/header context. Timestamps are also event-spine/export metadata, not
platform-sdk payload fields.

| Event | Payload | When |
| --- | --- | --- |
| `platform.ready` | `ready: boolean` | SDK init success or failure is known. |
| `game.loading_finished` | none | One-shot initial loading lifecycle: the initial required asset set is loaded and the first interactive screen can replace the loading screen. |
| `gameplay.start` | none | Player enters active gameplay after first input. |
| `gameplay.stop` | none | Gameplay pauses, ends, menu opens, or an ad is planned. |
| `ad.interstitial.request` | `placement?: string` | Game asks for an interstitial opportunity. |
| `ad.interstitial.result` | `placement?: string`, `supported: boolean`, `shown: boolean`, `reason?: string` | Interstitial shown, skipped, blocked, or failed. |
| `ad.rewarded.request` | `placement?: string` | Player opts into a rewarded ad. |
| `ad.rewarded.result` | `placement?: string`, `supported: boolean`, `shown: boolean`, `rewarded: boolean`, `reason?: string` | Rewarded ad result; reward grants only when `rewarded` is true. |
| `auth.changed` | `authorized: boolean`, `reason: string` | The player's identity changed: a login was accepted, or a signed-in player was reported at boot. A declined or unsupported login changes nothing and emits nothing; screens read `platform_sdk_login_pending()` for the dialog itself. |

Every login attempt, whatever its outcome, goes to the bounded measure sink as
`auth / result / accepted | declined | unsupported | failed`, so the prompt's
conversion is visible on portals with an analytics sink without adding a
second event per attempt.

`placement` values must be finite, stable IDs such as `revive`,
`double_reward`, or `level_break`. Do not pass dynamic strings, counters, player
IDs, prices, or free-form text.

Pure queries, cleanup, loading progress, storage operations and the pause, audio
and visibility callbacks are not events. Neither is forwarding to portal
analytics. A blocked `gameplay_start` is a dev warning.

`game.loading_finished` marks the initial load only. Content loaded later emits
events of the asset system; if that load blocks play, surround it with
`platform_sdk_gameplay_stop()` and `platform_sdk_gameplay_start()`, and do not call
`platform_sdk_game_loading_finished()` again.

Scorecards may consume a mixed stream containing these platform-sdk events plus
game/app events such as `first_60s.complete`, `gameplay.stop`, `items.txn`,
`items.move`, `progression.levelup`, `progression.xp_added`,
`progression.level_set`, and `progression.reset`. Session length is derived from
timestamps in the exported NDJSON stream, not from a required `session.end`
event.

## Platform SDK Adapters

What each portal requires and how its adapter maps it: `portals/<portal>.md`. An
adapter without a leaderboard or an analytics sink answers `unsupported` or does
nothing.

### `mock`

Used by `local` and `itch`; needs no network.

- `local`, web: an interstitial completes and a rewarded ad is granted at once,
  `login()` signs in a fake player, and a canned board ranks the best score
  submitted on the page among fixed rivals.
- `local`, native: `platform_sdk_mock.h` holds an ad or a login until the player
  answers it; `platform_sdk_debug.h` draws the choice. Only an explicit success
  grants the reward.
- `itch`: ads, login and leaderboards answer `unsupported`, because itch.io has no
  game SDK ([its HTML5 rules](https://itch.io/docs/creators/html5)).

### `playgama`

The first gameplay start sends `level_started`, a start after a stop sends
`level_resumed`, a stop sends `level_paused`. `game_ready` goes out when the
game is playable and Bridge has answered. Bridge also draws a loading screen of its
own, which the facade cannot hide while `initialize()` hangs.
