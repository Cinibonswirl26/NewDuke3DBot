#!/usr/bin/env bash
# Run the bot nav test on every Atomic Edition map and summarise.
#
# Usage: tools/bottest/sweep.sh [ticks] [bots] [extra autoexec lines...]
#   DUKE3D_GRP must point at the Atomic DUKE3D.GRP.
# Output: tools/bottest/out/<map>.json and a summary table on stdout.
set -euo pipefail

repo="$(cd "$(dirname "$0")/../.." && pwd)"
ticks="${1:-9000}"
bots="${2:-8}"
shift $(( $# > 2 ? 2 : $# )) || true

out="$repo/tools/bottest/out"
mkdir -p "$out"
export BOTRUN_DIR="$repo/botrun"
mkdir -p "$BOTRUN_DIR"

# Atomic Edition: E1 has 8 maps, E2-E4 have 11.
maps=()
for l in 1 2 3 4 5 6 7 8; do maps+=("1 $l"); done
for v in 2 3 4; do for l in $(seq 1 11); do maps+=("$v $l"); done; done

# Maps that hang in upstream NetDuke32 DM mode (even without bots); see design doc.
skip="${SKIP_MAPS:-E2L8 E3L4 E3L7}"

for m in "${maps[@]}"; do
    read -r v l <<< "$m"
    name="E${v}L${l}"
    if [[ " $skip " == *" $name "* ]]; then
        echo "{\"map\": \"$name\", \"error\": \"skipped (upstream DM hang)\"}" > "$out/$name.json"
        continue
    fi
    {
        echo "r_maxfps 0"
        echo "bot_turbo 16"
        for extra in "$@"; do echo "$extra"; done
        echo "bot_navtest $ticks $name.json"
    } > "$BOTRUN_DIR/autoexec.cfg"
    rm -f "$BOTRUN_DIR/$name.json"
    "$repo/tools/bottest/run.sh" --timeout 600 -- "-q$bots" -a "-v$v" "-l$l" > /dev/null || true
    if [[ -f "$BOTRUN_DIR/$name.json" ]]; then
        mv "$BOTRUN_DIR/$name.json" "$out/$name.json"
    else
        echo "{\"map\": \"$name\", \"error\": \"no report\"}" > "$out/$name.json"
        cp "$BOTRUN_DIR/netduke32.log" "$out/$name.log" 2>/dev/null || true
    fi
done

python3 -I "$repo/tools/bottest/summarize.py" "$out"
