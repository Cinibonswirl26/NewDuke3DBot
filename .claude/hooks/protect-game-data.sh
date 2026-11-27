#!/usr/bin/env bash
# PreToolUse (Write|Edit|Bash): keep the copyrighted Duke Nukem 3D game data
# (DUKE3D.GRP, or the .rar it was uploaded in) out of the repository.
# Exit 2 blocks the tool call; the message on stderr goes back to Claude.
set -u
shopt -s nocasematch

input="$(cat)"
tool="$(jq -r '.tool_name // empty' <<< "$input")"
repo="$(cd "$(dirname "$0")/../.." && pwd)"

block() {
    echo "Blocked by .claude/hooks/protect-game-data.sh: $1" >&2
    echo "Game data lives outside the repo (/root/gamedata); see CLAUDE.md. Ask the user if this is really intended." >&2
    exit 2
}

case "$tool" in
    Write | Edit)
        f="$(jq -r '.tool_input.file_path // empty' <<< "$input")"
        case "$f" in
            "$repo"/*) ;;
            *) exit 0 ;;
        esac
        [[ "$f" =~ \.(grp|rar)$ ]] && block "writing game data ($f) inside the repository"
        ;;
    Bash)
        cmd="$(jq -r '.tool_input.command // empty' <<< "$input")"

        # Only look at the arguments of each "git add" (up to ; & | or newline),
        # not at the rest of the command line (commit messages, echo text...).
        while IFS= read -r seg; do
            [[ "$seg" =~ \.(grp|rar)([[:space:]\"\'\)]|$) ]] && block "git add of a .grp/.rar file"
            [[ "$seg" =~ [[:space:]](-f|--force|-[a-zA-Z]*f[a-zA-Z]*)([[:space:]]|$) ]] &&
                block "git add --force could stage ignored game data"
        done < <(grep -oiE 'git[[:space:]]+add[^;&|]*' <<< "$cmd")

        if [[ "$cmd" =~ git[[:space:]]+(commit|push) ]]; then
            staged="$(git -C "$repo" diff --cached --name-only 2> /dev/null | grep -iE '\.(grp|rar)$' || true)"
            [ -n "$staged" ] && block "game data is staged: $staged"
        fi
        ;;
esac

exit 0
