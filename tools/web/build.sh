#!/usr/bin/env bash
# Build the browser version (NetDuke32 and the bots as WebAssembly) and put the
# page in a folder ready to serve or publish: index.html, netduke32.js and
# netduke32.wasm. No game data goes in: the page asks for emulator.zip (the
# shareware) or a DUKE3D.GRP and keeps it in the browser.
#
# Usage: tools/web/build.sh [OUTDIR]        (default: <repo>/botrun/web)
# Env:
#   EMSDK             emsdk checkout (https://github.com/emscripten-core/emsdk),
#                     installed and activated (default: /root/emsdk-parent/emsdk)
#   EMCC_LOCAL_PORTS  e.g. sdl2=/path/to/SDL (an SDL2 2.32 source tree) when
#                     emsdk cannot download its SDL2 port
#   JOBS              make -j (default 4)
#
# Objects go to obj/web, apart from the native build's. To try the page:
#   cd OUTDIR && python3 -m http.server 8000     # then open http://localhost:8000
set -euo pipefail

repo="$(cd "$(dirname "$0")/../.." && pwd)"
out="${1:-$repo/botrun/web}"
emsdk="${EMSDK:-/root/emsdk-parent/emsdk}"

if [[ ! -f "$emsdk/emsdk_env.sh" ]]; then
    echo "no emsdk at $emsdk: set EMSDK" >&2
    exit 1
fi
# shellcheck disable=SC1091
source "$emsdk/emsdk_env.sh" > /dev/null 2>&1

cd "$repo"
log="$repo/obj/web-make.log"
mkdir -p obj
echo "building (log: $log)" >&2
if ! make netduke32 PLATFORM=EMSCRIPTEN ARCH=wasm32 obj=obj/web -j"${JOBS:-4}" > "$log" 2>&1; then
    tail -30 "$log" >&2
    exit 1
fi

mkdir -p "$out"
cp platform/web/index.html netduke32.js netduke32.wasm "$out/"
echo "$out"
