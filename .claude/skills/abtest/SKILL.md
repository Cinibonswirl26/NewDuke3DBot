---
name: abtest
description: Measure the bot's combat code against the original (baseline) code in 4-against-4 headless matches on all 41 Atomic maps, and report kill share, accuracy by weapon, self-damage, deaths and stuck causes per group. Use after any change to bot_combat.cpp or to combat-related parts of dukebot.cpp, or when the user types /abtest.
argument-hint: "[seeds=1|\"1 2\"] [maps...] [vs=<old folder>]"
---

# /abtest: combat A/B strength test

`bot_ab 1` (offline only) makes odd-numbered players fight with the original combat code
(`Baseline_*` in `dukebot.cpp`); even-numbered ones use `bot_combat.cpp`. Player 0 is the
idle local player, so 9 players gives 4 bots against 4. It is free-for-all: each group also
fights itself, which is fine for comparing them.

## Steps

1. **Game data and build.** `$DUKE3D_GRP`, else `/root/gamedata/**/duke3d.grp` (see
   `/navtest` step 1). If any file under `source/` is newer than `./netduke32`, run
   `make netduke32 -j4` (never pipe `make` into `head`). Never rebuild while a sweep runs.
2. **Run** in the background, one folder per seed (default seed 1, about 4 minutes;
   `SEEDS="1 2"` doubles it and halves the noise). Name the folder after what changed:
   ```sh
   AB=1 SEEDS="1" LOGOUT=<scratchpad>/ab-<name> JOBS=4 DUKE3D_GRP=... \
       tools/bottest/logsweep.sh 9000 9 [maps...]
   ```
   Wait for it with one `until` loop (or Monitor) on the last map's JSON, not by polling.
3. **Report.**
   ```sh
   python3 -I tools/bottest/abreport.py <folder>-s1 [<folder>-s2] --stuck --deaths
   ```
   With `vs=<old folder>`, give the old folder too and compare the two side by side.
   Keep your summary short: the kill share and damage share, damage per round for each
   weapon, self-damage, the biggest death causes not by an enemy, and stuck events per
   goal reached for both groups.
4. **Read the numbers carefully.**
   - The kill share moves by about 2 points between seeds, and damage per RPG rocket swings
     by ±4. Don't act on smaller differences without a second seed.
   - The new code's bots navigate more (they don't stand and fight), so they log more stuck
     events per minute. Compare **stuck events per goal reached** (about 0.33 for both).
   - Last recorded result (b2d1c61, seed 1): kill share 61.5%, damage share 59.6%, and
     damage per round: pistol 6.4, shotgun 52.7, chaingun 5.6, RPG 25.5. The original code
     gets 3.5, 21.7, 3.5 and 24.2. The full table is in the design doc's Combat section.
5. **Before committing** a combat change, use `/botcommit` (determinism checks and review).
   Record the new numbers in the design doc's Combat section when they move.
