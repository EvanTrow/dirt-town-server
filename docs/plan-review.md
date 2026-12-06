# Plan review

A review of `PLAN.md` against the shipped game (build 27140130, version 0.1.0, commit `32f1c090b71d`), done on 2026-12-05. The evidence is in [re-ledger.md](re-ledger.md). Ghidra was still unavailable (REA's server saw JDK 21), so the RE was done with capstone over `dirttown.exe` directly.

## Findings that change the plan

### 1. The CLI release gate cannot be "opened": the dev parser is not in the release build

The plan's server launch line is `dirttown.exe --offscreen --host <site>`, made possible by a patch to the release check. The release `main` (`0x141ad0d00`) has no dev-flag parser to unlock:

- Its argument loop compares only `--version` (9 bytes), `+connect` (8) and `+connect_lobby` (14).
- Any other argument prints `%s: a release build takes --version, +connect and +connect_lobby alone` and exits with code 2.
- The `--host`, `--offscreen`, `--load-save` and other dev-flag strings survive only inside validation messages.

**Change:** hosting has to start from inside the running game.

- **Now:** an `[autohost]` input script. The shim posts key and click events into the game window until the game opens its listen socket. The shim sees that happen in `CreateListenSocketP2P`.
- **Later:** call the hosting path directly. The candidates are the window loop `0x1407a5060`, which calls the session start `0x140b352a0`, which calls the host start `0x140b1c510`. The host start sets up the Steam transport, prints `net: hosting on Steam as %llu` and creates the lobby.

`--offscreen` is not needed either way, because Xvfb provides a display.

**Consequence:** a restarted server can't resume a save from the command line (`--load-save` is gone too). Resuming has to come from the menus (the input script) or from the save/load path once it is mapped (ledger Q5).

### 2. The player cap is 4 including the host, so hiding the server player costs a seat

The host's hello handler turns a joiner away with `cmp r8d, 3; jg <the session holds %d players>`, and the message is printed with the constant 4.

- A player-hosted game seats the host plus 3 joiners.
- A dedicated server whose own seat is hidden would seat only 3 real players.

**Change:** the cap patch is required, not one of the extras. The default config raises the cap to 5, which is 4 players besides the server.

- The patch rewrites the compare's immediate. Its signature is unique in this build.
- Above 4 is experimental. The 8-bit link mask suggests per-peer arrays of 8, but arrays sized 4 elsewhere are not ruled out.
- The patch is clamped to 8.

### 3. The join box takes exactly 17 decimal digits, which settles the ID scheme

The parser at `0x140b346c0` rejects any input whose length isn't 17 or that contains a non-digit. It does no other SteamID check before storing the ID.

- **Chosen scheme:** universe 1, type 3 (game server), with a marker nibble `0xD` that encodes the IPv4 address and port. It always encodes to 17 digits. For example, `127.0.0.1:27015` is `89343598289485825`.
- **Rejected alternative:** an individual-type ID that carries the IP address in the account bits. Those values are real players' accounts, so a mod that hooks `ConnectP2P` would hijack dials to real people.

### 4. GameNetworkingSockets can be loaded at run time, so the shim needs no GNS SDK

GNS exports the same flat `SteamAPI_ISteamNetworkingSockets_*` functions as Steam. The shim binds them with `GetProcAddress` from `GameNetworkingSockets.dll` next to the exe.

- The shim builds with MSVC alone. vcpkg, protobuf and OpenSSL are only needed to produce that one DLL.
- The DLL must come from the overlay port in `deploy/vcpkg/ports`, not stock GNS (finding 6).
- A missing DLL degrades cleanly: the game runs, hosting fails, and the log says why.

### 5. Players' identities need a fallback

A player's Steam-signed certificate may not verify under open-source GNS. If GNS reports the remote identity as an IP address, the game would see no SteamID for that joiner.

**Change:** the shim gives such players a marker SteamID (`0xE` + their address), so the game always sees a SteamID.

- Other players who try a Steam P2P link to that ID will fail, and the game's existing host relay takes over (`players %d and %d unlinked, relaying between them`).
- The interop test didn't take this path: GNS reported the player's SteamID from their Steam cert (finding 6).

### 6. Interop test: Steam reaches open-source GNS after a small GNS patch

`tests/spike.cpp` ran the shim with GNS 1.6.1 as the server. Real Steam (`ConnectByIPAddress`, AppID 480, as the plan allows) was the client.

Stock GNS refused every handshake: `Cert is not authorized for appid 0, only 480`. Steam certs are bound to the client's app. Open-source GNS keeps an app ID internally (`CSteamNetworkingUtils::SetAppID`) but no public function sets it, so it stays 0.

**Change:** a vcpkg overlay port (`deploy/vcpkg/ports/gamenetworkingsockets`) adds one export, `GameNetworkingSockets_SetAppID`. The shim calls it with `[steam] app_id` before `GameNetworkingSockets_Init`. If the export is missing, the shim logs a warning.

With the patched DLL, everything worked over loopback:

- **Connection:** connected, with three lanes configured on both ends.
- **Messages:** 17-byte messages on each lane and a 60 KB message all came back.
- **Side channel:** the Welcome (name, MOTD) reached the client.
- **Identity:** the server saw the player's real SteamID (identity type 16), so the address-marker fallback (finding 5) wasn't needed.

**Caveat:** open-source GNS has no Valve root CA built in (`STEAMNETWORKINGSOCKETS_HARDCODED_ROOT_CA_KEY` is not defined). The server therefore can't verify a client cert's signature. `IP_AllowWithoutAuth=2` accepts it anyway, so a modified client could claim any SteamID.

- IP bans hold.
- SteamID bans and SteamID-based admin trust can be spoofed.
- Fixing this means building GNS with Valve's CA key and checking the cert's signature.

### 7. Smaller corrections

| Plan item | Problem | Done instead |
|---|---|---|
| Admin console on stdin | A Windows GUI process launched outside a console has no stdin, and systemd's `ExecStop` can't type into a service's stdin. | stdin when there is one, plus a loopback TCP console (`control_port`, optional password) and `deploy/linux/dtctl`. `kill` works even when the game's loop is stuck. |
| `kick` closes the connection | GNS sends no callback for a connection closed locally, so the game would keep a dead peer. | Send the reason over the side channel, close the GNS connection, then give the game a synthetic `ClosedByPeer` event. |
| `players` shows game names | Reading names needs wire RE. | The client mod sends its Steam persona name in its side-channel hello. Players without the mod show as "(no dtclient)". |
| Toasts in an ImGui panel | Needs ImGui RE (Q8). | A click-through topmost overlay window. It works in windowed and borderless play; exclusive fullscreen may hide it. |
| Info responder | A small UDP request answered with JSON is an amplification vector. | Requests must be padded to 256 bytes, responses are capped at 1000 bytes, and each address is rate-limited. |
| In-game join | The ImGui server panel (step B) needs RE. | The game's own Join box already accepts a server ID (finding 3). Later the browser moved into dtclient as a panel over the game window (F7), not an ImGui window, so no ImGui functions need mapping. Its **JOIN** hands the game the Steam join request it already accepts at the main menu (ledger Q8), and the separate `dtbrowser.exe` was removed. |
| Server saves in `%APPDATA%` | A server on a machine that also runs the game shares its data home. This happened during testing: the test server wrote over the running game's `dirttown.log`, which was backed up and restored. | The shim redirects the exe's `SHGetFolderPathW(CSIDL_APPDATA)` to `serverdata\` next to the exe. Saves, settings and logs stay with the server. |
| version.dll proxy forwards 3 functions | Other DLLs in the process (drivers, the overlay) resolve `version.dll` from the game folder too. | All 16 documented exports are forwarded. |
| MinHook, tomlplusplus, vcpkg | No CMake, clang-cl or vcpkg on the build machine. The patches are plain byte patches and IAT swaps. | No third-party code. A small TOML reader, MSVC with CMake + Ninja. |
| Repo at `D:\dev\dirttown-dedicated` | The user created `D:\git\dirt-town-server`. | Used that folder. |
| Steamworks SDK headers | Behind a partner login. | The 15 structs the shim touches are declared in `common/steam_types.h`, and `static_assert`s pin their sizes to SDK 1.59 / GNS 1.4 layouts. |

## Still open (unchanged from the plan, now with addresses)

- **Q2** Does the host ever dial a joiner? The shim fails such a dial asynchronously, the way an unreachable peer would. Watch the log for `the game dialed`.
- **Q5** The save routine, needed for autosave, a clean stop and resuming after a restart.
- **Q6** Hiding the server's own figure. Answered and patched (`hide_server`). A joining player confirmed that the figure and name tag are gone.
- **Q8** The join call: answered (a Steam join request at the main menu). The ImGui functions are no longer needed: the in-game browser is the mod's own panel.
- **In-game join.** The transport works (finding 6). Next is the real game, with the mod, joining the real server (runbook step 1).
- **GPU in Docker.** `deploy/docker` runs the game to its main menu on an Intel Arc A770 under Unraid. That needed two Mesa settings for presenting on Xvfb (README, "Docker").
  - **Not yet tested:** NVIDIA, and a session with players. Frame time and GPU load while hosting are unknown.
  - **Plan risk:** the plan's "GPU under vkd3d" risk still stands. The main-menu backdrop's 60 ticks took 35 s on the Arc, on every start including ones with a warm shader cache. On Docker Desktop's CPU fallback the same step took 18 s.
  - **Suspects:** Mesa's CPU-copy presentation, or Arc's vkd3d-proton performance.
  - **Next:** measure the tick rate while hosting before relying on this GPU.
