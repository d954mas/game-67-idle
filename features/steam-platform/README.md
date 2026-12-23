# Steam platform

## Purpose

The process's connection to Steam behind pure C headers. A build without the
Steamworks SDK compiles, links and plays solo with the same calls. The second target,
`steam_net_link`, is a `net-link` transport on Steam's networking sockets: by IP address,
or P2P by the host's SteamID.

Who plays, and the way in through a lobby, belong to `coop-net` (`coop_lobby.h`).
`features/steam-coop-lobby` binds the two. Achievements are not here.

## Public surface

- `steam_platform.h`: start, one call a frame, the overlay, the signed-in account.
- `steam_lobby.h`: friends-only lobbies, their data, invites and join requests.
- `steam_net_link.h` (target `steam_net_link`, present where the consumer added
  `features/net-link` first): opens links; the rest is `net_link.h`.
- `steam_dispatch.h`: raw Steam callbacks and asynchronous call results for a native
  module that uses other SDK interfaces.

The headers are the contract. Every call comes from the thread that called
`steam_platform_start`, and nothing in Steam calls the game back: callbacks arrive inside
`steam_platform_run_frame`.

### Ways to end up solo

None of them shows a dialog. The game gets a status and a message for its log, and every
other call does nothing.

| Situation | `steam_platform_start` answers |
|---|---|
| Built without the SDK | `NO_SDK` |
| Steam is not running or cannot be reached | `NO_CLIENT` |
| Steam's runtime library is missing beside the executable (Windows) | `FAILED`, naming the file |
| No Steam installed | `FAILED` with Steam's text (seen on Linux) |
| Outdated client, account without the app, another app in `steam_appid.txt` | `FAILED` with Steam's text |

A game treats every answer but `READY` and `RESTARTING` as solo.

`restart_through_steam` is the exception. A release build started outside Steam gets
`RESTARTING` and must exit at once. By Steam's documentation this also launches a Steam
client that is not running.

### The SDK and its licence

The SDK never enters git, neither headers nor binaries. The root `.gitignore` refuses stray
`steam_appid.txt`, `steam_api*.dll`, `steam_api*.lib` and `libsteam_api.*`. Only the runtime
libraries from `redistributable_bin` may leave the developer's machine, beside the
executable. The code needs SDK 1.58 or newer; 1.65 is the one built and run here.

### The runtime library

On Windows `steam_api64.dll` is delay-loaded, so a game without it still reaches `main`.
On Linux and macOS the system loader needs the library before the program runs, and
`steam_platform_deploy` sets a run path beside the executable. macOS has not been built.
The Windows shim uses the SDK's C++ interfaces, so it needs MSVC or clang targeting MSVC.

Valve's library prints two lines at each start on Windows, one with the account's full
SteamID. Mind them in shared logs.

### Development on AppID 480

Until a game has its own app it runs as Spacewar, AppID 480, through a `steam_appid.txt`
beside the executable. The account then appears as playing Spacewar. Lobbies on 480 are
shared with every developer in the world, and the game's own achievements and store data
are absent.

### The Steam link

Facts measured on SDK 1.65 that the header does not hold:

- Steam packs the messages of one flush into packets. An unreliable message behind other data
  may be split, and is lost when either packet is. At 30 % loss a 1200-byte message arrived
  0.72 of the time alone and 0.47 behind a 400-byte one.
- Steam sends a close once and does not repeat it. A peer that sends nothing after the close
  packet was lost reads `TIMEOUT`. That is why a close is held for a moment
  (`steam_net_link_lingering`).
- Steam's own linger is not used. A lingering connection dies silently with its listen socket
  or the platform.
- Two windows of one account see the same SteamID. Two processes of one account never connect
  over P2P; they meet by IP on 127.0.0.1.
- `net_link_set_rate` fixes a connection's send rate. Steam does not estimate the channel;
  `coop_rate` of `coop-net` does.

## Validation

```powershell
cmake --build ai_studio/feature_testing/consumer/build/feature-verify --target test_steam_platform test_steam_net_link test_steam_lobby
ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify -R "^test_steam" --output-on-failure
```

With the SDK, in a tree of its own:

```powershell
cmake -S ai_studio/feature_testing/consumer -B ai_studio/feature_testing/consumer/build/feature-verify-steam -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug -DSTEAMWORKS_SDK_DIR=<sdk>
cmake --build ai_studio/feature_testing/consumer/build/feature-verify-steam --target test_steam_platform test_steam_platform_dispatch steam_platform_probe test_steam_net_link test_steam_lobby test_steam_lobby_sdk steam_lobby_live steam_net_link_contract steam_net_link_probe steam_net_link_closes_live steam_net_link_two_windows
cmake -E env STEAM_PLATFORM_REQUIRE_CLIENT=1 ctest --test-dir ai_studio/feature_testing/consumer/build/feature-verify-steam -j4 -R "steam" -L "core|slow" --output-on-failure
```

The `slow` tests need a running Steam client and show the account as playing Spacewar. Without a
client they are skipped, and a skip proves nothing: `STEAM_PLATFORM_REQUIRE_CLIENT=1` turns it
into a failure. They dial only inside their own block of 200 ports; `STEAM_LIVE_PORT_SHIFT` moves
the block for a second run on one machine.

`steam_platform_overlay_example` opens a window, asks for the overlay and exits 0 only when it
showed.

One account cannot show an accepted invite, "Join Game" from a friend's list, an owner change made
by Steam, or a P2P route other than `LOCAL`. These need two accounts.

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

## Extension points

A native module that needs other SDK interfaces registers its handlers through
`steam_dispatch.h`. Keep SDK structures inside that module, register a call's result right after
issuing the call, and unregister handlers before their owner goes away.
`src/steam_platform_internal.h` is for this module and its tests; a game never includes it.
