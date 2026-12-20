# Dirt Town dedicated server

An always-on Dirt Town server. No player has to host, so the session doesn't end when someone quits.

The server is the real game, running as host with a replacement `steam_api64.dll` (**dtserver**) that runs it without Steam, without a screen and without a GPU, and takes players over plain UDP. A web page (**dtmanager**) runs it and changes its site and settings. Players install a small mod (**dtclient**, a `version.dll` in their game folder) and join from the server browser the mod draws in the game (**F7**), or by server ID. On the server they can chat with each other (**T**). Links between players still use Steam.

- The plan is in [PLAN.md](PLAN.md).
- The review of that plan, and what changed because of it, is in [docs/plan-review.md](docs/plan-review.md).
- The reverse-engineering evidence is in [docs/re-ledger.md](docs/re-ledger.md).
- Operations are in [docs/runbook.md](docs/runbook.md).

## Screenshots

The server browser that the client mod draws over the game (**F7**):

![The in-game server browser, a sheet of the game's clipboard paper listing a dedicated server with its site, players and ping](docs/images/server-browser.png)

The web manager's Overview page, with the server's state, performance and players:

![The web manager's Overview page for a hosting server](docs/images/server-manager.png)

## Install

**Server.** In a separate copy of the game folder, never the Steam install:

1. Replace `steam_api64.dll` with `build\steam_api64.dll`.
2. Add the GameNetworkingSockets DLLs, built from the overlay port in `deploy/vcpkg/ports` (runbook). Stock GNS refuses every Steam client.
3. Add `dtserver.toml`, starting from `deploy\dtserver.toml.example`. Set `public_ip`.

On Linux, run it in [Docker](#docker), or under Wine directly with `deploy/linux/` (runbook).

**Players.** The client mod is one file, `version.dll`. Windows loads it from the game folder when the game starts. Download `dtclient-<version>.zip` from the [latest release](https://github.com/EvanTrow/dirt-town-server/releases/latest). It holds `version.dll`, `dtclient.toml.example`, `INSTALL.txt`, which has these steps, and `FONT-LICENSES.md`. The browser and its notes print in the game's own fonts, Roboto and Courier Prime, which `version.dll` carries under their open licenses ([client/fonts/LICENSES.md](client/fonts/LICENSES.md)).

1. Quit Dirt Town.
2. In Steam, right-click Dirt Town, then choose **Manage → Browse local files**. This opens the game folder (the one with `dirttown.exe`).
3. Copy `version.dll` from the zip into that folder. If you built it yourself, it is `build\version.dll`. If Windows asks, replace the old copy.
4. Optional: copy `dtclient.toml.example` (in the zip, or `deploy\` in this repo) there as `dtclient.toml` to change the browser's or the chat's key or the browser's size, or to turn off chat or the toasts.
5. Start the game from Steam, then press **F7** at the main menu.

`dtclient.log` in the game folder shows that the mod loaded. To update, copy the new `version.dll` over the old one. To uninstall, delete `version.dll` (and `dtclient.toml`). Steam's "verify files" and game updates leave the file alone, but a reinstall of the game deletes it: copy it again. On Steam Deck or Proton, add the launch option `WINEDLLOVERRIDES="version=n,b" %command%`.

**Versions.** The server and the client mod share one version number (`common/version.h`) and are released together. A server lets in only `dtclient` of its own version. It turns any other client away, and the game shows why ("Removed from the server: this server needs dtclient 0.6.0 and you have 0.5.0. Update the client mod: ..."). Older clients show this too. The browser marks such a server "needs dtclient X" and refuses to join it.

The server and every player run the game from Steam, on the same version. The game refuses a join when the player's game data differs from the host's ("your game data differs from the host's"). The web manager's **Mods** tab manages mods on the server, but this project hasn't tested mods with players yet: expect players to need the same mods as the server.

**Joining.** Press **F7** in the game to open the server browser. It draws over the game window, in windowed and borderless play.

- **Add** a server by its address (`host:port`, the game port) or its server ID. The list is saved in `%APPDATA%\Dirt Town\dtservers.toml`, which game updates and reinstalls leave alone. A list from the old `dtbrowser.exe` (`servers.toml`) has the same format: copy it there under the new name.
- Each server shows its name, site, players and ping.
- **JOIN** (or a double-click) works from the main menu. The mod hands the game the same "join game" request Steam sends when you accept a friend's invite, so the game joins through its own menu path. From inside a site the game refuses it, and the browser says so.
- **Copy ID** puts the server ID on the clipboard for the game's own Join box, or for friends.
- `dtclient.toml`'s `[browser]` section changes the key (`key = "F8"`, say), the size, or turns the browser off.
- Or launch the game with `+connect <server id>`. The server's console (`status`) and the web manager show its ID.

**Chat.** On a dtserver, press **T** to type a message to everyone on the server, and **Enter** to send it. Messages show at the bottom left and fade after 12 seconds. The server's own messages and restart warnings show there too, after its `chat_prefix` ("Server" unless the owner changes it). `dtclient.toml`'s `[chat]` section changes the key or turns chat off. With chat off, the server's messages show as toasts instead.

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
- **Settings:** the `dtserver.toml` keys with their help text, on sub-tabs: Server, Render & Network, Auto-Messages, Auto-Restart, Map & Advanced, and Game. They are written back with their comments kept (the previous file stays as `dtserver.toml.prev`). An **Auto-Save** switch saves each change as you make it; otherwise **Save changes** does. `motd`, `player_cap` and `hide_server` apply at once through the console; the rest at the next restart, which the page offers. The Game sub-tab holds the game's own `settings.machine.toml` (`tick_hz` and the rest); those wait for the next start. `whitelist`, `whitelist_file` and `idle_fps` are not on the page yet: set them in the file.
  - **Auto-Messages** (`[messages]`): messages the server sends to players every `interval_min` minutes, in order or at random. A message that starts with `<minutes>|` keeps its own timer (`"180|Take a short break!"`).
  - **Auto-Restart** (`[autorestart]`): restarts at set times (`time = "04:00"`, or several separated by commas), with warnings to players before each (`warn_schedule = "15, 5, 1"` minutes). The times are the container's local time, which is UTC unless you set `TZ` in `.env` (`TZ=America/New_York`, say).
- **Saves:** download, upload, remove (moved to the backups) and restore backups. Changes to a save the game has open happen with the server stopped, because the game writes its save as it closes; the page restarts it for them.
- **Mods:** the mods in the data folder's `mods/` (each a folder with a `mod.toml`). Turn them on or off (off moves the folder to `mods_disabled/`), delete them, or upload one as a zip of its folder. Changes need a restart, which the page can do after each one.
- **Bans, Console, Logs:** the ban list (from the console, or `bans.txt` while stopped), any console command, and `dtserver.log`, the game's run log or the process output.
- **Users:** accounts for the page. An admin can do everything; a moderator sees the Overview, Bans, Console and Logs tabs, can start, stop and restart the server, and can use the console's `say`, `kick`, `ban`, `unban` and `map`.

The page and the site map are in English or German: the **EN | DE** switch picks one, and until then they follow the browser's language.

**Signing in to the page:** until you set a login it has none, and anyone who reaches port 8080 controls the server. Any of these adds one:

- **An account** on the Users tab. The first is always an admin, and turns the sign-in page on. Accounts are kept in `dtusers.json` in the game folder. If every password is lost, delete that file to start again.
- **`DT_WEB_PASS`** (and `DT_WEB_USER`, `admin` by default) in `.env`: one login, which the browser asks for.
- **A reverse proxy** that asks for a password (nginx with `auth_basic`, say).

After 5 wrong logins in 15 minutes, an address has to wait. Behind a proxy on another machine or in another container, set `DT_WEB_TRUSTED_PROXIES` to the proxy's address, or all visitors count as one. The page serves plain HTTP, so from outside your LAN always put a proxy with TLS in front, publish 8080 only to that proxy (`DT_WEB_BIND`), and raise the proxy's upload limit for save uploads (nginx: `client_max_body_size 64m;`, since its default 1 MB is smaller than a save). Changes need an `X-DT` header, which other sites' pages cannot send. `DT_WEB=0` runs the server without the manager, as before.

**How it runs:**

- **Ports:** UDP `27015` (game) and `27016` (browser queries) are published, TCP `8080` for the web manager and TCP `8090` for the site map. Host and container ports must be the same for the UDP ports, because the port is part of the server ID.
- **Console:** stays on the container's loopback. Reach it with `docker compose exec dtserver dtctl …`. Set `DTCTL_PASSWORD` in `.env` if `control_password` is set.
- **Stopping:** `docker stop` (and `compose stop`/`down`) runs the console's `stop`: it warns players for `DT_STOP_SECONDS` (default 10), kicks them and closes the game.
  - Compose allows 90 s for this.
  - With plain `docker run`, pass `--stop-timeout 90`. Docker's default timeout kills the server partway through the warning.
- **Empty server:** with `[render] idle_fps` set (the example file sets 10), the game drops to that many frames a second after 30 s with no players, and goes back up when one joins. The game runs at most 2 ticks a frame, so the site's simulation slows while it is empty (to a third at 10). Set it to 0 to keep full speed.
- **Health:** the container reports healthy once `dtctl status` shows `hosting yes`. A server stopped from the web page shows as unhealthy.
- **Seeing the screen:** not needed. To watch the game anyway, set `[render] offscreen = false` and `draw = true`, and add `compose.vnc.yaml` (or `-e DT_VNC=1 -e DT_VNC_PASSWORD=…`), which starts x11vnc and noVNC on the virtual display at `http://<host>:6080/vnc.html`. Keep 5900 and 6080 on the LAN.
- **Image size:** about 5.4 GB.
- **Data:** saves, the game's logs, `dtserver.log` and `bans.txt` stay in `game/` (`data_dir = "serverdata"`). Back that folder up. The Wine prefix lives in the image and needs no backup.
- **No GPU:** the entrypoint names `llvmpipe` as the device and starts. Keep `[render] draw = false`. `LP_NUM_THREADS` trades CPU for headroom: 8 threads held 30 frames a second on 4 cores, 4 threads used 3.3 cores but came close to the frame time. Set `DT_REQUIRE_GPU=1` to refuse to start without a GPU.
- **Image options:** build args `WINE_BRANCH` (`stable`, `staging`, `devel`), `VKD3D_PROTON_VERSION`, `DXVK_VERSION`, `DT_UID` and `DT_GID`. The prefix belongs to that user, so change these rather than running the container as another user.

## Site map

A read-only web page that shows the hosted site in 3D, low-poly, with the game's own models: the ground as it stands (dug and dumped ground, materials, grass, water), the trees and rocks where they are now (felled trees, cut logs and pushed rocks follow their physics bodies), the machines and the players on foot, with name tags. Machines, players, the ground, trees and rocks are all updated every 2 seconds by default (the example `dtserver.toml` sets 10 and 30 s). The page picks how often it fetches them. A button turns the view straight down. When the server is stopped, the page shows the last map it wrote and how old it is.

**Off on game build 27535554:** the shim doesn't find the site's data in this build yet, so the server writes no map and the page shows none. The log says what it couldn't find.

- **Turning it off:** the map is optional. Untick **Site map → Site map on** on the manager's Settings tab, under Map & Advanced (`[map] enabled = false` in `dtserver.toml`): it applies at once, with no restart. The server stops reading and writing the map, and the page only says the map is turned off: it shows nothing of the site. The console's `map off` / `map on` do the same for the running server only. `DT_MAP=0` also closes the page's port (the container must be recreated for that).
- **Port:** `8090` (`DT_MAP_PORT`, `DT_MAP_BIND`). The page only reads, so the port can be forwarded for players.
- **How it works:**
  - The shim reads the site from the running game every frame it is due, on the game's own thread, and writes `<data_dir>/dtmap/`: `entities.json` (machines and players), `objects.json` (trees and rocks) and `ground.bin`. The two slower files are written only when they change.
  - `deploy/manager/dtmap.py` serves the page and those files. `dtmanager.py` runs it on its second port; it also runs by itself: `python deploy/manager/dtmap.py --game <game folder> --port 8090`.
  - The models come from the server's own `data.pack` at run time (`dtassets.py`) and are cached in `<data_dir>/dtmap/models/`. Nothing from the game is in this repository or the image.
- **Settings:** `[map]` in `dtserver.toml` (`enabled`, `interval_s`, `ground_interval_s`, `ground_cell_m`), also on the manager's Settings tab. The console's `map` shows its state, `map now` writes everything at once and `map probe` logs what it reads.
- **Cost:** on Flower Hill (14 machines, 469 trees, 1170 rocks), measured on Windows and in Docker under Wine, on the game thread every 2 s:
  - machines and players: about 0.05 ms;
  - trees and rocks: about 0.5 ms to read (the rocks and felled trees from their physics bodies) and compare. When something changed, the file's text (about 3 ms) is made on the shim's own writer thread;
  - ground: about 1.3 ms, at most 2 ms in any one frame, never in the same frame as the trees and rocks.

  A file is written, and fetched again by the page, only when it changed. The ground settles about 15 s after the site loads and then stays put until someone digs. The game's own tick figures were the same with the map on and off (mean about 1.3 ms with nobody on). With a player driving and everything every 2 s, the mean was 1.7 ms and the p99 2.2 ms. The console's `map` shows the last time of each. On a big site, raise `ground_interval_s` if the tick suffers.
- **Not shown yet:** where a player moved a rock to (rocks show where the site put them), how far a loader or hauler is bent at its hinge (the rear half is drawn straight), and logs from felled trees.

## Console

Commands come from stdin, or on Linux from `deploy/linux/dtctl <command>`, or from TCP `127.0.0.1:27017`.

| Command | Does |
|---|---|
| `status` | Name, join ID, hosting state, players, autohost and stop state |
| `players` | Index, connection, name (from dtclient), SteamID, address, state, ping, quality |
| `kick <player> [reason]` | Sends the reason to the player's mod, then closes the connection |
| `ban <player\|steamid\|ip\|cidr> [reason]` / `unban <steamid\|ip\|cidr>` / `bans` | `bans.txt`, checked before the game sees a connection. An address range bans everyone in it (`203.0.113.0/24`). |
| `banip <player\|ip\|cidr> [reason]` | Bans a player's address (or an address or range) and kicks everyone on it |
| `whitelist [on\|off\|list\|reload]` / `whitelist add <steamid\|ip> [note]` / `whitelist remove <steamid\|ip>` | With the whitelist on, only the SteamIDs and addresses in `whitelist.txt` get in. `on`/`off` last until the server restarts; set `whitelist = true` in `dtserver.toml` to keep it on. Entries are single addresses: `whitelist add 203.0.113.0/24` lets in only `203.0.113.0`. |
| `say <text>` | A message for players with dtclient, in their chat (or as a toast, with chat off) |
| `motd [text]` | Show or set the message of the day |
| `cap [n]` | Show or set the seat count, including the server |
| `hide [on\|off]` | Show or set whether the server's own figure stays stowed |
| `patches` | The state of each code patch |
| `json` | Status, players and patches as one JSON object, for the web manager |
| `map [on\|off\|now\|probe]` | The site map's state and how long its last passes took; `on`/`off` turn it on or off without a restart, `now` writes it at once, `probe` logs what it reads |
| `stop [seconds] [reason]` | Warns players, kicks them, closes the game |
| `kill` | TCP only: ends the process at once, even when the game's loop is stuck |

`<player>` is the index from `players`, a connection handle or a SteamID.

## Status

| Part | State |
|---|---|
| Fake Steam layer: all the game's Steam imports (90 in build 27535554), user, lobby, stats, UGC, manual dispatch | Done. The game starts on it, reaches the main menu and exits cleanly. |
| Data folder redirect (`serverdata\`) | Done and tested. |
| Player cap patch (default 5 seats = 4 players + the server) | Done. The signature matched and the patch applied in builds 27140130 and 27535554. Caps above 4 are experimental. |
| Admin console (stdin + loopback TCP): status, players, kick, ban, banip, unban, whitelist, say, motd, cap, hide, patches, json, stop, kill | Done. Tested without players. |
| Info responder (UDP, padded queries, rate-limited) | Done and tested. |
| GNS networking: listen by IP, ban filter, identity mapping, kicks, side channel | Tested with `dt_spike`: real Steam's `ConnectByIPAddress` → the shim on GNS 1.6.1. It connected, used three lanes, echoed a 60 KB message, sent the Welcome, and saw the player's SteamID. Needs the GNS patch in `deploy/vcpkg/ports`. SteamID bans can be spoofed (plan review, finding 6). |
| Client mod: ConnectP2P → ConnectByIPAddress, identity rewrite, side channel, toasts, chat | Done. A player joined the Docker server over the LAN, and a local server from the in-game browser's **JOIN**. It loads and stays off in a server install. |
| Docker image (Wine 11 + vkd3d-proton + DXVK dxgi + Xvfb, NVIDIA or AMD/Intel GPU) | Runs on an Intel Arc A770 (Unraid 7.3, Mesa 25). The game reaches the main menu and its GPU ground probes match the CPU. The console, the LAN browser query and `docker stop` (12 s, exit 0) work. NVIDIA is untested. It hosts on its own after a restart, and a LAN player has joined. |
| In-game server browser (F7): list, query, JOIN, Copy ID | Done (ledger Q8). Opened, added a server and joined it from the main menu, on Windows. Not tried under Proton or on Steam Deck. |
| Host a site from start-up (`[host]`) | Done (ledger Q4). The shim fills in the window loop's own site, save and host arguments, so the game opens the site and hosts it with no menus. `[autohost]` (recorded menu clicks) stays for a server with no `[host]` site. |
| Headless: no screen, no GPU (`[render]`) | Done (ledger Q10). The game's own offscreen mode, its draw calls turned off, 30 frames a second. Mesa's llvmpipe runs the simulation of Flower Hill on about 4 CPU cores and 5 GB of memory, holding 60 ticks a second. Valley, a much bigger site, manages only about 9 ticks a second on the CPU, so big sites need a GPU. A full session with players on llvmpipe has not been played yet. |
| Web manager (`deploy/manager/`, Docker's default) | Runs and restarts the server; picks the hosted site and save; edits `dtserver.toml` and the game's own settings; saves (download, upload, restore backups); mods; players, bans, console, logs; accounts with admin and moderator roles; timed messages and scheduled restarts; English and German. Scheduled restart warnings were checked in a simulation across midnight, not yet on a running server. |
| Hide the server's player (`hide_server`, console `hide on\|off`) | Done (ledger Q6). The server's figure stays stowed, like a player sitting in a machine. A joining player sees neither the figure nor its name tag. |
| Leave the server's seat out of a sale's crew (follows `hide_server`) | Done (ledger Q14), not yet tested with a player selling. The server pays a player's sale on the players alone; dtclient shows the same crew on the truck card. Before, a lone player sold as a "crew of 2". Off on build 27535554, where the sell function's signature doesn't match, so a lone player sells as a crew of 2 there again. |
| Site map (`[map]`, port 8090) | Off on build 27535554 (see Site map). Before that, it worked on a local server, on Windows and in Docker under Wine with llvmpipe (ledger Q12, Q13): Flower Hill's ground, 469 trees, 1170 rocks and 6 machines with the game's models, all live every 2 s. Tried with a player joined on Windows: their name tag on foot and on the dozer they drove, and the ground they pushed with it, on the page within about 2 s. Not yet tried on other sites or with more than one player. |
| Game build 27535554 (Steam's public version from 2026-12-20) | Hosts Valley from its save in Docker on the Arc A770 at full speed. The player cap, `hide_server` and offscreen patches apply; the site map and the sale crew fix are off. No player has joined it yet. |
| In-game chat (**T**, side-channel `Chat` frames, `chat_prefix`) | Added in 0.6.0. |
| Whitelist and address-range bans | Added in 0.6.0. |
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

## Ownership

Run the server from a copy you own, and never distribute the game's files. The shim replaces Steam only on the server. Every player still runs the game from Steam.

## License

This project's own code is licensed under the GNU General Public License, version 3 ([LICENSE](LICENSE)). The bundled fonts ([client/fonts/LICENSES.md](client/fonts/LICENSES.md)), three.js ([its license](deploy/manager/static/map/vendor/three/LICENSE)) and GameNetworkingSockets (BSD-3-Clause) keep their own licenses. The license does not cover Dirt Town or its files.
