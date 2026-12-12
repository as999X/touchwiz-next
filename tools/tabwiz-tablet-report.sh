#!/bin/bash
# TabWizDE: everything needed to fix problems, read from the running tablet (reads only, changes nothing).
# Run on the tablet:  sudo bash tabwiz-tablet-report.sh     (or from the PC: bash tabwiz-get-report.sh)
# Result: /home/goya/tabwiz-tablet-report.txt
set -u
U=${SUDO_USER:-goya}; UH=$(getent passwd "$U" | cut -d: -f6); UID_=$(id -u "$U")
OUT=$UH/tabwiz-tablet-report.txt
RUN=/run/user/$UID_
WD=$(ls $RUN/wayland-? 2>/dev/null | head -1); WD=${WD##*/}
AS() { sudo -u "$U" env XDG_RUNTIME_DIR=$RUN WAYLAND_DISPLAY=${WD:-wayland-0} DBUS_SESSION_BUS_ADDRESS=unix:path=$RUN/bus "$@"; }
sec() { echo; echo "===== $* ====="; }
T() { timeout "$@"; }

{
echo "TabWizDE tablet report $(date -Is)"
sec "system"
cat /etc/os-release | grep PRETTY; uname -a; cat /proc/cmdline; uptime; free -m; df -h / /boot/efi 2>/dev/null
cat /usr/local/share/goya/version 2>/dev/null; ls -la /boot/zImage* /boot/*.dtb /boot/efi/*.dtb 2>/dev/null
sec "session"
loginctl list-sessions --no-legend; for s in $(loginctl list-sessions --no-legend | awk '{print $1}'); do loginctl show-session "$s" -p Type -p Desktop -p Service -p State; done
ps -eo pid,user,rss,args --sort=-rss | grep -vE "\[|ps -eo" | head -25
sec "kernel messages (all of this boot)"
dmesg -T 2>/dev/null | tail -n 1500
sec "errors this boot / previous boot"
journalctl -b -p warning --no-pager -q | tail -n 200
journalctl -b -1 -p err --no-pager -q 2>/dev/null | tail -n 60
sec "failed units"; systemctl --failed --no-legend; AS systemctl --user --failed --no-legend 2>/dev/null

sec "power: charger, battery, PMIC"
for f in /sys/class/power_supply/*/uevent; do echo "--- $f"; cat "$f"; done
for e in /sys/class/extcon/*; do echo "--- $e $(cat $e/name 2>/dev/null): $(cat $e/state 2>/dev/null)"; done
i2cdetect -l 2>/dev/null
for b in $(i2cdetect -l 2>/dev/null | awk '{print $1}' | sed 's/i2c-//'); do
	for a in 0x30 0x34 0x14; do v=$(i2cget -f -y "$b" $a 0x10 2>/dev/null) && echo "i2c-$b $a reg0x10=$v reg0x01=$(i2cget -f -y $b $a 0x01 2>/dev/null)"; done
done

sec "USB / OTG"
lsusb 2>/dev/null; lsusb -t 2>/dev/null
for r in /sys/class/usb_role/*/role /sys/bus/platform/devices/*/role /sys/kernel/debug/ci_hdrc.*/role; do [ -e "$r" ] && echo "$r: $(cat $r)"; done 2>/dev/null
ls /sys/class/udc 2>/dev/null; for u in /sys/class/udc/*; do echo "$u: $(cat $u/state 2>/dev/null)"; done
dmesg 2>/dev/null | grep -iE "usb|otg|ci_hdrc|ehci|vbus|smb328|rt8973|extcon" | tail -n 80

sec "camera"
ls -la /dev/video* /dev/media* 2>/dev/null
v4l2-ctl --list-devices 2>&1 | head -20
for v in /dev/video*; do echo "--- $v"; T 10 v4l2-ctl -d "$v" --all 2>&1 | head -60; T 10 v4l2-ctl -d "$v" --list-formats-ext 2>&1 | head -40; done
for m in /dev/media*; do T 10 media-ctl -d "$m" -p 2>&1 | head -80; done
for v in /dev/video*; do echo "--- gst $v"; GST_DEBUG=3 T 20 gst-launch-1.0 -q v4l2src device=$v num-buffers=5 ! fakesink 2>&1 | tail -n 30; done
dmesg 2>/dev/null | grep -iE "cam|ccic|isp|sensor|sr030|sr200|s5k|v4l|mipi|csi" | tail -n 60

sec "sensors / rotation"
for b in 5; do echo "--- i2c bus $b (accelerometer, stock: BMA255 at 0x18)"; i2cdetect -y -r $b 2>&1; for a in 0x18 0x19; do echo "$a chip id: $(i2cget -f -y $b $a 0x00 2>&1)"; done; done
grep -i "gpio-3[56]\|gpio-10 " /sys/kernel/debug/gpio 2>/dev/null
for d in /sys/bus/iio/devices/*; do echo "$d $(cat $d/name 2>/dev/null)"; done
systemctl status iio-sensor-proxy --no-pager -l 2>&1 | head -12
AS timeout 4 monitor-sensor 2>&1 | head -12
AS wlr-randr 2>&1 | head -30
cat /etc/xdg/autostart/*rotfix* 2>/dev/null; pgrep -af rotfix

sec "Phosh: keyboard, suspend, log out"
ls /usr/share/applications/ | grep -iE "osk|squeek|stevia|keyboard"
update-alternatives --display Phosh-OSK 2>&1 | head; ls -la /etc/alternatives/ | grep -iE "osk|keyboard"
pgrep -af "squeekboard|phosh-osk|stevia|phoc|phosh|gnome-session" | head
AS gsettings get org.gnome.desktop.a11y.applications screen-keyboard-enabled 2>&1
AS gsettings get sm.puri.phosh.osk enabled 2>&1
AS gsettings list-recursively org.gnome.desktop.lockdown 2>&1 | head
AS gsettings get org.gnome.desktop.interface icon-theme 2>&1; AS gsettings get org.gnome.desktop.interface gtk-theme 2>&1
busctl call org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager CanSuspend 2>&1
busctl call org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager CanPowerOff 2>&1
cat /sys/power/state /sys/power/mem_sleep 2>/dev/null
ls /etc/polkit-1/rules.d/; cat /etc/polkit-1/rules.d/*tabwiz* /etc/polkit-1/rules.d/*goya* 2>/dev/null | head -40
AS journalctl --user -b --no-pager -q 2>/dev/null | grep -iE "phosh|phoc|squeek|osk|gnome-session|logout|suspend|error" | tail -n 120

sec "graphics, boot screen (plymouth), boot animation"
ls -la /dev/dri /dev/fb* 2>/dev/null; for c in /sys/class/drm/card*-*; do echo "$c $(cat $c/status 2>/dev/null) $(head -1 $c/modes 2>/dev/null)"; done
cat /proc/fb 2>/dev/null; lsmod | grep -iE "drm|armada|fb|vx5b3d|panel|etnaviv|galcore"
systemctl list-units --all --no-pager 'plymouth*' 2>&1 | head -15
cat /etc/plymouth/plymouthd.conf 2>/dev/null; plymouth-set-default-theme 2>/dev/null
journalctl -b --no-pager -q -u plymouth-start 2>/dev/null | tail -n 20; coredumpctl --no-pager list plymouthd 2>/dev/null | tail -3
tail -n 150 /var/log/plymouth-debug.log 2>/dev/null; ls -la /sys/class/drm/ /dev/dri/by-path/ 2>/dev/null
lsinitramfs /boot/initrd.img-$(uname -r) 2>/dev/null | grep -iE "plymouth|drm|/fb|armada|panel|vx5b3d|themes" | head -40
grep -iE "plymouth|splash|drm|fb" /etc/initramfs-tools/modules /etc/initramfs-tools/conf.d/* 2>/dev/null
ls -la /usr/local/share/goya/bootanim* /usr/local/share/tabwiz/bootanim* 2>/dev/null | head
grep -iE "boot|anim|render|egl|gles|pixman|error" $UH/.cache/goya-desktop.log 2>/dev/null | head -60
cat /etc/greetd/config.toml 2>/dev/null

sec "J2ME and Game Hub"
ls -la /usr/local/share/tabwiz/j2me 2>/dev/null; ls /usr/local/lib/libretro /usr/lib/*/libretro 2>/dev/null | head -30; java -version 2>&1 | head -2

sec "TabWizDE settings and log"
grep -vE "token|pass|key=" $UH/.config/goya/desktop.conf 2>/dev/null
tail -n 200 $UH/.cache/goya-desktop.log 2>/dev/null
ls -la $UH/.cache/*.log 2>/dev/null
} > "$OUT" 2>&1
chown "$U": "$OUT"
echo "done: $OUT ($(wc -l < "$OUT") lines)"
