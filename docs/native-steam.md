# Optional native Steam transport

The existing direct-IP/GNS transport remains the default. Native Steam uses
Valve's game-server P2P transport and permits stock clients to join by the
Steam-provided game-server ID. The client mod is still needed for features
that depend on its side channel (such as the upstream in-game chat overlay).

## Setup (Windows x64, or Wine/Proton on Linux)

1. Stop the instance. Back up the current shim and game data.
2. In your authorized Dirt Town game installation, keep the replacement
   server shim at the usual steam_api64.dll location. Put the original Valve
   Steam API runtime in steam-native/steam_api64_native.dll, with its matching
   required Steam runtime dependencies (including steamclient64.dll) in that
   private directory. No Valve runtime is distributed by this change.
3. Create an empty steam-native/enable file next to the game executable.
   The native data directory is serverdata-native, independent from the
   default direct-IP profile. Retain the usual dtserver.toml configuration,
   including public_ip and game_port.
4. For a persistent identity use a game server login token (GSLT) for AppID
   5275590, one per server instance. Set STEAM_GSLT in the server process
   environment or provide a private steam-native/gslt.txt containing one
   token. A nonempty environment value takes precedence; if neither exists,
   anonymous login is attempted. Never commit or print credentials. Restrict
   access to the environment, token file and any backups.
5. Start and check status. A persistent ID should be stable across a restart.
   An invalid/rejected configured token must fail rather than silently fall
   back to another identity. Join with the stock game's Join field using the
   reported ID. The invite command prints shareable connection information,
   not a Steam friend invitation or public lobby listing.

For native P2P connections, address-based rules may not identify a player
(the peer address may be absent). Prefer SteamID whitelist/ban entries.
Existing direct-IP GNS rate tuning is not applied as native Steam tuning.
Native Steam does not provide authorized Workshop downloads through a GSLT;
SteamCMD account downloads are a separate future integration.

## Test status

Built with MSVC Windows x64 against upstream 61e52ae066d9b2c66f92d7c8bc129d2081f46f50.
The unit suite covers token parsing and account-type checks alongside the
upstream tests. Native login, rejected token, anonymous mode, repeated
restart with stable ID, stock client join, direct-IP regression, whitelist,
chat side-channel interaction and Wine operation must be verified on a
disposable game instance before release. This is not a game update or a
complete GGH release; manual-save and map hotfixes are separate work.
