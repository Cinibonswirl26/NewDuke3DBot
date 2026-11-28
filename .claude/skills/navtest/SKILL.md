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
   - For `all`: `SEEDS="1 2" JOBS=4 DUKE3D_GRP=... tools/bottest/logsweep.sh <ticks> <bots>`
     (two seeds, about 4 minutes; results in `tools/bottest/logs-s1` and `-s2`). Run it in
     the background and wait for completion. One seed (`SEED=1`, about 2 minutes) is enough
     for a quick look, but single runs are noisy (secrets found moves by about ±6).
   - For named maps: add the map names after `<ticks> <bots>`.
   - Always also run `tools/bottest/determinism.sh 1 1 3000 8`.
4. **Compare.** If there is a previous run of the parent commit (same seeds, e.g. kept
   from before the change), use
   `python3 -I tools/bottest/compare.py <old>-s1,<old>-s2 tools/bottest/logs-s1,tools/bottest/logs-s2`.
   It prints headline deltas, the maps that changed most, stuck causes and stranded
   bots. Otherwise compare `python3 -I tools/bottest/summarize.py tools/bottest/logs-s1 tools/bottest/logs-s2`
   with the last sweep table in
   `docs/superpowers/specs/2026-11-27-dukebot-navigation-design.md`. Key numbers:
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
