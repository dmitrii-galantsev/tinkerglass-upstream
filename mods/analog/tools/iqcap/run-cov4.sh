# On the goggles: sh run-cov4.sh <mhz> <seconds> <outdir> [--delay S] [--wait-video S] [--handover S] [-- cov4 options]
# (README.md, "cov4"). From the directory that holds cov4, hold and radio_hook.bin (build-with.sh), or with COV4_BIN,
# COV4_HOLD and COV4_CAPHOOK naming them (Fox Hunt's copies). Detaches itself at once (setsid, no tty,
# output to <outdir>/run.log), so the adb session and the USB cable may go. Then: waits --delay seconds, then up to
# --wait-video seconds for the analog picture to have video (the drone seen), then inside one hold: MacieGx's hook
# loaded, cov4 for <seconds>, the installed hook loaded back (stock if that fails), always, also after an error or a
# signal (not SIGKILL of the script itself). Refuses to start, and to load, unless SELinux is permissive.
# --handover S: once our hook is back, STATUS says "restored" (or "restored stock") and the hold waits up to S seconds
# for analog.status to say state=holding (Fox Hunt taking the radio back) before it lets go of the picture.
# COV4_CAPSUM: the capture hook's sha256; it refuses to start on another. Exit codes before detaching: 2 usage, 3 a
# tool missing or the wrong hook, 4 SELinux not permissive, 1 else. COV4_* variables point it at fakes for the tests.
# <outdir>/STATUS is one line, rewritten at each step; the last one starts with "done" or "failed".
VIEW=${COV4_VIEW:-/vendor/tinkerglass/current/mods/analog/bin/analog_view}
HOOK=${COV4_HOOK:-/vendor/tinkerglass/current/mods/analog/assets/radio_hook.bin}
STATUSF=${COV4_STATUS:-/data/tinkerglass/data/analog/analog.status}
SETSID=${COV4_SETSID:-busybox setsid}
AWK=${COV4_AWK:-busybox awk}
GETENFORCE=${COV4_GETENFORCE:-getenforce}
cd "$(dirname "$0")" || exit 1
COV4=${COV4_BIN:-$PWD/cov4}
HOLD=${COV4_HOLD:-$PWD/hold}
CAP=${COV4_CAPHOOK:-$PWD/radio_hook.bin}
MHZ=$1; SECS=$2; OUT=$3
[ -n "$OUT" ] || { echo "usage: sh run-cov4.sh <mhz> <seconds> <outdir> [--delay S] [--wait-video S] [-- cov4 options]"; exit 2; }
shift 3
DELAY=0; WAITV=0; HANDOVER=0
while [ $# -gt 0 ]; do
  case "$1" in
    --delay) DELAY=$2; shift 2 ;;
    --wait-video) WAITV=$2; shift 2 ;;
    --handover) HANDOVER=$2; shift 2 ;;
    --) shift; break ;;
    *) echo "unknown option $1"; exit 2 ;;
  esac
done
for v in "$MHZ" "$SECS" "$DELAY" "$WAITV" "$HANDOVER"; do
  case "$v" in ""|*[!0-9]*) echo "mhz, seconds, --delay, --wait-video and --handover are whole numbers"; exit 2 ;; esac
done

if [ -z "$COV4_DETACHED" ]; then
  [ -x "$VIEW" ] && [ -f "$HOOK" ] && [ -f "$CAP" ] && [ -f "$COV4" ] && [ -f "$HOLD" ] || { echo "missing analog_view, the installed hook, the capture hook, cov4 or hold"; exit 3; }
  if [ -n "$COV4_CAPSUM" ]; then
    sum=$(sha256sum "$CAP" | $AWK '{print $1}')
    [ "$sum" = "$COV4_CAPSUM" ] || { echo "the capture hook's sha256 is $sum, not $COV4_CAPSUM: nothing loaded"; exit 3; }
  fi
  [ "$($GETENFORCE 2>&1)" = Permissive ] || { echo "SELinux is not permissive (the hook loads need it): ./tg adb first"; exit 4; }
  mkdir -p "$OUT" || exit 1
  [ -e "$OUT/cov.bin" ] && { echo "$OUT/cov.bin exists: use a new directory"; exit 1; }
  [ -n "$COV4_BIN$COV4_HOLD" ] || chmod 755 "$COV4" "$HOLD"
  COV4_DETACHED=1 $SETSID sh "$0" "$MHZ" "$SECS" "$OUT" --delay "$DELAY" --wait-video "$WAITV" --handover "$HANDOVER" -- "$@" > "$OUT/run.log" 2>&1 < /dev/null &
  echo "started: log $OUT/run.log, status $OUT/STATUS"
  exit 0
fi

trap '' HUP
status() { echo "$*" > "$OUT/STATUS"; echo "status: $* ($(date +%T))"; }
echo "run-cov4 $MHZ MHz $SECS s into $OUT, delay $DELAY s, wait for video $WAITV s, handover $HANDOVER s, cov4 options: $*"
echo "pid $$, $(date), $(grep MemAvailable /proc/meminfo), sha256 $(sha256sum "$COV4" "$CAP" | $AWK '{printf "%s ", substr($1, 1, 16)}')"
df -h "$OUT" | tail -n 1
status "waiting $DELAY s"
i=0; while [ $i -lt "$DELAY" ]; do sleep 1; i=$((i + 1)); done
if [ "$WAITV" -gt 0 ]; then
  status "waiting up to $WAITV s for video"
  i=0
  while [ $i -lt "$WAITV" ] && ! grep -q '^video=1' "$STATUSF" 2>/dev/null; do sleep 1; i=$((i + 1)); done
  if grep -q '^video=1' "$STATUSF" 2>/dev/null; then echo "video seen after $i s"; else echo "no video after $WAITV s: recording anyway"; fi
  tr '\n' ' ' < "$STATUSF"; echo
fi

# Inside the hold: the trap restores on every way out; cov4 runs in the background so that a signal is taken at once
cat > "$OUT/inner.sh" <<EOF
restored=0; rrc=0
restore() {
  [ \$restored = 1 ] && return
  restored=1
  if [ -n "\$pid" ] && kill \$pid 2>/dev/null; then
    w=0; while kill -0 \$pid 2>/dev/null && [ \$w -lt 15 ]; do sleep 1; w=\$((w + 1)); done
    kill -0 \$pid 2>/dev/null && { echo "cov4 does not end: SIGKILL"; kill -9 \$pid; sleep 1; }
  fi
  echo "load installed \$(date +%T)"
  if $VIEW load $HOOK; then echo "restored: installed hook"; back=restored; else echo "installed hook did not load: stock"; $VIEW stock; rrc=3; back="restored stock"; fi
  if [ $HANDOVER -gt 0 ]; then
    echo "\$back" > $OUT/STATUS
    w=0; while [ \$w -lt $HANDOVER ] && ! grep -q '^state=holding' $STATUSF 2>/dev/null; do sleep 1; w=\$((w + 1)); done
    if grep -q '^state=holding' $STATUSF 2>/dev/null; then echo "handed over after \$w s"; else echo "nobody took the radio in $HANDOVER s"; fi
  fi
}
trap 'echo "signal: stopping"; restore; exit 1' INT TERM
trap 'c=\$?; restore; [ \$c = 0 ] && c=\$rrc; exit \$c' EXIT
echo "load capture hook \$(date +%T)"
$VIEW load $CAP || { echo "load failed"; exit 1; }
echo "recording" > $OUT/STATUS
$COV4 $MHZ $SECS $OUT $* &
pid=\$!
t=0; limit=\$(( $SECS + 120 ))
while kill -0 \$pid 2>/dev/null; do
  sleep 1; t=\$((t + 1))
  [ \$t -eq \$limit ] && { echo "cov4 still running after \$t s: stopping it"; kill \$pid; }
  [ \$t -eq \$((limit + 30)) ] && { echo "cov4 ignores SIGTERM: SIGKILL"; kill -9 \$pid; }
done
wait \$pid; rc=\$?
pid=
echo "cov4 exit \$rc"
restore
[ \$rc = 0 ] && rc=\$rrc
exit \$rc
EOF
# the mode may have changed while waiting (another host tool): with enforcing our hook would not load back
mode=$($GETENFORCE 2>&1)
if [ "$mode" != Permissive ]; then
  echo "SELinux: $mode: nothing loaded"
  status "failed (SELinux not permissive, nothing loaded), $(grep '^state=' "$STATUSF" 2>/dev/null)"
  rm -f "$OUT/inner.sh"
  exit 1
fi
status "recording (starting)"
$HOLD "sh $OUT/inner.sh"
rc=$?
echo "hold exit $rc $(date +%T)"
# the lock is gone: the service starts its picture again by itself, or holds the radio for whom took it back
state=
i=0
while [ $i -lt 30 ]; do
  state=$(grep '^state=' "$STATUSF" 2>/dev/null)
  [ "$state" = state=viewing ] || [ "$state" = state=holding ] && break
  sleep 1; i=$((i + 1))
done
echo "picture: $state after $i s"
last=$(grep '^COV4 ' "$OUT/run.log" | tail -n 1)
summary=$(grep -E '^(cov4:|lost:|stream:|cpu:|written|imu:)' "$OUT/run.log" | tail -n 6 | tr '\n' ' ')
if [ $rc = 0 ] && [ "$last" = "COV4 OK" ]; then status "done ok, $state; $summary"; else status "failed (hold $rc, $last), $state; $summary"; fi
rm -f "$OUT/inner.sh"
