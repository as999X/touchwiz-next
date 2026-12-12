#!/bin/bash
# TabWizDE: record what happens while you try Cinnamon X11, Cinnamon Wayland, Chromium and LibreOffice.
# Over SSH:  sudo bash tabwiz-session-record.sh start      (then try everything on the tablet)
#            sudo bash tabwiz-session-record.sh stop       (makes ~/rec.tar.gz)
# It runs in its own session, so it keeps recording when the desktop crashes back to the login screen.
H=/home/goya; R=$H/rec
case "$1" in
start)
	rm -rf "$R" "$H/rec.tar.gz"; mkdir -p "$R"
	{
		echo "== packages"; dpkg -l | grep -i -E "cinnamon|muffin|xserver-xorg|xinit|lightdm|greetd|chromium|libreoffice-(core|gtk|writer)|mesa-" | awk '{print $1,$2,$3}'
		echo "== session files"; ls -l /usr/share/xsessions /usr/share/wayland-sessions
		echo "== any cinnamon launcher"; find / -xdev \( -iname "*cinnamon*session*" -o -iname "*cinnamon*.desktop" -o -iname "*cinnamon*wayland*" \) 2>/dev/null | head -30
		echo "== greetd"; cat /etc/greetd/config.toml 2>&1; ls /etc/greetd 2>&1
		echo "== env"; cat /run/goya/env /etc/environment.d/*.conf 2>/dev/null
		echo "== kernel"; uname -a; cat /proc/cmdline
	} > "$R/00-install.txt" 2>&1
	setsid nohup journalctl -f -o short-precise --no-pager > "$R/journal-live.txt" 2>&1 < /dev/null & echo $! >> "$R/pids"
	setsid nohup dmesg -w > "$R/dmesg-live.txt" 2>&1 < /dev/null & echo $! >> "$R/pids"
	setsid nohup bash -c 'while :; do date +%T; free -m | sed -n 2p; ps -eo pid,pcpu,pmem,rss,etime,args --sort=-pcpu | head -8 | cut -c1-160; echo; sleep 3; done' > "$R/load.txt" 2>&1 < /dev/null & echo $! >> "$R/pids"
	chown -R goya "$R"
	echo "Recording. Now on the tablet, in this order, a minute each:"
	echo "  1) log in to Cinnamon X11, open a menu, a file manager; then back to the login screen"
	echo "  2) Cinnamon Wayland: click the menu, open Terminal"
	echo "  3) TabWizDE: open Chromium, then LibreOffice Writer; type and scroll"
	echo "Then: sudo bash $0 stop"
	;;
stop)
	[ -d "$R" ] || { echo "no recording, run start first"; exit 1; }
	kill $(cat "$R/pids") 2>/dev/null; sleep 1
	journalctl -b -o short-precise --no-pager > "$R/journal-boot.txt" 2>&1
	dmesg > "$R/dmesg-boot.txt" 2>&1
	mkdir -p "$R/logs"
	cp -a $H/.local/share/xorg "$R/logs/xorg-user" 2>/dev/null
	cp -a /var/log/Xorg*.log /var/log/lightdm /var/log/greetd* "$R/logs/" 2>/dev/null
	cp -a $H/.xsession-errors* $H/.wayland-errors "$R/logs/" 2>/dev/null
	for d in $H/.cache/cinnamon* $H/.local/share/cinnamon* $H/.cache/chromium/*.log; do cp -a "$d" "$R/logs/" 2>/dev/null; done
	ls -la /var/crash /var/lib/systemd/coredump 2>/dev/null > "$R/logs/crashes.txt"
	chown -R goya "$R"; tar -C "$H" -czf "$H/rec.tar.gz" rec && chown goya "$H/rec.tar.gz"
	ls -lh "$H/rec.tar.gz"
	;;
*) echo "usage: sudo bash $0 start|stop"; exit 1;;
esac
