# Dirt Town dedicated server

An always-on Dirt Town server. No player has to host, so the session doesn't end when someone quits.

The server is the real game, running as host with a replacement `steam_api64.dll` (**dtserver**) that runs it without Steam, without a screen and without a GPU, and takes players over plain UDP. A web page (**dtmanager**) runs it and changes its site and settings. Players install a small mod (**dtclient**, a `version.dll` in their game folder) and join from the server browser the mod draws in the game (**F7**), or by server ID. Links between players still use Steam.

- The plan is in [PLAN.md](PLAN.md).
- The review of that plan, and what changed because of it, is in [docs/plan-review.md](docs/plan-review.md).
- The reverse-engineering evidence is in [docs/re-ledger.md](docs/re-ledger.md).
- Operations are in [docs/runbook.md](docs/runbook.md).

## Status

| Part | State |
|---|---|
| Fake Steam layer: all 72 imports, user, lobby, stats, UGC, manual dispatch | Done. The game starts on it, reaches the main menu and exits cleanly. |
| Data folder redirect (`serverdata\`) | Done and tested. |
| Player cap patch (default 5 seats = 4 players + the server) | Done. The signature matched and the patch applied in build 27140130. Caps above 4 are experimental. |
| Admin console (stdin + loopback TCP): status, players, kick, ban, unban, say, motd, cap, hide, patches, json, stop, kill | Done. Tested without players. |
| Info responder (UDP, padded queries, rate-limited) | Done and tested. |
| GNS networking: listen by IP, ban filter, identity mapping, kicks, side channel | Tested with `dt_spike`: real Steam's `ConnectByIPAddress` → the shim on GNS 1.6.1. It connected, used three lanes, echoed a 60 KB message, sent the Welcome, and saw the player's SteamID. Needs the GNS patch in `deploy/vcpkg/ports`. SteamID bans can be spoofed (plan review, finding 6). |
| Client mod: ConnectP2P → ConnectByIPAddress, identity rewrite, side channel, toasts | Done. A player joined the Docker server over the LAN, and a local server from the in-game browser's **JOIN**. It loads and stays off in a server install. |
| Docker image (Wine 11 + vkd3d-proton + DXVK dxgi + Xvfb, NVIDIA or AMD/Intel GPU) | Runs on an Intel Arc A770 (Unraid 7.3, Mesa 25). The game reaches the main menu and its GPU ground probes match the CPU. The console, the LAN browser query and `docker stop` (12 s, exit 0) work. NVIDIA is untested. It hosts on its own after a restart, and a LAN player has joined. |
| In-game server browser (F7): list, query, mods check, JOIN, Copy ID | Done (ledger Q8). Opened, added a server, saw the mods match and joined it from the main menu, on Windows. Not tried under Proton or on Steam Deck. |
| Host a site from start-up (`[host]`) | Done (ledger Q4). The shim fills in the window loop's own site, save and host arguments, so the game opens the site and hosts it with no menus. `[autohost]` (recorded menu clicks) stays for a server with no `[host]` site. |
| Headless: no screen, no GPU (`[render]`) | Done (ledger Q10). The game's own offscreen mode, its draw calls turned off, 30 frames a second. Mesa's llvmpipe runs the simulation of Flower Hill on about 4 CPU cores and 5 GB of memory, holding 60 ticks a second. Valley, a much bigger site, manages only about 9 ticks a second on the CPU, so big sites need a GPU. A full session with players on llvmpipe has not been played yet. |
| Web manager (`deploy/manager/`, Docker's default) | Runs and restarts the server; picks the hosted site and save; edits every `dtserver.toml` setting and the game's own settings; saves (download, upload, restore backups); players, bans, console, logs. |
| Hide the server's player (`hide_server`, console `hide on\|off`) | Done (ledger Q6). The server's figure stays stowed, like a player sitting in a machine. A joining player sees neither the figure nor its name tag. |
| Saves | The game saves the hosted site every 5 minutes and as it closes (ledger Q5). `[host] save` picks the save it opens. A console `save` on demand waits on RE. |

## Build

Needs Visual Studio 2022 or later with the C++ x64 tools, plus CMake and Ninja on `PATH`.

```powershell
.\build.ps1
```

Outputs in `build\`:

- `steam_api64.dll`: the server shim
- `version.dll`: the client mod, with the in-game server browser
- `dt_tests.exe`: unit tests, also run by the script

## Install

**Server.** In a separate copy of the game folder, never the Steam install:

1. Replace `steam_api64.dll` with `build\steam_api64.dll`.
2. Add the GameNetworkingSockets DLLs, built from the overlay port in `deploy/vcpkg/ports` (runbook). Stock GNS refuses every Steam client.
3. Add `dtserver.toml`, starting from `deploy\dtserver.toml.example`. Set `public_ip`.

On Linux, run it in [Docker](#docker), or under Wine directly with `deploy/linux/` (runbook).

**Players.** Copy `build\version.dll`, and optionally `dtclient.toml`, into the game folder (Steam → Dirt Town → Manage → Browse local files). To uninstall, delete them. Steam's "verify files" leaves them alone. On Steam Deck or Proton, add the launch option `WINEDLLOVERRIDES="version=n,b" %command%`.

**Joining.** Press **F7** in the game to open the server browser. It draws over the game window, in windowed and borderless play.

- **Add** a server by its address (`host:port`, the game port) or its server ID. The list is saved in `%APPDATA%\Dirt Town\dtservers.toml`, which game updates and mod managers leave alone. A list from the old `dtbrowser.exe` (`servers.toml`) has the same format: copy it there under the new name.
- Each server shows its name, site, players, ping and whether its game data matches yours (**Mods**).
- **JOIN** (or a double-click) works from the main menu. The mod hands the game the same "join game" request Steam sends when you accept a friend's invite, so the game joins through its own menu path. From inside a site the game refuses it, and the browser says so.
- **Copy ID** puts the server ID on the clipboard for the game's own Join box, or for friends.
- `dtclient.toml`'s `[browser]` section changes the key (`key = "F8"`, say), the size, or turns the browser off.
- Or launch the game with `+connect <server id>`. The server's console (`status`) and the web manager show its ID.

**Mods and the Dirt Town Mod Manager.** The game refuses a join when the player's game data differs from the host's ("your game data differs from the host's"), so every player needs the same mods as the server. The [Dirt Town Mod Manager](https://www.nexusmods.com/dirttown/mods/54) merges mods into `data.pack`, and for any mod with a `mod.toml` it also patches `dirttown.exe`. It records the enabled mods in `_ModCache\mod_manager_state.json`.

- The server reports a fingerprint of its `data.pack` and, when that state file is in its game folder, the names of its mods.
- The browser compares both with the player's own. The **Mods** column says **same** or **different**. For a different server it says which mods to turn on or off, or that the order or a mod's version or settings differ, and it asks again before JOIN.
- The manager builds the same `data.pack` and `dirttown.exe` from the same mods, so players who enable the same mods in the same order match the server.

To run a modded server, see "Running a modded server" in [docs/runbook.md](docs/runbook.md). dtclient changes no game files and hooks only the exe's Steam imports. The manager's exe patch leaves those imports alone (it adds a `.dtvar` section), and the server shim's code signatures all still match on the patched exe. Checked on the November build: a server and a player both on the same manager-built files joined and played; with different files, the browser warned and the game refused the join.

## Docker

The image in `deploy/docker/` runs the server on a Linux host, with or without a GPU, and serves the web manager on port 8080. It contains:

- **Wine:** WineHQ stable (11), with a prebuilt 64-bit prefix that has the VC++ runtime.
- **vkd3d-proton:** 3.2, for the game's D3D12.
- **DXVK's `dxgi.dll`:** the game makes its swapchain through DXGI, and Wine's built-in DXGI crashes with vkd3d-proton.
- **Mesa settings in the entrypoint:** Xvfb has no DRI3, so the entrypoint sets two variables. Both can be overridden with `-e`.
  - `MESA_VK_WSI_DEBUG=sw` presents frames through a CPU copy.
  - `VKD3D_DISABLE_EXTENSIONS=VK_KHR_present_wait` is needed because that CPU path never signals present waits, which hung the game on Arc.
- **Xvfb:** a virtual display.
- **tini** as the init process, and **Python 3** for the web manager.

The game simulates soil and water in GPU compute shaders. With `[render] draw = false` (the default) that is all the GPU does, and Mesa's llvmpipe runs it on the CPU: about 4 cores at `LP_NUM_THREADS=8` for Flower Hill. The cost grows with the site: Valley runs at about a seventh of normal speed on the CPU (ledger Q10). A Vulkan GPU takes the load off the CPU. On an Intel Arc A770, Flower Hill uses 0.3 cores and 2.5% of the GPU, and Valley runs at full speed on 0.5 cores. The image holds no game files. You mount the server's game folder into it.

**Host requirements:**

- **No GPU:** nothing. Plan on 4 cores and 6 GB of memory for the server.
- **NVIDIA:** the proprietary driver and the [NVIDIA Container Toolkit](https://docs.nvidia.com/datacenter/cloud-native/container-toolkit/latest/install-guide.html). Run `sudo nvidia-ctk runtime configure --runtime=docker`, then restart Docker. Use `compose.nvidia.yaml`.
- **AMD or Intel, Arc included:** the host's `/dev/dri` render nodes. Use `compose.dri.yaml`. If the render node isn't world-accessible, set `DT_RENDER_GID` to `stat -c %g /dev/dri/renderD128`.
- **Unraid:** see the runbook, "Unraid". It has no `docker compose`, and its shares are owned by `99:100`.
- **Image user:** match `DT_UID`/`DT_GID` to the owner of the game folder.

**Setup.** Run these in `deploy/docker/` on the host:

1. Make `game/`, a copy of the game: `dirttown.exe`, `data.pack` and `shaders/`, from a Windows install or SteamCMD (runbook, "Linux deployment").
2. Add the server files to `game/`:
   - `steam_api64.dll` from `build\`, replacing the game's own
   - the GNS DLLs
   - `dtserver.toml`
3. In `dtserver.toml`, set the following, or leave the file out and set them on the web page (the server waits for `public_ip`):
   - `public_ip` to the host's public address
   - `build_id`, because a copied install has no Steam manifest
   - `stdin_console = false`
   - `[host] site`, the site to host (`flower_hill` in the example)
4. Make the folder writable by the container's user: `sudo chown -R 1000:1000 game`.
5. Optional: put the shim and the GNS DLLs in `dist/` as well. They are copied over `game/` at every start, so a game update that restores Steam's `steam_api64.dll` doesn't break the server.
6. Copy `.env.example` to `.env`. Pick the GPU file in `COMPOSE_FILE`, or none.
7. Start it:

```sh
docker compose up -d --build
docker compose logs -f              # the entrypoint names the Vulkan device it found
# then open http://<host>:8080/, or the proxy in front of it
docker compose exec dtserver dtctl status
docker compose exec dtserver dtctl players
docker compose stop                 # warns players, kicks them, closes the game
```

**The web manager** (`deploy/manager/dtmanager.py`, Python standard library only) is the container's main process. It starts the server, starts it again if it exits by itself (with a growing delay), and stops it through the console's `stop` so the game saves. A crashed game doesn't exit: it logs `crash:` and waits behind an error box no one can see, while the shim keeps telling the server browser it is open. So the manager watches the game's log for that line, and for a console that stays silent for 2 minutes (`DT_FROZEN_S`) while the processes use no CPU. In either case it ends the game, shows why on the page, and starts it again. Its page has these tabs:

- **Overview:** state, join command, players (kick, ban), a message to players, and the game's own once-a-minute figures: ticks a second, tick time, frames a second, GPU time and its share of the frame. Live CPU use as a percentage of the CPUs the container may use. GPU use as the server's busy share of the GPU, with its video memory: from the kernel's DRM fdinfo for Intel (i915, xe) and AMD, or from `nvidia-smi` for NVIDIA (not tried yet). The server's memory.
- **Site:** the site to host (the built-in ones, sites in the data folder's `sites/` and `workshop/`, any site that has a save, or a `.toml` path) and the save to open (latest, start over, or a file). "Latest" is the site's newest save file. "Start over" applies to one start only; once the new site is hosted, the manager sets the save back to the latest, so later restarts continue it. Switching warns players, restarts the server (or starts a stopped one), and the game saves the old site as it closes. Sites from `sites/` and `workshop/` have not been tried yet.
- **Settings:** every `dtserver.toml` key with its help text, written back with its comments kept (the previous file stays as `dtserver.toml.prev`). `motd`, `player_cap` and `hide_server` apply at once through the console; the rest at the next restart, which the page offers. Below them, the game's own `settings.machine.toml` (`tick_hz` and the rest); those wait for the next start.
- **Saves:** download, upload, remove (moved to the backups) and restore backups. Changes to a save the game has open happen with the server stopped, because the game writes its save as it closes; the page restarts it for them.
- **Bans, Console, Logs:** the ban list (from the console, or `bans.txt` while stopped), any console command, and `dtserver.log`, the game's run log or the process output.

The page has no password and serves plain HTTP: anyone who reaches port 8080 controls the server. Put a reverse proxy with a password and TLS in front (nginx with `auth_basic`, say), publish 8080 only to that proxy (`DT_WEB_BIND`), and raise the proxy's upload limit for save uploads (nginx: `client_max_body_size 64m;`, since its default 1 MB is smaller than a save). Changes need an `X-DT` header, which other sites' pages cannot send. `DT_WEB=0` runs the server without the manager, as before.

**How it runs:**

- **Ports:** UDP `27015` (game) and `27016` (browser queries) are published, and TCP `8080` for the web manager. Host and container ports must be the same, because the port is part of the server ID.
- **Console:** stays on the container's loopback. Reach it with `docker compose exec dtserver dtctl …`. Set `DTCTL_PASSWORD` in `.env` if `control_password` is set.
- **Stopping:** `docker stop` (and `compose stop`/`down`) runs the console's `stop`: it warns players for `DT_STOP_SECONDS` (default 10), kicks them and closes the game.
  - Compose allows 90 s for this.
  - With plain `docker run`, pass `--stop-timeout 90`. Docker's default timeout kills the server partway through the warning.
- **Health:** the container reports healthy once `dtctl status` shows `hosting yes`. A server stopped from the web page shows as unhealthy.
- **Seeing the screen:** not needed. To watch the game anyway, set `[render] offscreen = false` and `draw = true`, and add `compose.vnc.yaml` (or `-e DT_VNC=1 -e DT_VNC_PASSWORD=…`), which starts x11vnc and noVNC on the virtual display at `http://<host>:6080/vnc.html`. Keep 5900 and 6080 on the LAN.
- **Image size:** about 5.4 GB.
- **Data:** saves, the game's logs, `dtserver.log` and `bans.txt` stay in `game/` (`data_dir = "serverdata"`). Back that folder up. The Wine prefix lives in the image and needs no backup.
- **No GPU:** the entrypoint names `llvmpipe` as the device and starts. Keep `[render] draw = false`. `LP_NUM_THREADS` trades CPU for headroom: 8 threads held 30 frames a second on 4 cores, 4 threads used 3.3 cores but came close to the frame time. Set `DT_REQUIRE_GPU=1` to refuse to start without a GPU.
- **Image options:** build args `WINE_BRANCH` (`stable`, `staging`, `devel`), `VKD3D_PROTON_VERSION`, `DXVK_VERSION`, `DT_UID` and `DT_GID`. The prefix belongs to that user, so change these rather than running the container as another user.

## Console

Commands come from stdin, or on Linux from `deploy/linux/dtctl <command>`, or from TCP `127.0.0.1:27017`.

| Command | Does |
|---|---|
| `status` | Name, join ID, hosting state, players, autohost and stop state |
| `players` | Index, connection, name (from dtclient), SteamID, address, state, ping, quality |
| `kick <player> [reason]` | Sends the reason to the player's mod, then closes the connection |
| `ban <player\|steamid\|ip> [reason]` / `unban <steamid\|ip>` / `bans` | `bans.txt`, checked before the game sees a connection |
| `say <text>` | A toast for players with dtclient |
| `motd [text]` | Show or set the message of the day |
| `cap [n]` | Show or set the seat count, including the server |
| `hide [on\|off]` | Show or set whether the server's own figure stays stowed |
| `patches` | The state of each code patch |
| `json` | Status, players and patches as one JSON object, for the web manager |
| `stop [seconds] [reason]` | Warns players, kicks them, closes the game |
| `kill` | TCP only: ends the process at once, even when the game's loop is stuck |

`<player>` is the index from `players`, a connection handle or a SteamID.

## Ownership

Run the server from a copy you own, and never distribute the game's files. The shim replaces Steam only on the server. Every player still runs the game from Steam.
