#!/bin/bash
# tools/run.sh [-t seconds] [-v] [KEY=value ...] -- test run of the built plugin under Wine.
# Makes game/ on first use (needs GAME_DIR and ASI_LOADER): links to the files of GAME_DIR (a GTA San Andreas 1.0 US install; never written to),
# a copy of the exe, and its own scripts/ holding treadmill.asi, treadmill.ini and treadmill_routes.txt.
# Headless on Xvfb :93 unless -v (visible, on the desktop). -r WxH sets the resolution (default: the monitor's when visible).
# -o: visible and started through obs-gamecapture, for OBS's Game Capture source. Stops after -t seconds (default 90, 0 = no limit).
# KEY=value pairs are written to the [Test] section of scripts/treadmill.ini for this run (AutoNewGame=1 AutoRoute=2 ...).
# While it runs: tools/shot.sh out.png takes a screenshot of the headless display.
set -e
root="$(cd "$(dirname "$0")/.." && pwd)"; src="$GAME_DIR"; g="$root/game"
loader="$ASI_LOADER"	# Ultimate ASI Loader (32-bit dinput8.dll)
t=90; vis=; res=; cap=; kv=()
while [ $# -gt 0 ]; do case "$1" in -t) t=$2; shift 2;; -v) vis=1; shift;; -r) res=$2; shift 2;; -o) cap=obs-gamecapture; vis=1; shift;; *=*) kv+=("$1"); shift;; *) echo "unknown argument $1" >&2; exit 2;; esac; done
if [ ! -f "$g/gta_sa.exe" ]; then
	: "${GAME_DIR:?set GAME_DIR to a GTA San Andreas 1.0 US install}" "${ASI_LOADER:?set ASI_LOADER to the Ultimate ASI Loader dinput8.dll}"
	mkdir -p "$g/scripts"
	cp "$src/gta_sa.exe" "$loader" "$g/"
	cp -r "$src/data" "$g/data"
	for f in anim audio models text eax.dll ogg.dll vorbis.dll vorbisFile.dll vorbisHooked.dll stream.ini; do [ ! -e "$src/$f" ] || ln -s "$src/$f" "$g/$f"; done
fi
[ ! -L "$g/movies" ] || unlink "$g/movies"; mkdir -p "$g/movies"	# no intro videos: straight to the main menu
cp "$root/build/treadmill.asi" "$root/build/treadmill_sensor" "$g/scripts/"
cp "$root"/deps/widescreenfix/GTASA.WidescreenFix.* "$g/scripts/" 2>/dev/null || true	# ThirteenAG's widescreen fix
cp "$root/dist/treadmill_routes.txt" "$g/scripts/" 2>/dev/null || true
grep -v -A999 '^\[Test\]' "$root/dist/treadmill.ini" > "$g/scripts/treadmill.ini" 2>/dev/null || true
{ echo "[Test]"; for p in "${kv[@]}"; do echo "$p"; done; } >> "$g/scripts/treadmill.ini"
export WINEPREFIX="$root/game/.wine" WINEDEBUG="${WINEDEBUG:--all}" WINEDLLOVERRIDES="dinput8=n,b;winemenubuilder.exe=d"
if [ ! -d "$WINEPREFIX" ]; then
	wineboot -i > /dev/null 2>&1
	wineserver -w
	docs="$WINEPREFIX/drive_c/users/$USER/Documents"; if [ -L "$docs" ]; then unlink "$docs"; mkdir -p "$docs"; fi	# test saves stay out of ~/Documents
fi
xp=; ns=
if [ -z "$vis" ]; then
	# the game stops with "cannot find Audio card" when Wine has no sound driver: a silent sink of its own instead
	ns=$(pactl load-module module-null-sink sink_name=treadmill_test 2> /dev/null) && export PULSE_SINK=treadmill_test
	[ ! -S /tmp/.X11-unix/X93 ] || { echo "display :93 is in use" >&2; exit 2; }
	Xvfb :93 -screen 0 1280x720x24 +extension GLX -nolisten tcp > /dev/null 2>&1 & xp=$!
	export DISPLAY=:93; unset WAYLAND_DISPLAY
	for ((w = 0; w < 40; w++)); do [ -S /tmp/.X11-unix/X93 ] && break; sleep 0.05; done
fi
# the Wine desktop, the largest resolution the game can be set to: the primary monitor's size when visible, or -r WxH
[ -n "$res" ] || { [ -n "$vis" ] && res=$(xrandr 2> /dev/null | sed -n 's/.* connected primary \([0-9]*x[0-9]*\)+.*/\1/p' | head -1); }
[ -n "$res" ] || res=1280x720
cd "$g"; rm -f scripts/treadmill.log
# one CPU core: on several the game's loading now and then stops for good (its streaming thread)
$([ "$t" = 0 ] || echo "timeout $t") taskset -c ${GAME_CPU:-2} $cap wine explorer /desktop=treadmill,$res ./gta_sa.exe > wine.log 2>&1 || true
wineserver -k 2> /dev/null || true
[ -z "$xp" ] || kill "$xp" 2> /dev/null || true
[ -z "$ns" ] || pactl unload-module "$ns" 2> /dev/null || true
cat scripts/treadmill.log 2>/dev/null | tail -${LOGTAIL:-40}
