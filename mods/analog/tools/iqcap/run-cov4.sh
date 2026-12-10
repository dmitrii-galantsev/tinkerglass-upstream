# On the goggles: sh run-cov4.sh <mhz> <seconds> <outdir> [--delay S] [--wait-video S] [-- cov4 options]   (README.md, "cov4")
# From the directory that holds cov4, hold and radio_hook.bin (build-with.sh). Detaches itself at once (setsid, no tty,
# output to <outdir>/run.log), so the adb session and the USB cable may go. Then: waits --delay seconds, then up to
# --wait-video seconds for the analog picture to have video (the drone seen), then inside one hold: MacieGx's hook
# loaded, cov4 for <seconds>, the installed hook loaded back (stock if that fails), always, also after an error or a
# signal (not SIGKILL of the script itself). Refuses to start, and to load, unless SELinux is permissive.
# COV4_* variables point it at fakes for test/run-cov4-test.sh.
# <outdir>/STATUS is one line, rewritten at each step; the last one starts with "done" or "failed".
VIEW=${COV4_VIEW:-/vendor/tinkerglass/current/mods/analog/bin/analog_view}
HOOK=${COV4_HOOK:-/vendor/tinkerglass/current/mods/analog/assets/radio_hook.bin}
STATUSF=${COV4_STATUS:-/data/tinkerglass/data/analog/analog.status}
SETSID=${COV4_SETSID:-busybox setsid}
AWK=${COV4_AWK:-busybox awk}
GETENFORCE=${COV4_GETENFORCE:-getenforce}
cd "$(dirname "$0")" || exit 1
MHZ=$1; SECS=$2; OUT=$3
[ -n "$OUT" ] || { echo "usage: sh run-cov4.sh <mhz> <seconds> <outdir> [--delay S] [--wait-video S] [-- cov4 options]"; exit 2; }
shift 3
DELAY=0; WAITV=0
while [ $# -gt 0 ]; do
  case "$1" in
    --delay) DELAY=$2; shift 2 ;;
    --wait-video) WAITV=$2; shift 2 ;;
    --) shift; break ;;
    *) echo "unknown option $1"; exit 2 ;;
  esac
done
for v in "$MHZ" "$SECS" "$DELAY" "$WAITV"; do
  case "$v" in ""|*[!0-9]*) echo "mhz, seconds, --delay and --wait-video are whole numbers"; exit 2 ;; esac
done

if [ -z "$COV4_DETACHED" ]; then
  [ -x "$VIEW" ] && [ -f "$HOOK" ] && [ -f radio_hook.bin ] && [ -f cov4 ] && [ -f hold ] || { echo "missing analog_view, the installed hook, radio_hook.bin, cov4 or hold"; exit 1; }
  [ "$($GETENFORCE 2>&1)" = Permissive ] || { echo "SELinux is not permissive (the hook loads need it): ./tg adb first"; exit 1; }
  mkdir -p "$OUT" || exit 1
  [ -e "$OUT/cov.bin" ] && { echo "$OUT/cov.bin exists: use a new directory"; exit 1; }
  chmod 755 cov4 hold
  COV4_DETACHED=1 $SETSID sh "$0" "$MHZ" "$SECS" "$OUT" --delay "$DELAY" --wait-video "$WAITV" -- "$@" > "$OUT/run.log" 2>&1 < /dev/null &
  echo "started: log $OUT/run.log, status $OUT/STATUS"
  exit 0
fi

trap '' HUP
status() { echo "$*" > "$OUT/STATUS"; echo "status: $* ($(date +%T))"; }
echo "run-cov4 $MHZ MHz $SECS s into $OUT, delay $DELAY s, wait for video $WAITV s, cov4 options: $*"
echo "pid $$, $(date), $(grep MemAvailable /proc/meminfo), sha256 $(sha256sum cov4 radio_hook.bin | $AWK '{printf "%s ", substr($1, 1, 16)}')"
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
  if $VIEW load $HOOK; then echo "restored: installed hook"; else echo "installed hook did not load: stock"; $VIEW stock; rrc=3; fi
}
trap 'echo "signal: stopping"; restore; exit 1' INT TERM
trap 'c=\$?; restore; [ \$c = 0 ] && c=\$rrc; exit \$c' EXIT
echo "load capture hook \$(date +%T)"
$VIEW load $PWD/radio_hook.bin || { echo "load failed"; exit 1; }
echo "recording" > $OUT/STATUS
./cov4 $MHZ $SECS $OUT $* &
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
./hold "sh $OUT/inner.sh"
rc=$?
echo "hold exit $rc $(date +%T)"
# the lock is gone: the service starts its picture again by itself
state=
i=0
while [ $i -lt 30 ]; do
  state=$(grep '^state=' "$STATUSF" 2>/dev/null)
  [ "$state" = state=viewing ] && break
  sleep 1; i=$((i + 1))
done
echo "picture: $state after $i s"
last=$(grep '^COV4 ' "$OUT/run.log" | tail -n 1)
summary=$(grep -E '^(cov4:|lost:|stream:|cpu:|written|imu:)' "$OUT/run.log" | tail -n 6 | tr '\n' ' ')
if [ $rc = 0 ] && [ "$last" = "COV4 OK" ]; then status "done ok, $state; $summary"; else status "failed (hold $rc, $last), $state; $summary"; fi
rm -f "$OUT/inner.sh"
