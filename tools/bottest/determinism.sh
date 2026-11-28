#!/usr/bin/env bash
# Determinism check: run the same bot match twice (fresh processes, so
# different address-space layouts) and require identical per-tick bot traces
# and identical bot reports. Bots run inside the lockstep game tick on every
# peer, so any divergence here would be a netgame desync.
#
# Usage: tools/bottest/determinism.sh [volume] [level] [ticks] [bots]
# Env:   DUKE3D_GRP (required), SEED (bot_seed, default 0), KEEP (folder: keep
#        the two reports there, e.g. to compare seeds)
set -euo pipefail

repo="$(cd "$(dirname "$0")/../.." && pwd)"
vol="${1:-1}" lev="${2:-5}" ticks="${3:-5400}" bots="${4:-8}"
export BOTRUN_DIR="$repo/botrun"
mkdir -p "$BOTRUN_DIR"
tmp="$(mktemp -d)"

tracePlayer=$((bots - 1))

for run in 1 2; do
    rm -f "$BOTRUN_DIR/det_trace.csv" "$BOTRUN_DIR/det.json"
    {
        echo "r_maxfps 0"
        echo "bot_turbo 16"
        echo "bot_seed ${SEED:-0}"
        echo "bot_trace $tracePlayer det_trace.csv"
        echo "bot_navtest $ticks det.json"
    } > "$BOTRUN_DIR/autoexec.cfg"
    "$repo/tools/bottest/run.sh" --timeout 600 -- "-q$bots" -a "-v$vol" "-l$lev" > /dev/null || true
    cp "$BOTRUN_DIR/det_trace.csv" "$tmp/trace$run.csv"
    # Drop fields that legitimately differ: timings and the cosmetic bot names.
    python3 -I - "$BOTRUN_DIR/det.json" "$tmp/report$run.json" <<'EOF'
import json, sys
d = json.load(open(sys.argv[1]))
for b in d["bots"]:
    b.pop("usPerThink", None)
    b.pop("name", None)
d["nav"].pop("buildMs", None)
json.dump({"nav": d["nav"], "bots": d["bots"], "simtest": d["simtest"]}, open(sys.argv[2], "w"), sort_keys=True)
EOF
done

status=0
if [[ -n "${KEEP:-}" ]]; then mkdir -p "$KEEP" && cp "$tmp"/report*.json "$KEEP"/; fi
cmp -s "$tmp/trace1.csv" "$tmp/trace2.csv" && echo "traces: identical" || { echo "traces: DIFFER"; status=1; }
cmp -s "$tmp/report1.json" "$tmp/report2.json" && echo "reports: identical" || { echo "reports: DIFFER"; status=1; }
rm -rf "$tmp"
exit $status
