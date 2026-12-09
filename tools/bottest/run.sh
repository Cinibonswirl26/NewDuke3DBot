#!/usr/bin/env bash
# Headless NetDuke32 runner for bot tests.
#
# Usage: tools/bottest/run.sh [--timeout SECONDS] -- <netduke32 args...>
#   e.g. tools/bottest/run.sh -- -q8 -a -v1 -l1 +bot_navtest 900
#
# Env:
#   DUKE3D_GRP   path to the Atomic DUKE3D.GRP (required; never committed)
#   BOTRUN_DIR   scratch run directory (default: <repo>/botrun)
#   MONSTERS     1 keeps monsters in the map; default is off (-m), as in
#                normal deathmatch.
set -euo pipefail

repo="$(cd "$(dirname "$0")/../.." && pwd)"
timeout_s=120
while [[ $# -gt 0 ]]; do
    case "$1" in
        --timeout) timeout_s="$2"; shift 2 ;;
        --) shift; break ;;
        *) break ;;
    esac
done

: "${DUKE3D_GRP:?set DUKE3D_GRP to your Atomic DUKE3D.GRP}"
rundir="${BOTRUN_DIR:-$repo/botrun}"
mkdir -p "$rundir"

# NETDUKE32_BIN: run another build (basebuild.sh), with the eduke32.dat beside it.
bin="${NETDUKE32_BIN:-$repo/netduke32}"
dat="$(dirname "$bin")/eduke32.dat"
[[ -f "$dat" ]] || dat="$repo/eduke32.dat"
cp -f "$bin" "$rundir/netduke32"
cp -f "$dat" "$rundir/eduke32.dat"
ln -sf "$(realpath "$DUKE3D_GRP")" "$rundir/DUKE3D.GRP"

# A config file must exist or the GTK setup window blocks startup.
if [[ ! -f "$rundir/netduke32.cfg" ]]; then
    cat > "$rundir/netduke32.cfg" <<'EOF'
[Setup]
ConfigVersion = 192
ForceSetup = 0

[Screen Setup]
ScreenMode = 0
ScreenWidth = 640
ScreenHeight = 480
ScreenBPP = 8
EOF
fi

monsters=(-m)
[[ "${MONSTERS:-0}" == 1 ]] && monsters=()

cd "$rundir"
set +e
SDL_AUDIODRIVER=dummy timeout "$timeout_s" \
    xvfb-run -a -s "-screen 0 1024x768x24" \
    ./netduke32 -usecwd -nosetup -nologo -ns -nm "${monsters[@]}" "$@" > stdout.log 2>&1
rc=$?
set -e
echo "netduke32 exited with $rc (124 = timeout); logs in $rundir"
exit $rc
