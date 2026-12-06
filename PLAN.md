# Dirt Town dedicated server: plan

## Context

Dirt Town multiplayer only works while one player hosts from their own copy of the game. When that player quits, everyone gets "THE HOST HAS LEFT" and the session ends. The goal is an always-on server that players can join with no player acting as host.

Decisions from the user:

- The server runs on a **Linux box with a GPU**.
- The server runs **without Steam**. Players install a **client mod** to connect to it by IP.
- The first build includes all four extras: **admin console**, **hidden server player**, **client server browser** and **raised player cap**.

## What the game does today (static review of the shipped files)

Sources: REA `inspect_pe_imports` on `dirttown.exe`, REA `inspect_native_exports` on `steam_api64.dll` (evidence `ev_83027d35…`), string extraction from the exe, and `THIRD-PARTY-LICENSES.md`.

- **Engine.** A custom C++ engine ("dig"), built with GCC/libstdc++ for Windows. It uses SDL3 GPU on D3D12 (the `shaders/*.dxil` files) and Jolt Physics. The soil, grain, water and snow simulation runs in **GPU compute shaders** (`g_solve`, `water_flow`, `apply_events`, `scatter_edits`, …). No anti-cheat was found.
- **Transport is Steam only.** The game imports 72 functions from `steam_api64.dll`. Networking goes through `ISteamNetworkingSockets` v012: `CreateListenSocketP2P`, `ConnectP2P`, `SendMessages`, `ConfigureConnectionLanes`, `RunCallbacks`, and the global status callback. It also uses `ISteamNetworkingUtils` (relay, config) and Steam lobbies (`CreateLobby`, `JoinLobby`, `Get/SetLobbyData`). Steam callbacks are read with `SteamAPI_ManualDispatch_*`. The exe imports no `ws2_32` and no game-server API.
    - `steam_api64.dll` **does export** `ConnectByIPAddress`, `CreateListenSocketIP`, `GetIdentity`, `RequestLobbyList`, `SteamInternal_GameServer_Init_V2` and the game-server sockets accessor. The game doesn't import them, but a mod can look them up with `GetProcAddress`.
- **Topology: a full peer-to-peer mesh with an authoritative host.** Every peer runs its own copy of the GPU simulation. Each peer owns the machines it drives. The host decides world events: shop, missions, tow chains, rocks, trees, storm and snow, races and the owners table. Joiners "ask the host" and the host "answers".
    - Peers also dial each other. When two players can't link directly, the host relays between them (`players %d and %d unlinked, relaying between them`).
    - Soil and water consistency works by joiners sending block hashes to the host. The host answers with records, so the design already tolerates GPU results that differ slightly between machines.
- **Wire.** About 50 message kinds: `hello welcome need owners state tick cells records handover take ghosts block wreck roster bye rest ping pong hash water meet loose_pose … machine_ask … line_pull`. Payloads are deflate-compressed and fragmented. There are three lanes (control, bulk, fast). Rates are tuned in `data/net.toml` (`ghost_hz`, `diff_hz`, `state_hz`, `steam_send_kbs`, `allow`, …).
- **Join flow.**
    1. The joiner enters the lobby, reads the `host` SteamID from it, and leaves the lobby.
    2. It calls `ConnectP2P` to the host. The two sides exchange `hello` and `welcome`, checking the network version, data stamp, recipe stamp and player cap (`the game is full`).
    3. The host sends its site file "over the wire". The joiner then asks for soil records block by block and syncs to the host's clock.
    - The joiner can **reconnect** if its link to the host drops. There is **no host migration**.
- **Entry points.** A release build accepts only `--version`, `+connect <steamid>` and `+connect_lobby <id>`. The join box accepts "a join link or a Steam id".
    - The dev flags are compiled in but refused by a release check (`a release build takes --version, +connect and +connect_lobby alone`). They include `--host`, `--join`, `--offscreen` ("hidden window, nothing presented, audio to the dummy device"), `--headless`, `--load-save`, `--fresh` and `--hello-from`.
- **The link mask is 8 bits** (`linked 0x%02x`). That suggests a hard ceiling of 8 peers.

**Conclusion.** A from-scratch server is not workable, because the host must run the full GPU soil and water simulation and the physics. The dedicated server will therefore be **the real game running as a headless host**, with a replacement `steam_api64.dll` that runs it without Steam. Clients reach it over UDP through a small client mod. Client-to-client links keep using normal Steam P2P.

**Later (2026-12-06): no GPU or screen needed.** The shim now turns on the game's own offscreen mode, stops it drawing, paces it at 30 frames a second and opens the hosted site straight from start-up (ledger Q4, Q10). Only the simulation's compute work is left, and Mesa's llvmpipe runs it on about 4 CPU cores. A web manager (`deploy/manager/`) runs the server and changes its site and settings, so neither VNC nor the menus are needed.

## Design

```
 Linux box (GPU)                                           Player PCs (Steam)
 ┌─────────────────────────────────────────┐              ┌──────────────────────────────────┐
 │ Wine/Proton + vkd3d-proton + Xvfb       │   UDP 27015  │ dirttown.exe (unmodified)        │
 │ dirttown.exe --offscreen --host <site>  │◄────────────►│  + version.dll  (dtclient mod)   │
 │  + steam_api64.dll = dtserver shim      │  (GNS wire)  │    ConnectP2P(serverId) →        │
 │     ├ fake Steam (user/lobby/dispatch)  │              │    ConnectByIPAddress(ip:port)   │
 │     ├ ISteamNetworkingSockets → open-   │   UDP 27016  │    server browser / MOTD         │
 │     │  source GameNetworkingSockets     │◄────────────►│                                  │
 │     ├ patches: CLI gate, hide player 0, │  info query  └──────────────────────────────────┘
 │     │  player cap                       │                    ▲ client↔client links stay on
 │     ├ admin console (stdin), autosave   │                    ▼ real Steam P2P (or host relay)
 │     └ info/query responder              │
 └─────────────────────────────────────────┘
```

- **Server identity.** The shim reports a fake server SteamID64 that **encodes the IPv4 address and port**, with a marker in the universe and type bits. Any client with the mod can then decode a `+connect <id>`, a pasted ID, or a Steam rich-presence "Join game" without a lookup table. If reverse engineering shows the game rejects that ID shape, fall back to an individual-type ID plus a `servers.toml` map.
- **Main-thread hook with no game reverse engineering.** The game calls `SteamAPI_ManualDispatch_RunFrame` every frame. The shim owns that function, so it is the tick for the autosave timer, console commands and patch checks.
- **Server/mod side channel.** The server shim and the client mod share every connection. Frames marked with a magic prefix are taken out in `ReceiveMessagesOnConnection` before the game sees them, which carries MOTD, broadcast and kick reasons. The wire table has no chat kind, so this is the only way to "say" things.

## Phases

### 0. Tooling (prerequisite)

- REA's Ghidra provider is unavailable because the running REA server sees `JAVA_HOME` = JDK 21. The earlier REA setup session pointed `~\.claude\settings.json` at JDK 25 and Ghidra 12.2 in `C:\Tools`. **Restart Claude** so REA starts with JDK 25, then confirm with `binary_session`.
- Raise `ghidra.startup_timeout_ms` with `update_analysis_settings`, because the exe is 31 MB. Open `dirttown.exe` with `open_binary`. Export an evidence bundle so later sessions can reuse the analysis.
- Create a new git repo **outside the Steam library** (proposed `D:\dev\dirttown-dedicated`). Toolchain: C++20, CMake, clang-cl, and vcpkg (`minhook`, `gamenetworkingsockets` with OpenSSL, `tomlplusplus`). Add Steamworks SDK 1.59 headers for the flat-API signatures and struct layouts. They are downloaded from partner.steamgames.com and not committed.

### 1. RE ledger (`docs/re-ledger.md`): answer each question with REA evidence and an AOB signature

Each question lists what its answer unblocks.

1. **Net wrapper:** who calls `ConnectP2P` and `CreateListenSocketP2P`, the virtual port, the lane setup, how frame headers and fragments are built, and how `GetConnectionInfo().m_identityRemote` is used (`a link from %s says it is player %d`). _Unblocks the shim and the client mod._
2. **Mesh dialing rules:** whether the host ever dials a joiner (rather than the joiner dialing the host), plus the reconnect and simultaneous-dial paths. _Decides what the shim's server-side `ConnectP2P` must do._
3. **SteamID checks** in the `+connect` and paste-box parsers (`that is not a join link or a Steam id`). _Decides whether the ID encoding can be used._
4. **CLI release gate** and what `--host`, `--offscreen` and `--load-save` do. Does the host path need a lobby callback before it listens? _Decides the server launch line and the gate patch._
5. **Save routine:** when the host saves, where saves live (under Wine they map into the prefix), and how to call a save from the tick. _Needed for autosave and a clean stop._
6. **Local player 0:** how its figure spawns, and how its `state` and `ghosts` are sent. _Needed to hide the server player._ Answered: `docs/re-ledger.md` Q6.
7. **Player cap:** the constant behind `the game is full` and the sizes of the roster and link mask. _Gives the safe ceiling for the cap patch, probably ≤ 8._
8. **Client UI:** where the statically linked ImGui 1.92.9 functions are (`Begin`, `End`, `Text`, `Button`, `Render`), found with REA `match_native_functions` against an ImGui build from the same compiler. Also the function that `+connect` and "Join" call. _Needed for the in-game browser._
9. **Steam calls on the host path:** every Steam call and callback on host startup and play. _Defines how complete the fake-Steam layer must be._

### 2. Interop spike (go/no-go before building)

Test whether **open-source GameNetworkingSockets** and **Steam's built-in copy** can talk over plain UDP. Use a small GNS listen server, with identity set to the fake SteamID and `IP_AllowWithoutAuth=2`. Use a small client on real `steam_api64` (AppID 480 is fine for the test) calling `ConnectByIPAddress` with `IP_AllowWithoutAuth=2`. Check four things:

- The connection comes up.
- The lanes and message sizes work.
- Each side sees the identity it expects.
- The real-time status values are sane.

Also check that the struct layouts match between SDK 1.59 and the GNS headers (`SteamNetworkingMessage_t`, `SteamNetConnectionInfo_t`, the real-time and lane status structs) with `static_assert`s.

**If the spike fails:** keep the same shim shape, but put Steam's own networking on the server through an **anonymous Steam game-server login** (`SteamInternal_GameServer_Init_V2` and `SteamGameServerNetworkingSockets`). That needs only the redistributable steamclient and no account that owns the game. Clients still call `ConnectByIPAddress`.

### 3. Server shim: `dtserver` (built as `steam_api64.dll`, Windows x64, runs under Wine)

- **Exports:** all 72 functions the game imports. Group them as follows:
    - **User, Friends, Utils, Apps:** fixed values. `GetSteamID` returns the encoded ID and the persona name is the server name. `GetAppID` returns 5275590. `GetAppBuildId` returns the build from the installed manifest, so the version check matches clients. Overlay, rich presence and achievement calls do nothing.
    - **Matchmaking:** an in-memory fake lobby that queues `LobbyCreated` and `LobbyEnter` callbacks.
    - **UGC:** reports no subscribed items. Workshop sites are copied to the server as local site folders.
    - **ManualDispatch:** a callback queue plus a store of results for async API calls.
    - **NetworkingSockets and Utils:** forwarded to GNS.
        - `CreateListenSocketP2P` becomes `CreateListenSocketIP` on the configured port.
        - `ConnectP2P` follows the rule found in RE question 2. It either fails cleanly, which lets the game's own relay path take over, or it maps to a known client's address.
        - `InitRelayNetworkAccess` does nothing.
- **Patches:** an AOB scanner plus MinHook. Each patch checks its signature and fails loudly with the game's build ID when the signature is missing.
    1. Open the CLI release gate.
    2. Hide or park player 0, based on RE question 6.
    3. Set the player cap from config, clamped to the ceiling found in RE question 7.
- **Server loop**, run from the `RunFrame` hook:
    - Autosave every N minutes using the save routine from RE question 5.
    - Graceful stop: save, then send each client a side-channel "server restarting" message, then quit.
    - A ban list enforced when connections are accepted, so the game never sees a banned client's connection.
- **Admin console** (a stdin thread feeding a main-thread queue):
    - `status`, `players` (connection table with game names, ping and loss), `kick <p> [reason]`, `ban` and `unban`
    - `save`, `say <msg>` (side channel), `motd`, `stop [secs]`, `cap <n>`
- **Info responder** on its own UDP port. It returns JSON with the name, site, player count and cap, network version, build and the encoded ID, for the server browser.
- **Config:** `dtserver.toml` holds the name, site, save directory, ports, autosave interval, cap, MOTD and ban file. Logs go to the console and a rotating file.

### 4. Client mod: `dtclient` (a `version.dll` proxy in the game folder)

- **Loading:** it forwards the 3 `VERSION.dll` functions the game uses to the system DLL. It also hooks the exe's `steam_api64` IAT entries, so it needs no game code reverse engineering for the core path.
    - `ConnectP2P(identity)`: when the ID carries the server marker, it calls `ConnectByIPAddress` (looked up with `GetProcAddress`) with `IP_AllowWithoutAuth=2`. It returns that connection handle, so sends, receives, lanes and status keep working unchanged.
    - `GetConnectionInfo`: if the GNS identity on that connection comes back as an IP address, report the expected server SteamID instead.
    - `ReceiveMessagesOnConnection`: takes out side-channel frames for MOTD, broadcasts and kick reasons.
- **Server browser:**
    - **Step A:** `servers.toml` plus a small external launcher that queries info ports and starts `steam://run/5275590//+connect <encodedId>`.
    - **Step B:** an in-game ImGui panel in the Join menu, using the functions from RE question 8, with a list, live status and a Join button. Side-channel messages show as toasts.
    - **As built:** the browser is part of dtclient. It is a panel the mod draws over the game window (F7), not an ImGui window, so it needs no game code mapped and survives game updates. Its **JOIN** hands the game a Steam join request through the dispatch imports (ledger Q8). Step A's launcher is gone.
- **Install:** drop `version.dll` and `dtclient.toml` into the game folder. Steam's "verify files" leaves extra files alone. Uninstall by deleting them.

### 5. Linux deployment

- **Runtime:** Proton-GE through `umu-run`, or Wine ≥ 9 with vkd3d-proton ≥ 2.12, which supplies `d3d12` and `d3d12core`. Run under Xvfb. Use the NVIDIA proprietary or Mesa RADV Vulkan driver.
- **Game files:** copy the exe, `data.pack`, `shaders/` and the shim into a server folder. Get them through SteamCMD (`@sSteamCmdForcePlatformType windows`, `app_update 5275590`, logged in as the owning account), or rsync them from a Windows install. **The server must be updated whenever the game updates.** Otherwise the game refuses joins with "another version of the game".
- **Service:** a `systemd` unit with `Restart=always` and graceful-stop support (`ExecStop` sends `stop`). Rotate saves and back them up. Open UDP 27015 (game) and 27016 (info) in the firewall.
- **Later:** an optional Docker image built on the NVIDIA container toolkit.

### 6. Hardening

- On an update, a missing patch signature disables only the feature it belongs to. The core can keep running through the shim, because it needs no patches. Write a runbook for refreshing signatures with REA (`find_changed_behavior` and `compare_functions` between builds).

## Proposed repo layout

```
dirttown-dedicated/
  CMakeLists.txt  vcpkg.json
  common/   aob.cpp hook.cpp steamid_codec.cpp sidechannel.cpp log.cpp
  server/   exports.def steam_fake/*.cpp net_gns.cpp patches/*.cpp console.cpp autosave.cpp query.cpp config.cpp
  client/   version_proxy.cpp iat_hooks.cpp connect_redirect.cpp ui_imgui.cpp
  spike/    gns_server.cpp steam_client.cpp
  deploy/   linux/run.sh  dtserver.service  Dockerfile
  docs/     re-ledger.md  runbook.md
```

## Risks

- **GNS interoperability** (phase 2) is the biggest unknown. The fallback is the anonymous Steam game-server login.
- **GPU under vkd3d.** The simulation may give slightly different results or run slower. Watch the game's own `sync_*` and `hashes_*` counters and `net_minute.txt`, plus the host lag (`%d ms behind`).
- **Updates:** each game update means updating the server files and checking signatures.
- **Ownership:** the server runs without Steam's ownership check. Run it from a legitimately owned copy, never distribute game files, and consider asking the developer (Dirt Town Discord) for support or blessing.

## Verification

1. **Spike:** the GNS server and Steam client connect, exchange messages on 3 lanes, and report the expected identities and stats.
2. **Local loop on this Windows PC:**
    - Run the server from a separate game-folder copy with the shim, using `--offscreen --host <site>`.
    - Run the client from Steam with `dtclient`, using `+connect <encodedId>`.
    - The client log shows `net: joined … as player 1`.
    - Play for 10 minutes and check that `own_sync` and `records` settle.
    - Check the server player is invisible, autosave files update, and `kick`, `ban`, `say` and `stop` work.
    - Restart the server and confirm the session resumes from the save.
3. **Second client** on another PC: client-to-client Steam P2P links form, or the host relay reports in the net graph. Test the cap patch by filling the session.
4. **Linux:** repeat steps 2 and 3 against the Linux server over the internet. Leave a 24-hour soak running with autosave and restarts, and compare the net counters with a normal player-hosted session.
5. **Update drill:** run the shim against a changed exe. Patches must report missing signatures cleanly, and the shim-only core must still host.
