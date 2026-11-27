#!/usr/bin/env bash
# Self-test for protect-game-data.sh. Run: .claude/hooks/test-hooks.sh
# (Payloads live here, not on the command line, so the live hook doesn't
# block the test itself.)
set -u
dir="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$dir/../.." && pwd)"
fail=0

expect() { # expect <exit> <label> <json>
    printf '%s' "$3" | "$dir/protect-game-data.sh" > /dev/null 2>&1
    local rc=$?
    if [ "$rc" = "$1" ]; then echo "ok    $2"; else echo "FAIL  $2 (exit $rc, wanted $1)"; fail=1; fi
}

bash_cmd() { jq -cn --arg c "$1" '{tool_name: "Bash", tool_input: {command: $c}}'; }
write_to() { jq -cn --arg f "$1" '{tool_name: "Write", tool_input: {file_path: $f}}'; }

expect 2 "write game data into repo"       "$(write_to "$repo/botrun/DUKE3D.GRP")"
expect 0 "write game data outside repo"    "$(write_to /root/gamedata/duke3d.grp)"
expect 0 "write source file"               "$(write_to "$repo/source/netduke32/src/bot_nav.cpp")"
expect 2 "git add of GRP"                  "$(bash_cmd 'git add botrun/DUKE3D.GRP')"
expect 2 "git add of rar then commit"      "$(bash_cmd 'git add a x.rar && git commit -m hi')"
expect 2 "git add -f"                      "$(bash_cmd 'git add -f tools/x.txt')"
expect 2 "git add -Af"                     "$(bash_cmd 'git add -Af')"
expect 0 "commit message mentioning .grp"  "$(bash_cmd 'git add CLAUDE.md && git commit -m "keep .grp/.rar out"')"
expect 0 "git add -A docs tools"           "$(bash_cmd 'git add -A docs tools')"
expect 0 "unrelated command"               "$(bash_cmd 'ls -la')"

exit $fail
