#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# run-cov4.sh against fakes of cov4, hold and analog_view, under each shell given (default: busybox sh, dash):
# it detaches, the hook is loaded back on every way out, nothing is loaded unless SELinux is permissive, STATUS says
# how it ended.
set -u
HERE="$(cd "$(dirname "$0")/.." && pwd)"
SHELLS=("${@:-busybox sh}")
[ $# -eq 0 ] && command -v dash >/dev/null && SHELLS+=(dash)
fails=0
T=$(mktemp -d /tmp/opencode/run-cov4-test.XXXXXX)
trap 'rm -rf "$T"' EXIT

setup() {   # $1: dir, $2: cov4 behaviour, $3: view behaviour
  local d=$1
  mkdir -p "$d/bin" "$d/out"
  cp "$HERE/run-cov4.sh" "$d/bin/"
  echo hook > "$d/bin/radio_hook.bin"; echo installed > "$d/installed.bin"
  printf 'state=viewing\nlink=1\nvideo=1\n' > "$d/analog.status"
  cat > "$d/bin/hold" <<'EOF'
#!/bin/sh
sh -c "$1"
EOF
  cat > "$d/bin/cov4" <<EOF
#!/bin/sh
echo "cov4 \$*"
case "$2" in
  ok) sleep 1; echo "COV4 OK" ;;
  fail) echo "COV4 FAILED"; exit 1 ;;
  hang*) trap 'echo "cov4: signal"; echo "COV4 OK"; exit 0' TERM; echo \$PPID > "$d/inner.pid"; echo \$\$ > "$d/cov4.pid"; i=0; while [ \$i -lt 60 ]; do sleep 1; i=\$((i+1)); done ;;
esac
EOF
  cat > "$d/view" <<EOF
#!/bin/sh
echo "\$*" >> "$d/view.log"
case "$3:\$2" in
  capfail:*/bin/radio_hook.bin) exit 1 ;;
  instfail:*/installed.bin) exit 1 ;;
esac
exit 0
EOF
  chmod +x "$d/bin/hold" "$d/bin/cov4" "$d/view"
}

run() {     # $1: shell, $2: name, $3: cov4, $4: view, $5: expected STATUS prefix, $6: expected view calls, $7: SELinux mode
  local d="$T/$2-${1// /_}" mode="${7:-Permissive}" who=cov4
  setup "$d" "$3" "$4"
  # "flips": permissive when asked at the start, enforcing once the run has its STATUS (after the wait)
  cat > "$d/getenforce" <<EOF
#!/bin/sh
case "$mode" in
  flips) if [ -f "$d/out/STATUS" ]; then echo Enforcing; else echo Permissive; fi ;;
  *) echo "$mode" ;;
esac
EOF
  chmod +x "$d/getenforce"
  ( cd "$d/bin" && COV4_VIEW="$d/view" COV4_HOOK="$d/installed.bin" COV4_STATUS="$d/analog.status" COV4_AWK=awk \
      COV4_GETENFORCE="$d/getenforce" $1 run-cov4.sh 5695 2 "$d/out" --delay 1 --wait-video 2 -- --no-keys > "$d/start.log" 2>&1 )
  if [ "$mode" = Enforcing ]; then
    sleep 1
    if grep -q 'not permissive' "$d/start.log" && [ ! -e "$d/view.log" ] && [ ! -e "$d/out/run.log" ]; then echo "ok   [$1] $2: refused, nothing loaded"
    else echo "FAIL [$1] $2: started under enforcing"; fails=$((fails + 1)); fi
    return
  fi
  if [ "$3" = hang ] || [ "$3" = hang-inner ]; then
    [ "$3" = hang-inner ] && who=inner
    for _ in $(seq 50); do [ -f "$d/cov4.pid" ] && break; sleep 0.1; done
    kill "$(cat "$d/$who.pid")"
  fi
  for _ in $(seq 100); do grep -qE '^(done|failed)' "$d/out/STATUS" 2>/dev/null && break; sleep 0.2; done
  local st calls
  st=$(cat "$d/out/STATUS" 2>/dev/null)
  calls=$(awk '{printf "%s:%s ", $1, ($2 ~ /\/bin\/radio_hook.bin$/ ? "cap" : $2 ~ /installed.bin$/ ? "inst" : "-")}' "$d/view.log" 2>/dev/null)
  if [[ "$st" == "$5"* ]] && [ "$calls" = "$6" ] && grep -q '^started' "$d/start.log"; then
    echo "ok   [$1] $2: $calls| ${st:0:40}"
  else
    echo "FAIL [$1] $2: calls '$calls' want '$6'; STATUS '$st' want '$5...'"; sed 's/^/    /' "$d/out/run.log"; fails=$((fails + 1))
  fi
}

# --handover: STATUS says restored inside the hold; the hold leaves once state=holding comes (taker on), else after S
handover() {   # $1: shell, $2: name, $3: taker on (1/0)
  local d="$T/$2-${1// /_}"
  setup "$d" ok ok
  printf '#!/bin/sh\necho Permissive\n' > "$d/getenforce"; chmod +x "$d/getenforce"
  ( cd "$d/bin" && COV4_VIEW="$d/view" COV4_HOOK="$d/installed.bin" COV4_STATUS="$d/analog.status" COV4_AWK=awk \
      COV4_GETENFORCE="$d/getenforce" COV4_BIN="$d/bin/cov4" COV4_HOLD="$d/bin/hold" COV4_CAPHOOK="$d/bin/radio_hook.bin" \
      COV4_CAPSUM="$(sha256sum "$d/bin/radio_hook.bin" | cut -d' ' -f1)" \
      $1 run-cov4.sh 5695 1 "$d/out" --handover 3 -- --no-keys > "$d/start.log" 2>&1 )
  local seen=0
  for _ in $(seq 100); do
    if [ $seen = 0 ] && grep -q '^restored$' "$d/out/STATUS" 2>/dev/null; then
      seen=1; [ "$3" = 1 ] && printf 'state=holding\nholder=foxhunt\n' > "$d/analog.status"
    fi
    grep -qE '^(done|failed)' "$d/out/STATUS" 2>/dev/null && break; sleep 0.1
  done
  local st; st=$(cat "$d/out/STATUS" 2>/dev/null)
  if [ "$3" = 1 ]; then
    if [ $seen = 1 ] && [[ "$st" == "done ok, state=holding"* ]] && grep -q 'handed over after' "$d/out/run.log"; then echo "ok   [$1] $2: restored, then held: ${st:0:30}"
    else echo "FAIL [$1] $2: seen $seen STATUS '$st'"; sed 's/^/    /' "$d/out/run.log"; fails=$((fails + 1)); fi
  else
    if [ $seen = 1 ] && grep -q 'nobody took the radio in 3 s' "$d/out/run.log" && [[ "$st" == "done ok, state=viewing"* ]]; then echo "ok   [$1] $2: restored, nobody took it, left after 3 s"
    else echo "FAIL [$1] $2: seen $seen STATUS '$st'"; sed 's/^/    /' "$d/out/run.log"; fails=$((fails + 1)); fi
  fi
}

# a capture hook with another sha256: exit 3, nothing loaded, nothing detached
badsum() {
  local d="$T/badsum-${1// /_}" rc
  setup "$d" ok ok
  printf '#!/bin/sh\necho Permissive\n' > "$d/getenforce"; chmod +x "$d/getenforce"
  ( cd "$d/bin" && COV4_VIEW="$d/view" COV4_HOOK="$d/installed.bin" COV4_STATUS="$d/analog.status" COV4_AWK=awk \
      COV4_GETENFORCE="$d/getenforce" COV4_CAPSUM=0000 $1 run-cov4.sh 5695 1 "$d/out" > "$d/start.log" 2>&1 ); rc=$?
  sleep 0.5
  if [ $rc = 3 ] && grep -q "sha256" "$d/start.log" && [ ! -e "$d/view.log" ] && [ ! -e "$d/out/run.log" ]; then echo "ok   [$1] wrong capture hook: refused (3), nothing loaded"
  else echo "FAIL [$1] wrong capture hook: rc $rc"; cat "$d/start.log"; fails=$((fails + 1)); fi
}

for sh in "${SHELLS[@]}"; do
  handover "$sh" handover-taken 1
  handover "$sh" handover-nobody 0
  badsum "$sh"
done

for sh in "${SHELLS[@]}"; do
  run "$sh" normal ok ok "done ok" "load:cap load:inst "
  run "$sh" cov4-fails fail ok "failed" "load:cap load:inst "
  run "$sh" stopped hang ok "done ok" "load:cap load:inst "
  run "$sh" capture-load-fails ok capfail "failed" "load:cap load:inst "
  run "$sh" installed-load-fails ok instfail "failed" "load:cap load:inst stock:- "
  run "$sh" script-signalled hang-inner ok "failed" "load:cap load:inst "
  run "$sh" enforcing-at-start ok ok "" "" Enforcing
  run "$sh" enforcing-after-the-wait ok ok "failed (SELinux" "" flips
done
echo "run-cov4 test: $fails failed"
exit $((fails != 0))
