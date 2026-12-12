#!/bin/bash
# tabwiz-render-probe.sh [chromium|libreoffice|all]  - run it ON THE TABLET, inside the desktop session (a terminal there, or ssh with DISPLAY/WAYLAND_DISPLAY set).
# It starts the program once per setting, waits for you to look at the screen, asks how it felt and records the CPU use.
# Result: ~/render-probe.txt  (send it back). Nothing is changed on the system.
OUT=$HOME/render-probe.txt; : > "$OUT"
say() { echo "$*" | tee -a "$OUT"; }
[ -z "$DISPLAY$WAYLAND_DISPLAY" ] && export DISPLAY=:$(ls /tmp/.X11-unix 2>/dev/null | sed 's/X//' | sort -n | tail -1)
say "session: XDG_SESSION_TYPE=${XDG_SESSION_TYPE:-?} DISPLAY=$DISPLAY WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-} desktop=${XDG_CURRENT_DESKTOP:-?}"
say "gpu: $(glxinfo -B 2>/dev/null | grep 'OpenGL renderer' | head -1)"
run() {   # run NAME CMD...  (env assignments before the command are allowed)
	local name=$1; shift
	say; say "=== $name"; pkill -f "probe-profile" 2>/dev/null; pkill -f soffice.bin 2>/dev/null; sleep 3
	say "free before: $(free -m | awk '/Mem:/{print "used "$3" MB, available "$7" MB"}  /Swap:/{print "swap used "$3" MB"}' | tr '\n' ' ')"
	( env "$@" >"/tmp/probe-$$.log" 2>&1 & echo $! > /tmp/probe-$$.pid )
	local pid t0=$SECONDS shown=""; pid=$(cat /tmp/probe-$$.pid)
	while [ $((SECONDS - t0)) -lt 120 ]; do   # up to 2 minutes: time to the first visible window
		if command -v xdotool >/dev/null && [ -n "$(xdotool search --onlyvisible --pid "$(pgrep -n -f "$1" 2>/dev/null || echo 0)" 2>/dev/null | head -1)" ]; then shown=$((SECONDS - t0)); break; fi
		sleep 2
	done
	say "first window: ${shown:+after ${shown} s}${shown:-not seen by xdotool within 120 s (or xdotool missing: sudo apt install -y xdotool)}"
	say "cpu (top, 3 s, all programs over 3%):"; top -b -n 2 -d 3 | awk '/^ *PID/{f=1;n++} f&&n==2&&$9>3{print "   ",$9"%",$12}' | head -6 | tee -a "$OUT"
	say "free after: $(free -m | awk '/Mem:/{print "used "$3" MB, available "$7" MB"}  /Swap:/{print "swap used "$3" MB"}' | tr '\n' ' ')"
	read -r -p "Look at the screen. Does it draw and respond? y/n: " a; say "draws: $a"
	read -r -p "Smoothness 1 (unusable) .. 5 (smooth), Enter to skip: " s; say "smooth: ${s:-skipped}"
	grep -iE "gpu|egl|gl_|angle|ozone|error|fail|segv" "/tmp/probe-$$.log" | sort | uniq -c | sort -rn | head -6 | tee -a "$OUT"
	pkill -P "$pid" 2>/dev/null; kill "$pid" 2>/dev/null; pkill -f "probe-profile" 2>/dev/null; pkill -f soffice.bin 2>/dev/null; sleep 3
}
WHAT=${1:-all}
if [ "$WHAT" = chromium ] || [ "$WHAT" = all ]; then
	B=$(command -v chromium || command -v chromium-browser)
	if [ -z "$B" ]; then say "chromium not installed (sudo apt install -y chromium)"; else
		P="--user-data-dir=/tmp/probe-profile --no-first-run --enable-logging=stderr"
		run "chromium default" $B $P about:blank
		run "chromium no gpu raster" $B $P --disable-gpu-rasterization about:blank
		run "chromium lean (no gpu raster, 1 renderer, no extras)" $B $P --disable-gpu-rasterization --renderer-process-limit=1 --disable-extensions --disable-background-networking --disable-sync --disable-component-update --disable-features=Translate,OptimizationHints,MediaRouter about:blank
		run "chromium lean + wayland" $B $P --ozone-platform=wayland --disable-gpu-rasterization --renderer-process-limit=1 --disable-extensions --disable-background-networking --disable-sync --disable-component-update --disable-features=Translate,OptimizationHints,MediaRouter about:blank
	fi
fi
if [ "$WHAT" = libreoffice ] || [ "$WHAT" = all ]; then
	command -v soffice >/dev/null || say "libreoffice not installed"
	printf 'Test line\n' > /tmp/probe.txt
	run "libreoffice default" soffice --writer /tmp/probe.txt
	run "libreoffice no skia" SAL_DISABLESKIA=1 soffice --writer /tmp/probe.txt
fi
say; say "done: $OUT"
