#!/usr/bin/env bash
# Container entrypoint: checks the game folder, finds the GPU (if any), then hands over to the web
# manager, which runs the server (run.sh), restarts it if it dies, and turns `docker stop` into the
# console's clean stop (warn players, kick them, close the game). With DT_WEB=0 this script runs
# the server itself, with no web page.
#
#   DTSERVER_DIR      the server's game folder (a volume)              /opt/dtserver/game
#   DT_DIST_DIR       optional: DLLs copied into the game folder at   /opt/dtserver/dist
#                     every start (the shim and GNS), so a game update
#                     that restores Steam's steam_api64.dll is undone
#   DT_STOP_SECONDS   warning time on docker stop                      10
#   DT_STOP_REASON    shown to players on docker stop                  "the server is restarting"
#   DT_REQUIRE_GPU    1 = refuse to start on a software Vulkan device  0
#   DTCTL_PASSWORD    the console password, if dtserver.toml sets one
#   DT_WEB            1 = the web manager (port 8080; no password)     1
#                     and the site map (port 8090; read-only)
#   LP_NUM_THREADS    CPU threads for llvmpipe when there is no GPU    8
#   DT_VNC            1 = show the screen over VNC (5900) and noVNC (6080); see run.sh  0
#   DT_VNC_PASSWORD   required with DT_VNC=1
set -euo pipefail

GAME="${DTSERVER_DIR:-/opt/dtserver/game}"
DIST="${DT_DIST_DIR:-/opt/dtserver/dist}"
log() { printf '[entrypoint] %s\n' "$*"; }
die() { log "error: $*"; exit 1; }

[ -d "$GAME" ] || die "$GAME is missing; mount the server's game folder there"
[ -w "$GAME" ] || die "$GAME is not writable by uid $(id -u); on the host: chown -R $(id -u):$(id -g) <game folder>"

if [ -d "$DIST" ] && compgen -G "$DIST/*.dll" >/dev/null; then
  cp -f "$DIST"/*.dll "$GAME"/
  log "copied $(compgen -G "$DIST/*.dll" | wc -l) DLL(s) from $DIST into the game folder"
fi

[ -f "$GAME/dirttown.exe" ] || die "no dirttown.exe in $GAME"
grep -qa DtServerShimVersion "$GAME/steam_api64.dll" 2>/dev/null \
  || die "$GAME/steam_api64.dll is not the dtserver shim; copy build\\steam_api64.dll over it (or into $DIST)"
[ -f "$GAME/GameNetworkingSockets.dll" ] \
  || die "no GameNetworkingSockets.dll in $GAME (docs/runbook.md, \"Getting GameNetworkingSockets.dll\")"
if [ ! -f "$GAME/dtserver.toml" ]; then
  [ "${DT_WEB:-1}" != 0 ] || die "no dtserver.toml in $GAME (start from deploy/dtserver.toml.example)"
  # The web page can fill it in: public_ip left empty keeps the server from starting until then.
  sed 's/^public_ip = .*/public_ip = ""/' /opt/dtserver/dtserver.toml.example > "$GAME/dtserver.toml"
  log "made $GAME/dtserver.toml from the example; set public_ip on the web page's Settings tab"
fi

# NVIDIA: the container toolkit mounts the driver. Older toolkits leave out the Vulkan ICD file,
# so point the loader at the driver ourselves when it is missing.
if compgen -G '/usr/lib/x86_64-linux-gnu/libGLX_nvidia.so.*' >/dev/null \
   && ! compgen -G '/etc/vulkan/icd.d/nvidia_icd*.json' >/dev/null \
   && ! compgen -G '/usr/share/vulkan/icd.d/nvidia_icd*.json' >/dev/null; then
  printf '{"file_format_version":"1.0.0","ICD":{"library_path":"libGLX_nvidia.so.0","api_version":"1.3"}}\n' \
    > /tmp/nvidia_icd.json
  export VK_ADD_DRIVER_FILES="/tmp/nvidia_icd.json${VK_ADD_DRIVER_FILES:+:$VK_ADD_DRIVER_FILES}"
  log "NVIDIA driver found without a Vulkan ICD file; using /tmp/nvidia_icd.json"
fi

# Mesa's hardware Vulkan drivers (Intel ANV, AMD RADV) present to X through DRI3, which Xvfb
# lacks: the swapchain fails with "No DRI3 support detected". "sw" makes Mesa copy each frame
# through the CPU instead, which is plenty for a window nobody watches. NVIDIA ignores it.
export MESA_VK_WSI_DEBUG="${MESA_VK_WSI_DEBUG:-sw}"
# That CPU path never signals VK_KHR_present_wait, and vkd3d-proton paces frames with it: the
# game's main thread then spins in a fence wait forever (seen on an Arc A770). Without it
# vkd3d-proton falls back to plain pacing ("Latency will increase"), which a server doesn't mind.
export VKD3D_DISABLE_EXTENSIONS="${VKD3D_DISABLE_EXTENSIONS:-VK_KHR_present_wait}"

gpus="$(vulkaninfo --summary 2>/dev/null | sed -n 's/^[[:space:]]*deviceName[[:space:]]*=[[:space:]]*//p' || true)"
if [ -z "$gpus" ]; then
  log "warning: no Vulkan device found. NVIDIA: install the NVIDIA Container Toolkit and use compose.nvidia.yaml. AMD/Intel: pass /dev/dri (compose.dri.yaml)."
  [ "${DT_REQUIRE_GPU:-0}" = 1 ] && die "DT_REQUIRE_GPU=1 and there is no Vulkan device"
else
  while IFS= read -r g; do log "Vulkan device: $g"; done <<<"$gpus"
  if ! grep -qv -i 'llvmpipe' <<<"$gpus"; then
    log "no GPU: llvmpipe runs the game's GPU simulation on ${LP_NUM_THREADS:-all} CPU threads. Keep [render] draw = false (about 4 cores at 30 frames a second)."
    [ "${DT_REQUIRE_GPU:-0}" = 1 ] && die "DT_REQUIRE_GPU=1 and only a software Vulkan device was found"
  fi
fi

if [ "${DT_WEB:-1}" != 0 ]; then
  exec python3 -u /opt/dtserver/manager/dtmanager.py
fi

child=""
stopping=0
stop_server() {
  [ "$stopping" = 1 ] && return
  stopping=1
  log "stop requested: warning players for ${DT_STOP_SECONDS:-10} s, then closing the game"
  if ! dtctl stop "${DT_STOP_SECONDS:-10}" "${DT_STOP_REASON:-the server is restarting}"; then
    log "the console did not answer; ending the server"
    [ -n "$child" ] && kill -TERM "$child" 2>/dev/null || true
  fi
}
trap stop_server TERM INT

/opt/dtserver/run.sh &
child=$!
log "server started (pid $child); console: docker exec <container> dtctl status"

set +e
while :; do
  wait "$child"
  rc=$?
  kill -0 "$child" 2>/dev/null || break   # a trap interrupted wait; keep waiting for the exit
done
log "server exited with status $rc"
exit "$rc"
