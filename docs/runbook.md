# Runbook

## Getting GameNetworkingSockets.dll

Build it from the overlay port in `deploy/vcpkg/ports/gamenetworkingsockets`.

- The port is GNS 1.6.1 plus one export, `GameNetworkingSockets_SetAppID`.
- Stock GNS has no app ID, and refuses every Steam client with `Cert is not authorized for appid 0` (plan review, finding 6).
- With stock GNS the shim still starts, but logs `unpatched: Steam clients will be refused`.

```powershell
git clone https://github.com/microsoft/vcpkg C:\dev\vcpkg
C:\dev\vcpkg\bootstrap-vcpkg.bat
C:\dev\vcpkg\vcpkg install gamenetworkingsockets:x64-windows --overlay-ports=<repo>\deploy\vcpkg\ports
```

The DLLs land in `C:\dev\vcpkg\installed\x64-windows\bin\`. Copy all of them into the server's game folder:

- `GameNetworkingSockets.dll`
- `libprotobuf*.dll` and `libprotoc.dll`
- `libcrypto-3-x64.dll`, `libssl-3-x64.dll` and `legacy.dll`
- `abseil_dll.dll`

They link the VC++ runtime dynamically. Windows usually has it; the Docker image installs it into its Wine prefix. Players don't need GNS.

### If vcpkg can't find Visual Studio

`Unable to find a valid Visual Studio instance` means vcpkg found no complete VS through `vswhere`. Use the overlay triplet in `deploy/vcpkg/`, which takes the compiler from a VS developer shell instead. Run from that shell:

```powershell
$env:VCPKG_ROOT = 'C:\dev\vcpkg'
$env:DT_DEVSHELL_PATH = $env:PATH
C:\dev\vcpkg\vcpkg install gamenetworkingsockets:x64-windows-devshell --overlay-ports=<repo>\deploy\vcpkg\ports --overlay-triplets=<repo>\deploy\vcpkg --host-triplet=x64-windows-devshell
```

- **`DT_DEVSHELL_PATH`:** vcpkg rebuilds `PATH` for its build steps, so the triplet adds the shell's `PATH` back from this variable.
- **`--host-triplet`:** protobuf's code generator is a host tool. Without this option vcpkg builds it with the stock triplet, which fails the same way.
- **No `cl.exe` in the shell:** check with `where cl`. Some VS installs set up only the Windows SDK. Then prepend an MSVC's `bin\Hostx64\x64` to `PATH`, its `include` to `INCLUDE` and its `lib\x64` to `LIB` before setting `DT_DEVSHELL_PATH`. Build Tools works, for example `C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\<version>`.

The DLLs then land in `installed\x64-windows-devshell\bin\`.

## Interop spike (no game needed)

`dt_spike` checks the shim, GNS and real Steam without starting the game. It ran clean on this build (plan review, finding 6).

1. Make a folder with `build\steam_api64.dll`, the GNS DLLs and a `dtserver.toml`:
   - `public_ip = "127.0.0.1"`
   - spare ports, for example 27035/27036/27037
   - `stdin_console = false`
   - `data_dir = ""`
   - `[steam] app_id = 480`, because the client runs as Spacewar
2. Start the server: `$env:DTSERVER_CONFIG = '<folder>\dtserver.toml'; build\dt_spike.exe server <folder>`.
3. With Steam running, from a folder whose `steam_appid.txt` says `480`, run the client: `build\dt_spike.exe client "<Steam's Dirt Town folder>\steam_api64.dll" 127.0.0.1:27035`.
   - It prints the server's identity, the side-channel Welcome and four echoes, then exits with 0.
   - The server's `dtserver.log` shows the player's SteamID and persona name.
4. Stop the server with the console's `kill`. The spike has no game window, so `stop` only ends it after 20 s.

## Step 1: local loop on one Windows PC (plan verification 2)

This is also the plan's phase 2 interop test. It checks whether Steam's `ConnectByIPAddress` reaches open-source GNS.

1. Make a separate copy of the game folder (the server must not run from the Steam install). Add:
   - `build\steam_api64.dll`, replacing the original
   - the GNS DLLs
   - `dtserver.toml` from `deploy\dtserver.toml.example`, with `public_ip = "127.0.0.1"` and `build_id` set to the Steam build (27140130 at the time of writing)
2. Start the copy's `dirttown.exe`. `dtserver.log` should print the server ID, `gns: loaded` and `console: listening`.
3. Host by hand in the server's window, through the game's menus, and note every click (see "Recording the autohost script" below). The log should print `net: hosting.`
4. Copy `build\version.dll` into the **Steam install's** game folder and start the game from Steam.
   - Press F7 in the main menu, add the server's address (`127.0.0.1:<game port>`) and press JOIN. Or launch the game with `+connect <server id>`, or paste the ID into the game's Join box.
   - `dtclient.log` should show `handing the game a join request` (from the browser), `dialing dtserver`, then `connected to the server`. The server's `players` command should list the player with their persona name.
5. Play for 10 minutes and watch the game's net graph (`own_sync`, `records`).
6. Test `say`, `kick 0`, `ban 0`, `unban <id>` and `stop 10`.

If step 4 never connects, the interop question has failed. Fall back to an anonymous Steam game-server login (plan, phase 2). Only `server/net.cpp` changes.

Talk to the console with any TCP client, for example:

```powershell
python -c "import socket;s=socket.create_connection(('127.0.0.1',27017));s.sendall(b'status\n');print(s.recv(4096).decode())"
```

## Testing the site map

On the local copy from step 1, with `[host] site` set so it hosts on its own:

1. Add `[map]` to its `dtserver.toml` (from `deploy\dtserver.toml.example`) and start `dirttown.exe`. Once the site has loaded (about 15 s on Windows, 35 s under Wine), `dtserver.log` should print `map: hooked the session pump`, `map: objects: N tree(s), N rock(s)` and `map: ground WxH at 1.00 m`, and `serverdata\dtmap\` should hold `entities.json`, `objects.json` and `ground.bin`.
2. Serve the page from the repository: `python deploy\manager\dtmap.py --game <the copy> --port 8090 --bind 127.0.0.1`. It should print `N models from the game's data.pack ready`. Open `http://127.0.0.1:8090/`.
3. Check the machines against the save: in the console, `map probe` logs every machine with its position.
4. Join with your own game and dtclient. Your figure should appear with your name within 2 s, follow you, and turn into a tag on any machine you drive. Dig or fell a tree: the ground and the trees should change within about 2 s.
5. Run the tests: `python -m unittest discover -s deploy\manager -p "test_*.py"`.

In Docker the manager runs the map on port 8090; publish it with `-p 8090:8090` (compose does this). `DT_MAP=0` turns the page off (the manager logs `[map] off (DT_MAP=0)`). In the container, `dtctl map` (with `DTCTL_PORT` set when `control_port` is not 27017) shows the export and how long each kind of pass took on the game thread.

**After a game update**, the map finds most of what it reads by itself. At start-up the shim looks up each offset it reads in the game's own code, with the locators in `server/worldmap_locators.inc`, and logs `map: located N of M offsets`, plus any that moved. Each of the map's three parts (machines and players, ground, trees and rocks) goes off on its own when one of its offsets is not found, and pauses for a pass when what it reads fails its checks. `dtctl map` and `dtctl patches` say which part is off and why.

When a part stays off, or the hook is not found (`map off: ...`), refresh with `tools/re/maplocators.py` (needs `python -m pip install capstone pefile`), keeping the previous build's `dirttown.exe`:

1. `check --exe <new build>=<new exe>` lists what the shim will and will not find. Run it before deploying a new build, too.
2. `propose --from <old build>=<old exe> --to <new build>=<new exe>` votes on each field's new value from the places the old build uses it. Small offsets inside records get no vote: diff the functions named in the tool's `FIELDS` (ledger Q12 says what each reads).
3. Add the new build's values to `FIELDS` (and new `ctx` addresses if those functions moved), run `gen` with both exes, set `kWrittenForBuild` and the written values in `server/worldmap.cpp`, rebuild, and confirm with `map probe`.

## Recording the autohost script

Not needed when `[host] site` is set: the server then opens and hosts its site from start-up (ledger Q4). The script is for a server that must go through the menus.

The release build can't be told to host from the command line (ledger Q4), so the server replays the menu path. The shim records that path for you while you host once by hand.

1. In `dtserver.toml`, set `[autohost] record = true`. Recording plays nothing, whatever `enabled` says.
2. Open the server's screen:
   - **Docker:** start the container with the screen viewer. With compose, add `compose.vnc.yaml` to `COMPOSE_FILE` and set `DT_VNC_PASSWORD` in `.env`. With `docker run`, add `-e DT_VNC=1 -e DT_VNC_PASSWORD=<password> -p <LAN address>:6080:6080 -p <LAN address>:5900:5900`. Then open `http://<host>:6080/vnc.html` in a browser, or a VNC viewer at `<host>:5900`.
   - **Windows:** run the server copy windowed. Keep it at the resolution the server will use (1920x1080 in Docker), although steps are fractions of the window, so small size differences don't matter.
3. Host by hand through the game's menus. `dtserver.log` prints each step as it happens (`autohost record: "click:0.512,0.734"`), with `wait:` steps for your pauses. Only left clicks, the keys `[autohost]` knows and typed text are recorded; anything else is logged as a warning.
4. Once the game hosts, the shim writes `autohost-recorded.toml` next to the exe.
5. Paste its `steps` into `[autohost]`, set `enabled = true` and `record = false`, and restart without the viewer. The log should print `autohost: playing N step(s)` and then `autohost: the game is hosting`.

Notes:

- **The menu changes once a site has a save.** The job ticket then shows CONTINUE, NEW, LOAD and HOST, so buttons move. A script recorded before the first save can click NEW the next time and start a solo game; this happened on the Unraid server. Re-record after the first session, or click the site's row and then HOST, which resumes the latest save. On build 27140130 at 1920x1080 that is `"click:0.760,0.176"` (the first site), then `"click:0.731,0.885"` (HOST).
- **Waits:** recorded waits are your own pauses, rounded up to 250 ms. A wait for a world to generate may need more time on a slower start; add some margin there.
- **Raw input:** if the log warns that the game reads raw input (`WM_INPUT`) and the replay doesn't click anything, the menus don't react to posted clicks.
- **Viewer security:** VNC's password check is weak (8 characters, no encryption). Publish 5900/6080 on the LAN address only, never forward them on the router, and remove them once the steps work.

## Linux deployment

The simplest route is the Docker image (README, "Docker"), which bundles the Wine, vkd3d-proton and Xvfb setup below. The steps here are for running on the host itself.

Docker troubleshooting:

- **`no Vulkan device found` on NVIDIA:**
  - Check that `docker run --rm --gpus all ubuntu nvidia-smi` works.
  - Check that the container toolkit is configured (`nvidia-ctk runtime configure`).
  - The compose file asks for the `graphics` capability. Without it the toolkit mounts no Vulkan driver.
- **Only `llvmpipe` on AMD/Intel:** `/dev/dri` isn't reachable. Check `DT_RENDER_GID` against `getent group render`.
- **`steam_api64.dll is not the dtserver shim`:** a game update restored Steam's DLL. Copy the shim back, or keep it in `dist/`.
- **The container exits at once:** run `docker compose logs`. The entrypoint states what is missing from `game/`.
- **`No DRI3 support detected` / `Surface is not supported for presentation` (Mesa GPUs):** `MESA_VK_WSI_DEBUG` was overridden. The entrypoint's default `sw` is what makes presentation work on Xvfb.
- **The console times out (`the game's main loop did not run the command`), the game's run log shows `hang:` with a stack ending in `winevulkan.dll`, and `docker stop` runs out its timeout:** the main thread is stuck waiting on a present. Check that `VKD3D_DISABLE_EXTENSIONS` still contains `VK_KHR_present_wait`; the container log should say `supports neither present_wait1 or present_wait2`.
  - One or two 10 s `hang:` entries during the first start are normal: shaders compile then.
  - The compiled shaders are kept in `vkd3d-proton.cache` in the game folder, so later starts are faster.

### Unraid

Unraid has no `docker compose` unless the Compose Manager plugin is installed, so use `docker build` and `docker run` from the Unraid terminal.

1. **Pick the GPU, if any.**
   - None: the server runs on the CPU through llvmpipe (about 4 cores, 5 GB). Leave out the GPU options below.
   - An Intel Arc or AMD card on the host driver (`/dev/dri/renderD*`, as Frigate, Jellyfin and Ollama use it) needs no host changes. Pass `--device /dev/dri`. Arc needs the trixie-based image (Mesa 25).
   - For NVIDIA you need three things:
     - the Nvidia-Driver plugin, with a driver branch that supports the card (Pascal/GTX 10xx needs the 580 legacy branch; 590 and later dropped it)
     - the card not bound to `vfio-pci` (Tools → System Devices), which a VM passthrough setup does
     - a reboot
     
     Then pass `--runtime=nvidia -e NVIDIA_VISIBLE_DEVICES=<GPU UUID> -e NVIDIA_DRIVER_CAPABILITIES=all`.
2. **Copy the build context.** Copy `.dockerignore` and `deploy/` to, for example, `/mnt/user/appdata/dtserver/src/`.
3. **Build** as `nobody:users`, so the share permissions line up:

   ```sh
   cd /mnt/user/appdata/dtserver/src
   docker build -f deploy/docker/Dockerfile --build-arg DT_UID=99 --build-arg DT_GID=100 -t dtserver .
   ```

4. **Prepare the game folder.** Put it in `/mnt/user/appdata/dtserver/game/` (see the README's Docker setup), then `chown -R 99:100` it. Optionally fill `dist/` too.
5. **Run it:**

   ```sh
   docker run -d --name dtserver --restart unless-stopped --stop-timeout 90 \
     -p 27015:27015/udp -p 27016:27016/udp -p 8080:8080/tcp \
     -v /mnt/user/appdata/dtserver/game:/opt/dtserver/game \
     -v /mnt/user/appdata/dtserver/dist:/opt/dtserver/dist:ro \
     dtserver
   docker logs -f dtserver
   docker exec dtserver dtctl status
   ```

   With a GPU, add `--device /dev/dri` (or the NVIDIA options) and `-e DT_REQUIRE_GPU=1`. Then open `http://<unraid>:8080/`. The page has no login until you set one: add a user on its Users tab, set `-e DT_WEB_PASS=…`, or put it behind a reverse proxy that asks for a password (Nginx Proxy Manager's access list, or `auth_basic`). Give a proxy `client_max_body_size 64m;` so save uploads fit.

6. **Forward the ports.** On the router, forward UDP 27015 and 27016 to the Unraid host, and set `public_ip` to the WAN address. Cloudflare tunnels and reverse proxies carry no game UDP. Never forward 8080: the web page is plain HTTP, so a password sent to it can be read on the way.
7. **Check the space.** The image is a few GB, so check the free space in `docker.img` (Settings → Docker) first.
8. **Moving a server that ran with VNC and `[autohost]`** (done on the live server on 2026-12-06):
   - Back up `dtserver.toml`, `dist/` and the data folder's `saves/`.
   - In `dtserver.toml`, add `[host] site` and `save = ""` (the latest save), and `[render]` with `offscreen = true`, `draw = false`, `max_fps = 30` and `low_settings = true`. Set `[autohost] enabled = false`.
   - Put the new shim in `dist/`.
   - Check `dtctl players`, then `docker stop -t 90` the old container: the game saves as it closes. Rename it, and set `--restart=no` on it so it stays stopped as a fallback.
   - Run the new image without `DT_VNC`, with `-p 8080:8080/tcp` added. The server ID stays the same, because it comes from `public_ip` and the game port.

1. Set up the runtime. Proton-GE with `umu-run` brings all of this itself; otherwise install Wine 9+ and set up a prefix at `/opt/dtserver/prefix`:
   - **vkd3d-proton 2.12+** (`d3d12`, `d3d12core`)
   - **DXVK's `dxgi.dll`:** Wine's own DXGI crashes with vkd3d-proton
   - **the VC++ runtime**, for GNS:

     ```sh
     WINEPREFIX=/opt/dtserver/prefix winetricks vkd3d dxvk vcrun2022
     ```

   Also install `xvfb-run` and a Vulkan driver: the NVIDIA proprietary driver or Mesa (RADV, ANV). The Dockerfile is a working reference for this setup.
2. Copy the game files into `/opt/dtserver/game`: the exe, `data.pack` and `shaders/`, rsynced from a Windows install, or fetched with SteamCMD (`@sSteamCmdForcePlatformType windows`, `app_update 5275590`). Then add the shim, the GNS DLLs and `dtserver.toml`, with `build_id` set because there is no app manifest there.
3. Install `deploy/linux/run.sh` and `deploy/linux/dtctl` into `/opt/dtserver/` and make them executable. Install `deploy/linux/dtserver.service` into `/etc/systemd/system/`.
4. Open UDP 27015 (game) and UDP 27016 (info). TCP 27017 is loopback only and must stay closed.
5. **After every game update:** copy the new files, set `build_id`, then check that `dtctl patches` shows `player_cap applied`.

Saves and the game's logs are under `/opt/dtserver/game/serverdata/Dirt Town/`. Back that folder up.

## Refreshing signatures after a game update

On start-up, `dtctl patches` (or the log) lists any patch whose signature no longer matches, together with the build. The core (fake Steam, GNS, console, side channel) keeps working.

1. In REA, open the old and new `dirttown.exe`. Run `find_changed_behavior`, then `compare_functions` on the function that held the patch. The ledger lists each function's address and string anchors, such as `the session holds %d players` for the cap.
2. Find the same instruction in the new build and write a new signature. Check that it matches exactly once.
3. Update the constant in `server/patches.cpp` and the entry in `docs/re-ledger.md`, rebuild, and confirm with `dtctl patches`.
