#!/usr/bin/env bash
# Film moments of a bot match (found with clipfind.py) as small MP4 clips.
#
# Usage: clips.sh <map> <outdir> <from>:<to>:<player>:<name> [...]
#   e.g. SEED=1 tools/bottest/clips.sh E1L1 /tmp/clips 3150:3420:4:fall
#
# Replays the map with the same seed and bot count as the logs the moments
# came from (matches repeat exactly), with a bot_clip for each moment, then
# encodes clip_<name>.rgb to <outdir>/<map>_<name>.mp4 and keeps the run's
# log beside them (<map>.log) to check against the first run.
# Env: SEED (default 0), BOTS (default 8), CRF (default 28), DUKE3D_GRP.
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
name="$1"; out="$2"; shift 2
v="${name:1:1}"; l="${name#E?L}"
mkdir -p "$out"
dir="$(mktemp -d "$out/run-$name-XXXX")"
last=0
{
    echo "r_maxfps 0"
    echo "bot_turbo 16"
    echo "bot_debug 1"
    echo "bot_seed ${SEED:-0}"
    for c in $(printf '%s\n' "$@" | sort -n); do
        IFS=: read -r from to player cname <<< "$c"
        echo "bot_clip $from $to $player $cname"
        (( to > last )) && last=$to
    done
    echo "bot_navtest $((last + 30)) $name.json"
} > "$dir/autoexec.cfg"
BOTRUN_DIR="$dir" "$repo/tools/bottest/run.sh" --timeout 600 -- "-q${BOTS:-8}" -a "-v$v" "-l$l" > /dev/null 2>&1 || true
cp -f "$dir/netduke32.log" "$out/$name.log"
for c in "$@"; do
    IFS=: read -r from to player cname <<< "$c"
    raw="$dir/clip_$cname.rgb"
    if [[ ! -s "$raw" ]]; then echo "no frames: $name $cname"; continue; fi
    ffmpeg -loglevel error -y -f rawvideo -pix_fmt rgb24 -s 640x480 -r 30 -i "$raw" \
        -c:v libx264 -preset slow -pix_fmt yuv420p -crf "${CRF:-28}" -movflags +faststart "$out/${name}_$cname.mp4"
    echo "wrote $out/${name}_$cname.mp4"
done
rm -rf "$dir"
