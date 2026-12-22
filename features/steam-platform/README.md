# Steam platform

## Purpose

The process's connection to Steam behind a pure C header: start, one call a
frame that empties Steam's callback queue, typed events the game pulls, and
stop. A native integration using additional Steam interfaces can register raw
callback handlers and asynchronous call results in `steam_dispatch.h`.
The platform delivers both during its next frame pumps. Keep SDK structures
inside that integration and unregister handlers before unloading their owner.

Its second target, `steam_net_link`, is a `net-link` transport on Steam's
networking sockets. In IP mode two windows on one PC, or machines on one LAN,
meet over plain UDP with Steam's certificates and its reliability layer; in
P2P mode a guest names the host by its SteamID and Steam picks a direct path
or its relays. The game uses the link through `net_link.h` like any other.

Lobbies and invitations are `steam_lobby.h` (below); who plays and the way in
through a lobby are coop-net's (`coop_lobby.h`), and the binding of the two is
its own feature, `features/steam-coop-lobby`. Achievements are not here.

### Ways to end up solo

Every one of them is silent: no dialog, no message box, nothing on stdout from
the module. The game gets a status and a short English message for its log,
and the module stays stopped, so every other call is inert.

| Situation | `steam_platform_start` answers |
|---|---|
| Built without the SDK (`STEAMWORKS_SDK_DIR` empty) | `NO_SDK` |
| Built with the SDK, Steam not running or not reachable | `NO_CLIENT` |
| Built with the SDK, Steam's runtime library missing beside the executable (Windows) | `FAILED`, the message names the file |
| Built with the SDK, no Steam installed on the machine | `FAILED` with Steam's text (seen on Linux: Steam cannot load its client module) |

The status follows Steam's own init result, so a game treats every answer but
`READY` and `RESTARTING` as solo and does not tell `NO_CLIENT` from `FAILED`.

Anything else (an outdated client, an account that may not run the app, a
`steam_appid.txt` naming another app than `config.app_id`) is `FAILED` with
Steam's own text. Steam reports ownership only as text, so it cannot be a
status of its own.

`restart_through_steam` is the exception to "solo without Steam": a release
build started outside Steam gets `RESTARTING` and must exit at once. Steam
documents that `SteamAPI_RestartAppIfNecessary` also launches a Steam client
that is not running; a real restart needs the game's own app and was not run
here. Solo without Steam holds for builds that leave the flag off.

### The SDK and its licence

The Steamworks SDK comes from partner.steamgames.com, Downloads, and needs a
Steamworks login. The code needs SDK 1.58 or newer (`SteamAPI_InitEx`); only
1.65 has been built and run.

The SDK never enters git, neither its headers nor its binaries; the Studio
root `.gitignore` refuses stray `steam_appid.txt`, `steam_api*.dll`,
`steam_api*.lib` and `libsteam_api.*`. A developer unpacks the SDK anywhere and
passes its `sdk` folder (the one that holds `public/` and
`redistributable_bin/`) to a separate build tree:

```powershell
cmake -S <game> -B <game>/build/steam ... -DSTEAMWORKS_SDK_DIR=C:/develop/steamworks_sdk_165/sdk
```

A game's `native --steam` command finds the SDK itself (`--steam-sdk`, then
`NT_STEAMWORKS_SDK`, then `C:/develop` or `~/develop`); see `INSTALL.md`.

Do not set the environment variable `STEAMWORKS_SDK_DIR` globally. The cache
variable defaults from it, so every fresh tree, the standard one too, would
then become the SDK variant, and the stub would no longer be built or tested
anywhere. A set but wrong path is a configure error; only an empty one builds
the stub.

The only SDK files that may leave the developer's machine are the
`redistributable_bin` runtime libraries, copied next to the executable by
`steam_platform_deploy` (`steam_api64.dll` on 64-bit Windows,
`libsteam_api.so`, `libsteam_api.dylib`); see the SDK's `Readme.txt`.

### The runtime library

A build with the SDK needs Steam's runtime library beside the executable. On
Windows it is delay-loaded (`/DELAYLOAD` and `delayimp`, carried to the final
executable by the imported SDK target), and `steam_platform_start` loads it
from the executable's folder before the first Steam call: without it the game
still reaches `main` and `start` answers `FAILED` naming the file, with no
system dialog. On Linux and macOS `steam_platform_deploy` sets an `$ORIGIN`
(`@executable_path`) run path, and the system loader needs the library before
the program runs. 64-bit Windows was built and run against a Steam client.
Linux x86-64 was built with gcc and clang and started on a machine without
Steam, where the library was found beside the executable and `start` answered
`FAILED`. macOS was not built.

### Development on AppID 480

Until the game has its own app, development runs as Spacewar, AppID 480,
through a `steam_appid.txt` beside the executable (`steam_platform_deploy(...
APP_ID 480)`); Steam finds it there. Limits of 480: the signed-in account
appears as playing Spacewar; lobbies on 480 are shared with every developer in
the world, so a lobby search must filter on a key of its own; no achievements,
stats or store data of the game. A release build sets its own AppID, turns
`restart_through_steam` on and ships no `steam_appid.txt`:
`steam_platform_deploy(<target>)` without `APP_ID` removes a stale one after
each build. A development and a release target must not share an output
folder, or each build undoes the other.

The SDK's own `steam_api` library prints two lines on Windows at each start
(`Setting breakpad minidump AppID` and the account's SteamID in full). They
come from Valve's library, not from this module; mind them in shared logs.

## Public surface

`features/steam_platform/steam_platform.h`, C11, no handle (Steam's API is one
per process):

| Call | What it does |
|---|---|
| `steam_platform_start(config, message, size)` | In this order: a NULL config, or `restart_through_steam` with `app_id` 0, is `FAILED` in every build, also while ready (a ready module stays ready); a valid config while ready answers `READY` and changes nothing; otherwise the runtime check, the restart check when asked, init without UI, manual dispatch on. |
| `steam_platform_run_frame()` | Once a frame on the start thread: Steam's periodic work, then every queued callback is read, turned into events or handed to the feature's listeners, and freed; then Steam's per-thread call memory is released. |
| `steam_platform_next_event(&event)` | Pull one event; false when none waits. |
| `steam_platform_user()` | 64-bit SteamID of the signed-in account, zero when not ready. |
| `steam_platform_overlay_ready()` | True once Steam's overlay has hooked the window and is enabled. |
| `steam_platform_open_overlay(dialog)` | `ActivateGameOverlay`; NULL opens `"friends"`, any other name goes to Steam unchanged. |
| `steam_platform_stop()` | `SteamAPI_Shutdown`; drops unpulled events. Safe any time, also twice. |

Events, in a fixed queue of `STEAM_PLATFORM_EVENT_CAPACITY` (16) filled by
`run_frame`; when full the oldest is dropped. No allocation anywhere.

| Event | From | Fields |
|---|---|---|
| `OVERLAY` | `GameOverlayActivated_t` | `active`: shown. Only changes: Steam may repeat a state, the game hears it once. After `stop` the overlay counts as closed. |

A registered native extension receives its matching callbacks before the
platform frees their payloads. Unhandled callbacks are counted and freed in
the same frame.

Programmer errors on the caller's arguments do not crash: a NULL config is
`FAILED`; a NULL or zero-size message buffer is not written; a message is cut
to the buffer and always terminated; a NULL event pointer answers false and
takes nothing; a NULL dialog opens `"friends"`, and what Steam does with an
unknown name is Steam's (not verified).

### The shim

`src/steam_platform.cpp` uses the SDK's C++ interfaces (`SteamUser()`,
`SteamFriends()`, ...) and `SteamAPI_InitEx`, which checks at start that the
running Steam client supports every interface version this build was compiled
against; the flat init (`SteamAPI_InitFlat`) does not. The C++ interfaces tie
the shim to compilers with the MSVC ABI on Windows (MSVC, clang targeting
MSVC); a MinGW build was not tried and is expected to need the flat API
instead. The queue, the config
check and the overlay dialog default live in `src/steam_platform_common.c`,
pure C compiled into both builds.

### Dispatch model

Manual dispatch only: `SteamAPI_ManualDispatch_Init` after init, then each
`run_frame` calls `SteamAPI_ManualDispatch_RunFrame` and loops
`GetNextCallback` / `FreeLastCallback`, and ends with
`SteamAPI_ReleaseCurrentThreadMemory`, which nothing else calls under manual
dispatch. Asynchronous call results arrive as `SteamAPICallCompleted_t` and are
read with `GetAPICallResult` into a fixed 4 KB buffer for whoever awaited that
call. No `STEAM_CALLBACK`, `CCallResult` or `SteamAPI_RunCallbacks`: nothing in
Steam calls the game back, and callback order is the order of `run_frame`'s
loop.

The networking library's callbacks (`SteamNetConnectionStatusChangedCallback_t`,
`SteamRelayNetworkStatus_t`) arrive in the same queue once the networking
interface exists, and are heard by id like any other. The library's
function-pointer callbacks (`k_ESteamNetworkingConfig_Callback_*`, fired by
`ISteamNetworkingSockets::RunCallbacks`) are not used and must not be mixed
in: Steam then reports every change twice, once through each path.

### Lobbies

`features/steam_platform/steam_lobby.h`, C11. Everything a lobby, a launch or
a friend hands the game is untrusted and is refused (0 or false) when it does
not pass; nothing asserts. The rules need no Steam and are tested in both
builds:

- A lobby id is what `CSteamID::IsLobby` calls one (valid universe, chat
  account, the lobby instance flag) with a non-zero account; a member or owner
  is a valid individual on the desktop instance (console users, which
  `BIndividualAccount` also takes, are refused). A core test with the SDK's
  headers checks both against `CSteamID` at every field's edge.
- A join string names exactly one `+connect_lobby <id>`: one decimal spelling,
  no wrap, a valid lobby id, terminated within 256 bytes
  (`k_cchMaxRichPresenceValueLength`); other tokens are ignored, two are
  refused. Arguments: `+connect_lobby` and the id as the next argument, once.
- A key is 1..255 printable ASCII characters without spaces
  (`k_nMaxLobbyKeyLength`); a value at most 255 printable ASCII characters
  (our cap: the headers name none).
- `EChatRoomEnterResponse` reads OK, FULL, GONE, DENIED (not allowed, banned,
  limited, clan disabled, community ban, blocked either way) or ERROR, as
  Steam gave it (Steam answers success when an owner enters its own lobby).
  `EChatMemberStateChange` reads
  the strongest removal (kicked or banned, then dropped, then left), else
  joined.

The calls, after `steam_lobby_start()` (once per platform start; `stop` leaves
the lobby and clears the join presence; a refused start leaves nothing behind
and may be tried again):

| Call | Steam | Notes |
|---|---|---|
| `steam_lobby_create(n)` | `CreateLobby(FriendsOnly, n)` -> `LobbyCreated_t` | `n` 1..16 (our cap). Event `CREATED` (`ok`, `result` = EResult). Refused, with nothing asked of Steam, when no call slot is free to hear the answer. |
| `steam_lobby_join(id)` | `JoinLobby` -> `LobbyEnter_t` | Event `ENTERED` (`enter`, `member` = owner, `result` = the raw response). The lobby it is already in may be entered again. A refused enter leaves whatever Steam half-held. |
| `steam_lobby_forget()` | nothing | Drops the lobby as a leave does (state, calls in flight, queued events but `JOIN_REQUESTED`) and never calls `LeaveLobby`, now, on a late answer or at stop. Steam counts an account once in a lobby and one process leaving takes it out for all: a second process of the account forgets. |
| `steam_lobby_leave()` | `LeaveLobby` | A create or enter in flight is abandoned: its lobby is left when Steam answers, with no event, and new calls go at once. Steam takes one create at a time, so a create right after takes the abandoned one over (one `CREATED`, the size asked last); so does an enter of the same lobby. Queued events but `JOIN_REQUESTED` are dropped. |
| `steam_lobby_current/owner/members` | `GetLobbyOwner`, `GetLobbyMemberByIndex` | Only valid individuals are returned. |
| `steam_lobby_set_data/data` | `SetLobbyData`, `GetLobbyData` | Keys and values checked both ways. A read answers `OK` (unset reads ""), `REFUSED` (the value breaks the rule or does not fit) or `NONE` (no lobby, a bad key). |
| `steam_lobby_invite_dialog()` | `ActivateGameOverlayInviteDialog` | Needs the overlay on the game's window. |
| `steam_lobby_set_join_presence(on)` | `SetRichPresence("connect", "+connect_lobby <id>")` | Off deletes the key (NULL, as the header documents). |
| `steam_lobby_launch_lobby(argc, argv)` | `GetLaunchCommandLine` | The arguments first, then Steam's launch line; a line Steam had to cut is not read. |

Events (`steam_lobby_next_event`, 16 queued, the oldest dropped): `CREATED`,
`ENTERED`, `DATA` (`LobbyDataUpdate_t` for the lobby itself), `MEMBER_JOINED`
and `MEMBER_LEFT` (`LobbyChatUpdate_t`, with how), `OWNER` (the SDK has no
owner callback: the owner is read again after every chat and data update),
`KICKED` (`LobbyKicked_t`, or this player's own removal), `JOIN_REQUESTED`
(`GameLobbyJoinRequested_t`, `GameRichPresenceJoinRequested_t`'s connect
string, `NewUrlLaunchParameters_t`'s launch line). Every event names its
lobby; a connect string that fills Steam's 256 bytes without a terminator is
refused, not cut.

Rich presence `connect`: `isteamfriends.h` documents the key as "the
command-line for how a friend can connect to a game", and Spacewar, the SDK's
own sample for AppID 480, sets it to `+connect_lobby <id>`
(`SpaceWarClient.cpp`, `UpdateRichPresenceConnectionInfo`). That a friend's
list then offers "Join Game" under 480 is not yet seen: it needs a second
account. `steam_display` is not set: it names a localization token, and
under 480 only Spacewar's tokens exist.

Live on one account (`steam_lobby_live`, slow, 480):

- with the listener table full, `steam_lobby_start` is refused and then
  starts once there is room;
- a friends-only lobby of 4 is created; this account is its owner and only
  member; a card written under `coop` reads back; unset keys read ""; a short
  buffer reads REFUSED, a key with a space and a value of 256 characters are
  refused before Steam, a control byte written straight through the SDK reads
  REFUSED; the owner hears its own data change as `DATA`; presence and the
  invite dialog calls are accepted;
- the owner entering its own lobby again: Steam answers success (1) and the
  call reads OK; after a leave the empty lobby reads GONE (Steam answers 2);
- a leave while a create is in flight, then a create at once: one `CREATED`,
  of the size asked last; with the platform's call table full, create and join
  are refused and no lobby comes;
- the lobby's callbacks fed raw (`steam_platform_internal_feed`): data, member
  joined and dropped, another lobby's and an invalid member's ignored, an
  invite, a connect string, one that fills the buffer refused; a leave drops
  the queued events but a join request; `LobbyKicked_t` gives `KICKED` for the
  lobby and the module is out of it;
- a forget: the module is out of the lobby, Steam still counts the account in
  it, a kick fed for it reaches nobody, entering it again is a plain enter, and
  an enter forgotten in flight brings no event.

coop-net's flow over a real lobby (card, admission, self-dial, a kick at a
seated run, two windows over `--dial-local`) is `steam_coop_lobby_live` in
`features/steam-coop-lobby`.

Only the two-account run (one PC with a VM, at the end of the epic) shows: an
invite received and accepted while running (`JOIN_REQUESTED`) and from a cold
start (`+connect_lobby` on the command line), "Join Game" from rich presence,
another member's `MEMBER_JOINED`/`MEMBER_LEFT` from Steam itself, `OWNER` when
the host quits or drops, admission of a real second identity, the dial that
reaches the host before Steam told it of the new member (coop-net's admission
grace), a full lobby, and a P2P route other than LOCAL.

What is done here is the lobby layer, proven live on one account. Two steps
are still open. In the game, an invite has to land in the game loop with host
and guest in two windows on one PC (the game's T0035); no game uses these calls
yet. A friend accepting an invite is checked in T0044, on one PC with a VM
for the second account; nothing in the list above is claimed before that run.

### Threading

Single-threaded by contract: every call from the thread that called `start`.
Steam runs its own threads inside its library; their results reach the game
only through `run_frame` on that thread.

### The Steam link

`features/steam_platform/steam_net_link.h`, target `steam_net_link` (exists
where the consumer added `features/net-link` first). It opens links; everything
else is `net_link.h`.

| Call | What it does |
|---|---|
| `steam_net_link_host_ip(config, address, port)` | A host link listening on `port`: on every interface for a NULL `address`, on `"127.0.0.1"` for this machine only (loopback, nothing a firewall filters). NULL for a bad config, port 0, a taken port, a bad address or one that names a port, 8 links open, or a platform not ready. An open right after a host of this process left the port waits for Steam to free it, 250 ms at most. |
| `steam_net_link_join_ip(config, address, port)` | A guest link dialling `address:port`; CONNECTED or DISCONNECTED follows. |
| `steam_net_link_host_p2p(config, virtual_port)` | A host link on `CreateListenSocketP2P`: guests find it by this account's SteamID and `virtual_port` (0..999, Steam asks for a small number; most games use 0). NULL for a bad config or port, 8 links open, or a platform not ready. |
| `steam_net_link_join_p2p(config, steam_id, virtual_port)` | A guest link on `ConnectP2P` to that SteamID. NULL also for a SteamID that is not an individual account (`CSteamID::IsValid`'s rules: universe 1..4, type 1, an account number, instance 1). It dials once this process has its certificate and Steam's relay network is usable; a deadline that passes first, or a relay network Steam cannot try, reads TRANSPORT. Once dialled, a host offline or not listening (Steam's 5008, 5010) or silent until `connect_timeout_s` reads UNREACHABLE; a refusing host is named by its SteamID. |
| `steam_net_link_route(link, peer)` | How a connected peer's packets go: `DIRECT`, `RELAYED` (Steam's relays or TURN) or `LOCAL` (both ends in this process), from `GetConnectionInfo`'s flags; `NONE` for anything else and without the SDK. It may change while connected. |
| `steam_net_link_lingering()` | True while a close made through `net_link_close` is in hand (host or guest, link destroyed or not); false by itself within `close_wait_s` plus 3 s (8 s by default), false without the SDK or a ready platform. |
| `steam_net_link_set_fake(send, recv, reorder_ms)` | Steam's process-wide fake loss, lag, reorder and duplicates, clamped. Steam's own shutdown clears them: fake loss set before a stop was gone after the next start, which the probe records. |

P2P mode is the IP mode's link with two other opens: the same lanes, closes
in hand, keepalives, ledger and certificate wait. What differs:

- The first P2P open of a start calls `InitRelayNetworkAccess`; Steam takes a
  few seconds to join the relay network. A guest's wait for its certificate
  (`steam_net_link_dial_decision`, pure C) also waits for
  `GetRelayNetworkStatus` to be current. Steam does not retry a failed relay
  network by itself, so while it reads failed (or lost) the waiting guest calls
  `InitRelayNetworkAccess` again, at most once a second
  (`steam_net_link_relay_retry_due`); only "cannot try" ends the wait early.
  A P2P host does the same for as long as it listens: a friend may come at any
  time, and a host whose relay network failed once would otherwise never be
  reachable through a relay again.
- One deadline holds from the open to CONNECTED, in both modes
  (`steam_net_link_guest_deadline`): Steam's own connect timer starts again with
  each state, and a P2P connect passes through Connecting and FindingRoute, so
  left to Steam it could run nearly twice as long. The promotion to CONNECTED
  asks it too (`steam_net_link_promotion_refused`), as Steam's callback can be
  read first in a frame past the deadline.
- A connect Steam refuses at once, in the open or after the wait, reads
  DISCONNECTED on the first poll, in both modes: the open never answers by
  whether the keys happened to be ready. The reason is TRANSPORT, except for a
  P2P dial to this account's own SteamID (`steam_net_link_dial_refused`): Steam
  joins those only to a listen socket of this process and refuses one at once
  when none listens on that port, also from a second process of the account,
  so it reads UNREACHABLE when no socket of this process (a host link, or one
  kept for its closes) holds that port, and TRANSPORT when one does, since
  Steam then refused for a reason of its own. Two processes of one account
  never connect over P2P; two accounts are needed.
- A guest that ends before CONNECTED keeps the identity Steam reports when the
  host answered (REFUSED, an app code) and zero otherwise, as net-link asks.
- The route is Steam's and the player's: the link sets no
  `P2P_Transport_ICE_Enable` or any other route option, so Steam's defaults and
  the player's Steam settings decide between a direct path and the relay. Only
  a test hook (`steam_net_link::test_force_relay`, in the internal header) leaves
  ICE out, so a check can force the relay. It holds for one start of the
  platform: it is refused while the platform is not ready, and cleared at the
  start's first use of the module and at the stop, whether or not a link was
  ever opened.
- `net_link_set_rate` sets `SendRateMin` and `SendRateMax` of one connection to the
  same value and applies to what is already queued; zero returns to Steam's
  default. Steam does not estimate the channel: `coop_rate` of `coop-net` does.
- The route is a call of its own rather than a field of `net_link_stats_t`:
  those fields are what every transport fills, and a Steam-only one there would
  be a value the other transports could only leave empty.
- A host's listen socket is keyed by its virtual port in the table of closes in
  hand: hosting again on that virtual port ends the wait of the closes kept on
  the old socket, as hosting again on an IP address and port does. The two
  keys never meet.
- `local_without_proof` is ignored: P2P always needs the certificate.

Shutdown order: destroy every link, run frames while
`steam_net_link_lingering()`, then `steam_platform_stop()`. A stop cuts every
connection at once: with a guest process that closed and stopped at once, the
host read REMOTE_CLOSE and none of the queued messages, even for a single
16-byte one. With the loop, a 400 KB burst arrived whole and then the close
code, from a guest process and from a host process (`steam_net_link_two_windows`).

How a close is carried out (`src/steam_net_link_closing.cpp`): `net_link_close`
takes the peer away from the link at once (no more events, its place free) and
hands the connection to a module table of closes in hand. Each frame reads
Steam's `GetConnectionRealTimeStatus`; when nothing is pending or unacknowledged
it calls `CloseConnection` with the reason. Steam sends the close once and does
not resend it on a timer: with the close packet dropped, an idle peer never
heard it and timed out after 20 s; when the peer sent something 1.5 s or 3 s
later the closed connection answered with the reason at once, and after 6 s
it no longer did. So the entry stays a short hold after the close: two
keepalives of the link's timeout (an idle peer with the same config sends one
each quarter of it) plus four round trips, at most 3 s. A close not
acknowledged within `close_wait_s` (5 s by default) is closed anyway: its peer
reads the code and loses what was not delivered. The peer leaving or timing
out first frees the entry too.

Steam's own linger (the flag of `CloseConnection`) is never used. A lingering
connection dies without a word when its listen socket closes or the platform
stops. Measured with a host that queued 3.2 MB (12.5 s at Steam's send rate),
closed and was destroyed: left to Steam's linger, its guest read 115 of 200
messages and TIMEOUT after 20 s, and with the port hosted again it stayed
connected and silent for the 45 s it was watched. Closed at the deadline
instead (`close_wait_s` 1 s), the guest read 15 of 200 and the code after
1.0 s. At most 32 closes are in hand; one more closes the one due first at
once. Measured: a small close with a 1 s timeout was done in 0.57 s; 160 KB under 10 % loss and 80 ms
lag in 3.7 s, every message and the code delivered; 400 KB between two
processes with a 2 s timeout in 2.6 s. A host's listen socket stays while a
close on it is in hand, since closing it kills its connections without a word
(proved: 0 of 20 messages and no reason arrived).

The config: lanes, their priorities (Steam sends a lower number first, as
net-link has it) and weights (Steam shares one priority by them; 0 is settled
to 1, since Steam refuses it), `max_peers` (1..16), `max_reliable_bytes` (1..524288, 16384
by default; Steam's `RecvMaxMessageSize` is set from it, so a peer cannot make
this side buffer a larger message), `send_buffer_bytes` (Steam's
`SendBufferSize`), `timeout_s` (60 s by default, above coop-net's default
silence timeout of 45 s, so a session at its defaults judges a stopped game
itself; `test_steam_coop_defaults` holds the two together), `connect_timeout_s`
(10 s by default) and `local_without_proof`
(Steam's `IPLocalHost_AllowWithoutAuth`, development only, both ends; with
it on one end only, the connect works or not by whether the certificates are
ready). With it on both ends a fresh child process connected before its
certificate existed and named the host as this account's SteamID.

`admit` (host only) decides who may connect. Steam asks it with the knocking
peer's SteamID before the connection is accepted and before the full check, so
a refused peer learns nothing about the seats. 0 admits; an app code
1001..1999 refuses with that code, which the guest reads as its DISCONNECTED
reason (over P2P with the host's SteamID, as for REFUSED); any other value
refuses as REFUSED. It runs inside `steam_platform_run_frame` and knows no
lobby: a game's admission rule (coop-net's `coop_lobby_admit`, members of the
lobby and players whose seat the host's session holds) is the predicate it
passes.
Live: a self-dial refused with an app code read that code, one refused with a
non-app value read REFUSED, the host never reported either, and the same port
then admitted the same dial with route LOCAL.

How it maps, all measured on SDK 1.65 against a running client:

| net-link | Steam |
|---|---|
| peer handle | slot and generation, never reused; Steam's connection user data names the link (registry index and serial) and the peer, set before a connection can deliver anything |
| identity | the SteamID the peer presents, proven by Steam's certificate. Two windows of one account see the same SteamID. Unproven (and so only claimed) under `local_without_proof`; zero for UNREACHABLE. For REFUSED (or a host's app code before CONNECTED) it is what Steam reports of the host: zero over IP, where a refusing host tells the guest nothing about itself, and the host's SteamID over P2P, which the guest dialled by it |
| close reason | app codes 1001..1999 unchanged; anything else is sent as 1000 and read as REMOTE_CLOSE, as is Steam's shutdown code 2999; a full host refuses with 2001 (REFUSED); a rule-breaking peer is closed with 2002 (TRANSPORT); Steam's own timeouts read TIMEOUT, or UNREACHABLE before the connect; everything else of Steam's reads TRANSPORT |
| `max_unreliable` | Steam's `MTU_DataSize`, 1200: the largest message that goes in one packet when it is sent alone. Steam's own packet trace showed a message alone in its flush staying in one UDP packet up to 1220 bytes on lane 0 and 1218 on lanes 1..7 (8 lanes), also with acknowledgements flowing back. Steam packs the messages of one flush, so a message behind other data may be split and is then lost when either packet is: under 30 % fake loss a 1200-byte message arrived 0.72 of the time alone and 0.47 behind a 400-byte one (400 tries each; the square of 0.7 is 0.49). A larger unreliable message is refused at send |
| send results | `k_EResultLimitExceeded` is FULL for reliable, DROPPED for unreliable; `k_EResultIgnored` (a NoDelay message Steam could not send soon) is DROPPED; a dead or unknown peer is NO_PEER |
| `NET_LINK_SEND_NO_DELAY` | `k_nSteamNetworkingSend_Unreliable \| k_nSteamNetworkingSend_NoDelay`, never `UnreliableNoDelay`: that also turns Nagle off, and Nagle lets one tick's small unreliable sends to a peer share packets until the end-of-tick flush |
| timeout | Steam's `TimeoutConnected` counts only while reliable data waits for an acknowledgement; an idle connection was seen to notice silence after Steam's ten-second keepalive plus the timeout (13 s for 3 s). Each end therefore sends an empty reliable message, on its lane that goes first, after a quarter of the timeout without reliable traffic; the other end consumes an empty reliable message on any of net-link's lanes, also one it does not have itself (a host with lanes [1, 1, 0] sends it on lane 2, and a one-lane guest stays connected). A cut is then read within the timeout plus about half a second (2.1 s for 1.5 s); an idle link sent a couple of packets in 2 s at a 10 s timeout |
| close | see above: closed once acknowledged, then a short hold, `close_wait_s` at most for the acknowledgement. A destroyed host keeps its listen socket while a close on it is in hand and turns newcomers away at once (UNREACHABLE, 0.03 s in the probe). Hosting again on the same address and port closes those closes at once (the old guest read its code in 0.01 s, with what it had) and closes the socket. Another address on that port does not end the wait. Steam frees a port a moment after its listen socket closes: an open right after a destroy was refused, one 3 ms later took the port, so an open that follows a close of this module retries for up to 250 ms |
| first connect | a fresh process needs Steam's certificate and keys, one to two seconds after start; a guest waits for them inside `connect_timeout_s` before it dials, as a connect without them fails on the certificate (`Remote_BadCert`). A deadline that passes during that wait reads TRANSPORT (this side could not even try); a certificate that comes inside the deadline is followed by a dial with what is left, which reads UNREACHABLE when nobody answers in time. A fresh process with a 0.25 s deadline whose certificate came later read TRANSPORT after 0.25 s. With `local_without_proof` on both ends a fresh process connected while its certificate was not current |

Received messages are untrusted: one on a lane the link does not have, an
empty one other than the keepalive, an unreliable one over `max_unreliable`
or a reliable one over `max_reliable` never reaches the owner; the peer is
closed and reads DISCONNECTED with TRANSPORT, and the other end reads this
transport's code 2002. A reliable message over `max_reliable` never gets that
far: Steam's `RecvMaxMessageSize` cuts it with Steam's own 5002. Steam itself
also cuts a connection that carries a message on lane 8 or above (5002),
which is why net-link's eight lanes are all Steam has to give and the
keepalive is the empty message.

A keepalive yields no event, so nothing but its own rule bounds it: a peer
may send 16 a second (what the shortest timeout asks for) after a burst of
1024 (what waits in Steam while the owner does not poll). A peer that sends
more is closed with 2002 like any other rule break. A poll that returns zero
has left nothing waiting, as `net_link.h` promises.

Steam's sender prints `steamnetworkingsockets_snp.cpp (2590) :
l.m_cbCurrentSendMessageSent < pNextMsg->m_cbSize` for an empty *unreliable*
message (only the probe's hostile raw peer sends one), once when it is sent
and once when Steam's shutdown frees that connection. Bracketing the probe's
`steam_platform_stop` showed the second print inside it, and it went away
when the raw-peer case was left out; no other case, keepalives included,
prints it. The link's own keepalive is an empty *reliable* message, which
never did in any queue state tried.

Memory: one allocation per open, holding up to 16 peers and 64 of Steam's
messages (those the last poll handed out and those fetched for the next);
nothing of ours per message or event. Steam allocates its own messages.

## Validation

- `test_steam_platform` (always built, CTest label `core`): every call inert
  before start and after any failed start; NULL config; `restart_through_steam`
  with app 0 refused in both builds; message cut and termination with guard
  bytes; double stop; the NULL-dialog default; the event queue (changes only,
  oldest dropped when full, NULL `out` takes nothing, reset drops and forgets
  the overlay state). Without the SDK it proves `start` answers `NO_SDK`. With
  the SDK a test hook makes `start` fail without touching Steam, and the test
  proves each init result's status and `RESTARTING`.
- `test_steam_platform_dispatch` (only with the SDK, `core`): real
  `GameOverlayActivated_t` structs fed through the shim's dispatch by a test
  hook: changes only, events kept across `run_frame`, more than the capacity,
  `stop` drops them, short and unknown callbacks counted unhandled.
- `steam_platform_probe` (only with the SDK, label `slow`: it needs a running
  Steam and shows the account as playing Spacewar; exit 77 is a CTest skip):
  a start as app 481 is `FAILED`; then 480, a second start `READY`, a NULL
  config `FAILED` while staying ready; relay status and connection status
  (a local socket pair) by id, a `CheckFileSignature` call result, a second
  await refused, a cancelled call not delivered; stop; a start whose listener
  stops the module from inside `run_frame`; a fresh start where a listener and
  an await deliver again; hooks (NULL, duplicate and a fifth refused, each
  moment once per hook, `STOPPING` with Steam still callable, a `FRAME` hook
  that stops the module leaves later hooks only `STOPPING`).
  `--simulate-no-client` takes the skip path on purpose.
- `steam_platform_overlay_example` (only with the SDK and the engine, not built
  by default, not in CTest): an engine window that waits for
  `overlay_ready`, opens the friends overlay, waits for the `OVERLAY` event and
  closes itself within 14 s. Exit 0 only when both happened, 2 otherwise, 77
  without Steam.
- `test_steam_net_link` (built wherever `steam_net_link` is, `core`): every
  open answers NULL and `lingering` false without the SDK and, with it, while
  the platform is not started or after a failed start; the config's defaults
  and ranges, the reasons both ways, peer handles and their wrap, connection
  user data, what a received message may be, the keepalive lane, address text
  that names a port, the hold after a close (bounded; extreme inputs that
  would wrap land on the cap), the table of closes in hand (`src/steam_net_link_closes.c`:
  the acknowledgement, the deadline closing with the code, the hold and
  release, the peer leaving first, a full table cutting the close due first,
  an orphaned socket closing with its last close and not before, hosting
  again cutting its closes, forget), the keepalive allowance (the fastest
  honest rate is never refused, a burst is, a long silence earns no more than
  the burst), the certificate
  order (a deadline and a certificate in one frame give up), the event ledger
  (order, CONNECTED before its DISCONNECTED, the first DISCONNECTED kept) and
  the fake values, all without Steam.
- `test_steam_net_link_sdk` (only with the SDK, `core`, no client): the
  SteamID rule against the SDK's own `CSteamID::IsValid`, every field at and
  around each edge in every combination.
- `steam_net_link_contract` (only with the SDK, `slow`, exit 77 skips): the
  17 cases of net-link's contract suite on this transport, host and guests in
  one process over 127.0.0.1, with the cut done by Steam's fake loss.
  `steam_net_link_contract_p2p` is the same executable with `--p2p`: the
  host opens with `steam_net_link_host_p2p` in the contract's block of virtual
  ports, the guests dial this account's own SteamID with
  `steam_net_link_join_p2p`, and REFUSED must name the host. It first waits for
  the relay network (five to seven seconds, past the cases' 3 s connect
  deadline), asking again after a failure. In both modes every CONNECTED a poll
  hands out must have the mode's route: DIRECT over 127.0.0.1, LOCAL over P2P.
  Steam joins a P2P connect to this account inside the process (route LOCAL),
  past the packet layer, and that is a known limit of this check: its fake loss
  cannot cut such a connection, so the two cut cases are skipped (15 of 17
  run); the linger cases finish on the first tick, as nothing waits on a
  network; and the size and unreliable cases never meet a packet. Forcing the
  relay through the test hook still reads LOCAL. The two-account check at the
  end of the epic (`steam_net_link_p2p_check`, two accounts on one PC with a
  VM) covers the real path and the relay.
- `steam_net_link_probe` (only with the SDK, `slow`, 22 cases): an unreliable
  message of `max_unreliable` sent alone leaves in one UDP packet on lane 7 of
  8 by Steam's packet trace and one byte more is TOO_LARGE; a 524288-byte
  reliable message arrives; a full send buffer answers FULL and DROPPED and
  recovers; stats become measured; a raw Steam client that breaks the rules
  seven ways, and a raw host one way, is closed with TRANSPORT, the raw end
  reading 2002 or Steam's own 5002; a guest polls before the frame that would
  bring its "connected" callback and still reads CONNECTED before the host's
  messages; a peer's 50 messages come before its DISCONNECTED when the host
  polls late; a burst of 600 keepalives is consumed by one poll, which
  returns the message behind it, and 3000 more get the raw peer closed with
  2002; the keepalive rides
  the sender's first lane (lane 2 of [1, 1, 0]) and a one-lane guest stays
  connected to it; silence times out within the configured time; address
  text with a port is refused; an idle link sends a handful of packets, not
  one a frame; fake lag shows in the ping and clears; fake loss is gone after
  a stop and a start (Steam's own shutdown clears it; the case records that);
  a link that outlives `steam_platform_stop` reports TRANSPORT once and stays
  inert, and a new start serves new links. P2P, as far as one account shows
  it, run live on SDK 1.65: every bad
  argument refused while ready; a connected IP peer's route is DIRECT or
  LOCAL from both ends, and NONE for no peer, a non-Steam link or a peer that
  left; a second host on a held virtual port is refused, and the port hosts
  again after a destroy, three times; a connect to this account's own SteamID
  ends in exactly one of CONNECTED or DISCONNECTED, with a route LOCAL or
  RELAYED when connected, and prints which (LOCAL, after 5 to 7 s with the
  relay wait); a dial to a virtual port nobody holds reads UNREACHABLE while
  another port is hosted, and the hosted port then connects with route LOCAL;
  a host's `admit` predicate refuses with an app code or REFUSED and then
  admits. Virtual ports belong to the account, so the live tests take blocks of them
  as of UDP ports (`steam_live::virtual_port`, moved by
  `STEAM_LIVE_PORT_SHIFT`). `STEAM_NET_LINK_PROBE_ONLY` and
  `_SKIP` take a part of the case names.
- `test_steam_lobby` (always built, `core`): lobby and member ids, the join
  string (one token, one spelling, the 256-byte cap, an unterminated buffer),
  argv, keys and values, every enter response and member change; without a
  started platform every call refuses, and `launch_lobby` still reads argv.
- `test_steam_lobby_sdk` (only with the SDK, `core`, no client): the id rules
  against `CSteamID`, the constants against the SDK's, every enter response
  and member change by the SDK's own names.
- `steam_lobby_live` (only with the SDK, `slow`, 6 cases): see Lobbies.
- `steam_net_link_closes_live` (only with the SDK, `slow`, 10 cases; filters
  `STEAM_NET_LINK_CLOSES_ONLY` / `_SKIP`): a small close in either role is
  done well under a second; under 10 % loss and 80 ms lag a 160 KB burst,
  close and destroy in either role delivers every message before `lingering`
  turns false, then the code; with everything this process sends dropped,
  `close_wait_s` 1 s ends the wait (still in hand just before it, done within
  it plus the hold), and once the loss is lifted and the guest sends
  something, it reads the code with none of the burst; a peer that
  leaves first ends the close waiting for it in about 0.5 s against a
  `close_wait_s` of 20; two closes in hand on one destroyed host under loss
  both arrive with their own codes; a host close of 480 KB lingers past
  destroy while late guests are turned away within a second; hosting again
  on that port starts at once and the old guest reads its code at once (with
  none of its queue); a destroyed host whose 3.2 MB queue outlasts a 1 s
  `close_wait_s` still delivers its code at the deadline, and the port hosts
  again after it; hosting again right after a destroy gets the port, five
  times in a row; a stop forgets every close in hand.
- `steam_net_link_two_windows` (only with the SDK, `slow`): the test starts
  itself again as guest processes under the same account, in a Windows job
  object that kills them when the test ends on any path: reliable and
  unreliable messages cross on every lane both ways, the guest sees the host
  as the same SteamID, closes with an app code and the host reads it; a guest
  that sends 400 KB, closes, destroys and runs frames while lingering before
  its stop delivers all of it and then its code; a guest that stops Steam with
  its link open reads REMOTE_CLOSE; a guest whose close packet is dropped
  still delivers its code through the hold after the close (with the hold at
  zero the host read TIMEOUT); a killed guest reads TIMEOUT within the
  timeout plus two seconds; a fresh process with a 0.25 s deadline gives up
  within a second, TRANSPORT when its certificate came too late and
  UNREACHABLE when it came in time (watched frame by frame); a fresh process
  with `local_without_proof` on both ends connects before its certificate
  exists; a fresh process whose certificate comes inside a 3 s deadline, with
  nobody hosting, reads UNREACHABLE at the deadline itself (it fails when the
  certificate does not come in time, since the case exists for that branch);
  a host process that sends 400 KB, closes, destroys and lingers before its
  stop delivers all of it and its code to this process.
- `steam_net_link_p2p_check` (only with the SDK, built and never run by
  CTest): the check for two accounts on two machines, below.
- `steam_live_no_client_skips` and `steam_live_no_client_fails_when_required`
  (only with the SDK, `slow`: they run the live executables, though they never
  touch Steam): every live run above on its simulated no-client path exits 77,
  and 1 with `STEAM_PLATFORM_REQUIRE_CLIENT=1`.

Each live test prints one line per case with its time. The live tests host
and dial only inside their own block of 200 ports (`STEAM_LIVE_PORT_SHIFT`
moves every block, for two runs on one machine) and fail when they run out of
it, so CTest may run them at once (`-j4`). `STEAM_NET_LINK_CONTRACT_ONLY` runs the contract cases whose
name contains the text.

A skip is not proof: CTest prints only `Skipped` and exits 0, and the reason
is only in the log (`ctest ... -V` or `--output-junit <file>`). A run that
claims Steam was there sets `STEAM_PLATFORM_REQUIRE_CLIENT=1`, and then a
missing client fails every live run:
`cmake -E env STEAM_PLATFORM_REQUIRE_CLIENT=1 ctest --test-dir <tree> -j4 -R steam -L "core|slow"`.
- `node features/validate_contracts.mjs` checks this contract.

### Two machines over P2P

`steam_net_link_p2p_check` connects two Steam accounts through Steam's
backend and runs a fixed exchange: the connect, the route, the host's
identity, a reliable message on each of three lanes both ways, 50 unreliable
ones checked against their pattern and lane, a 400 KB reliable message there
and back, the stats and the route again, and a close by the host with an app
code. The guest prints PASS or FAIL per step; a route that reads none once
connected fails, and with `--relay` any route but relay fails. Exit 0 means
every step passed, 2 a command line it refused (every number is checked
whole and in its range).

1. Build it with the static runtime for the whole tree, as one binary
   cannot mix runtimes with the feature libraries it links:
   `cmake -S ai_studio/feature_testing/consumer -B <tree> -G Ninja
   -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang
   -DCMAKE_CXX_COMPILER=clang++ -DSTEAMWORKS_SDK_DIR=<sdk>
   -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded`, then
   `cmake --build <tree> --target steam_net_link_p2p_check`. Its imports are
   then KERNEL32 alone (`llvm-objdump -p`); Steam's library is loaded at run
   time.
2. Copy one folder to each machine: the exe, `steam_api64.dll` from the SDK's
   `redistributable_bin/win64`, and a `steam_appid.txt` holding `480`. None of
   it enters git.
3. On each machine, Steam runs and is signed in, each with its own account.
4. Host, in a console window: `steam_net_link_p2p_check --host`. It prints its
   SteamID masked, and writes one line `copy for the guest:  --join <id>`
   (with `--port N` when the port is not 0) to the console device only, so a
   redirected or captured output never holds it; without a console it says
   so and prints only the masked id. Steam's own library prints the account's
   full SteamID once at start (see "The runtime library"): do not share those
   first lines.
5. Guest: `steam_net_link_p2p_check --join <id>`, then again with `--relay`,
   which forces the relay on the guest's side through the test hook. The
   guest's own first lines carry its id from Steam's library too.
6. Host restart check: `--join <id> --watch 60`, then close the host's window
   while the guest watches, and start it again; the guest prints what it reads
   and when.

`--port N` picks another virtual port on both sides.

## Compatibility

`feature.json.version` is exact SemVer. A PATCH fixes behaviour to match this
contract without changing it. A MINOR adds a target, calls, event types, event
fields at the end of the struct or config fields with a zero default that keeps
today's behaviour. A MAJOR changes a call, a status or event meaning, the event
struct layout, a close code on the wire, or what a build without the SDK does.
The internal headers are not part of the contract and change with the feature.

## Extension points

`features/steam_platform/steam_dispatch.h` serves native modules that use
additional SDK interfaces. `steam_dispatch_listen` and `steam_dispatch_unlisten`
manage raw callback handlers by SDK callback ID. `steam_dispatch_await` takes
the handle returned by an asynchronous SDK call and its expected callback ID.
Register the result before the next frame. On an I/O failure the payload can
be null. The handlers run on the game thread, and payload bytes live through
the call. A stopped platform and a build without the SDK reject registrations.

`src/steam_platform_internal.h` is the seam for other translation units of
this feature and its tests; a game never includes it:

- `steam_platform_internal_listen(callback_id, fn, user)`: hear a raw Steam
  callback by its `k_iCallback` during `run_frame`, Steam's struct valid until
  the handler returns. A listener may unlisten or stop from inside; stop takes
  effect after the current callback.
- `steam_platform_internal_await_call(handle, expected_id, fn, user)`: the
  result of one `SteamAPICall_t`, delivered once. Await right after issuing
  the call: a result that completes in a `run_frame` before the await is
  registered is freed as unhandled. A handle already awaited is refused;
  `steam_platform_internal_cancel_call(handle)` forgets one.
- `steam_platform_internal_hook(fn, user)`: two moments, `FRAME` at the end
  of every `run_frame` (work on time, not on a callback) and `STOPPING` inside
  `steam_platform_stop` while Steam can still be called (release what Steam
  allocated, reset what was set process-wide). A hook lasts one start; there
  is no unhook. A `FRAME` hook may stop the module: the hooks after it then
  hear only `STOPPING`.
- Counters (callbacks seen, unhandled, call results, dropped events) and the
  test hooks `steam_platform_internal_simulate_failure` and
  `steam_platform_internal_feed`.

`steam_platform_stop` calls the `STOPPING` hooks, then forgets every listener,
hook and pending call.

The second target is `steam_net_link`, four C++ files built with the SDK and
a stub without it: `src/steam_net_link.cpp` is one link (open, poll, send,
close; it fills `net_link_ops_t`), `src/steam_net_link_module.cpp` is what the
process has once (the registry that routes
`SteamNetConnectionStatusChangedCallback_t`, heard by id, to a link or to a
close in hand; the `FRAME` hook for the guest's wait on the certificate,
keepalives and closes; the fake network), `src/steam_net_link_closing.cpp`
performs the table of closes in hand on Steam (reads Steam's status, makes
the calls the table asks for), and two pure-C files hold every decision that
needs no Steam, compiled into both builds and tested without a client:
`src/steam_net_link_common.c` (config, reasons, handles, user data, verdicts
on received messages, the keepalive lane, the hold after a close, the ledger
of events poll owes with their order) and `src/steam_net_link_closes.c` (the
table of closes in hand on opaque handles with time passed in, and the order
of the certificate wait). The poll loop itself
stays in the C++ file: it interleaves the ledger with Steam's fetches (what
was fetched goes first, a peer's connection is drained before its
DISCONNECTED, then the poll group). Only the C++ files include Steam's headers. They never cache
`SteamNetworkingSockets()`, whose pointer changes across a stop and start,
never call `ISteamNetworkingSockets::RunCallbacks` and never set the
library's function-pointer callbacks. P2P (`CreateListenSocketP2P`,
`ConnectP2P` to a SteamID) is a second pair of opens on the same link code;
lobbies and invitations (`steam_lobby.h`) hear their callbacks and call
results through the same internal API. Install: [INSTALL.md](INSTALL.md).
