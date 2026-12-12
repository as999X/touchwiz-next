#!/bin/bash
# touchwiz-next-preview.sh — TouchWiz Next in a window on your PC, without the tablet.
# It runs in a Debian 13 container (podman, no root) with the PC's own kernel: the same Debian, wlroots 0.18,
# GTK and GStreamer as the tablet, so the look and behaviour are those of the tablet (only the tablet's hardware is
# missing: Wi-Fi, battery, rotation sensor, its GPU). The mouse is the finger: drag from the bottom edge for the
# gestures, from the left/right edge for Back.
#
#   bash tools/touchwiz-next-preview.sh --fw ~/Downloads/MOT-P3110XWBLH3-....zip    first time: your firmware's pictures
#   bash tools/touchwiz-next-preview.sh                      landscape 1024 x 600 (the tablet's screen)
#   bash tools/touchwiz-next-preview.sh --portrait           600 x 1024
#   bash tools/touchwiz-next-preview.sh --setup              the first-boot setup screen
#   bash tools/touchwiz-next-preview.sh --app goya-settings  one app on the TouchWiz Next desktop
#   bash tools/touchwiz-next-preview.sh --rebuild            build the container again (new Debian updates)
# Your code changes are built again at every start (only what changed, a few seconds).
# Everything it keeps is in ~/.cache/touchwiz-next-preview (the container's home: settings, files).
# The Samsung pictures go to ~/.local/share/goya/touchwiz: from YOUR firmware, for you only.
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
[ -f "$HERE/meson.build" ] || { echo "run it from the TouchWiz Next folder (tools/touchwiz-next-preview.sh)"; exit 1; }
[ "$(id -u)" != 0 ] || { echo "run it as yourself, not with sudo"; exit 1; }
C=$HOME/.cache/touchwiz-next-preview; TW=$HOME/.local/share/goya/touchwiz; IMG=touchwiz-next-preview
mkdir -p "$C/home" "$C/build" "$TW"
SIZE=1024x600; SETUP=0; APP=""; FW=""; REBUILD=0
while [ $# -gt 0 ]; do
	case "$1" in
	--portrait) SIZE=600x1024 ;; --setup) SETUP=1 ;; --rebuild) REBUILD=1 ;;
	--app) APP=$2; shift ;; --fw) FW=$2; shift ;;
	-h|--help) sed -n 2,17p "$0"; exit 0 ;;
	*) echo "unknown: $1 (see --help)"; exit 2 ;;
	esac; shift
done
command -v podman >/dev/null || { echo "=== installing podman (asks for your password once)"; sudo dnf install -y podman; }
[ -n "${WAYLAND_DISPLAY:-}" ] && [ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ] || { echo "start it from a Wayland desktop (GNOME / KDE on Fedora are)"; exit 1; }

# ---- 1. the Samsung pictures, sounds and fonts, from your firmware (no root: debugfs reads the system image)
if [ ! -d "$TW/ics-launcher2" ]; then
	[ -n "$FW" ] || { echo "first time: give your GT-P3110 firmware:  --fw ~/Downloads/MOT-P3110XWBLH3-....zip"; exit 1; }
	command -v debugfs >/dev/null || sudo dnf install -y e2fsprogs
	T=$(mktemp -d "$C/fw.XXXX"); trap 'rm -rf "$T"' EXIT
	echo "=== taking the pictures out of $(basename "$FW") (a few minutes)"
	python3 "$HERE/tools/tabwiz-fw-extract" "$FW" "$T/system.img"
	mkdir -p "$T/p3110"
	debugfs -R "rdump /app /framework /fonts /media /build.prop $T/p3110" "$T/system.img" >/dev/null 2>&1 || true
	[ -d "$T/p3110/app" ] || { echo "could not read the system image of the firmware"; exit 1; }
	rm -f "$T/system.img"
	python3 "$HERE/tools/goya-import-touchwiz" --dest "$TW" "$T" | sed 's/^/    /'
	rm -rf "$T"; trap - EXIT
fi

# ---- 2. the container: Debian 13 with what TouchWiz Next needs (made once, ~1 GB)
if [ "$REBUILD" = 1 ] || ! podman image exists "$IMG"; then
	echo "=== making the Debian 13 container (once, a few minutes)"
	podman build -t "$IMG" -f - "$C" <<'CF'
FROM docker.io/library/debian:trixie
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
	build-essential meson ninja-build pkg-config libwlroots-0.18-dev libwayland-dev libxkbcommon-dev libcairo2-dev \
	libpango1.0-dev libgdk-pixbuf-2.0-dev libdrm-dev libpixman-1-dev libxcb1-dev libcurl4-openssl-dev libjson-c-dev \
	libjpeg-dev libvterm-dev libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev wayland-protocols libcrypt-dev \
	xwayland python3-gi python3-gi-cairo gir1.2-gtk-3.0 gir1.2-webkit2-4.1 librsvg2-common dconf-cli \
	gstreamer1.0-plugins-base gstreamer1.0-plugins-good gstreamer1.0-libav gstreamer1.0-pipewire pipewire-bin \
	fonts-roboto fonts-noto-core fonts-noto-color-emoji fontconfig grim network-manager tzdata sudo \
	libgl1-mesa-dri libegl-mesa0 mesa-utils ca-certificates python3-pil xdg-utils dbus dbus-user-session \
	&& rm -rf /var/lib/apt/lists/*
RUN echo 'ALL ALL=(ALL) NOPASSWD: ALL' > /etc/sudoers.d/preview && mkdir -p /home/goya && chmod 777 /home/goya
CF
fi

# ---- 3. build (incremental) and start inside the container, in a window
GPU=(); [ -d /dev/dri ] && GPU=(--device /dev/dri)
cat > "$C/run.sh" <<'RUN'
#!/bin/bash
set -e
B=/build/b
if [ ! -f $B/build.ninja ]; then meson setup $B /src --prefix=/usr/local --buildtype=debugoptimized >/build/meson.log; fi
echo "=== building TouchWiz Next"; ninja -C $B | tail -1
sudo ninja -C $B install >/dev/null
sudo mkdir -p /usr/local/share/applications /usr/local/share/goya
for d in /src/data/goya-*.desktop /src/data/org.goya.*.desktop; do sudo cp "$d" /usr/local/share/applications/; done
sudo install -m 755 /src/browser/goya-browser /usr/local/bin/goya-browser
sudo cp -r /src/data/lockfx /src/data/live /usr/local/share/goya/ 2>/dev/null || true
sudo install -m 755 /src/system/tabwiz-desktops /usr/local/sbin/ 2>/dev/null || true
sudo ln -sfn /home/goya/.local/share/goya/touchwiz /usr/local/share/goya/touchwiz
mkdir -p ~/.local/share/fonts; ln -sfn ~/.local/share/goya/touchwiz/fonts ~/.local/share/fonts/goya-touchwiz; fc-cache -f >/dev/null 2>&1 || true
export WLR_BACKENDS=wayland WLR_NO_HARDWARE_CURSORS=1   # XDG_CURRENT_DESKTOP=Goya is set by goya-desktop
if [ ! -e /dev/dri/renderD128 ]; then export WLR_RENDERER=pixman; echo "    (no graphics chip: drawing on the processor; the window may not open on every PC)"; fi
# the preview: the screen never turns off by itself, no lock screen at the start
mkdir -p ~/.config/goya; touch ~/.config/goya/desktop.conf
grep -q '^idle=' ~/.config/goya/desktop.conf || echo 'idle=0' >> ~/.config/goya/desktop.conf
grep -q '^lock_on_boot=' ~/.config/goya/desktop.conf || echo 'lock_on_boot=0' >> ~/.config/goya/desktop.conf
if [ "$PREVIEW_SETUP" = 1 ]; then
	sudo mkdir -p /var/lib/tabwiz; sudo touch /var/lib/tabwiz/firstboot
	export GOYA_SETUP=1 GOYA_SECOND_RUN=goya-setup
fi
ARGS=(); [ -n "$PREVIEW_APP" ] && ARGS=(-s "exec $PREVIEW_APP")
echo "=== TouchWiz Next ($GOYA_SIZE). Close the window to stop. Log: ~/.cache/touchwiz-next-preview/home/preview.log"
exec dbus-run-session -- /usr/local/bin/goya-desktop "${ARGS[@]}" > ~/preview.log 2>&1
RUN
chmod +x "$C/run.sh"
exec podman run --rm -it --userns=keep-id --security-opt label=disable "${GPU[@]}" \
	-e WAYLAND_DISPLAY=/run/host-wayland/wayland-0 -e XDG_RUNTIME_DIR=/tmp/xdg -e GOYA_SIZE="$SIZE" \
	-e PREVIEW_SETUP="$SETUP" -e PREVIEW_APP="$APP" -e HOME=/home/goya \
	--tmpfs /tmp/xdg:mode=0700,uid=$(id -u) \
	-v "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY:/run/host-wayland/wayland-0" \
	-v "$HERE:/src:ro" -v "$C/build:/build" -v "$C/home:/home/goya" -v "$TW:/home/goya/.local/share/goya/touchwiz:ro" \
	-v "$C/run.sh:/run.sh:ro" "$IMG" /run.sh
