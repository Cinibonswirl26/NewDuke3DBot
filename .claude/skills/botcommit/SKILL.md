---
name: botcommit
description: The pre-commit gate for bot code. Runs the determinism script on several maps and the determinism-reviewer subagent at the same time, checks the docs are up to date, then commits with the session's attribution lines, pushes to the session branch and checks the Windows CI build. Use whenever a change to source/netduke32/src/bot_* or dukebot* (or their hooks in upstream files) is ready to commit, or when the user types /botcommit.
argument-hint: "[maps=\"1 1,2 4,4 2\"]"
---

# /botcommit: verify, commit, push, check CI

CLAUDE.md requires both determinism checks before any commit that touches bot code. Run
them in parallel: neither needs the other.

## Steps

1. **What is changing.** Run `git status --short` and `git diff --stat`. List new files too:
   untracked files are not in `git diff`. Make sure no game data is staged (the PreToolUse
   hook blocks it, but look anyway). Every new bot source file must be in `GNUmakefile`
   (`netduke32_game_objs`) and in both `platform/Windows/netduke32.vcxproj` and
   `.vcxproj.filters`.
2. **Build** if `source/` is newer than `./netduke32` (`make netduke32 -j4`), and stop on
   errors or new warnings in bot files. Never rebuild while a sweep runs in the background.
3. **Both determinism checks at once:**
   - In the background, `determinism.sh` on three maps with seed 1. Map arguments are
     volume and level; the default set is E1L1, E2L4 and E4L2. The runs share `botrun/`,
     so they must run one after another:
     ```sh
     for m in "1 1" "2 4" "4 2"; do echo "== $m"; SEED=1 DUKE3D_GRP=... tools/bottest/determinism.sh $m 4000 8 2>&1 | tail -2; done
     ```
     Every map must print `traces: identical` and `reports: identical`.
   - The **determinism-reviewer** subagent, in the background, on "uncommitted changes".
     Tell it about untracked new files, and name the risky points: new globals, new reads
     of game state, hitscans, any per-tick caches.
   - Any mismatch or hazard: fix it, rebuild, and run the check that failed again. Don't
     commit around it.
4. **Docs.** If behaviour or measured results changed, update
   `docs/superpowers/specs/2026-11-27-dukebot-navigation-design.md`: the session section,
   its results table, and the determinism maps checked; and its last section, "Where things
   stand", when the headline numbers or the open list moved. A fact about the engine, a map
   or one of the bot's rules goes into `docs/bot-field-notes.md` under its topic. If a file,
   hook point, console command, log line or tool was added, update `CLAUDE.md` (code map,
   hook points, commands, testing). Keep `CLAUDE.md` short: it is loaded into every session.
5. **Commit.**
   - Stage files by name: never `git add -A` blindly, and never `git add -f`.
   - Message: a summary line, then the why and the measured effect.
   - End the message with the attribution lines from the session's system reminder (`Co-Authored-By:` and `Claude-Session:`).
   - No model names in the message, in code or in comments.
6. **Push** to the session branch named in the system prompt:
   `git push -u origin <branch>`. On a network error, retry up to 4 times with backoff.
   If the push is rejected because the remote has commits you lack, merge as the system
   prompt says; never force-push.
7. **Windows CI.** A few minutes after the push, check it once:
   `gh api repos/Cinibonswirl26/NewDuke3DBot/commits/<sha>/check-runs --jq '.check_runs[] | "\(.name) \(.status) \(.conclusion)"'`.
   If it is still running, carry on with other work and look again later. A failure
   usually means a Windows-only problem: `near` and `far` are macros there, a file is
   missing from the `.vcxproj`, or an MSVC warning is treated as an error.
