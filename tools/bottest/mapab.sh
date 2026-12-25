#!/usr/bin/env bash
# Before/after on a few maps: run them with a build of another commit and with
# the current ./netduke32, on several seeds, all at once, then compare.
# One map's numbers swing a lot between seeds (E2L6 rooms visited: 69 to 84 %),
# so use four seeds or more before reading anything into a single map.
#
# Usage: tools/bottest/mapab.sh <base-rev> <ticks> <bots> <maps...> [-- compare.py options]
#   e.g. tools/bottest/mapab.sh HEAD~1 9000 8 E2L6 E4L4 -- --count 'PLANFAIL.*sect 324 '
# Env: DUKE3D_GRP (required), SEEDS (default "1 2 3 4"), JOBS (runs at once,
#      default 4), OUT (default ${TMPDIR:-/tmp}/mapab), BASE_WT (basebuild.sh's
#      worktree), BASE_BIN (use this binary as the base instead of building
#      <base-rev>).
# Output: $OUT/base-s<N> and $OUT/new-s<N> (logsweep.sh folders), then
# compare.py's report. Don't rebuild ./netduke32 while it runs.
set -euo pipefail

repo="$(cd "$(dirname "$0")/../.." && pwd)"
base="${1:?usage: mapab.sh <base-rev> <ticks> <bots> <maps...> [-- compare options]}"
ticks="${2:?ticks}"
bots="${3:?bots}"
shift 3
maps=()
while [[ $# -gt 0 && "$1" != "--" ]]; do
    maps+=("$1")
    shift
done
[[ $# -gt 0 ]] && shift
[[ ${#maps[@]} -gt 0 ]] || { echo "name at least one map" >&2; exit 1; }
: "${DUKE3D_GRP:?set DUKE3D_GRP to your Atomic DUKE3D.GRP}"

seeds="${SEEDS:-1 2 3 4}"
jobs="${JOBS:-4}"
out="${OUT:-${TMPDIR:-/tmp}/mapab}"
mkdir -p "$out"
if [[ -n "${BASE_BIN:-}" ]]; then
    basebin="$BASE_BIN"  # A binary kept from an earlier build (uncommitted work): <base-rev> only names it.
else
    basebin="$("$repo/tools/bottest/basebuild.sh" "$base" | tail -1)"
fi
cp -f "$repo/netduke32" "$out/new-netduke32"  # A rebuild during the runs won't mix builds.
cp -f "$repo/eduke32.dat" "$out/eduke32.dat"

running=0
for s in $seeds; do
    for side in base new; do
        bin="$basebin"
        [[ "$side" == new ]] && bin="$out/new-netduke32"
        NETDUKE32_BIN="$bin" RUN_TAG="mapab-$side-s$s-" SEED="$s" LOGOUT="$out/$side-s$s" JOBS=1 \
            "$repo/tools/bottest/logsweep.sh" "$ticks" "$bots" "${maps[@]}" > "$out/$side-s$s.out" 2>&1 &
        sleep 2  # Let xvfb-run pick a free display before the next one starts.
        running=$((running + 1))
        if [[ $running -ge $jobs ]]; then
            wait -n || true
            running=$((running - 1))
        fi
    done
done
wait || true

A="" B=""
for s in $seeds; do
    A+="${A:+,}$out/base-s$s"
    B+="${B:+,}$out/new-s$s"
done
echo "== base $(git -C "$repo" log --oneline -1 "$base") vs current build, maps ${maps[*]}, seeds $seeds"
python3 -I "$repo/tools/bottest/compare.py" "$A" "$B" "$@"
