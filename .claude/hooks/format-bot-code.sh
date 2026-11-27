#!/usr/bin/env bash
# PostToolUse (Edit|Write): clang-format our bot sources after Claude edits them,
# using the repo's _clang-format. Upstream NetDuke32 files are never touched so
# our diffs against upstream stay small and mergeable.
set -u

f="$(jq -r '.tool_response.filePath // .tool_input.file_path // empty')"

case "$f" in
    */source/netduke32/src/bot_*.cpp | */source/netduke32/src/bot_*.h | \
    */source/netduke32/src/dukebot.cpp | */source/netduke32/src/dukebot.h) ;;
    *) exit 0 ;;
esac

[ -f "$f" ] || exit 0
command -v clang-format > /dev/null || exit 0

repo="$(cd "$(dirname "$0")/../.." && pwd)"
clang-format -i --sort-includes=0 --style="file:$repo/_clang-format" "$f"
