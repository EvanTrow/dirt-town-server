# Dirt Town dedicated server

An always-on Dirt Town server. No player has to host, so the session doesn't end when someone quits.

The server is the real game, running as host with a replacement `steam_api64.dll` (**dtserver**) that runs it without Steam and takes players over plain UDP. Players install a small mod (**dtclient**, a `version.dll` in their game folder) and connect by server ID or through the server browser (**dtbrowser**). Links between players still use Steam.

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
| Admin console (stdin + loopback TCP): status, players, kick, ban, unban, say, motd, cap, hide, patches, stop, kill | Done. Tested without players. |
| Info responder (UDP, padded queries, rate-limited) | Done and tested. |
| GNS networking: listen by IP, ban filter, identity mapping, kicks, side channel | Tested with `dt_spike`: real Steam's `ConnectByIPAddress` → the shim on GNS 1.6.1. It connected, used three lanes, echoed a 60 KB message, sent the Welcome, and saw the player's SteamID. Needs the GNS patch in `deploy/vcpkg/ports`. SteamID bans can be spoofed (plan review, finding 6). |
| Client mod: ConnectP2P → ConnectByIPAddress, identity rewrite, side channel, toasts | Done. A player joined the Docker server over the LAN from the browser's **Join**. It loads and stays off in a server install. |
| Docker image (Wine 11 + vkd3d-proton + DXVK dxgi + Xvfb, NVIDIA or AMD/Intel GPU) | Runs on an Intel Arc A770 (Unraid 7.3, Mesa 25). The game reaches the main menu and its GPU ground probes match the CPU. The console, the LAN browser query and `docker stop` (12 s, exit 0) work. NVIDIA is untested. It hosts on its own after a restart, and a LAN player has joined. |
| Server browser: list, query, Join (`steam://run … +connect`), Copy ID for the Join box | Done. `--id` tested. |
| Auto-host on start | An input script (`[autohost]`), because the release build has no `--host` flag. The steps are recorded once: `record = true` logs them while you host by hand (in Docker, over VNC). Two clicks (the site row, then **HOST**) replay after a restart. |
| Hide the server's player (`hide_server`, console `hide on\|off`) | Done (ledger Q6). The server's figure stays stowed, like a player sitting in a machine. A joining player sees neither the figure nor its name tag. |
| Autosave, resume from a save, in-game ImGui browser | Waiting on RE (ledger Q5, Q8). |

## Build

Needs Visual Studio 2022 or later with the C++ x64 tools, plus CMake and Ninja on `PATH`.

```powershell
.\build.ps1
```

Outputs in `build\`:

- `steam_api64.dll`: the server shim
- `version.dll`: the client mod
- `dtbrowser.exe`: the server browser
- `dt_tests.exe`: unit tests, also run by the script

## Install

**Server.** In a separate copy of the game folder, never the Steam install:

1. Replace `steam_api64.dll` with `build\steam_api64.dll`.
2. Add the GameNetworkingSockets DLLs, built from the overlay port in `deploy/vcpkg/ports` (runbook). Stock GNS refuses every Steam client.
3. Add `dtserver.toml`, starting from `deploy\dtserver.toml.example`. Set `public_ip`.

On Linux, run it in [Docker](#docker), or under Wine directly with `deploy/linux/` (runbook).

**Players.** Copy `build\version.dll`, and optionally `dtclient.toml`, into the game folder (Steam → Dirt Town → Manage → Browse local files). To uninstall, delete them. Steam's "verify files" leaves them alone. On Steam Deck or Proton, add the launch option `WINEDLLOVERRIDES="version=n,b" %command%`.

**Joining:**

- Run `dtbrowser.exe` and pick **Join**.
- Or **Copy ID** in the browser and paste it into the game's Join box.
- Or launch the game with `+connect <server id>`. `dtbrowser.exe --id host:port` prints the ID.

## Docker

The image in `deploy/docker/` runs the server on a Linux host with a GPU. It contains:

- **Wine:** WineHQ stable (11), with a prebuilt 64-bit prefix that has the VC++ runtime.
- **vkd3d-proton:** 3.2, for the game's D3D12.
- **DXVK's `dxgi.dll`:** the game makes its swapchain through DXGI, and Wine's built-in DXGI crashes with vkd3d-proton.
- **Mesa settings in the entrypoint:** Xvfb has no DRI3, so the entrypoint sets two variables. Both can be overridden with `-e`.
  - `MESA_VK_WSI_DEBUG=sw` presents frames through a CPU copy.
  - `VKD3D_DISABLE_EXTENSIONS=VK_KHR_present_wait` is needed because that CPU path never signals present waits, which hung the game on Arc.
- **Xvfb:** a virtual display.
- **tini** as the init process.

The game simulates soil and water in GPU compute shaders, so it needs a real Vulkan GPU. The image holds no game files. You mount the server's game folder into it.

**Host requirements:**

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
3. In `dtserver.toml`, set:
   - `public_ip` to the host's public address
   - `build_id`, because a copied install has no Steam manifest
   - `stdin_console = false`
4. Make the folder writable by the container's user: `sudo chown -R 1000:1000 game`.
5. Optional: put the shim and the GNS DLLs in `dist/` as well. They are copied over `game/` at every start, so a game update that restores Steam's `steam_api64.dll` doesn't break the server.
6. Copy `.env.example` to `.env`, and pick the GPU file in `COMPOSE_FILE`.
7. Start it:

```sh
docker compose up -d --build
docker compose logs -f              # the entrypoint names the Vulkan device it found
docker compose exec dtserver dtctl status
docker compose exec dtserver dtctl players
docker compose stop                 # warns players, kicks them, closes the game
```

**How it runs:**

- **Ports:** UDP `27015` (game) and `27016` (browser queries) are published. Host and container ports must be the same, because the port is part of the server ID.
- **Console:** stays on the container's loopback. Reach it with `docker compose exec dtserver dtctl …`. Set `DTCTL_PASSWORD` in `.env` if `control_password` is set.
- **Stopping:** `docker stop` (and `compose stop`/`down`) runs the console's `stop`: it warns players for `DT_STOP_SECONDS` (default 10), kicks them and closes the game.
  - Compose allows 90 s for this.
  - With plain `docker run`, pass `--stop-timeout 90`. Docker's default timeout kills the server partway through the warning.
- **Health:** the container reports healthy once `dtctl status` shows `hosting yes`. Until the `[autohost]` steps are recorded, the game stays at the main menu and the container stays unhealthy.
- **Seeing the screen:** `compose.vnc.yaml` (or `-e DT_VNC=1 -e DT_VNC_PASSWORD=…`) starts x11vnc and noVNC on the virtual display. Open `http://<host>:6080/vnc.html` to host by hand, or to record the `[autohost]` steps with `record = true` (runbook, "Recording the autohost script"). Keep 5900 and 6080 on the LAN.
- **Image size:** about 5.4 GB.
- **Data:** saves, the game's logs, `dtserver.log` and `bans.txt` stay in `game/` (`data_dir = "serverdata"`). Back that folder up. The Wine prefix lives in the image and needs no backup.
- **No GPU:** the entrypoint warns if it finds no Vulkan device or only `llvmpipe`, and still starts. Set `DT_REQUIRE_GPU=1` to refuse instead.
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
| `patches` | The state of each code patch |
| `stop [seconds] [reason]` | Warns players, kicks them, closes the game |
| `kill` | TCP only: ends the process at once, even when the game's loop is stuck |

`<player>` is the index from `players`, a connection handle or a SteamID.

## Ownership

Run the server from a copy you own, and never distribute the game's files. The shim replaces Steam only on the server. Every player still runs the game from Steam.
