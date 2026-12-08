#!/usr/bin/env bash
# PostToolUse (Edit|Write): clang-format our bot sources after Claude edits them,
# using the repo's _clang-format. Upstream NetDuke32 files are never touched so
# our diffs against upstream stay small and mergeable.
#
# Only the lines that differ from HEAD are formatted (clang-format-diff): the
# files were not all formatted with this clang-format version, and formatting
# whole files buried each edit in unrelated reformatting. A new file that git
# doesn't track yet is formatted whole.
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
style="file:$repo/_clang-format"
cd "$repo" || exit 0
rel="${f#"$repo"/}"

if command -v clang-format-diff > /dev/null && git ls-files --error-unmatch -- "$rel" > /dev/null 2>&1; then
    git diff -U0 --no-color HEAD -- "$rel" | clang-format-diff -p1 -i -style "$style"
else
    clang-format -i --sort-includes=0 --style="$style" "$f"
fi
