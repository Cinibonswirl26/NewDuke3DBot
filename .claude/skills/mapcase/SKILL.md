---
name: mapcase
description: Investigate one spot on one Duke3D map where bots misbehave (stuck, stranded, falling, looping, a door or lift they can't use) and explain why the nav graph is cut or wrong there, from the GRP map data, bot_nav_why, the nav dump and a cropped render. Use when the user types /mapcase, sends a video or bot_mark line of a dumb bot moment, or a sweep names a map and sector worth a closer look.
---

# /mapcase: why do bots get it wrong here?

Arguments: a map (`E1L2`) and one or more sectors (`201 200`), or a `MARK` line,
`STUCK` line or `PLANFAIL` line copied from a log. If you got a video, first watch it with
the watch-video skill, then ask the user for the `bot_mark` line or the log if they
have one. Without either, estimate the place from the video and confirm the sectors
with `mapinfo.py`.

## Steps

1. **Game data and build.** As in `/navtest` step 1 and 2: `$DUKE3D_GRP` (or
   `/root/gamedata/**/duke3d.grp`), and `make netduke32 -j4` if `source/` is newer than
   `./netduke32`. Never pipe `make` into `head`: that cuts the link and leaves an empty
   binary.
2. **What is already known.** `grep -n "<MAP>\|<the mechanic>" docs/bot-field-notes.md`
   (doors, water, sprite walkways, the ledge guard, ...): the spot or its mechanic may
   have a note, and the design doc a dated section on what was tried there.
3. **Map data.**
   `python3 -I tools/bottest/mapinfo.py $DUKE3D_GRP <MAP> sect <S> [<neighbours>...]`.
   Read the lotags (doors, lifts, ST18 elevators, exits 65534/65535), the SEs (SE7
   transports, SE13 breakables, SE31/32 movers), ACTIVATOR/MASTERSWITCH/TOUCHPLATE
   lotags, and the heights. To find a trigger, search walls and sprites for the same
   lotag (see the small Python snippet pattern in `mapinfo.py`'s `parse_map`).
4. **Short run with probes.** Make a folder in the scratchpad, write `autoexec.cfg`:
   ```
   r_maxfps 0
   bot_turbo 16
   bot_nav_why <S> <T>          # one line per sector pair, up to 16; add a lift level as a 3rd arg
   bot_nav_dump                 # writes navdump.txt once the map is built
   bot_at 1800 bot_mark probe   # optional: every bot's state at a tick
   bot_navtest 3600 x.json
   ```
   and run
   `BOTRUN_DIR=<folder> DUKE3D_GRP=... tools/bottest/run.sh --timeout 200 -- -q8 -a -v<v> -l<l>`.
   Remember: `autoexec.cfg` runs before the map loads (the probes are queued until the
   graph is built); `bot_nav_why`, `bot_goto`, `bot_at` and `bot_seed` are offline only.
   Add `bot_debug 1` for STUCK/PLANFAIL/DEATH lines in `netduke32.log`.
5. **Graph around the spot.**
   - `python3 -I tools/bottest/navquery.py <folder>/navdump.txt sect <S> [<T>...]` gives,
     per sector: node heights and components, links in and out by type, and the
     neighbours' components.
   - `navquery.py ... comp <C>` lists a component's sectors and every link that leaves
     or enters it; a component with none is a trap.
   - `navquery.py ... node <N>` lists one node's links (use the node numbers from
     STUCK/PLANFAIL lines).
   - `navquery.py ... png <S> out.png [--pad 1536]` renders the area. Look at it with the
     Read tool (green: main component, magenta: other components, red: orphans, yellow:
     spawns).
6. **Explain.** Say in a few sentences which link is missing or wrong and why, from:
   - the `bot_nav_why` reason (blocked, headroom, step, far, layer, void);
   - node-less sectors (too narrow to sample);
   - lift levels;
   - a spawn inside a trap;
   - a door or lift with no known switch;
   - a one-way drop.

   For a puzzle (a switch combination, an odd lift, a touchplate), ask the user one
   concrete question (map, sector, what the bots do). They know the maps well.
7. **Fix and check.** A fix that is general is better than a per-map one. Check it with
   the same probes, then on the map itself against the last commit, four seeds at once
   (one map's numbers swing a lot between seeds):
   `OUT=<scratch>/m tools/bottest/mapab.sh HEAD <ticks> 8 <MAP> -- --count '<regex>'`
   (with the fix uncommitted, HEAD is the old build). Then on all maps:
   `SEEDS="1 2" JOBS=4 tools/bottest/logsweep.sh 9000 8`, and compare with
   `python3 -I tools/bottest/compare.py <old>-s1,<old>-s2 <new>-s1,<new>-s2 --count '<a regex for this spot>'`.
   Bot code changes need `tools/bottest/determinism.sh` and the determinism-reviewer
   before committing (see `CLAUDE.md`).
