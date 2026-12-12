#!/bin/bash
# TabWizDE: why other desktops and apps fail (Cinnamon X11/Wayland, Chromium, LibreOffice).
# Run over SSH as the normal user AFTER trying each failing desktop once on the tablet:
#   bash tabwiz-session-probe.sh > ~/session-probe.txt 2>&1
S() { echo; echo "===== $* ====="; }
U=$(id -u)

S "system GPU setup"
cat /run/goya/env /run/goya/kms-card 2>/dev/null; cat /etc/X11/xorg.conf.d/20-goya-kms.conf 2>/dev/null
cat /etc/environment.d/*.conf 2>/dev/null; grep -v '^#' /etc/environment 2>/dev/null
ls -l /dev/dri; id

S "sessions available"
ls /usr/share/xsessions /usr/share/wayland-sessions 2>/dev/null

S "Cinnamon X11: Xorg log (errors and the end)"
for f in ~/.local/share/xorg/Xorg.0.log /var/log/Xorg.0.log; do
	[ -f "$f" ] && { echo "-- $f"; grep -E "\(EE\)|\(WW\).*(kms|drm|glamor|modeset)|modeset|glamor|kmsdev|Fatal" "$f" | head -40; tail -15 "$f"; }
done
S "Cinnamon X11: session errors"
tail -60 ~/.xsession-errors 2>/dev/null
journalctl -b --no-pager -t cinnamon-session -t cinnamon -t lightdm -t greetd 2>/dev/null | tail -40

S "Cinnamon Wayland"
journalctl --user -b --no-pager 2>/dev/null | grep -i -E "cinnamon|muffin|wayland|xwayland|menu|applet|gjs|error" | tail -60

S "Chromium (5 s run, its own errors)"
C=$(command -v chromium || command -v chromium-browser)
if [ -n "$C" ]; then
	export XDG_RUNTIME_DIR=/run/user/$U
	W=$(ls /run/user/$U 2>/dev/null | grep -m1 -E '^wayland-[0-9]+$')
	[ -n "$W" ] && export WAYLAND_DISPLAY=$W
	echo "wayland: ${W:-none}"
	timeout 8 $C --ozone-platform-hint=auto --enable-logging=stderr --v=0 about:blank 2>&1 | grep -v -E "^$|Fontconfig" | head -40
	cat /etc/chromium.d/* 2>/dev/null | grep -v '^#'
else echo "chromium not installed"; fi

S "LibreOffice: rendering"
command -v soffice && soffice --version
grep -o 'name="UseSkia".*\|name="ForceSkia".*\|name="UseOpenGL".*' ~/.config/libreoffice/4/user/registrymodifications.xcu 2>/dev/null
ls /usr/lib/libreoffice/program/ 2>/dev/null | grep -E "^libvclplug"
echo "SAL_USE_VCLPLUGIN=$SAL_USE_VCLPLUGIN SAL_DISABLESKIA=$SAL_DISABLESKIA"
dpkg -l 'libreoffice-gtk*' 'libreoffice-kf*' 'libreoffice-qt*' 2>/dev/null | grep '^ii'

S "memory and CPU now"
free -m; uptime; cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null
