#!/bin/bash
# TabWizDE hardware probe: accelerometer bus (i2c 5) and USB OTG host, read straight from the registers.
# Run on the tablet (it asks questions at the end):  sudo bash tabwiz-hwprobe.sh 2>&1 | tee ~/hwprobe.txt
# Start with the OTG cable + the adapter that lights up plugged in; it tells you when to swap to the USB stick.
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
export LC_ALL=C

mem() {  # mem ADDR [VALUE [MASK]] : read (or read-modify-write) one 32-bit register
python3 - "$@" <<'E'
import mmap, os, struct, sys
a = int(sys.argv[1], 16); pg = a & ~0xfff
fd = os.open('/dev/mem', os.O_RDWR | os.O_SYNC)
m = mmap.mmap(fd, 0x1000, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE, offset=pg)
o = a - pg; v = struct.unpack_from('<I', m, o)[0]
if len(sys.argv) > 2:
    val = int(sys.argv[2], 16); mask = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0xffffffff
    n = (v & ~mask) | (val & mask); struct.pack_into('<I', m, o, n)
    print('%08x: %08x -> %08x' % (a, v, struct.unpack_from('<I', m, o)[0]))
else:
    print('%08x: %08x' % (a, v))
E
}
lvl() { cat /sys/class/gpio/gpio$1/value 2>/dev/null || echo "?"; }

echo "===== accelerometer bus (i2c-gpio 'i2c-sensor', SCL=GPIO35 SDA=GPIO36) ====="
echo "--- PMIC 88PM822 power page (bus 2 @0x31): LDO enables 0x51/0x52 (LDO11 = 0x52 bit 2), LDO11 VOUT 0x14"
for r in 0x51 0x52 0x14; do printf '%s=%s\n' $r "$(i2cget -f -y 2 0x31 $r 2>&1)"; done
echo "--- pin setup (MFPR) before"
mem d401e168; mem d401e16c
echo "--- release the bus driver and read the bare lines (1 = pulled up, 0 = nothing pulls them up)"
echo i2c-sensor > /sys/bus/platform/drivers/i2c-gpio/unbind 2>&1
sleep 0.3
for g in 35 36; do echo $g > /sys/class/gpio/export 2>/dev/null; echo in > /sys/class/gpio/gpio$g/direction; done
sleep 0.1
echo "no pull:      SCL=$(lvl 35) SDA=$(lvl 36)"
echo "--- turn on the SoC's own pull-ups on both pins"
mem d401e168 c000 e000; mem d401e16c c000 e000
sleep 0.1
echo "with pull-up: SCL=$(lvl 35) SDA=$(lvl 36)"
for g in 35 36; do echo $g > /sys/class/gpio/unexport 2>/dev/null; done
echo i2c-sensor > /sys/bus/platform/drivers/i2c-gpio/bind 2>&1
sleep 1.5
echo "--- bus 5 scan with pull-ups on"
B=$(for d in /sys/class/i2c-adapter/i2c-*; do [ "$(cat $d/name)" = i2c-sensor ] && basename $d | cut -d- -f2; done)
echo "bus number: $B"
[ -n "$B" ] && i2cdetect -y -r "$B" 2>&1
for a in 0x18 0x19; do echo "$a chip id: $([ -n "$B" ] && i2cget -f -y "$B" $a 0x00 2>&1)"; done
dmesg | grep -i -E "bmc150|bma2|i2c-sensor" | tail -5
ls /sys/bus/iio/devices/ 2>&1; for d in /sys/bus/iio/devices/iio:device*; do echo "$d $(cat $d/name)"; done
cat /sys/kernel/debug/gpio 2>/dev/null | grep -E "gpio-3[56] "

echo
echo "===== USB OTG ====="
echo "--- MUIC rt8973a (bus 7 @0x14) registers 0x01-0x15"
for r in $(seq 1 21); do printf '0x%02x=%s ' $r "$(i2cget -f -y 7 0x14 $r 2>&1)"; done; echo
echo "--- charger smb328 (bus 6 @0x34) registers 0x00-0x0a, 0x30-0x3b"
for r in $(seq 0 10) $(seq 48 59); do printf '0x%02x=%s ' $r "$(i2cget -f -y 6 0x34 $r 2>&1)"; done; echo
echo "--- controller (0xd4208000): USBCMD USBSTS PORTSC OTGSC USBMODE"
for o in 140 144 184 1a4 1a8; do mem d4208$o; done
echo "--- PHY (0xd4207000)"
for o in 000 004 008 00c 010 014 018 01c 020 024 028 02c 030 034 038 03c 040 054 058 05c 104; do mem d4207$o; done
echo "--- role, devices"
cat /sys/bus/platform/devices/ci_hdrc.0/role 2>&1
lsusb 2>&1; lsusb -t 2>&1
cat /sys/class/power_supply/smb328-charger/uevent /sys/class/extcon/extcon0/state 2>&1
dmesg | grep -i -E "usb|ci_hdrc|smb328|rt8973|hub" | tail -25

echo
echo "===== boot screen (plymouth): where it crashes ====="
tail -60 /var/log/plymouth-debug.log 2>&1
coredumpctl list plymouthd 2>&1 | tail -3
coredumpctl info plymouthd 2>&1 | grep -A25 "Stack trace" | head -30

echo
echo "===== OTG power test (interactive) ====="
ask() { local a; read -r -p "$1 [y/n] " a </dev/tty >/dev/tty 2>&1; echo "  -> $1 : $a"; [ "$a" = y ]; }
cg() { i2cget -f -y 6 0x34 $1; }
cs() { i2cset -f -y 6 0x34 $1 $2; }
mg() { i2cget -f -y 7 0x14 $1; }
ms() { i2cset -f -y 7 0x14 $1 $2; }
C06=$(cg 0x06); C31=$(cg 0x31); M02=$(mg 0x02); M13=$(mg 0x13)
echo "start: smb 0x06=$C06 0x31=$C31 status 0x36=$(cg 0x36) 0x37=$(cg 0x37); muic 0x02=$M02 0x13=$M13"
w06() { cs 0x31 $(( C31 | 0x80 )); cs 0x06 $1; cs 0x31 $C31; echo "  smb 0x06 <- $1 (now $(cg 0x06)) status 0x36=$(cg 0x36) 0x37=$(cg 0x37)"; }
w31() { cs 0x31 $1; echo "  smb 0x31 <- $1 (now $(cg 0x31)) status 0x36=$(cg 0x36) 0x37=$(cg 0x37)"; }
if ask "Is the OTG cable with the light-up adapter plugged in right now?"; then
  ask "Step 0 (as TabWizDE leaves it): is the adapter lit?" && echo "  VBUS already on"
  w06 $(( C06 ^ 0x20 )); sleep 1.5
  ask "Step 1 (0x06 bit5 flipped): is the adapter lit?"
  w06 $(( C06 | 0x20 )); w31 $(( (C31 | 0x80 | 0x02) )); sleep 1.5
  ask "Step 2 (command bit1): is the adapter lit?"
  w31 $(( (C31 | 0x80 | 0x20) & ~0x02 )); sleep 1.5
  ask "Step 3 (command bit5): is the adapter lit?"
  w31 $(( (C31 | 0x80 | 0x40) )); sleep 1.5
  ask "Step 4 (command bit6): is the adapter lit?"
  w31 $(( C31 | 0x80 )); w06 $C06
fi
echo "--- data path: MUIC to manual USB switch, as the stock kernel does for OTG (0x13=0x24, 0x02 bits 0x44 off)"
read -r -p "Now plug the USB stick (or mouse) into the OTG cable, then press Enter " _ </dev/tty >/dev/tty 2>&1
ms 0x13 0x24; ms 0x02 $(( M02 & ~0x44 )); sleep 4
echo "  muic 0x02=$(mg 0x02) 0x13=$(mg 0x13)"; for o in 184 1a4; do mem d4208$o; done
lsusb 2>&1; dmesg | grep -i -E "usb [0-9]|new .*speed|usb-storage|sd[a-z]" | tail -8
ask "Did the stick/mouse light up or work?"
echo "--- back to how it was"
ms 0x13 $M13; ms 0x02 $M02; cs 0x31 $(( C31 | 0x80 )); cs 0x06 $C06; cs 0x31 $C31
echo "end: smb 0x06=$(cg 0x06) 0x31=$(cg 0x31); muic 0x02=$(mg 0x02) 0x13=$(mg 0x13)"
