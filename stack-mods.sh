#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
stack-mods.sh: rebuild users/dgalants/stack-mods from its parts (STACK-MODS.md), and publish it

  ./stack-mods.sh status    each part's head, and whether the branch already has it
  ./stack-mods.sh rebuild   fetch the parts, rebuild the branch in this worktree (rerere replays known resolutions)
  ./stack-mods.sh publish   push the branch and its glue refs to upstream-fork, where CI builds the release

Order: origin/main, #36, fix36 (the glue that keeps tracked mods and --experimental after #36), #89, #90, #79,
users/dgalants/stack-analog, then the glue commits (mods as standalone mods, this recipe, the release workflow).
Glue lives as two ranges: stack-mods-fix36-base..stack-mods-fix36 and stack-mods-glue-base..stack-mods-glue;
rebuild cherry-picks them and moves those four refs. A conflict rerere cannot resolve stops the rebuild: resolve,
commit, and run rebuild again from that point by hand (the steps are printed).
EOF
}

wt=$(cd "$(dirname "$0")" && pwd)
g() { git -C "$wt" "$@"; }
B=users/dgalants/stack-mods
FIX=users/dgalants/stack-mods-fix36
GLUE=users/dgalants/stack-mods-glue
MERGES=("origin/pr/89" "origin/pr/90" "origin/pr/79" "users/dgalants/stack-analog")

fetch() {
  g fetch --quiet origin main \
    '+refs/pull/36/head:refs/remotes/origin/pr/36' '+refs/pull/89/head:refs/remotes/origin/pr/89' \
    '+refs/pull/90/head:refs/remotes/origin/pr/90' '+refs/pull/79/head:refs/remotes/origin/pr/79'
}

status() {
  for p in origin/main origin/pr/36 "${MERGES[@]}"; do
    printf '%-30s %s %s\n' "$p" "$(g rev-parse --short "$p")" \
      "$(g merge-base --is-ancestor "$p" "$B" && echo in || echo MOVED)"
  done
}

merge() {
  echo "merge $1"
  g -c rerere.enabled=true -c rerere.autoupdate=true merge --no-ff --no-edit -m "$2" "$1" >/dev/null 2>&1 && return 0
  if [ -z "$(g diff --name-only --diff-filter=U)" ]; then g commit --no-edit --quiet; return 0; fi
  echo "unresolved: $(g diff --name-only --diff-filter=U | tr '\n' ' ')" >&2
  echo "resolve, git commit, then continue with the remaining merges and the glue cherry-picks" >&2
  exit 1
}

pick() {
  echo "cherry-pick $1..$2"
  g -c rerere.enabled=true -c rerere.autoupdate=true cherry-pick "$1..$2" >/dev/null || {
    echo "cherry-pick stopped: resolve, git cherry-pick --continue, then move the refs by hand" >&2; exit 1; }
}

rebuild() {
  [ -z "$(g status --porcelain --untracked-files=no)" ] || { echo "worktree not clean" >&2; exit 1; }
  fetch
  local fixb glueb old
  fixb=$(g rev-parse "$FIX-base"); glueb=$(g rev-parse "$GLUE-base")
  old=$(g rev-parse "$B")
  local fix glue; fix=$(g rev-parse "$FIX"); glue=$(g rev-parse "$GLUE")
  g checkout --quiet -B "$B" origin/main
  merge origin/pr/36 "Merge tinkerglass-org#36 (mod marketplace) into the mods stack"
  g branch -f "$FIX-base" HEAD
  pick "$fixb" "$fix"
  g branch -f "$FIX" HEAD
  for p in "${MERGES[@]}"; do merge "$p" "Merge $p into the mods stack"; done
  g branch -f "$GLUE-base" HEAD
  pick "$glueb" "$glue"
  g branch -f "$GLUE" HEAD
  echo "was $(g rev-parse --short "$old"), now $(g rev-parse --short HEAD); tree diff: $(g diff --stat "$old" HEAD | tail -1)"
}

publish() {
  GH_TOKEN=$(gh auth token -u dmitrii-galantsev) g \
    -c credential.helper= -c 'credential.helper=!gh auth git-credential' \
    push --force upstream-fork "refs/heads/$B:refs/heads/$B" \
    "refs/heads/$FIX-base:refs/heads/$FIX-base" "refs/heads/$FIX:refs/heads/$FIX" \
    "refs/heads/$GLUE-base:refs/heads/$GLUE-base" "refs/heads/$GLUE:refs/heads/$GLUE"
}

case "${1:-}" in
  status) fetch; status ;;
  rebuild) rebuild ;;
  publish) publish ;;
  *) usage; [ $# -eq 0 ] || exit 2 ;;
esac
