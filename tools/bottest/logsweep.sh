#!/usr/bin/env bash
# Like sweep.sh, but runs maps in parallel and keeps each map's console log,
# with bot_debug on, for analysing STUCK / DEATH lines (see stuckreport.py).
#
# Usage: tools/bottest/logsweep.sh [ticks] [bots] [maps...]
#   maps default to all Atomic maps (E1L1 ... E4L11).
# Env: DUKE3D_GRP (required), JOBS (default: nproc), BOT_DEBUG (default 1),
#      LOGOUT (default tools/bottest/logs), SEED (bot_seed, default 0),
#      SEEDS (e.g. "1 2 3": one sweep per seed into $LOGOUT-s<N>; average them
#      with summarize.py or compare.py, which take several folders),
#      DUMP=1 (also keep each map's bot_nav_dump as $LOGOUT/<map>.nav, for
#      splits.py and navquery.py), SPLITS=1 (keep each map's
#      bot_split_report as $LOGOUT/<map>.split, for borders.py), AB=1 or 2 (bot_ab: 1 =
#      odd-numbered bots fight with the baseline combat code, 2 = all do; summarize.py
#      reports the current code's share of kills and damage), NETDUKE32_BIN (run
#      another build, see basebuild.sh), RUN_TAG (prefix for the run folders, so
#      two sweeps of the same map can run at once; mapab.sh sets it), EXTRA
#      (further autoexec lines, e.g. 'bot_at 3440 "bot_mark a"').
# Output: $LOGOUT/<map>.log and $LOGOUT/<map>.json.
set -euo pipefail

repo="$(cd "$(dirname "$0")/../.." && pwd)"

if [[ -n "${SEEDS:-}" ]]; then
    base="${LOGOUT:-$repo/tools/bottest/logs}"
    for s in $SEEDS; do
        echo "== seed $s -> $base-s$s"
        SEEDS="" SEED="$s" LOGOUT="$base-s$s" "$0" "$@"
    done
    exit 0
fi
ticks="${1:-3600}"
bots="${2:-8}"
shift $(( $# > 2 ? 2 : $# )) || true

: "${DUKE3D_GRP:?set DUKE3D_GRP to your Atomic DUKE3D.GRP}"
jobs="${JOBS:-$(nproc)}"
out="${LOGOUT:-$repo/tools/bottest/logs}"
mkdir -p "$out"

maps=("$@")
if [[ ${#maps[@]} -eq 0 ]]; then
    for l in 1 2 3 4 5 6 7 8; do maps+=("E1L$l"); done
    for v in 2 3 4; do for l in $(seq 1 11); do maps+=("E${v}L$l"); done; done
fi

run_map() {
    local name="$1" v l dir
    v="${name:1:1}"
    l="${name#E?L}"
    dir="$repo/botrun-par/${RUN_TAG:-}$name"
    rm -rf "$dir"
    mkdir -p "$dir"
    {
        echo "r_maxfps 0"
        echo "bot_turbo 16"
        echo "bot_debug ${BOT_DEBUG:-1}"
        echo "bot_seed ${SEED:-0}"
        if [[ -n "${AB:-}" ]]; then echo "bot_ab $AB"; fi
        if [[ -n "${DUMP:-}" ]]; then echo "bot_nav_dump"; fi
        if [[ -n "${SPLITS:-}" ]]; then echo "bot_split_report"; fi
        if [[ -n "${EXTRA:-}" ]]; then printf '%s\n' "$EXTRA"; fi
        echo "bot_navtest $ticks $name.json"
    } > "$dir/autoexec.cfg"
    BOTRUN_DIR="$dir" "$repo/tools/bottest/run.sh" --timeout 900 -- "-q$bots" -a "-v$v" "-l$l" > /dev/null 2>&1 || true
    cp -f "$dir/netduke32.log" "$out/$name.log" 2>/dev/null || cp -f "$dir/stdout.log" "$out/$name.log" 2>/dev/null || true
    if [[ -n "${DUMP:-}" && -f "$dir/navdump.txt" ]]; then mv -f "$dir/navdump.txt" "$out/$name.nav"; fi
    if [[ -n "${SPLITS:-}" && -f "$dir/splitreport.txt" ]]; then mv -f "$dir/splitreport.txt" "$out/$name.split"; fi
    if [[ -f "$dir/$name.json" ]]; then
        mv -f "$dir/$name.json" "$out/$name.json"
    else
        echo "{\"map\": \"$name\", \"error\": \"no report\"}" > "$out/$name.json"
    fi
    rm -rf "$dir"
    echo "done $name"
}

running=0
for m in "${maps[@]}"; do
    run_map "$m" &
    sleep 2  # Let xvfb-run pick a free display before the next one starts.
    running=$((running + 1))
    if [[ $running -ge $jobs ]]; then
        wait -n
        running=$((running - 1))
    fi
done
wait
