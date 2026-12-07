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

**Build 27184849:** `main`'s call into the window loop moved to `0x141b4ba6c` (window loop `0x1407d58f0`, followed by the `exit: code %d` log). It passes the same arguments: `rcx` site string, `rdx` options at `rsp+0x410`, `[rsp+0x20]` fresh, `[rsp+0x28]` save string. The signature is now `4C 89 84 24 ?? ?? 00 00 45 31 C0 C6 84 24 ?? ?? 00 00 00 C6 84 24 ?? ?? 00 00 00 E8 ?? ?? ?? ?? 48 89 E9 89 84 24` + 27 (1 match). The addresses below are build 27140130's.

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
- **Build 27184849:** the site moved to `0x140b9487a` and the `lea` now loads `r15` with no store after it: `4C 8D BC 24 ?? ?? 00 00 41 83 F8 03 0F 8F ?? ?? ?? ??` (1 match), the byte at + 11. The jump still goes to the same message with `edx = 4`.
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

## Q12 The site, as the site map reads it: answered for Flower Hill

**Build 27184849: refreshed 2026-12-07** by matching each place the old build uses an offset (the code around it, its own offsets and addresses masked) in the new build, and by diffing the functions named below instruction by instruction. The pump call is now `0x1407cf204` into the pump `0x140b9d390`, with G in `rbx`: `E9 ?? ?? ?? ?? 48 8B 8C 24 ?? ?? 04 00 48 89 DA E8 ?? ?? ?? ?? E9`, the call at + 16 (1 match). The session's players vector moved to `session+0x1440`; the shim still reads it from the pump. G's offsets moved: machines `0x14ee0`, first walker `0x14e10`, controlled `0x152ec`, control mode `0x152f0`, local slot `0x153b4`, owner slots `0x153b8`, state records `0x153d0`, remote `0x154d8`, driver `0x15668`, physics `0x48c0`, surface `0x3850`, grid `0x38ec`/`0x38f0`, cell `0x38fc`, origin `0x390c`/`0x3910`, water depth `0x39f0`, water edits (map `0x3a08`) first node `0x3a18` and count `0x3a20`, sea `0x7770`/`0x7774`, trees `0x10860`, tree count `0x16920`, species `0x10728`, rocks `0x23178`, rock bodies `0x11938`. Materials stay at `0x3090`, 0x170 bytes each with the no-grass byte still at + 0x48, but the site map colour moved from + 0x148 to + 0x14c (r, g, b at + 0x14c, + 0x150, + 0x154 wherever the game reads it). Unchanged: the surface's own fields (its accessors are byte-identical), the tree, rock, rock-body and species records, the machine name and stowed byte, the save-state vtable slot `0x190` (all 14 call sites), the player record's slot and name, the body reader and the rock hulls. The addresses below are build 27140130's.

Since shim 0.2.3 the shim finds the fields listed in `tools/re/maplocators.py` (`FIELDS`) in the running game at start-up, from code that uses them, so an update that only moves them needs no refresh. The locators were picked to match once in both builds and read each build's value.

Read 2026-12-06 with REA's Ghidra (12.2, now on JDK 25) and a probe in the shim (`map probe`), on a local server hosting Flower Hill. `server/worldmap.cpp` holds the code. G is the game object.

- **Where to read it:** the play frame `0x140790490` runs the hosted session's message pump `0x140b5c3b0(session, G)` once a frame. The shim redirects that call (a near stub, `mov rax, imm64; jmp rax`) and reads the site after the pump returns, on the game's thread between ticks.
  - Call site: `88 84 24 ?? ?? 00 00 E9 ?? ?? ?? ?? 48 8B 8C 24 ?? ?? ?? ?? 4C 89 F2 E8 ?? ?? ?? ??` (1 match), the call at + 23.
  - The session's players vector (`session+0x1418`) is taken from the pump's own `mov rdx,[rsi+begin]` ... `cmp rdx,[rsi+end]`. A player record has the slot (`i32` at + 8) and the persona name (`std::string` at + 0x70; the game is built with libstdc++, so a string is pointer then length).
  - The figure pass that runs the walker visibility pass `0x140c8ddb0` does not run on a server with nobody on foot locally, so it cannot carry the hook. Its call site still gives the machines offset: `80 BE ?? ?? ?? ?? 00 75 08 48 89 F1 E8 ?? ?? ?? ?? 48 89 F1 E8 ?? ?? ?? ?? 45 84 FF` (+ 20), and the pass opens with `mov rbp,[rcx+end]; mov rdx,[rcx+begin]` on `G+0x14c60`.
- **Machines:** `G+0x14c60`, a vector of machine pointers. A machine has its class name (`std::string` at + 8, `dozer`, `truck`, `walker_2`, ...) and a stowed byte at + 0xa1. Walkers are machines too: `walker`, `walker_2` .. `walker_8`.
  - **Pose:** the machine's own save-state call, vtable slot + 0x190, `SaveState(machine, G+0x4890 physics, out)`, writes body 0's position (3 doubles) then its rotation (4 floats) first, as the save does. Every implementation checked (dozer, truck, hauler, loader, bucket, forward station, walker) only reads Jolt (double precision) through `0x1402e3a50` and writes below + 0x190. The shim calls it into a zeroed 0x400-byte buffer and drops a machine whose call writes past + 0x190. The dozer read (79.235, 9.194, 138.618), as in the save.
  - The per-machine state records at `G+0x15150` (400 bytes each) are zero for the host's own machines, so they are not used.
  - **Players:** `G+0x15138` holds the player slot that runs each machine (`i32` per machine): a walker's player, and the machine a remote player drives. `G+0x15134` is the server's own slot, whose walker the map leaves out. `G+0x15258` (a byte per machine) is set on what a remote player runs: their walker, and the machine they drive. Checked with a player joined (slot 1): their walker `walker_2` is stowed while they drive, and the dozer they drive has slot 1 and the remote byte. `G+0x153e8` (a byte per machine, slot + 1) stayed 0 for that player, so the map takes a stowed walker's machine from the slot and the remote byte, and the byte only for the host. The session's names (`session+0x1418`, slot at + 8, name at + 0x70) matched. **Open:** whether a machine keeps its slot after the player gets out (the map only looks one up for a stowed walker), and which machine wins if one player is marked on two.
- **The ground:** the CPU mirror the physics and the game's own site map read. Grid: width `G+0x38cc`, height `G+0x38d0`, cell `G+0x38dc` (0.25 m), origin in cells `G+0x38ec`, `G+0x38f0`. Cell (ix, iz) is centred at ((ix + ox + 0.5) cell, (iz + oz + 0.5) cell).
  - The surface S is at `G+0x3830`: `+0x9c` cells across, `+0xa4` blocks across (32 by 32 cells), `+0xe8` base cells, `+0x118` a height field, `+0x140` the list of edited base cells, `+0x1f8` per block a vector of slots, `+0x230` the pool of edited cells (slot × 1024 + cell in block), `+0x708` edited cells per block, `+0x818` and `+0x830` the mirror's and the GPU's version per block, `+0x878` per block a flag the game sets (bit 1) when the mirror is behind. The shim sets it as the game does.
  - A cell is 0x20 bytes: base, a, b (floats), bits (`u32`), 4 layer thicknesses. The top material is `(bits >> 8L) & 0x1f` for the highest layer L with a thickness; grass is `7 - ((bits >> 21) & 7)` when `bits & 0xe000`, else 0. The height is the larger of the height field and the slots' totals. The shim copies the game's accessors `0x14072fc50` (height), `0x14072fd50` (top cell) and `0x14071f470` (base).
  - **Materials:** `G+0x3090`, 0x170 bytes each: name (`std::string`), no-grass byte at + 0x48, the site map colour (3 floats) at + 0x148. Flower Hill has 16, from sand to rusty_ore.
  - **Water:** a depth per cell in `G+0x39d0`, with edits in a hash map whose first node is at `G+0x39f8` (key + 8, depth + 0xc) and count at `G+0x3a00`. The site's water level: on at `G+0x7710`, height at `G+0x7714`.
  - On Flower Hill (128 by 264 m) a pass at 1 m reads in about 1 ms. **Open:** whether the mirror follows players' digging within the 30 s, with a player digging.
- **Trees:** `G+0x106c0`, 0x2e0 bytes each: species (`u32`), scale (float), seed, variant (the species' model, 0..6), a tilt quaternion at + 0x10, the yaw in radians at + 0x20, the position (3 doubles) at + 0xc0, a standing byte at + 0xe0. `G+0x163a0` counts trees planted. The species are at `G+0x10588`, 0x138 bytes each, led by the name (`pine`, `birch`, `oak`). Flower Hill has 469 pines.
  - **Species record:** trunk radius at + 0x20, height + 0x24, canopy radius + 0x28, canopy bottom + 0x2c, root radius + 0x30, root depth + 0x34 (as in `trees.toml`).
  - **Bodies:** each tree has a Jolt body ID at + 0x2c4: a static body while it stands, a new moving one once it is felled. A standing tree's body is (height − root depth) × scale / 2 up its trunk from the base (5.04 m on a 0.754 pine), with the tilt as its rotation. The `[[fell]]` op `0x141171460` places a log's body the same way: butt + rotation × (0, that, 0).
  - **Felled trees and cut pieces:** the standing byte goes to 0 and the record keeps where the tree stood; the body is where it lies. Cutting makes more records of the same tree (same base, yaw and scale), each with its part of the tree as fractions of the height at + 0xe4 (from) and + 0xe8 (to), and its own body, which keeps the whole tree's frame: on a cut piece the record's point at + 0x40 is the middle of its part in that frame and + 0x60 the whole tree's tip. The record also keeps the body's pose twice (+ 0x160 and + 0x1b8, doubles then the rotation). So the map takes a felled tree's base as its body less that offset, with the body's rotation in place of the tilt, and draws only its part. Flower Hill's save had 12 such records, cut from 0–0.35 up to 0.71–1.
- **Rocks:** `G+0x22b10`, 0x60 bytes each, filled by the site's rock pass `0x140cb8d80` (its caller passes `G+0x22b10`, `+0x22b28`, `+0x22b40`) from the site's `[[rock]]` editor ops and its `rocks` features (the thrower `0x140cb7ee0`, "rocks: %s throws %zu rocks over %u blocks").
  - A rock: x, z (floats); a sink at + 8; a rotation quaternion at + 0x10; half sizes x, y, z at + 0x20; material at + 0x30 (6, rock); variant at + 0x34; y at + 0x38; the editor op at + 0x44 (-1 for a feature's rocks); its own hull points (a vector, empty here) at + 0x48.
  - A thrown rock has variant -1 and y NaN. Its variant is a hash of the bits of x and z, as in `0x140cb8d80`: `h = x * 0x9e3779b9 ^ z; h = (h >> 16 ^ h) * 0x7feb352d; h = (h ^ h >> 15) * 0x846ca68b; (h ^ h >> 16) % 5`. It sits on the ground, at ground + sink + half height (`0x140cb6cc0`).
  - The five unit hulls are a static that the size function `0x14031bcf0` builds on first use (`0x14031b1e0`): five vectors of 16-byte points, 37 to 45 points each, right after the function's guard byte. Found from `C7 41 0C 00 00 00 00 0F B6 05 ?? ?? ?? ?? 49 89 C9 84 C0 0F 84 ?? ?? ?? ?? C5 E2 5A C3` (1 match), the guard's `rel32` at + 10. A rock is its variant's hull scaled by its half sizes.
  - Flower Hill has 1170: 876 placed by editor ops, 294 thrown.
  - **Where a rock is now:** the rock list keeps where the site put it. Every loose piece of rock has a 0x480-byte record in the vector at `G+0x11760`, appended when its Jolt body is made: by `0x140cb57b0` for a site rock, `0x140cb0280` for one taken out of the ground ("take: rock %u of %zu own points ..."), `0x140cb1150` for blast and split pieces. Record: body ID (+ 0), half sizes (+ 0x10), material (+ 0x2c), where it was made (3 doubles, + 0x40), variant (+ 0x70), its own hull points in metres (a vector of float4 at + 0x78; empty means the variant's unit hull scaled by the half sizes, as the shape builder `0x14031a5a0` does; at most 32). A site rock's body is at its centre. The order is not the rock list's.
  - **Reading a body:** `0x1402e3a50(G+0x4890, body ID, out)` is the game's own read through the Jolt body interface: position (3 doubles), rotation (4 floats), then the velocities, 0x40 bytes. A body that is gone reads as (0, 0, 0). Signature `41 56 57 56 53 48 81 EC A8 00 00 00 C5 F8 11 74 24 70 C5 F8 11 BC 24 80 00 00 00 C5 78 11 84 24 90 00 00 00 48 8B 41 28 48 8B 78 38` (1 match).
- **Dead ends:** `G+0x22f20` held 295 records of 0xe88 bytes once and none on the next start. The 294-long vectors at `G+0x2818`, `+0x10960`, `+0x16220` and `+0x16238` are not rock transforms, and the `u32`s are not body IDs.

## Q13 The game's model files: answered

Read 2026-12-06 from the Mod Manager's source (Q11) and the files themselves. `deploy/manager/dtassets.py` reads them.

- **`data.pack` ("DIGP"):** a 32-byte XOR keyed by file position over everything after the magic; then `u32` version 1, `u64` index offset, `u64` index length. The index, at the end: `u32` count, then each entry `u16` name length, name, `u8` flag (1 = raw DEFLATE), `u64` offset, `u64` size, `u64` stored size. The key is in `dirttown.exe`'s `.rdata`, stored rotated by 4 bytes; the reader finds it there from the header, so no key is kept in the repository.
- **`.mesh` ("DIGM" v2 to v4):** `u32` version, nodes, submeshes, vertices, indices; nodes of 64 bytes (name in 32, parent `i32`, position, rotation quaternion); submeshes (node, material, first index, count, base vertex); vertices of 28 bytes (position, normal, RGBA colour); `u32` indices. v4 adds paint areas: a count, 32-byte names, then a paint index per submesh.
  - Materials 0 and 1 are the machine's paint and trim, 8 and 9 a tree's trunk and canopy, 10 the vertex colours; the rest follow `look.toml`'s `[machine]` colours.
  - **Trees** (`pines.mesh`, `birches.mesh`, and `trees.mesh` for oak) are one unit tall; the game scales them by the species' `height` in `trees.toml` (pine 14 m) and the tree's own scale. Each `@1`, `@2` child is a coarser level.
- **`.coarse` ("DIGC"):** levels and submeshes, then per level and submesh a (first, count) into its own index list over the mesh's vertices. The map uses the coarsest.
- **`.skin` ("DIGS"):** bones and animation clips, then 44-byte vertices and `u32` indices at the end. The map uses the bind pose of `avatar/bare_body.skin`.
- **Where a mesh sits against the pose** (the machine's first body). From the machine's `.toml`:
  - The dozer is modelled Z up with x forward; turned to the game's frame (x, y, z) to (y, z, x), its `[mesh] offset` (0, -0.98, 1.558) centres its tracks on the body.
  - The truck, tractor and hooklift give `[body] mesh_offset`.
  - Otherwise the `[wheels]` `hub_y` (or `axle_y`) against the mesh's wheel nodes gives the height: 1.10 m for the hauler, where its body was measured 1.16 m above the ground.
  - An articulated machine's pose is its front body's, and its mesh is drawn from the rear body's frame (the large loader) or the hinge (the hauler). The rear axle and the hinges (`rear_axle_z`, `hinge_rear_z`, `hinge_front_z`) give the front body's place in the mesh: 2.2 m for the loader, where its mesh has a `front` node at 2.2 m. The loader's bucket is a machine of its own (`large_loader_bucket`), so the map draws the mesh's `bucket` node by itself at that machine's pose.
  - **Open:** the angle between an articulated machine's halves; the map draws the rear half straight.

## Q14 A sale's crew: answered for build 27184849

Read 2026-12-07 from `dirttown.exe` (scratchpad capstone scripts: string references, callers, byte dumps). A lone player on a dtserver saw "crew of 2" on the truck card and was paid as one of two.

- **Pay:** `0x140569f80(sale in xmm0, n in edx, G+0x2ba0 in r8)` returns `sale × crew[min(n, len) - 1] / n`, with n below 1 taken as 1. `crew` is the `[pay] crew` list ("%s: [pay] crew is missing, empty or holds a figure not above 0"). The card's "x{0} / {1}" line is that factor and n; the result is added to the account (`G+0x113a8`, and `G+0x113b8`).
- **The seller counts n.** The sell function `0x140ec03a0` (logs "sell: %s sold %.2f t for %.2f at tick %d, %.2f of it paid each of a crew of %d") sets n to the number of 40-byte entries in the player list `G+0x159f8`..`G+0x15a00` (1 when it is empty), stores it at sale + 0x28, which the card shows ("crew of {0}"), and pays. The list holds the host, so the server's seat counts. On a client (`G+0x15a88` set) the sale is queued for the host with n at + 0x10 of the 0x30-byte record in `G+0x15250`.
- **The host pays on the seller's n.** The host's handler for a player's sale (logs "sell: %splayer %d sold ... %zu of its %zu rocks and %zu grains of this peer's taken off here") calls pay with n from its stack argument `[rsp+0x190]`, not its own count: `mov edx,[rsp+0x190]; lea r8,[rbx+0x2ba0]; vmovupd xmm0,xmm7; call <pay>` at `0x140eddb0a`, G in rbx.
- **Fix (`common/crew.h`):**
  - dtclient: the sell function's `cmovne edx,eax; mov [r12+0x28],edx` jumps to a stub that takes one off n (not below 1) while the server's welcome says it is not crew (its third field, "1" while `hide_server` is on). The card and the sale sent to the server then show the players alone. Signature `48 8B 89 ?? ?? ?? ?? 49 89 D4 44 89 CF 48 8B 83 ?? ?? ?? ?? 4C 89 84 24 ?? ?? ?? ?? 49 B8 CD CC CC CC CC CC CC CC BA 01 00 00 00 C4 C1 7B 10 44 24 ?? 48 29 C8 48 C1 F8 03 49 0F AF C0 48 39 8B ?? ?? ?? ?? 4C 8D 83 ?? ?? ?? ?? 0F 45 D0 41 89 54 24 ?? E8` (1 match), which also gives the list's offsets and the sale's field.
  - dtserver: the handler's `mov edx,[rsp+0x190]` jumps to a stub that, while `hide_server` is on, counts the host's own list less one and writes it back, so the account and the "sell:" log line use the players alone, whatever the client sent. Signature `8B 94 24 ?? ?? 00 00 4C 8D 83 ?? ?? ?? ?? C5 F9 10 C7 E8` (1 match).
- **Open:** checked against the exe only (both stubs disassembled in place). Not yet seen with a player selling on a server. Whether the host sends its account to the players, so that a player on an older client sees the host's figure rather than its own, is not known.
