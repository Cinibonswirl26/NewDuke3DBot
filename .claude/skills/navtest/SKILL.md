---
name: navtest
description: Run the DukeBot navigation regression check (headless bot matches on Atomic maps plus the determinism check) and compare the results with the last recorded ones. Use when the user types /navtest or asks to test bot navigation after a change.
disable-model-invocation: true
---

# /navtest: bot navigation regression check

Arguments (all optional, in any order):
- maps: `all` (default), or map names like `E1L1 E2L4`;
- `ticks=N` (default 9000, which is 5 game minutes);
- `bots=N` (default 8 players).

## Steps

1. **Game data.** Use `$DUKE3D_GRP` if it is set and the file exists. Otherwise look for
   `/root/gamedata/**/duke3d.grp` (any case). If there is none, stop and ask the user to
   upload their Atomic `DUKE3D.GRP` (or the `.rar`); extract it into `/root/gamedata/`
   (`unar -o /root/gamedata/extract <file>`), never into the repo.
2. **Build if needed.** If `./netduke32` is missing or any file under `source/` is newer
   than it, run `make netduke32 -j4` and stop on errors. If the build fails for missing
   SDL headers, the environment setup script did not run: install the dependencies listed
   in `CLAUDE.md`.
3. **Run.**
   - For `all`: `DUKE3D_GRP=... tools/bottest/sweep.sh <ticks> <bots>`. It takes about
     8 minutes, so run it in the background and wait for completion.
   - For named maps: for each `EvLl`, write `botrun/autoexec.cfg` with `r_maxfps 0`,
     `bot_turbo 16` and `bot_navtest <ticks> EvLl.json`, run
     `tools/bottest/run.sh --timeout 600 -- -q<bots> -a -v<v> -l<l>`, and move
     `botrun/EvLl.json` into `tools/bottest/out/`. Then run
     `python3 -I tools/bottest/summarize.py tools/bottest/out`.
   - Always also run `tools/bottest/determinism.sh 1 1 3000 8`.
4. **Compare** with the last results recorded in
   `docs/superpowers/specs/2026-11-27-dukebot-navigation-design.md` (the most recent
   sweep table at the end of the doc; for single maps, rerun `logsweep.sh` on the
   parent commit for a per-map baseline):
   - item reach % (higher is better);
   - stuck events per bot-minute (lower is better);
   - fall deaths (lower is better);
   - items picked;
   - max think time in µs (budget is about 300 µs per bot);
   - nav build time in ms;
   - map errors (must be 0);
   - determinism (must be identical).
5. **Report.** A short table of the key numbers next to the previous ones. Flag clear
   regressions plainly: a reach drop over 2 points, stuck events up over 10%, any new
   fall deaths cluster, think time over budget, any error, or a determinism mismatch. For
   a regression, name the worst maps and run `tools/bottest/stuckreport.py` on
   `tools/bottest/logsweep.sh` logs of those maps to see which stuck category grew. Don't edit the design doc unless the user asks to
   record the new baseline.
