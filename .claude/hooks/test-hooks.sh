#!/usr/bin/env bash
# Self-test for protect-game-data.sh and determinism-guard.sh.
# Run: .claude/hooks/test-hooks.sh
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

guard() { # guard <exit> <label> <json>
    printf '%s' "$3" | "$dir/determinism-guard.sh" > /dev/null 2>&1
    local rc=$?
    if [ "$rc" = "$1" ]; then echo "ok    $2"; else echo "FAIL  $2 (exit $rc, wanted $1)"; fail=1; fi
}
edit_of() { jq -cn --arg f "$repo/source/netduke32/src/$1" --arg s "$2" '{tool_name: "Edit", tool_input: {file_path: $f, old_string: "x", new_string: $s}}'; }
write_of() { jq -cn --arg f "$repo/source/netduke32/src/$1" --arg s "$2" '{tool_name: "Write", tool_input: {file_path: $f, content: $s}}'; }
multi_of() { jq -cn --arg f "$repo/source/netduke32/src/$1" --arg s "$2" '{tool_name: "MultiEdit", tool_input: {file_path: $f, edits: [{old_string: "x", new_string: "ok"}, {old_string: "y", new_string: $s}]}}'; }

guard 2 "guard: krand in bot_combat"        "$(edit_of bot_combat.cpp 'int r = krand() & 3;')"
guard 0 "guard: seed_krand is fine"         "$(edit_of bot_combat.cpp 'int r = seed_krand(&bot->rand);')"
guard 2 "guard: double in dukebot"          "$(edit_of dukebot.cpp 'double d = 0.5;')"
guard 0 "guard: float in a comment"         "$(edit_of bot_path.cpp 'x = 1;  // no float here')"
guard 0 "guard: rand in a string"           "$(edit_of bot_nav.cpp 'OSD_Printf("rand() %d", x);')"
guard 0 "guard: bot_debug is exempt"        "$(edit_of bot_debug.cpp 'double ms = 1.0;')"
guard 2 "guard: totalclock in a new file"   "$(write_of bot_sim.cpp 'int t = totalclock;')"
guard 2 "guard: myconnectindex in MultiEdit" "$(multi_of dukebot.h 'if (snum == myconnectindex) {}')"
guard 0 "guard: upstream file not checked"  "$(edit_of game.cpp 'double d;')"

exit $fail
