#!/usr/bin/env bash
# Build another commit of the game in a scratch git worktree, for before/after
# runs against the current build (mapab.sh uses it; or pass the binary to
# logsweep.sh as NETDUKE32_BIN).
#
# Usage: tools/bottest/basebuild.sh <rev> [worktree-dir]
#   worktree-dir defaults to $BASE_WT, else ${TMPDIR:-/tmp}/dukebot-base.
# Env: JOBS (make -j, default 4).
# Prints the built binary's path as its last line. A worktree already built at
# that commit is reused. One with uncommitted changes is left alone: save or
# discard them first.
set -euo pipefail

repo="$(cd "$(dirname "$0")/../.." && pwd)"
rev="${1:?usage: basebuild.sh <rev> [worktree-dir]}"
wt="${2:-${BASE_WT:-${TMPDIR:-/tmp}/dukebot-base}}"
sha="$(git -C "$repo" rev-parse --verify "$rev^{commit}")"

if [[ -d "$wt" ]]; then
    if [[ "$(git -C "$wt" rev-parse --show-toplevel 2>/dev/null)" != "$(cd "$wt" && pwd -P)" ]]; then
        echo "$wt exists and is not a git worktree" >&2
        exit 1
    fi
    if [[ -n "$(git -C "$wt" status --porcelain --untracked-files=no)" ]]; then
        echo "$wt has uncommitted changes; save or discard them first" >&2
        exit 1
    fi
    git -C "$wt" checkout -q --detach "$sha"
else
    git -C "$repo" worktree add -q --detach "$wt" "$sha"
fi

if [[ -x "$wt/netduke32" && "$(cat "$wt/.built-rev" 2>/dev/null)" == "$sha" ]]; then
    echo "$wt/netduke32"
    exit 0
fi
echo "building $(git -C "$repo" log --oneline -1 "$sha") in $wt (log: $wt/make.out)" >&2
rm -f "$wt/.built-rev"
if ! make -C "$wt" netduke32 -j"${JOBS:-4}" > "$wt/make.out" 2>&1; then
    tail -20 "$wt/make.out" >&2
    exit 1
fi
echo "$sha" > "$wt/.built-rev"
echo "$wt/netduke32"
