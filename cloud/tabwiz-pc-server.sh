#!/bin/sh
# Power Cloud on your own Linux PC (X11 session) - start this, then type the pairing code on the tablet.
# Windows: install Python 3, then:  pip install pynput  and  python tabwiz-stream-server.py
# Fedora / GNOME on Wayland: the screen cannot be captured by this program; use Settings > System > Remote Desktop
# (RDP) on the PC and "PC (Remote Desktop)" in Power Cloud on the tablet.
set -e
HERE=$(dirname "$(readlink -f "$0")")
if [ "${XDG_SESSION_TYPE:-}" = wayland ]; then
	echo "This is a Wayland session: turn on GNOME's Remote Desktop (Settings > System > Remote Desktop) and use"
	echo "\"PC (Remote Desktop)\" in Power Cloud. Or log in with an X11 session and run this again."; exit 1
fi
for c in ffmpeg xdotool python3; do command -v $c >/dev/null || { echo "Install $c first (Fedora: sudo dnf install ffmpeg xdotool python3)"; exit 1; }; done
exec python3 "$HERE/tabwiz-stream-server.py" "$@"
