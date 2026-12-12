#!/bin/bash
# Run on the tablet inside the desktop session (over SSH), then click around for 15 seconds:
#   bash tabwiz-cinnamon-measure.sh > ~/cin-measure.txt 2>&1
export DISPLAY=${DISPLAY:-:$(ls /tmp/.X11-unix 2>/dev/null | sed 's/X//' | sort -n | tail -1)}
echo "== effects"; gsettings get org.cinnamon desktop-effects; gsettings get org.gnome.desktop.interface enable-animations
echo "== memory / swap"; free -m; swapon --show; sysctl vm.swappiness vm.page-cluster
echo "== autostart (system)"; ls /etc/xdg/autostart | head -60
echo "== now click for 15 s"; sleep 3
echo "== threads over 15 s (cinnamon + helpers)"
top -H -b -n 6 -d 2.5 | grep -E "^ *[0-9]+ " | awk '$9>3' | sort -k9 -nr | head -40
echo "== processes"; ps -eo pid,pcpu,rss,comm --sort=-pcpu | head -15
