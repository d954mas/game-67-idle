# Steam coop lobby

## Purpose

coop-net's way into a session (`coop_lobby.h`) on a Steam lobby
(`steam_lobby.h`): one optional binding a game adds in a few calls instead of
writing the event-to-flow mapping itself. The lobby carries the card; the binding
resolves where to dial. A game without Steam lobbies does not add it.

The binding makes every lobby call the flow asks for (create, write the card,
set the join presence, enter, leave), feeds Steam's answers and events back,
and hands the game what it acts on. It never opens a session: the link and
the session are the game's, opened on `DIAL` (with `coop_session_join`, or
`body_sync_coop_create` on the link the binding opened; the adapter is used
as it is, not wrapped).

**Rules.**
- A lobby event never ends a run a player sits in. A seated guest ignores
  `KICKED`, an owner change and a member's leave; only its session's close or
  its own leave ends it. When its host is no longer in the lobby, a seated
  guest leaves the lobby too and plays on: Steam would make it the owner, and
  an invite or "Join Game" would then dial a player who hosts nothing; a joiner
  reads `GONE` instead. A host's session is never touched: a host gets
  `LOBBY_LOST`, never `ENDED`. Its run goes on with its seated guests (their
  seats are the session's, `coop_lobby_admit`), and `steam_coop_lobby_host`
  opens a new lobby for anyone new. `ENDED` is a guest's only: its join or run
  is over.
- Lobby data is untrusted and names no address. The binding reads only the
  card key; a guest dials the lobby's owner over P2P (`SetLobbyGameServer`'s
  owner SteamID, in Steam's terms), and the card and the session's handshake
  both check the build, as they would beside a game server entry.
- A Steam call refused at once ends the flow with the end its answer would have
  had (`CREATE_FAILED`, `ENTER_FAILED`); a guest link Steam will not open ends
  it with `TRANSPORT`.
- Teardown order: the host link from `open_host_link`, then the binding, then
  `steam_platform_stop`. The link calls `steam_coop_lobby_admit` with the
  binding (steam_net_link has no way to change its admission once open), and
  a stop leaves whatever lobby Steam still holds for the process.

## Public surface

`include/features/steam_coop_lobby/steam_coop_lobby.h`:

| Call | What |
|---|---|
| `steam_coop_lobby_create(config)` / `destroy` | One binding: `build_key`, `max_members`, P2P `virtual_port`, the flow's timeouts, `dial_local_port` |
| `steam_coop_lobby_host` / `join(lobby)` / `leave` | Start or stop; a join takes a `JOIN_REQUESTED` lobby or `steam_lobby_launch_lobby` |
| `steam_coop_lobby_update(now)` | Steam's lobby events and the flow's deadlines, once a frame after `steam_platform_run_frame` |
| `steam_coop_lobby_next_event` | Host: `HOSTING`, `LOBBY_LOST(reason)`. Guest: `DIAL`, `IN_ROOM`, `ENDED(reason)`. Both: `JOIN_REQUESTED(lobby)` |
| `steam_coop_lobby_open_host_link` / `open_guest_link` | The Steam link for this side, its admission set to the binding's |
| `steam_coop_lobby_seated` / `closed(reason)` | The guest session's WELCOME and close |
| `steam_coop_lobby_set_session` / `admit` | The host session whose held seats admission honours; the `admit` predicate |
| `steam_coop_lobby_flow` | The flow, for state, reason and lobby |
| `steam_coop_lobby_parse_dial_local(argc, argv)` | `--dial-local 127.0.0.1:<port>`, refusing anything else |

The game's frame:

```c
steam_platform_run_frame();
steam_coop_lobby_update(lobby, now);
while (steam_coop_lobby_next_event(lobby, &e)) {
    switch (e.type) {
    case STEAM_COOP_LOBBY_EVENT_HOSTING: /* enable "Invite" */ break;
    case STEAM_COOP_LOBBY_EVENT_LOBBY_LOST: /* keep playing; host() again for a new lobby */ break;
    case STEAM_COOP_LOBBY_EVENT_DIAL:
        link = steam_coop_lobby_open_guest_link(lobby, &link_config);
        if (!link) break; /* the binding ended the flow: ENDED(TRANSPORT) is queued */
        coop = body_sync_coop_create(&(body_sync_coop_config_t){.link = link, ...}, why, sizeof why);
        if (!coop) {
            net_link_destroy(link);
            steam_coop_lobby_closed(lobby, NET_LINK_REASON_TRANSPORT, now);
        }
        break;
    case STEAM_COOP_LOBBY_EVENT_ENDED: /* destroy coop and link if any */ break;
    case STEAM_COOP_LOBBY_EVENT_JOIN_REQUESTED: /* idle: join; in a run: ask the player */ break;
    default: break;
    }
}
/* guest: body_sync_coop WELCOME -> steam_coop_lobby_seated; CLOSED -> steam_coop_lobby_closed */
```

A `DIAL` after a reported close is a redial inside coop-net's admission grace:
the game destroyed the refused link and session when it reported the close.

With body-sync, the card's `build_key` is the session's: `body_sync_coop_create`
folds the seam into the handshake key, so the binding gets
`build_key ^ body_sync_coop_config_key(&seam)` and a seam mismatch fails at the
card, before any dial. The binding takes a key, not a seam: body-sync is
another `L2` feature and the binding stays usable with a bare `coop_session`.

## One PC

Two windows of one account meet through the full lobby flow with
`--dial-local 127.0.0.1:<port>` on both: the host window opens its link on that
port (`open_host_link`), the second, launched with `+connect_lobby <id>`,
enters the lobby, checks the card and dials 127.0.0.1 instead of the owner.
Only the explicit flag does this, and only for a lobby the window's own account
owns: a flagged window still dials a friend's lobby over P2P. It also sets
`dial_own_lobby`. A flagged host listens on 127.0.0.1 only, so a friend on
another PC cannot reach it.

What Steam does with two processes of one account in one lobby (probe:
`steam_coop_lobby_probe`, built with the SDK, never in CTest):
- the second process enters: Steam answers success, the account is one member
  and the owner is itself;
- either process leaving (an explicit leave, or `steam_platform_stop`) takes
  the account out for both; the other process gets no event and the empty
  lobby is gone (a later enter reads GONE);
- a killed process leaves nothing: the lobby and the membership stay;
- a process that drops the lobby with `steam_lobby_forget` and then stops
  never calls `LeaveLobby`, and the membership stays as after a kill.

So the second window forgets the lobby instead of leaving it: it is free to
enter the next lobby or host, a retry after a timed-out enter goes ahead, and
the host keeps its lobby when the window quits. An enter still in flight is
taken as one into the own account's lobby and forgotten too.

## Validation

```powershell
cmake --build ai_studio/feature_testing/consumer/build/feature-verify --target test_steam_coop_lobby
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R "^test_steam_coop_lobby$" --output-on-failure
cmake -E env STEAM_PLATFORM_REQUIRE_CLIENT=1 ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify-steam -R "steam_coop_lobby" -L "core|slow" --output-on-failure
```

The first test needs no Steam. The live one runs the whole flow on one account, two windows included.
Invites, another member's leave and P2P between machines need a second account.

## Extension points

The game chooses the build key, the lobby size, the P2P port, the flow's
timeouts, what it shows for each event and reason, and whether a join request
in a run is offered to the player. Another lobby service is not a plug-in
here: it writes its own binding against `coop_lobby.h`. The service table in
`src/steam_coop_lobby_internal.h` is this feature's test seam. Install:
[INSTALL.md](INSTALL.md).
