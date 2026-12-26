# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

# NewDuke3DBot

A deathmatch bot for Duke Nukem 3D: Atomic Edition, built on a fork of **NetDuke32**
(upstream: `https://voidpoint.io/StrikerTheHedgefox/eduke32-csrefactor.git`, branch
`netduke32_main`). Navigation and a first version of combat are in. The work now is to
iterate until the bot plays all 41 Atomic maps (Dukematch, items respawn, monsters off)
without visible dumb moments: stuck, stranded, drowning, indecision. Navigation comes
first, combat second.

Read before changing bot behaviour:
- `docs/superpowers/specs/2026-11-27-dukebot-navigation-design.md`: the design, the measured
  physics constants, and a dated log of every batch of fixes (what was measured, what was
  tried and dropped). Its last section, "Where things stand", has the current numbers, the
  open spots and what is in progress.
- `docs/bot-field-notes.md`: facts about the engine, the maps and the bot's own rules, by
  topic. See "Field notes" below.
- `docs/research/duke3d-engine-gameplay-weapons.md`: game facts (weapon numbers, splash,
  hitscan spread, projectile speeds, damage) with source references.
- `docs/research/navigation-roadmap.md`: the roadmap of 2026-12-08, kept as the baseline
  the later work is measured against.

## Determinism: the rule that matters most

NetDuke32 is **lockstep**. Bot input is computed inside the game tick
(`G_DoMoveThings`, `game.cpp`) **on every peer**, so any bot code that behaves
differently on two machines desyncs the netgame. In bot decision code:

- Integer math only: no `float`/`double`.
- Randomness only from the bot's own seed: `seed_krand(&bot->rand)`. Never `krand()`,
  `rand()` or `g_globalRandom`.
- Read only synchronized game state: sectors, walls, sprites, players' `ps`, `gameTick`,
  `ud` game settings. Never `totalclock`, timers, `myconnectindex`, `screenpeek`,
  prediction state, or cvars that can differ per client.
- Never budget work by wall-clock time; count node expansions instead.
- Iterate in a fixed order (by index); no pointer-ordered or hashed iteration whose
  order depends on addresses.
- Debug and timing code (`bot_debug.cpp`, `BotDebug_*`, `timerGetPerformanceCounter`)
  may *observe* but must never feed back into decisions.
- The nav graph is built at map load on every peer from map data only (`premap.cpp`).
  Any temporary world changes during the build (doors opened, lifts moved, players made
  non-blocking) must be restored.

Before committing changes to `bot_*` or `dukebot*`, run the **determinism-reviewer**
subagent and `tools/bottest/determinism.sh`: the `/botcommit` skill does both in parallel,
then commits, pushes and checks the Windows build. A PreToolUse hook
(`.claude/hooks/determinism-guard.sh`) blocks edits that put `krand()`, `rand()`,
`g_globalRandom`, `float`/`double`, `totalclock`, `myconnectindex` or `screenpeek` into
decision code (`bot_debug.*` is exempt).

## Code map

| File | Role |
|---|---|
| `source/netduke32/src/bot_sim.*` | Side-effect-free replica of the player physics in `P_ProcessInput` |
| `source/netduke32/src/bot_nav.*` | Nav graph: sampling, typed links, lifts, transports, switches and keys, jetpack links, reachability |
| `source/netduke32/src/bot_path.*` | A*, cost fields, path following, link actions, lift and door use, switch detours, breakable-wall blasts (shot, or a thrown pipebomb), ledge guard, Use safety |
| `source/netduke32/src/bot_debug.*` | Test harness and console commands (`bot_navtest`, `bot_trace`, `bot_physics`, `bot_turbo`, ...) |
| `source/netduke32/src/dukebot.*` | The bot brain: item choice, navigation goals, the per-tick flow; also the original combat code, kept verbatim as the A/B baseline (`Baseline_*`) |
| `source/netduke32/src/bot_combat.*` | Combat: noticing enemies (sight, hearing, being hit), aiming (lead, aim error, fire when lined up), weapon choice by range, splash safety, strafing and dodging, inventory |
| `source/netduke32/src/web.*`, `platform/web/index.html` | Browser build only (`__EMSCRIPTEN__`): the page's touch input and buttons into the game, a status line for the page (`web_status`); the page itself (game-file picker, watch/play, view controls, touch overlay) |

How a tick flows: at map load, `premap.cpp` calls `BotNav_BuildForMap`, which builds
`g_nav` once (sampling nodes and testing each candidate link with the `bot_sim` physics
replica). Every tick, `G_DoMoveThings` calls `DukeBot_GetInput` for each bot.
`dukebot.cpp` picks a target or item goal, using `BotPath_CostField` to price goals.
`BotPath_MoveTo` plans with A* over `g_nav`, follows the path, performs link actions
(jumps, lifts, doors, switches) and applies the ledge guard. The result is an `input_t`
that `P_ProcessInput` runs like a human player's.

Hook points into upstream code (keep these minimal so the fork stays mergeable):
- `game.cpp`: the per-tick bot input with think timing, the Pre/PostPlayerInput hooks, `BotDebug_EndTick`, the overhead-map overlay, `bot_turbo` in the main loop, and `BotDebug_FrameDrawn` before the frame is shown (`bot_clip`).
- `premap.cpp`: `BotNav_BuildForMap` and `BotDebug_MapLoaded`.
- `osdcmds.cpp`: `BotDebug_RegisterCommands`.
- `actors.cpp`: `BotDebug_PlayerHit` in `A_IncurDamage` (combat metrics; observation only).
- `baselayer.cpp`: the 0 Hz frame limiter fix.
- Browser build (all under `__EMSCRIPTEN__` or `PLATFORM=EMSCRIPTEN`): `Web_Frame` in the main loop and the See_Coop_View key while watching (`game.cpp`), `Web_AddInput` after `CONTROL_GetInput` (`player.cpp`), a yield to the browser every 4 ms in `handleevents` and a non-resizable window (`sdlayer.cpp`), `CLOCK_MONOTONIC` (`timer.cpp`), and the toolchain in `Common.mak`/`GNUmakefile`.

A new bot source file must be added to `GNUmakefile` (`netduke32_game_objs`) **and**
to both `platform/Windows/netduke32.vcxproj` and `.vcxproj.filters`. The Windows build
runs in GitHub Actions (`.github/workflows/windows-build.yml`) on push; check it with
`gh api repos/Cinibonswirl26/NewDuke3DBot/commits/<sha>/check-runs`.

## Build

```sh
make netduke32 -j4          # about 1 minute clean; produces ./netduke32
```

Dependencies (installed by the cloud environment's setup script):
`libsdl2-dev libsdl2-mixer-dev libflac-dev libvorbis-dev libvpx-dev libgtk2.0-dev nasm`.
For gdb with symbols, build in a separate worktree with `make netduke32 RELEASE=0`.

## Game data (copyrighted, never commit)

The user's Atomic `DUKE3D.GRP` is **not** in this repo. It is kept in the user's private
repo `Cinibonswirl26/duke3d-gamedata`; when that repo is in the session, the cloud
environment's setup script copies it to `/root/gamedata/extract/duke3d.grp`. If it is
missing, attach that repo with `add_repo` and copy it there yourself, or ask the user to
upload it (it may arrive as a `.rar` or `.zip`; extract it with `unar`) into
`/root/gamedata/`, outside the repo. When starting a cloud session, select both
repositories. `.gitignore` covers
`*.grp`, `*.GRP` and `*.rar`. A PreToolUse hook blocks writing game data into the repo,
`git add -f`, and committing staged game data.

Browser build: `EMCC_LOCAL_PORTS=sdl2=/home/user/libsdl-org/sdl tools/web/build.sh [outdir]` (emsdk in
`$EMSDK`, default `/root/emsdk-parent/emsdk`; objects in `obj/web`; about a minute clean, a
relink about 35 s) writes `index.html`, `netduke32.js` and `netduke32.wasm` to `botrun/web`.
Publish that folder as the "Bot Arena" artifact (`publish_files`, paths under the repo). Never
add game data to it: the page asks for the shareware `emulator.zip` or a `DUKE3D.GRP` and keeps
it in IndexedDB. The artifact viewer only lets a page load its own files, so it cannot fetch
the shareware itself.

## Testing (headless)

```sh
export DUKE3D_GRP=/root/gamedata/extract/duke3d.grp   # wherever it was extracted
tools/bottest/run.sh --timeout 300 -- -q8 -a -v1 -l1   # one map; driven by botrun/autoexec.cfg
tools/bottest/sweep.sh 9000 8                          # all 41 maps, 5 min each, prints a summary
tools/bottest/determinism.sh 1 1 3000 8                # two identical runs must match exactly
python3 -I tools/bottest/render_nav.py botrun/navdump.txt out.png --links   # after bot_nav_dump
JOBS=4 tools/bottest/logsweep.sh 9000 8                # all maps in parallel with bot_debug logs (~2 min)
SEEDS="1 2" JOBS=4 tools/bottest/logsweep.sh 9000 8    # one sweep per bot_seed into logs-s1, logs-s2 (averaging cuts noise)
python3 -I tools/bottest/summarize.py tools/bottest/logs-s1 tools/bottest/logs-s2  # per-seed headline numbers, mean, spread
python3 -I tools/bottest/compare.py OLD-s1,OLD-s2 NEW-s1,NEW-s2 [--count REGEX] [--pairs] [--only E2L6,E4L4]  # before/after: deltas, maps, stuck causes, stranded bots
OUT=/tmp/m JOBS=4 tools/bottest/mapab.sh HEAD~1 9000 8 E2L6 E4L4 -- --count 'PLANFAIL.*sect 324 '  # a few maps, 4 seeds, old build vs ./netduke32, in parallel (BASE_BIN=<binary>: a kept build as the base)
BASE_WT=/tmp/b tools/bottest/basebuild.sh bf98a19                       # build any commit in a scratch worktree; prints the binary (NETDUKE32_BIN for logsweep/run.sh)
python3 -I tools/bottest/stuckreport.py tools/bottest/logs --examples 5   # classify STUCK events
python3 -I tools/bottest/stucklinks.py NAVDIR LOGDIR... [--maps E1L3] [--examples 5]  # STUCK events by link type and crouch nodes (NAVDIR: DUMP=1 dumps)
python3 -I tools/bottest/doorstuck.py $DUKE3D_GRP LOGDIR... [--lotag 25] [--maps E2L5]  # STUCK events by the door type (sector lotag) of their link
python3 -I tools/bottest/mapinfo.py $DUKE3D_GRP E1L1 sect 12 34          # sector tags, SEs, activators from the GRP
python3 -I tools/bottest/mapinfo.py $DUKE3D_GRP E1L2 lotag 264          # every sprite and wall with that lotag (a door's triggers)
python3 -I tools/bottest/sectsprites.py $DUKE3D_GRP E3L1 241             # every sprite in those sectors: cstat, size, tags (what a node may stand on)
python3 -I tools/bottest/sprbridge.py $DUKE3D_GRP [E2L7]               # sprite walkways: blocking floor sprites well over their sector's floor, per map and sector
python3 -I tools/bottest/dipswitch.py $DUKE3D_GRP [E4L3]                 # switch combinations: members, states, presses needed, what the lotag opens
python3 -I tools/bottest/puzzles.py $DUKE3D_GRP [E3L2] [--all]            # dials (4-position switches), doors with several activator lotags, activator lotags nothing known fires
python3 -I tools/bottest/navquery.py navdump.txt sect 201 | comp 51 | node 123 | split | png 201 out.png  # graph around a spot / how a map falls apart; links show their door as walk[door]@176
python3 -I tools/bottest/navquery.py old.nav diff new.nav   # two builds of one map: sectors that left/joined the main part, link changes
python3 -I tools/bottest/overlaplinks.py navdump.txt [--hops 3] [--examples 5]   # links between sectors many portals apart (overlapping rooms)
python3 -I tools/bottest/twostate.py $DUKE3D_GRP [E1L4] [--all]   # floors and ceilings an activator moves between two states (standing room in both: no door)
python3 -I tools/bottest/clipsprites.py $DUKE3D_GRP tools/bottest/logs-s1   # which sprites block bots (STUCKC), by type and worst sprites
python3 -I tools/bottest/unseen.py tools/bottest/logs-s1 tools/bottest/logs-s2 --grp $DUKE3D_GRP   # the largest rooms no bot went into, pooled over sweeps
python3 -I tools/bottest/nav_boundary.py navdump.txt [top_n]   # cut-off components: sector pairs linked one way only, or touching with no link
python3 -I tools/bottest/plancut.py tools/bottest/logs-s1 [--maps E1L2,E4L7] [--across]   # why plans fail (PLANCUT lines: the cut links by reason; --across: plans between components)
python3 -I tools/bottest/stuckwhy.py tools/bottest/logs-s1 tools/bottest/logs-s2 [--maps E2L6] [--top 6] [--door]   # what the dumb stuck seconds are (STUCKW lines), by group, map and sector; --door: the door seconds, by detour
python3 -I tools/bottest/clipfind.py tools/bottest/logs-s1 [--kind stuck|loop|fall|self] [--maps E1L1]   # moments worth filming: long dumb stuck spells, loops, falls, self-kills, with ticks
SEED=1 tools/bottest/clips.sh E1L1 /tmp/clips 3150:3420:4:fall   # film them (from:to:player:name) into MP4s; same seed and bot count as the logs
DUMP=1 SEED=1 LOGOUT=/tmp/x JOBS=4 tools/bottest/logsweep.sh 9000 8 && python3 -I tools/bottest/splits.py /tmp/x $DUKE3D_GRP  # census of split regions, all maps
SPLITS=1 SEED=1 LOGOUT=/tmp/y JOBS=4 tools/bottest/logsweep.sh 30 8 && python3 -I tools/bottest/borders.py /tmp/y  # why regions are cut off (border pairs tested both ways)
```

## Skills and agents

- `/mapcase`: investigate one bad spot (map data, probes, graph, render).
- `/navtest`: the navigation regression check.
- `/abtest`: the combat A/B test.
- `/botcommit`: the pre-commit gate.
- The `log-analyst` subagent answers one narrow question about a sweep folder in a short
  summary. Use it rather than reading raw logs into the conversation.
- Write analysis scripts worth keeping into `tools/bottest/`, not the scratchpad. The
  container and its scratchpad are reclaimed.

## Things that will bite you

- Headless runs need `r_maxfps 0` in `autoexec.cfg`. `run.sh` creates a `netduke32.cfg`
  so the GTK setup window doesn't block startup.
- The sandbox has no IPv6, which NetDuke32's ENet needs, so a real netgame can't be run
  here. Netgame sync must be checked by the user on their PC.
- Bots must never end the round: no exit sectors, exit switches or nuke buttons
  (`Path_SafeToUse`).
- Never rebuild `./netduke32` while a sweep runs in the background: the maps started
  after the rebuild use the new binary and the sweep is mixed.
- Two sweeps at once share `botrun-par/<map>` and spoil each other's runs ("no report")
  unless each has its own `RUN_TAG`. Give each sweep a fresh `LOGOUT`: waiting for a
  folder to hold 41 reports ends at once if an old sweep left them there.
- Sweep results are chaotic: any graph change alters the whole match, so "secrets found"
  moves by about ±6 between runs, and rooms visited by about ±1.3 points between seeds (use
  `SEEDS="1 2 3 4"` for decisions that hinge on rooms). Compare reachability numbers (exact), and use
  per-map log counts (e.g. `STUCK` lines naming a link's sector) to tie a change to its effect.
- Windows headers define `near` and `far` as macros: don't use them as names (the Windows
  CI build catches this).

## Console commands

- `bot_turbo N` runs the game faster than real time (offline only); `bot_navtest
  <ticks> <file>` writes a JSON report and quits; `autoexec.cfg` runs before the map loads.
- Useful console commands: `bot_debug 1|2` (stuck and death logging), `bot_nav_why
  <sectA> <sectB> [liftLevel]` (queued until the map is built, up to 16), `bot_nav_dump`,
  `bot_physics`, `bot_give_jetpack` (offline test cheat), `bot_goto <sector>` (offline
  test: all bots head there, e.g. to check a breakable wall or a puzzle door),
  `bot_simwalk <x> <y> <eyez> <sect> <tx> <ty> [ticks]` (offline: the physics replica walks
  toward a point, printing each tick), `bot_nav_show`, `bot_path_show`.
- `bot_split_report [file]` (offline): every region outside the main graph component, its
  closest border pairs tested both ways (existing link, dry-run link test, or why not).
- Offline test helpers: `bot_seed N` (shifts every bot's random seed; set before the map
  loads), `bot_at <tick> <command>` (runs a console command mid-match), and `bot_mark
  [note]` (logs every bot's position, path and goal; the user can bind it to a key,
  `bind "F12" "bot_mark"`, to tie a video moment to the log).
- Offline probes such as `bot_simwalk` need the map loaded: queue them with `bot_at <tick> "<command>"`.
- `bot_at` holds 16 commands; more are refused (`bot_at: queue full` in the log).
- `EXTRA='bot_at 3440 "bot_mark a"'` gives `logsweep.sh` further autoexec lines. To see one bot tick by tick, replay the
  map and seed with `bot_at <tick> "bot_trace <player> tr.csv"` (and `bot_trace -1` to stop) in a `run.sh` folder of its own.
- Watch mode (offline): `bot_watch 1` makes player 0 a bot too; `bot_view next|prev|<n>`
  picks whose eyes to show, `bot_view auto 1` follows the action (the killer after a death; after
  12 s without a fight in view, a bot that is fighting; after 30 s, the next player), `bot_view map 0|1|2` and `bot_view zoom
  <steps>` set the overhead map. `bot_view` changes only the local view.
- `bot_simtest 1` checks the physics replica (`bot_sim`) against the engine every tick, and
  `bot_stats` prints the navigation metrics a `bot_navtest` report holds.

## Log lines (`bot_debug 1`)

- `bot_debug 1` log lines worth grepping: `STUCK*`, `REPATH`, `STUCK-LOOP`, `PLANFAIL`,
  `BLAST` (breakable-wall detours), `FAN` (shooting a fan in the way), `AIM`, `BREAKABLE`, `DEATH`, `AVOID` (feelers),
  `STUCKW` (each stuck second counted as noplan, noway, path or door: the bot's goal and plan state, for stuckwhy.py),
  `PLANCUT` (after every `PLANFAIL`: which links A* refused at the edge of what it
  reached, and why: locked, swing, bridge, break, pad, trap, oneshot), `CONFINED` (a bot shut in
  behind locked doors picks a patrol spot among the nodes it can reach), `BLASTNONE` (a breakable with nowhere to shoot
  a trigger from: each trigger, nodes in range the bot reaches, and how many see it), `DETOUR-OPEN` (a switch
  detour whose door opened, by Use or by a shot), `SHOOTSW` (shooting a switch Use cannot reach), `behind locked`
  and `found by a full search` (a detour whose switches are all behind other locks: it goes to a switch of the
  inner lock first, or to the one switch a full search reaches), `COMBO` (a switch of a combination is in
  place: on to the next), `nav: combination` (at the build), `nav: switch ... no node
  to stand on` (at the build). `bot_debug 2` adds `USEPROBE` (each
  switch press: the neartag hits at three heights and whether the activator is still moving).
- `SELFKILL` / `SELFROCKET` (`bot_debug 1`): on a bot's own-rocket death, its last splash fire decision (age, expected impact, hit kind) and its nearest own rocket's last position. Blocking cracks tied to an SE13 are hidden for the build like fans (`Nav_HideFans`).
- `bot_debug 2` also logs `FLIP` (a bot back at a goal it left under three seconds ago) and `DITHER` (its direction of travel turned round twice within two seconds, with the ticks since it last saw an enemy). Both fire on fair moves too (an item on the way, spiral stairs, sweeping a room of items), so film before fixing.

## Reports and what their numbers mean

- "Stuck seconds" are one-second windows in which a live bot moved under 256 units on the map and (since 2026-12-25)
  under 64 in height: a long fall, a lift ride or sinking after a dive is movement. That alone took 0.42 s per bot-minute
  off the figure, so compare only reports made with the same test (`basebuild.sh` a commit, copy the newer `bot_debug.cpp`
  in, rebuild). Fair stops are included. A `STUCKW` line ends with `moved`, the ground covered in the window: large for a
  bot that arrived and turned round. Reports since 2026-12-09 split them (`stuckBy`; summarize.py and compare.py print
  "of which ..."): fight, lift, door (at a switch, or clear of a swing door), blast, wait (on a taken item's spot until
  it is back; its own class since 2026-12-25, in noplan and path before) and turn (see below) are stops a player makes too; nocall means combat
  steered (no enemy in sight); noplan, noway and path are the dumb ones ("dumb: the last three"). `exploreRooms.unseen` lists the largest rooms no bot went into.
- Stuck seconds have a `turn` class (reports since 2026-12-25, second batch): over 512 units covered in the second, back
  within 256 of where it began, and a goal reached or an item taken in that second. It is a fair stop and no longer in
  `path`, so "dumb" from older reports is higher by that much. `STUCKW` lines end with `got N`: ticks since the bot last
  reached a goal or took an item. A round trip with no `got` is a change of mind.
- Reports since 2026-12-09 also count the weapon in hand (`heldW`: alive ticks, `seeW`: ticks with an
  enemy in sight) and how soon a life gets a real gun (shotgun, chaingun, RPG, devastator, freezer or
  expander with ammo: `lives`, `gunLives`, `gunDelay`, `gunTicks`, `gunHeld`); summarize.py prints them.
- `PLANFAIL` lines whose start and goal `comp` differ mean a bot is stranded with no
  way out in the graph. Trap nodes (`g_nav.nodeTrap`: no way back to the main component
  without flying) are never entered by A*; the report's stranded seconds count bots on them.
- `mapinfo.py`'s sector dicts carry `floorstat`, `ceilingstat`, the slopes and `extra`; sprite dicts `pal` and `extra`.
  The game sets every sector's `extra` to 256 at load (an ST30 turns 90 degrees).

## Clips and the combat A/B test

- Clips of bot moments: `bot_debug 1` logs carry a `TICK n` line every second; `clipfind.py` turns a sweep's logs into
  moments, and `bot_clip <fromTick> <toTick> <player> <name>` (offline, up to 16) films one from that player's eyes into
  `clip_<name>.rgb` (raw RGB, 640x480, one frame a tick; software renderer only). Matches repeat exactly for a map, seed and
  bot count, so `clips.sh` replays the match and encodes MP4s. Review pages go in `botrun/clips` (ignored), published as the
  "Dumb Bot Moments" artifact; clips are footage, never game files.
- Combat A/B test (`/abtest`): `bot_ab 1` (offline) makes odd-numbered bots fight with the
  original combat code. Player 0 is the idle local player, not a bot, so use 9 players for 4
  against 4: `AB=1 SEED=1 LOGOUT=/tmp/ab JOBS=4 tools/bottest/logsweep.sh 9000 9`. Then run
  `abreport.py /tmp/ab --stuck --deaths` for the per-group kills, damage per round by
  weapon, self-damage, deaths and stuck causes. The kill share moves by about 2 points
  between seeds.

## Field notes

`docs/bot-field-notes.md` holds about a hundred facts that each cost a debugging session:
how the engine really clips, steps, jumps and swims, how each kind of door and switch
works, what the graph build hides or moves, and what the follower does about it. They were
a flat list in this file until 2026-12-26.

- Before you investigate a spot or change a rule, read the section for that mechanic and
  grep the file for the map, the sector and the function:
  `grep -n "E2L7\|walkway\|Path_AtNodeHeight" docs/bot-field-notes.md`.
- When a fix teaches something new, add it there under its topic, not here. This file
  takes only what every session needs: rules, commands, tools, report definitions.
- A note names functions and fields as they were when it was written. Grep the source
  before relying on one.

Its sections: doors and locks; floors, bridges, trains and turnstiles that move; switches
and puzzles; breakables, props, glass and fans; steps, walls and clip bands; shallow water
and swimming; sprite walkways and platforms; jumps; drops, ledges and the ledge guard;
warps, teleporters and the jetpack; the graph build; following a path; player states and
pickups; map facts and open spots.

## Style

`clang-format` with the repo's `_clang-format` runs automatically (PostToolUse hook) on
`bot_*` and `dukebot*` files only, without re-sorting includes. It formats only the lines
that differ from HEAD (`clang-format-diff`), so the Edit tool is fine on bot files. Don't
reformat upstream files. Test the hooks with `.claude/hooks/test-hooks.sh`.
