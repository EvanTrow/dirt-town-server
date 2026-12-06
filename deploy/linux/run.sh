#!/usr/bin/env bash
# Runs the Dirt Town dedicated server under Wine (or Proton through umu-run) on a virtual display.
#
#   DTSERVER_DIR      server's copy of the game: dirttown.exe, data.pack, shaders/, the dtserver
#                     steam_api64.dll, GameNetworkingSockets.dll and its DLLs, dtserver.toml
#   WINEPREFIX        a prefix with vkd3d-proton (d3d12, d3d12core) and DXVK's dxgi installed
#   DT_RUNNER         "wine" (default) or "umu-run"
#   DT_SCREEN         the virtual screen                                       1920x1080x24
#   DT_VNC            1 = show the virtual screen over VNC, to host by hand or record the
#                     [autohost] steps. Needs x11vnc; noVNC (browser) too if installed.
#   DT_VNC_PASSWORD   required with DT_VNC=1. Classic VNC uses only the first 8 characters.
#   DT_VNC_PORT       x11vnc's port                                            5900
#   DT_NOVNC_PORT     noVNC's web port (http://<host>:<port>/vnc.html)         6080
set -euo pipefail

DTSERVER_DIR="${DTSERVER_DIR:-/opt/dtserver/game}"
export WINEPREFIX="${WINEPREFIX:-/opt/dtserver/prefix}"
export WINEDEBUG="${WINEDEBUG:--all}"
export WINEDLLOVERRIDES="${WINEDLLOVERRIDES:-steam_api64=n;d3d12=n;d3d12core=n;dxgi=n}"
RUNNER="${DT_RUNNER:-wine}"
SCREEN="${DT_SCREEN:-1920x1080x24}"

start_vnc() {
  if [ -z "${DT_VNC_PASSWORD:-}" ]; then
    echo "[run] DT_VNC=1 but DT_VNC_PASSWORD is empty; not starting VNC" >&2
    return
  fi
  if ! command -v x11vnc >/dev/null; then
    echo "[run] DT_VNC=1 but x11vnc is not installed; not starting VNC" >&2
    return
  fi
  local dir port webport
  dir="$(mktemp -d)"
  port="${DT_VNC_PORT:-5900}"
  webport="${DT_NOVNC_PORT:-6080}"
  x11vnc -storepasswd "$DT_VNC_PASSWORD" "$dir/passwd" >/dev/null 2>&1
  # Mouse and keys from the viewer reach the game the way a player's would.
  x11vnc -display "$DISPLAY" -auth "${XAUTHORITY:-}" -rfbauth "$dir/passwd" -rfbport "$port" \
    -forever -shared -quiet -noxdamage >"$dir/x11vnc.log" 2>&1 &
  echo "[run] VNC on port $port (display $DISPLAY)"
  local web=/usr/share/novnc
  if command -v websockify >/dev/null && [ -f "$web/vnc.html" ]; then
    websockify --web "$web" "$webport" "localhost:$port" >"$dir/novnc.log" 2>&1 &
    echo "[run] noVNC: http://<host>:$webport/vnc.html"
  fi
}

if [ "${1:-}" = "--in-display" ]; then
  # Called back by xvfb-run below, with DISPLAY and XAUTHORITY set for the virtual screen.
  [ "${DT_VNC:-0}" = 1 ] && start_vnc
  exec "$RUNNER" "$DTSERVER_DIR/dirttown.exe"
fi

cd "$DTSERVER_DIR"
# The game needs a display but nobody watches it. -noreset keeps Xvfb alive between clients.
exec xvfb-run --auto-servernum --server-args="-screen 0 ${SCREEN} -noreset" "$0" --in-display
