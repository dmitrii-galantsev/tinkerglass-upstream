#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# run-cov4.sh against fakes of cov4, hold and analog_view, under each shell given (default: busybox sh, dash):
# it detaches, the hook is loaded back on every way out, STATUS says how it ended.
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
  hang) trap 'echo "cov4: signal"; echo "COV4 OK"; exit 0' TERM; echo \$\$ > "$d/cov4.pid"; i=0; while [ \$i -lt 60 ]; do sleep 1; i=\$((i+1)); done ;;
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

run() {     # $1: shell, $2: name, $3: cov4, $4: view, $5: expected STATUS prefix, $6: expected view calls
  local d="$T/$2-${1// /_}"
  setup "$d" "$3" "$4"
  ( cd "$d/bin" && COV4_VIEW="$d/view" COV4_HOOK="$d/installed.bin" COV4_STATUS="$d/analog.status" COV4_AWK=awk \
      $1 run-cov4.sh 5695 2 "$d/out" --delay 1 --wait-video 2 -- --no-keys > "$d/start.log" 2>&1 )
  if [ "$3" = hang ]; then
    for _ in $(seq 50); do [ -f "$d/cov4.pid" ] && break; sleep 0.1; done
    kill "$(cat "$d/cov4.pid")"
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

for sh in "${SHELLS[@]}"; do
  run "$sh" normal ok ok "done ok" "load:cap load:inst "
  run "$sh" cov4-fails fail ok "failed" "load:cap load:inst "
  run "$sh" stopped hang ok "done ok" "load:cap load:inst "
  run "$sh" capture-load-fails ok capfail "failed" "load:cap load:inst "
  run "$sh" installed-load-fails ok instfail "failed" "load:cap load:inst stock:- "
done
echo "run-cov4 test: $fails failed"
exit $((fails != 0))
