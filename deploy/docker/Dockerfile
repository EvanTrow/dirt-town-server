# syntax=docker/dockerfile:1
# Dirt Town dedicated server: Wine + vkd3d-proton + Xvfb, run and managed by a web page
# (dtmanager, port 8080). No GPU is needed: with [render] draw = false the game only simulates,
# and Mesa's llvmpipe runs that on the CPU. A Vulkan GPU passed in takes the load off the CPU.
# The image holds no game files. Mount the server's game folder (the game, the dtserver shim,
# the GNS DLLs and dtserver.toml) at /opt/dtserver/game. See the README, "Docker".
#
# Build from the repository root:
#   docker build -f deploy/docker/Dockerfile -t dtserver .
FROM debian:trixie-slim

ARG WINE_BRANCH=stable
ARG VKD3D_PROTON_VERSION=3.2
ARG DXVK_VERSION=3.2
ARG WINETRICKS_REF=master
# The user the server runs as. Match the owner of the mounted game folder: Unraid shares are
# nobody:users, so build there with --build-arg DT_UID=99 --build-arg DT_GID=100.
ARG DT_UID=1000
ARG DT_GID=1000

ENV DEBIAN_FRONTEND=noninteractive \
    LANG=C.UTF-8

# Wine from WineHQ, for a current release. The 64-bit game still needs wine32 for the VC++
# runtime installer. Trixie's Mesa 25 supplies Vulkan for AMD (RADV) and Intel including Arc
# (ANV), plus llvmpipe (lavapipe), which runs Vulkan on the CPU: enough for a server that
# draws nothing. NVIDIA's driver comes in through the container toolkit. python3 runs the web
# manager. x11vnc and noVNC show the virtual screen when DT_VNC=1 (run.sh), to watch the game
# with [render] offscreen = false; they stay off otherwise.
RUN dpkg --add-architecture i386 \
 && apt-get update \
 && apt-get install -y --no-install-recommends \
      ca-certificates curl gnupg xvfb xauth zstd cabextract unzip tini procps python3 \
      libvulkan1 mesa-vulkan-drivers vulkan-tools \
      x11vnc novnc websockify \
 && mkdir -pm755 /etc/apt/keyrings \
 && curl -fsSL https://dl.winehq.org/wine-builds/winehq.key | gpg --dearmor -o /etc/apt/keyrings/winehq-archive.key \
 && curl -fsSL -o /etc/apt/sources.list.d/winehq-trixie.sources \
      https://dl.winehq.org/wine-builds/debian/dists/trixie/winehq-trixie.sources \
 && apt-get update \
 && apt-get install -y --no-install-recommends winehq-${WINE_BRANCH} \
 && curl -fsSL -o /usr/local/bin/winetricks \
      https://raw.githubusercontent.com/Winetricks/winetricks/${WINETRICKS_REF}/src/winetricks \
 && chmod 755 /usr/local/bin/winetricks \
 && rm -rf /var/lib/apt/lists/*

RUN (getent group ${DT_GID} >/dev/null || groupadd -g ${DT_GID} dtserver) \
 && useradd -m -u ${DT_UID} -g ${DT_GID} -s /bin/bash dtserver \
 && mkdir -p /opt/dtserver/game /opt/dtserver/dist \
 && chown -R ${DT_UID}:${DT_GID} /opt/dtserver

USER dtserver
ENV WINEPREFIX=/opt/dtserver/prefix \
    WINEARCH=win64 \
    WINEDEBUG=-all \
    DTSERVER_DIR=/opt/dtserver/game

# The prefix is built into the image: the VC++ runtime (GNS and its DLLs link against it),
# vkd3d-proton's d3d12/d3d12core, and DXVK's dxgi. The game makes its D3D12 swapchain through
# DXGI, and Wine's built-in dxgi can't drive vkd3d-proton (it crashes in wined3d), so this is
# the pairing Proton uses. run.sh sets the DLL overrides. Nothing in it needs to persist;
# the server's saves and logs go to the game folder (data_dir in dtserver.toml).
RUN xvfb-run -a sh -c 'WINEDLLOVERRIDES="mscoree,mshtml=" wineboot --init && wineserver -w \
      && winetricks -q --unattended vcrun2022 && wineserver -w' \
 && curl -fsSL "https://github.com/HansKristian-Work/vkd3d-proton/releases/download/v${VKD3D_PROTON_VERSION}/vkd3d-proton-${VKD3D_PROTON_VERSION}.tar.zst" \
      | tar --zstd -x -C /tmp \
 && cp /tmp/vkd3d-proton-${VKD3D_PROTON_VERSION}/x64/d3d12.dll \
       /tmp/vkd3d-proton-${VKD3D_PROTON_VERSION}/x64/d3d12core.dll \
       "$WINEPREFIX/drive_c/windows/system32/" \
 && curl -fsSL "https://github.com/doitsujin/dxvk/releases/download/v${DXVK_VERSION}/dxvk-${DXVK_VERSION}.tar.gz" \
      | tar -xz -C /tmp \
 && cp /tmp/dxvk-${DXVK_VERSION}/x64/dxgi.dll "$WINEPREFIX/drive_c/windows/system32/" \
 && rm -rf /tmp/vkd3d-proton-* /tmp/dxvk-* /home/dtserver/.cache

# The scripts and the web manager come last, so changing them doesn't rebuild the prefix.
USER root
COPY --chmod=755 deploy/linux/run.sh deploy/linux/dtctl deploy/docker/entrypoint.sh /opt/dtserver/
COPY deploy/manager/ /opt/dtserver/manager/
COPY deploy/dtserver.toml.example /opt/dtserver/
RUN sed -i 's/\r$//' /opt/dtserver/run.sh /opt/dtserver/dtctl /opt/dtserver/entrypoint.sh \
 && chmod -R a+rX,go-w /opt/dtserver/manager /opt/dtserver/dtserver.toml.example \
 && ln -s /opt/dtserver/dtctl /usr/local/bin/dtctl

USER dtserver
# llvmpipe's threads, when there is no GPU: 8 holds 30 frames a second on about 4 cores. The
# virtual screen only holds the game's hidden window.
ENV LP_NUM_THREADS=8 \
    DT_SCREEN=1024x768x24

VOLUME ["/opt/dtserver/game"]
EXPOSE 27015/udp 27016/udp
# The web manager (plain HTTP, no login until one is set). Publish it only to a reverse proxy with TLS.
EXPOSE 8080/tcp
# The site map (read-only, no controls): it can be published to players.
EXPOSE 8090/tcp
# Only with DT_VNC=1: VNC and noVNC (browser). Publish them on the LAN only, never the internet.
EXPOSE 5900/tcp 6080/tcp

# Healthy once the game is hosting. A server stopped from the web page shows as unhealthy.
HEALTHCHECK --interval=30s --timeout=20s --start-period=5m --retries=3 \
  CMD dtctl status | grep -Eq '^hosting +yes' || exit 1

ENTRYPOINT ["/usr/bin/tini", "--", "/opt/dtserver/entrypoint.sh"]
