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

## Q4 CLI release gate: answered, and there is nothing to patch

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
- **Next step for a direct auto-host:** find which field the window loop tests before `0x1407a6e32`, then set it (and the site) in a hook on `0x1407a5060`.

## Q5 Save routine: open

Leads: `--load-save` and `restart: relaunching %s` in `main` (`0x141ad3c26`, `0x141ad3a55`), and the per-account data home `<APPDATA>\Dirt Town\<account id>`.

## Q6 Local player 0: open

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

## Q8 Client UI (ImGui): open

The plan's REA `match_native_functions` approach stands. It is not needed for joining, because the Join box takes a server ID (Q3).

## Q9 Steam calls on the host path: observed in the smoke test

With the shim in place and no GNS, the game:

1. Logged `steam: up, app 5275590, account 2130706433, build 27140130, branch public, deck 0`. The account is the low 32 bits of the server ID: 127.0.0.1.
2. Received the fake `UserStatsReceived_t` (`steam: stats received`).
3. Reached the main menu (`main menu: 2 site row(s)`).
4. Quit with `exit: code 0` on `WM_CLOSE`.

Hosting has not been run yet; it needs GNS and the autohost steps.
