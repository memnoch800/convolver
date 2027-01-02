#!/bin/sh
# Plays the built Windows plugin in REAPER and checks what comes out. Run it
# before every release:
#   REAPER_DIR=/path/to/portable/reaper sh tests/reaper/run.sh [build folder]
# On Linux it uses Wine (and needs a display: start Xvfb first, or xvfb-run);
# on Windows run it from Git Bash. REAPER is not included: get it from
# reaper.fm and heed its licence.
# Optional: KC_OLD_PROJECT (a project saved with an older version) and
# KC_OLD_RENDER (its 32 bit float render, 8 s at 48 kHz, made with that version).
set -e
cd "$(dirname "$0")/../.."
B=${1:-build-win}
V="$B/bundle/K-space Convolver.vst3"
[ -f "$REAPER_DIR/reaper.exe" ] || { echo "set REAPER_DIR to a folder with reaper.exe"; exit 2; }
[ -d "$V" ] || { echo "no plugin in $B"; exit 2; }
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
mkdir "$T/out" "$T/vst3"
cp -r "$V" "$T/vst3/"
# Settings of its own (-cfgfile): it sees only this plugin and leaves the
# installed REAPER's settings alone.
mkdir "$T/cfg"
if command -v cygpath >/dev/null 2>&1; then
  win() { cygpath -w "$1"; }
  RUN=
else
  win() { echo "Z:$1" | tr / '\\'; }
  RUN=wine
fi
printf '[REAPER]\r\nvstpath64=%s\r\nverchk=0\r\nsplash=0\r\n[audioconfig]\r\nmode=4\r\n' "$(win "$T/vst3")" > "$T/cfg/reaper.ini"
python3 tests/reaper/measure.py tone "$T/out/tone.wav"
cp tests/reaper/test.lua "$T/out/"
KC_REAPER_OUT=$(win "$T/out")
KC_STARTUP_SEED=5
[ -z "$KC_OLD_PROJECT" ] || KC_OLD_PROJECT=$(win "$KC_OLD_PROJECT")
export KC_REAPER_OUT KC_STARTUP_SEED KC_OLD_PROJECT
# REAPER adds the system's VST3 folders to its list. An installed copy must not
# be tested instead (measure.py checks it): Wine gets an empty system of its
# own, Windows gets those folders pointed at nothing.
if [ -n "$RUN" ]; then
  export WINEPREFIX="$T/wine" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree=;mshtml="
  wineboot -i >/dev/null 2>&1
else
  mkdir "$T/none"
  COMMONPROGRAMFILES=$(win "$T/none")
  LOCALAPPDATA=$COMMONPROGRAMFILES
  export COMMONPROGRAMFILES LOCALAPPDATA
fi
(cd "$REAPER_DIR" && exec timeout "${KC_TIMEOUT:-240}" $RUN ./reaper.exe -cfgfile "$(win "$T/cfg/reaper.ini")" -nosplash -newinst "$(win "$T/out/test.lua")") >"$T/log" 2>&1 &
P=$!
i=0
while [ $i -lt "${KC_TIMEOUT:-240}" ] && ! grep -q "^done\|^error" "$T/out/result.txt" 2>/dev/null; do
  kill -0 $P 2>/dev/null || break
  sleep 1
  i=$((i + 1))
done
sleep 2
kill $P 2>/dev/null || true
[ -f "$T/out/result.txt" ] || { echo "REAPER never ran the script"; tail -5 "$T/log"; exit 1; }
python3 tests/reaper/measure.py "$T/out"
