# RE ledger

Target: `dirttown.exe` from Steam build **27140130** (game 0.1.0, commit `32f1c090b71d`, image base `0x140000000`). Method: the import table read with a PE parser, string references found by scanning `.text` for RIP-relative displacements, and functions bounded by `.pdata` and disassembled with capstone 5.0.7. REA's Ghidra provider was unavailable: it needs JDK 25, and the REA server ran with JDK 21.

Signatures are AOB patterns, where `??` is a wildcard. Each one is unique in `.text` for this build.

## Imports (the shim's export list)

The exe imports 72 functions from `steam_api64.dll`, all from the flat API, as the plan listed. It also imports 3 from `VERSION.dll`: `GetFileVersionInfoA`, `GetFileVersionInfoSizeA` and `VerQueryValueA`. The data home comes from `SHGetFolderPathW` in `SHELL32.dll`.

`build/steam_api64.dll` exports all 72 functions (checked with `peimports.py`) plus `DtServerShimVersion`.

## Q1 Net wrapper: partly answered

- The host start is at `0x140b1c510`, signature `41 56 57 56 53 48 83 EC 48 48 89 CB E8 ?? ?? ?? ?? 41 89 C0 84 C0`. In order, it:
  1. Calls `0x1411ba6a0` (Steam available?).
  2. Allocates a 16-byte transport object (vtable at `[0x141cdc280]+0x10`) and initializes it at `0x140b87ed0`.
  3. Pushes the transport onto the vector at `net+0x1400`.
  4. Sets `net+0x1b24 = 0x0101`.
  5. Prints `net: hosting on Steam as %llu`, with the ID from `0x1411ba6c0`.
  6. Calls `0x1411babb0`, likely `CreateLobby`.
- The vector of transports suggests the dev build had a second, non-Steam transport.
- **Open:** the frame header, fragment and lane layout. The shim and mod don't need it.

## Q2 Mesh dialing rules: open

The shim's server-side `ConnectP2P` returns a fake handle, then reports `ProblemDetectedLocally` on the next `RunCallbacks`. If the game relies on the host dialing joiners, `dtserver.log` will show `the game dialed …`.

## Q3 SteamID checks: answered

- **Parser:** `0x140b346c0`, signature `41 56 55 57 56 53 48 83 EC 60 48 8B 81 90 00 00 00 C6 00 00`. It is called from `0x140b351a6` and `0x140b6a910`.
  - Input of any length other than 17 is refused with `that is not a join link or a Steam id`.
  - Input of length 17 is checked, 16 characters with SSE and then 1 more, to be all `0`–`9`. Then it is stored as a string at `net+0x1270`, with no check on the universe or the account type.
- **Consequence:** any 17-digit ID passes. dtserver IDs (universe 1, type 3, marker `0xD`) fall between 89227567617277952 (`0x013D000000000000`) and 89509042593988607 (`0x013DFFFFFFFFFFFF`), so they are always 17 digits.

## Q4 CLI release gate: answered; the shim hosts through the window loop's own arguments

- **`main`:** `0x141ad0d00`, signature `41 57 41 56 41 55 41 54 55 57 56 53 48 81 EC 58 09 00 00 C5 F8 11 B4 24 40 09 00 00 41 89 CC`. The first 19 bytes alone match 4 functions.
  - Arguments are compared by length and 8-byte immediates: `--version` (9), `+connect` (8, followed by an argument stored at `rsp+0x4f8`) and `+connect_lobby` (14, its number stored at `rsp+0x518`).
  - Any other argument logs the release message at `0x141ad1354` and exits with code 2.
  - `argv[1] == "--crash-report"` with argc > 3 switches to crash-report mode.
- **No parser for dev flags exists.** The strings `--host`, `--offscreen` and `--load-save` appear only in validation messages.
- **The options struct** is passed to the run functions, among them the window loop `0x1407a5060` (50 KB of code with a 0x2f3a8-byte frame). The session part sits at `rsp+0x490`:

  | Offset | Contents |
  |---|---|
  | `+0x00` | word, zeroed |
  | `+0x08` | string |
  | `+0x28` | dword = 1 |
  | `+0x68` | the `+connect` string |
  | `+0x88` | the lobby id |

  The meaning of the other fields is open.
- **Session start:** `0x140b352a0`, signature `41 57 41 56 41 55 41 54 55 57 56 53 48 81 EC 88 01 00 00 4C 89 C5`.
  - Called from the window loop at `0x1407a6e32` and from `0x140b04934`.
  - Handles both hosting and joining. It contains `hosting needs Steam`, `save the site in the editor before hosting`, `this site is too long to host` and `entered the lobby, but {0}`, and calls the host start at `0x140b35d96`.
- **Direct host (in use, `[host]`, `server/directhost.cpp`).** `main` ends by calling the window loop at `0x141ad3db1`. Its arguments:

  | Argument | Contents |
  |---|---|
  | `rcx` | a `std::string` (libstdc++: pointer, length, 16-byte buffer or capacity): the site `.toml` to open at start. Empty = the main menu |
  | `rdx` | the session options above. A non-zero word at `+0x00` = host the session (0 = play alone) |
  | `[rsp+0x20]` | byte: start the site over instead of loading its latest save |
  | `[rsp+0x28]` | pointer to a `std::string`: a `.save` to load. Empty = the site's latest save |

  The release build fills none of these from its command line, but the window loop still honours them: with a site and the host word set, it opens the site, loads its save and opens a hosted session, as the menu's **HOST** does. A site stem resolves to `<exe folder>data/sites/<stem>/<stem>.toml`, which the game finds in `data.pack`. The built-in sites are `flower_hill` and `valley` (the menu's "THE GAME'S SITES"). The exe also names `sites/crossroads/crossroads.toml`, but that file is not in the pack: the game logs `fatal: … File could not be opened for reading` and exits with code 1. Hosting `valley` from start-up was seen to work (hosting about 20 s after the restart).
  - **Hook:** the call's `rel32` is pointed at a stub that fills the fields in from `[host]` and jumps on to the window loop with every register and stack slot as `main` left them. Call signature `48 89 7C 24 78 C6 84 24 ?? ?? 00 00 00 4C 89 9C 24 ?? ?? 00 00 E8 ?? ?? ?? ?? 48 89 F9 89 C6`, the call at + 21 (1 match). A long string is allocated with the UCRT's `malloc`, because the game frees it with the UCRT's `free`.
  - **Seen:** on llvmpipe with no GPU the game logged `net: hosting on Steam` a few seconds after start-up, and the site was loaded about 11 s later. No menu is drawn or clicked, so `[autohost]` is no longer needed.

## Q5 Save routine: open, but the game already saves on its own

- **Seen on the server (2026-12-06):** while hosting, the game writes the site's save every 18000 ticks, 5 minutes at 60 ticks a second (`save: wrote …/saves/flower_hill.2.save at tick 309274`, then 327274, 345274, 363274), and once more as it closes. As it opens a site it logs `save: continuing … from …/saves/<site>.2.save`. Copies of earlier saves appear in the data home's `backup/` as `<site>.2-<UTC time>.save`. A site hosted for the first time (`valley`) wrote `valley.save`.
- So `[autosave]` is only needed for a different interval or a save on demand (the console's `save`), which still need the routine itself.

Leads: `--load-save` and `restart: relaunching %s` in `main` (`0x141ad3c26`, `0x141ad3a55`), and the per-account data home `<APPDATA>\Dirt Town\<account id>`.

## Q6 Local player 0: answered

- **Figures are walker machines.** Site load (`0x140ecc660`) creates 8 machines named `walker` (slot 0, the host) and `walker_1`..`walker_7`. They sit in the machines vector at `game+0x14c60`; `game+0x14b90` holds the first walker's index and `game+0x15134` the local player's slot.
- **Stowed or shown** is decided every tick in `0x140c8ddb0`, which logs `%s %s at tick %d, %d player(s)` on a change. Machine byte `+0xa1` is the stowed flag, and the collision shapes follow it (`0x1402e2a20(game+0x4890, shape, !stowed)`).
  - **Own walker:** stowed unless the control mode `game+0x15070` is 2 (on foot) and the controlled machine `game+0x1506c` is that walker.
  - **Other players' walkers:** stowed when the float at `+0xa8` of their state record (`game+0x15150`, 400 bytes each) is above 0.5. The owner's `state` frames carry it, so each player decides its own figure's visibility for everyone.
- **Site:** `0x140c8e460`:

  ```
  41 BE 01 00 00 00        mov r14d, 1                  ; stowed
  83 BF 70 50 01 00 02     cmp dword [rdi+0x15070], 2   ; on foot?
  0F 85 xx xx xx xx        jne <apply>                  ; no: stays stowed
  39 B7 6C 50 01 00        cmp [rdi+0x1506c], esi       ; driving this walker?
  41 0F 95 C6              setne r14b
  ```

- **Patch:** at signature + 13, write `90 E9` in place of `0F 85`, which turns the `jne` into a `jmp` to the same target. The signature is `41 BE 01 00 00 00 83 BF ?? ?? ?? ?? 02 0F 85 ?? ?? ?? ?? 39 B7 ?? ?? ?? ?? 41 0F 95 C6` (1 match). It is the `hide_server` patch, on by default and switched by the console's `hide on|off`.
- **Effect seen on the server:** before the patch the run logged `walker shown at tick 5820, 1 player(s)` once the host took control. With it, the walker never leaves the stowed state it loads in, and that line does not appear.
- **Confirmed from a joining player:** the figure and its name tag are both gone. The tag follows the stowed state, as it does for a player sitting in a machine.

## Q7 Player cap: answered

- **Site:** `0x140b53d8b`, inside the host's message handler `0x140b50db0`:

  ```
  140b53d7e  48 8D 84 24 50 02 00 00   lea rax, [rsp+0x250]
  140b53d86  48 89 44 24 70            mov [rsp+0x70], rax
  140b53d8b  41 83 F8 03               cmp r8d, 3
  140b53d8f  0F 8F ED 1C 00 00         jg  0x140b55a82   ; "the session holds %d players" (edx = 4)
  ```

- **Patch:** write `cap - 1` into the byte at signature + 16. The signature is `48 8D 84 24 ?? ?? 00 00 48 89 44 24 ?? 41 83 F8 03 0F 8F ?? ?? ?? ??` (1 match). It was applied and verified in the smoke test.
- **Ceiling:** the link mask is 8 bits (`linked 0x%02x`). Per-player arrays sized 4 have not been ruled out, so caps above 4 are experimental.

## Q8 Client UI and the join call: the join is answered; ImGui is not needed

**Join from the mod.** The game handles Steam's "join game" request, so the mod can start a join without calling game code.

- **Callback dispatch:** `0x1411bf200` runs `SteamAPI_ManualDispatch_RunFrame`, then loops over `SteamAPI_ManualDispatch_GetNextCallback` / `FreeLastCallback`. Both are imported from `steam_api64.dll`.
- **Callback 337** (`GameRichPresenceJoinRequested_t`, 264 bytes: a SteamID, then `m_rgchConnect[256]`): if the size is at least `0x108`, it copies the string at `+8`, skipping a leading `+connect `, into a global `std::string` at `0x141ae3720` and logs `steam: a friend asked to join %s`. Callback 333 (`GameLobbyJoinRequested_t`) stores a lobby ID at `0x1424edc40` the same way.
- **Taken by** `0x1411ba960`, which moves that string out. It has three callers:
  - The window loop `0x1407a5060`: the main menu loops (`0x1407a7058`) while the session's connect string (`+0x918`) and lobby ID (`+0x998`) are empty, calling the menu frame and then `0x1411ba960`. A pending request becomes the connect string, the menu ends, and session start (`0x140b352a0`) parses and dials it as for `+connect`.
  - The play frame `0x140790490` and the editor frame `0x140804e10` take it too and refuse it: `net: a join request during play is not supported yet` and `net: a join request in the editor is not supported yet`.
- **dtclient** hooks the two dispatch imports. When the player picks JOIN, the next `GetNextCallback` returns a callback 337 that the mod built, with `+connect <server id>`, and the matching `FreeLastCallback` is not passed to Steam. **Seen (2026-12-06):** at the main menu the game took it and dialed the server 5.4 s later, then joined and loaded the site.

**UI.** The browser is a Win32 panel the mod draws over the game window, owned by it, so the game's statically linked ImGui 1.92.9 (strings `Debug##Default`, `/imgui.ini`) needs no mapping. That keeps the mod free of code signatures, so a game update cannot break the browser. F7 is unused by the game (its debug dump is F8; the default bindings use no function keys).

## Q9 Steam calls on the host path: observed in the smoke test

With the shim in place and no GNS, the game:

1. Logged `steam: up, app 5275590, account 2130706433, build 27140130, branch public, deck 0`. The account is the low 32 bits of the server ID: 127.0.0.1.
2. Received the fake `UserStatsReceived_t` (`steam: stats received`).
3. Reached the main menu (`main menu: 2 site row(s)`).
4. Quit with `exit: code 0` on `WM_CLOSE`.

Hosting has not been run yet; it needs GNS and the autohost steps.

## Q10 Headless running: answered

The release game always opens a window and draws. A server needs neither, and drawing is what made a GPU necessary.

- **Offscreen flag:** the byte at `0x142712821`. The argument parser never sets it (`--offscreen` is refused, Q4), but the code behind it is all there. With it set, the window loop opens a hidden window, never claims it for the GPU (no swapchain, nothing presented) and sends audio to the dummy device. It has to be set before the window opens, so the shim sets it as Steam starts.
  - Found through the renderer's frame-ready check `0x1412e3490`, which tests it first: signature `48 83 EC 38 80 3D ?? ?? ?? ?? 00 74 ?? 0F B6 05 ?? ?? ?? ?? 84 C0 74 ??` (1 match), the flag's `rel32` at + 6.
- **Offscreen frame pacing:** `0x1412e3390` sleeps until the frame time at `[renderer+0x28]`, then moves it on by the interval in nanoseconds held in `.data` at `0x141ae4ec0` (16666667, 60 frames a second). The shim writes `[render] max_fps` there. Signature `E8 ?? ?? ?? ?? 48 8B 4B 28 48 89 C2 48 39 C8 0F 82 ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? 4C 8D 04 41` (1 match), the `rel32` at + 24.
  - **Ticks per frame:** the game runs at most 2 simulation ticks a frame, so the frame rate must be at least half of `tick_hz` or the simulation slows. At 15 frames a second the server ran only 30 ticks a second; at 30 it held 60 (3600 a minute).
  - An earlier cap that counted `SteamAPI_RunFrame` calls halved the frame rate, because the game calls it twice a frame.
- **The simulation runs on the GPU.** Each tick waits for the grains pass, reads it back, fills the next batch, records it and submits it, and the ground probes (`gather`) are compute dispatches too. So compute must keep running; only drawing can go.
- **No draws (`[render] draw = false`):** the game links SDL3 statically, and SDL's checked entry points name themselves in their error strings. The shim finds each `_REAL` function from its string (the string in `.rdata`, the `lea r64,[rip+disp]` that loads it, the function start from `.pdata`) and makes it return at once (`C3`): `SDL_DrawGPUPrimitives_REAL`, `SDL_DrawGPUIndexedPrimitives_REAL`, `SDL_DrawGPUPrimitivesIndirect_REAL`, `SDL_DrawGPUIndexedPrimitivesIndirect_REAL` and `SDL_BlitGPUTexture_REAL`. Render passes still begin and end, so the GPU only clears small targets.
- **Measured on Mesa llvmpipe (no GPU), Unraid, 30 frames a second, `graphics = "low"`, `render_scale = 50`, 640x400:**

  | llvmpipe threads (`LP_NUM_THREADS`) | CPU | GPU work a frame |
  |---|---|---|
  | 24 (all) | 6.6 cores | 16 ms |
  | 8 | 4.0 cores | 19 ms |
  | 4 | 3.3 cores | 28 ms, close to the 33 ms frame |

  Memory was about 5 GB. For comparison, the same server on an Intel Arc A770 uses about 1.1 cores. The ground probes match the CPU's, as on a GPU.
- **The site's size decides it.** Those figures are Flower Hill (3810 cells when loaded). Valley (22273 cells, a 9.3 MB save) on the same llvmpipe setup with 8 threads (2026-12-06):
  - It loaded in 71 s, against Flower Hill's 11 s.
  - It ran at 4.6 frames a second, so only about 9 ticks a second instead of 60.
  - Its ticks took 162 ms on average: the ground pass alone took 141 ms, spent waiting on the GPU.
  - It used about 9 GB of memory.
  - The shim's 10 s stop countdown took 30 s.

  So without a GPU, Valley runs at about a seventh of normal speed. Big sites need a GPU.
- **The same headless setup on an Intel Arc A770** (`draw = false`, 30 frames a second, 2026-12-06):

  | Site | Ticks a minute | Tick time | GPU work a frame | CPU | Memory | Load |
  |---|---|---|---|---|---|---|
  | Flower Hill | 3501 (first minute) | 1.7 ms | 0.4 ms (2.5% busy, render engine) | 0.3 cores | 1.1 GB, plus 0.7 GB of video memory | 2.5 s to hosting |
  | Valley | 3494 (first minute) | 3.8 ms | 0.5 ms | 0.5 cores | 3.7 GB | 60 s (building the site runs on the CPU) |

  A second server on the same card (the live one, still drawing for VNC) kept its 3600 ticks a minute and 5.2 ms ticks.
- **Open: a crash starting Valley over.** On the Arc, one fresh start of Valley crashed while the site was being built.
  - The log has `crash: exception 0xc0000005`: a write inside the heap allocator (ntdll, called by ucrtbase's malloc from `dirttown.exe+0x1acc5dc`). That points to heap corruption.
  - It came just after `map floor: ... from under the recipe's lowest bedrock`.
  - The next fresh start loaded fine (53 s), as did one earlier on llvmpipe, so it is intermittent.
  - Whether the game, Wine or the shim causes it is not known yet.
  - After a crash the game stays up behind an error box, so the web manager watches for it (README).
- **Open:** whether a full session plays correctly on llvmpipe (digging and dumping with players joined) has not been checked yet.

## Q11 Dirt Town Mod Manager: answered for v1.1 on the November build; support removed

**Mods are not supported (2026-12-06).** The project supports only the plain game. The server no longer reports a `data.pack` fingerprint or a mod list, and the browser has no Mods column. The findings below are kept for reference.

Read from the manager's v1.1 source (Nexus mod 54), 2026-12-06. The manager's GUI was never run. Its backend built the files in a scratch copy of the game, and the Steam install held them only for the join test, then got its own files back.

- **What it writes:**
  - **`data.pack`:** the "DIGP" pack, repacked from `_ModCache\VanillaUnpacked` plus the enabled mods. Loose files replace the original ones, and `.toml` files are merged key by key, in load order.
  - **`dirttown.exe`:** patched by `dirttown_addons.patch_exe` when any enabled mod has a `mod.toml`. It is always rebuilt from `dirttown.exe.bak`.
  - **Backups:** `data.pack.bak` and `dirttown.exe.bak`.
  - **State:** `_ModCache\mod_manager_state.json`, `{"order": [...], "enabled": [...]}`.
  - It never touches `version.dll` or `steam_api64.dll`. It starts the game with `dirttown.exe` directly, which still loads dtclient.
- **The exe patch:**
  - It rewrites a resource resolver, the loader calls into it, the W900, the catalog and the menu code.
  - It appends a `.dtvar` section; the section count and `SizeOfImage` grow.
  - The import directory is unchanged, so dtclient's IAT hooks still apply.
  - It picks addresses by exe size, for three known builds (November 31878144 bytes, December 32127488, December second update). It refuses others.
- **The shim's signatures on a patched exe** (November build, `patch_exe` with no mods): cap, hide_server, offscreen, frame interval and the window-loop call each match once, at the same addresses as on the plain exe.
  - A server on a manager-built `data.pack` and `dirttown.exe` (one mod) applied every patch and hosted Flower Hill.
- **Determinism:** building twice from the same mods gave byte-identical `data.pack` and `dirttown.exe`, so comparing `data.pack` fingerprints worked across players.
- **The game's own check:** joining a host whose `data.pack` differs fails in the game with "COULD NOT JOIN: your game data differs from the host's". The connection opens and closes at once (`1000 Application closed connection` on the server).
- **A join with the same mods on both sides works** (2026-12-06):
  - The client ran the manager-built `data.pack` and `dirttown.exe`, byte-identical to the server's.
  - dtclient loaded in the patched exe, and the browser showed **same**.
  - JOIN connected, and the player was in Flower Hill on the server (`players` listed them, `connected`).
- **Open:** the December builds' profiles, and vehicle mods with `[[catalog]]` rows, which patch more of the exe.
