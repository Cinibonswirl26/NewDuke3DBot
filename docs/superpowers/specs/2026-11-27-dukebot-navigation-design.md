# DukeBot Navigation Design (Phase 1)

Status: approved 2026-11-27. This is the living design doc; measured constants are filled in as milestones land.

The document has grown into a dated log: the design and the measured constants first, then one section for every batch of fixes with what was measured and what was tried and dropped. **For where the work stands now, what is open and how to pick it up, read the last section, "Where things stand".** Engine and map facts, sorted by topic, are in `docs/bot-field-notes.md`.

## Context

Goal: a Duke Nukem 3D Atomic Edition deathmatch opponent running in **NetDuke32**. This phase is **navigation only**; combat comes later.
What you chose:
- **Nav goals (all four):** use the whole map (elevators, doors, water, teleporters, jumps, jetpack), smart item routes, human-like movement, and any map with no hand-placed waypoints.
- **Code home:** fork NetDuke32 with its git history into `cinibonswirl26/NewDuke3DBot` and build on top.
- **Design:** a nav graph sampled from the engine's collision code, with typed links, A* routing and path following.
- **Testing:** you upload your own Atomic `DUKE3D.GRP` to this session for automated runs, and you playtest on your PC.

### What exists today (verified in the source)
- Source: `https://voidpoint.io/StrikerTheHedgefox/eduke32-csrefactor.git`, branch `netduke32_main` (HEAD `a1113aa`, 2026-11-09). The game code is in `source/netduke32/src/`. Build with `make netduke32`. License is GPL-2.0, which our code inherits.
- The existing bot, `source/netduke32/src/dukebot.cpp` (1215 lines, by StrikerTheHedgefox), descends from Ken Silverman's 1996 bot:
  - **Pathing** (`DukeBot_GetNextWallForPath`, line 313): an unweighted BFS over sectors that steers to the midpoint of the next red (passable) wall. Height checks happen only at the wall midpoint, against a fixed `72<<8`. There are no costs, jump planning, drop/fall-damage handling or switch and key logic.
  - **Unsticking** (lines 981–1061): random jump, crouch, Use and kick after collisions, and drops the goal after 32 bumps.
  - **Item choice** (`DukeBot_GetSpriteScore`, line 141): a fixed score table using straight-line distance, plus the CON hook `EVENT_BOTGETSPRITESCORE`, which must be kept.
  - **Combat** (lines 796–864, plus the `fdmatrix` fight distances and projectile dodging) stays as it is for now.
- **Hook points:**
  - Bots are created in `game.cpp:8542-8558`.
  - Per-map reset is at `premap.cpp:1869` (`DukeBot_ResetAll`).
  - Per-tick input is at `game.cpp:9663`: `DukeBot_GetInput(i, &g_tickData[GAMETICK_CURRENT].playerInput[i])`.
  - Bots are started with `-q<N> -a`.
- **Hard constraint: determinism.** NetDuke32 is lockstep, and bot input is computed **inside the game tick on every peer** (`net_shared.cpp:2482` shows a server-side attempt that was abandoned because it desynced). So every bot computation must:
  - use only synchronized game state;
  - use integer math only (no floats in decision paths);
  - draw random numbers from per-bot seeded `seed_krand(&bot->rand)`, never `krand()` or `rand()`;
  - iterate in a fixed order;
  - never budget work by wall-clock time. Search time-slicing counts **node expansions**, not milliseconds.

---

## Research summary: bot navigation best practices that apply here

| Practice | Source / prior art | How we use it |
|---|---|---|
| Precomputed area graph with **typed reachabilities** (walk, jump, drop, swim, teleport, elevator…) | Quake III AAS (van Waveren, *The Quake III Arena Bot*, 2001); UT99 `ReachSpec` flags | The core of our nav graph: each link has a type, a cost and requirements. |
| **Off-mesh links** for jumps and drops, validated by simulation | Recast/Detour off-mesh connections | Jump, gap-jump and jetpack links are proven by a side-effect-free physics replica. |
| **Hierarchical search** (areas, then cells) | HPA* (Botea et al. 2004) | Coarse A* over sectors and portals, refined at cell level. Keeps the per-tick cost low on all peers. |
| **Path smoothing** (string-pulling, funnel) | "Simple Stupid Funnel"; Detour straight path | Removes the robotic wall-midpoint zig-zag. Needed for human-like movement. |
| **Steering and arrival** with lookahead, plus local avoidance | Reynolds steering behaviors | Smooth turning, slowing down near ledges, run-up before gap jumps. |
| **Stuck detection, edge penalties and replanning** | Standard in all production bots | Replaces random flailing. A link that fails gets a temporary cost penalty. |
| **Utility-based goal selection** using *path cost* | Modern FPS bots (e.g. Q3 fuzzy logic item weights) | Item value ÷ (travel time + respawn wait), using real routes instead of straight-line distance. |
| Learned links from human play (optional, later) | Eraser / Reaper bot node-dropping | Record human jetpack and trick-jump traces to add links. |

Rejected: **Recast as a library.** It uses floating point (a lockstep risk), and it fits Build's sector-over-sector rooms (SE7/TROR), moving sectors and sprite bridges badly. **Keeping the sector BFS** can't deliver human-like movement or fine platforming.

---

## Duke3D mechanics reference (refreshed against the engine source)

All values are engine units. `<<8` means the value is ×256 in Z. These must be **confirmed by measurement in M1**.
- **Tick rate:** game logic runs at 30 ticks/s (`REALGAMETICSPERSEC`, `duke3d.h:257`).
- **Player size and steps:**
  - eye height `PHEIGHT 38<<8`;
  - floor offset `PLAYER_ZOFF_NORMAL 40<<8`;
  - free step-up `PLAYER_STEP_HEIGHT 20<<8` (`player.h:10-17`);
  - crouch lowers by `11<<8`;
  - clip radius about 164 (`clipmove(..., 164, ...)` in dukebot).
- **Jump** (`player.cpp:3547-3590`):
  - needs headroom of more than `56<<8`;
  - `jumping_counter` adds 180 per tick up to 1280;
  - gravity is `g_spriteGravity` (176) + 80 per tick, capped at 6144.
  - My simulation of that code: **peak ≈ 63<<8, airtime ≈ 20 ticks**. Treat this as an estimate to confirm in M1.
  - In ST1 water, a jump is cut off past 768.
- **Fall damage:** `falling_counter` counts ticks with `vel.z > 2400`. Above 9 it does damage (`falling_counter - rand&3`), and above 62 it kills (`player.cpp:3456-3470`). Drop links get a cost from the damage, and lethal drops are banned. Landing in ST1 water is safe.
- **Jetpack** (`P_DoJetpack`, `player.cpp:2904`):
  - takeoff rises `jetpack_on<<7` per tick for 11 ticks;
  - the Jump key climbs 2048 per tick (512 when shrunk), and Crouch descends;
  - fuel is 1600, using 1 per tick, which is about 53 s (`player.cpp:1766`);
  - the existing bot reserves 106.
  - The jetpack opens up 3D routes: ledges, rooftops and the tops of pits.
- **Water:** sectors are ST1 (above water) and ST2 (underwater), linked by SE7 "warping" sectors (dive and surface). `airleft` runs down underwater, and the scuba gear (`GET_SCUBA`) extends it. Crouching swims down and jumping swims up.
- **Doors and elevators** (sector lotags, `ST_*`): 15 warp elevator, 16/17 platforms, 18/19 elevators, 20 ceiling door, 21 floor door, 22 split door, 23 swinging, 25 sliding, 26 split star, 28 drop floor, 29 teeth, 30 rotate-rise bridge. The flag `lotag & 16384` means locked. Doors are opened with Use (SK_OPEN). They animate (`GetAnimationGoal`), and SE10 closes them automatically.
- **Puzzles and switches** (`sector.cpp`):
  - `P_ActivateSwitch` (1232), `G_OperateActivators(lotag)` (1115), `G_OperateMasterSwitches` (1192), `G_OperateForceFields` (1203), `G_OperateSectors` (648) and `P_CheckSectors` (3333).
  - Switches (walls or sprites) with lotag L drive the ACTIVATOR, MASTERSWITCH and TOUCHPLATE sprites with lotag L, which in turn operate sectors.
  - ACCESSSWITCH plus the keycard palette gates locked doors.
  - SE13 explosive walls and cracks need an explosion, so they are deferred to the combat phase.
- **Transport:** SE7 teleporters (paired by lotag/hitag), SE23 one-way, SE17 warp elevators, SE6/14 subways, SE30 trains, SE24 conveyors and SE0 rotating sectors.
- **Hazards:** damaging floors (slime, lava, plasma; `P_CheckTouchDamage`, `player.cpp:2832`); protective boots (`GET_BOOTS`) negate them. Also crushers and moving sectors.
- **Geometry gotchas:** sloped floors, sector-over-sector faked with SE7, TROR (SE40/41/`yax_*`), floor-sprite bridges (`spritebridge`), blocking wall sprites, and masked blocking walls (`CSTAT_WALL_BLOCK`). Sampling with `getzrange` and `clipmove` handles most of these for free.
- **DM items:** weapons, ammo, health (cola, sixpak, atomic), armor, medkit, steroids, jetpack, scuba, boots, holoduke and heat sensor. Items respawn (respawn timing constants to be confirmed in `gamedef.cpp:5295` and the actor code). `RESPAWNMARKERGREEN` sprites signal an imminent respawn.

---

## Architecture

New module directory `source/netduke32/src/bot/`, with all code in integer math:

| File | Responsibility |
|---|---|
| `botsim.cpp/.h` | A side-effect-free replica of the player movement physics (horizontal accel/friction, gravity, jump, jetpack, water, `clipmove`/`getzrange`). Used to validate links and plan jumps. It makes no sounds, fires no events and changes no sprites. |
| `botnav_build.cpp/.h` | Builds the graph at map load: grid-samples each sector's floor (about 128 spacing, plus extra samples along every red-wall portal and on sprite bridges and TROR layers). Classifies each node as stand, crouch-only, water, hazard or ledge. |
| `botnav_links.cpp` | Link generation and typing. **Static links:** WALK, STEP, CROUCH, DROP(cost=damage), JUMP_UP, GAP_JUMP, SWIM, DIVE/SURFACE. **Conditional links:** TELEPORT, ELEVATOR, DOOR, LOCKED(key), SWITCH_GATED(lotag), JETPACK(fuel). Each jump-type link is proven with `botsim`. |
| `botnav_world.cpp` | Per-tick dynamic state, read from synced sector and sprite state: whether doors are open, elevator positions, locked flags, which switch drives which sector, and which items are available. Updates link costs and availability without a rebuild. |
| `botnav_path.cpp` | Hierarchical A*: an area (sector and portal) level, then a cell level. Time-sliced by node-expansion budget, with cached paths and failed-link penalties. Returns a typed path that includes subgoals such as "press switch S" or "get the blue key". |
| `botnav_follow.cpp` | Turns a path into `input_t`. Covers string-pulling, a lookahead point, turn-rate limits, slowing at ledges, run-up and jump timing, elevator wait/ride, and Use at doors and switches. Also stuck detection, then replanning, then recovery moves. |
| `botgoals.cpp` | Utility goal selection: item need × value ÷ (path cost + estimated respawn wait). Bots know where items spawn but learn respawn timing only from what they observe (fair knowledge). Also roam, hunt the last-seen position, and personality weights. Keeps `EVENT_BOTGETSPRITESCORE`. |
| `botdebug.cpp` | OSD cvars and commands (`bot_nav_show`, `bot_path_show`, `bot_goto`, `bot_stats`, `bot_navtest`). Draws the graph and paths on the 2D automap. Writes a trace/metrics dump to JSON. |

**Changes to existing code:**
- `dukebot.cpp`: delete `DukeBot_GetNextWallForPath` and the bump-and-flail block. `DukeBot_GetInput` becomes an orchestrator: pick a goal, request a path, follow it, then let the existing combat code adjust aim and fire.
- `DukeBotAI_t` in `dukebot.h`: add path and goal state.
- `premap.cpp`: build the nav graph next to `DukeBot_ResetAll` at map load.
- Build files (`GNUmakefile`/`Common.mak` and the MSVC project): add the new sources.
- `.gitignore`: add `*.grp`, `*.GRP`, `*.zip` and test output.

**Interface left for the combat phase:** follow takes a "movement request" (go to point, hold position, strafe around point, keep distance), so combat can steer the bot later without touching navigation.

**Performance budget** (all peers run every bot):
- under 0.3 ms per tick for 8 bots;
- graph build under 1 s per official map;
- memory under 8 MB.
`bot_stats` measures all three.

---

## Milestones (each ends with a commit and push to `ccr-86567447-6r9gz7`)

- **M0. Setup:**
  - Import NetDuke32 history (`git remote add upstream …`, fetch `netduke32_main`, and base our branch on it). Push. *Risk:* EDuke32's history is large (hundreds of MB). If GitHub rejects it, fall back to a history-trimmed import and tell you.
  - Install `libsdl2-dev` and its dependencies, then `make netduke32`.
  - Get a headless run working with `xvfb-run` and your GRP.
  - Commit the design doc to `docs/superpowers/specs/2026-11-27-dukebot-navigation-design.md` (this plan, expanded).
- **M1. Instruments and physics truth:**
  - Build the debug overlay and the trace recorder.
  - Write `botsim` and check it against real engine traces: jump height and distance, standing and running gap-jump distance, run speed, fall-damage thresholds, jetpack climb rate and fuel, swim speed. Record the measured constants in the design doc.
- **M2. Nav graph (static):**
  - Node sampling plus WALK/STEP/CROUCH/DROP/JUMP_UP/GAP_JUMP links.
  - An overlay to inspect the result.
  - A per-map report: node and link counts, and the percentage of item spawns and player spawns reachable from each other.
- **M3. Routing and following:**
  - A*, smoothing, steering and stuck recovery. Replaces the old BFS.
  - Bots roam to random goals and items on every E1–E4 map.
- **M4. Dynamic world:** doors, elevators and platforms (wait and ride), teleporters, water (dive, surface, air), hazards and boots.
- **M5. Puzzles:** links gated by switches, activators and masterswitches, plus keycard dependencies. A path that is blocked turns into sub-goals: go press switch S, or get the key, then continue.
- **M6. Jetpack and advanced platforming:**
  - 3D fly links with fuel cost; the bot picks up and uses the jetpack for shortcuts and high ledges.
  - Run-up gap jumps and crouch-jumps into vents.
- **M7. Smart item routes and human feel:**
  - Utility goals using path cost and respawn memory, so bots control power weapons and atomic health.
  - Turn-rate limits, natural look direction and per-bot personality seeds.
- **M8. Hardening:**
  - Determinism tests and 2-player loopback netgame sync with bots.
  - A sweep over user maps (you supply map packs).
  - Profiling, and cleanup of `BOT_DEBUG` logs.

**Out of scope for this phase:** combat improvements (aim, weapon choice, tactics), and SE13 breakable walls, which need explosives.

---

## Verification

1. **Build:** `make netduke32` succeeds on Linux here, and the code stays MinGW/MSVC-compatible for your Windows playtests.
2. **Headless nav test:** run `xvfb-run ./netduke32 -nosetup -map E1L1.MAP -q8 -a +bot_navtest 9000 out.json` (5 minutes of game time) on every Atomic map. The test fails if any metric drops below its threshold:
   - item spawns reachable (≥ 95% of the non-secret ones);
   - goals reached divided by goals attempted;
   - stuck events per bot-minute (target < 0.5);
   - average path time compared with the straight-line estimate;
   - per-tick ms.
3. **Synthetic scenario maps:** small `.map` files generated by a Python script, each testing one mechanic: step, max jump ledge, gap jump, vent crouch, lethal vs safe drop, water dive, jetpack tower, switch door, keycard door, elevator, teleporter. Each has a pass/fail "bot reaches marker within N ticks" test.
4. **Determinism:** the same map and seed run twice give an identical hash of bot trajectories. A 2-instance netgame over loopback with bots runs 10 minutes without NetDuke32 sync errors (`sync.cpp`).
5. **Playtest checklist for you** on Windows: watch with `bot_path_show 1`, follow bots, and note anything that looks dumb or robotic.

Sources used in the research: the NetDuke32 wiki (https://wiki.eduke32.com/wiki/NetDuke32), the NetDuke32 forum thread (https://forums.duke4.net/topic/11826-netduke32-enhanced-duke3d-netplay/), the Dukebot wiki (https://dukenukem.fandom.com/wiki/Dukebot), and the NetDuke32 source (voidpoint.io).


---

## Measured constants (M1, `bot_physics` on Atomic E1L1, BotSim validated against the engine)

BotSim one-step validation (E1L1, 3 bots, 1800 ticks): 6339 samples, 98.5% exact, 100% within 16 units / 1<<8 z.

| Quantity | Value | Notes |
|---|---|---|
| Max input velocity (world space) | 2880 | `MAXVEL` 90 rotated by `mulscale9`; old bot capped at 2560 |
| Run top speed | 194 units/tick (5820 u/s) | Atomic CON friction 0xCFD0; ~90% after 9 ticks |
| Crouch speed | ~99 units/tick | |
| Standing jump | peak eye rise 63<<8, airtime 20 ticks | needs > 56<<8 headroom |
| Max jumpable ledge | ~83<<8 | jump peak + 20<<8 clipmove step tolerance |
| Running jump | ~3500 units horizontal | flat ground |
| Fall damage | 64<<8: 0, 128<<8: 0, 256<<8: 13, 512<<8: 23, 1024<<8: 45 | `BotNav_FallModel` |
| Jetpack climb | ~9<<8 per tick (272<<8 in 30 ticks) | 1 fuel per tick |
| Headroom | stand 44<<8, crouch 22<<8 | clipmove ceildist 4<<8 vs eye |
| Step-up | < 20<<8 standing, ~0 crouched, < 13<<8 wading | clipmove flordist vs eye |

---

## Status (end of phase 1 session, 2026-11-27)

### What is built

| Area | Where | State |
|---|---|---|
| Physics replica (`BotSim`) | `bot_sim.cpp` | Done; validated every tick against the engine (`bot_simtest`). |
| Test harness | `bot_debug.cpp`, `tools/bottest/` | `bot_navtest`, `bot_trace`, `bot_physics`, `bot_turbo`, sweep, summary, renderer, boundary analyser, determinism check. |
| Nav graph | `bot_nav.cpp` | Adaptive grid (128/256/512) plus doorway and thin-strip samples. Walk, crouch, drop (fall-damage model), jump and crouch-jump (BotSim-proven), swim. SE7 teleporters, water dive/surface and fall-through transports. Lifts at both heights with ride links. Doors modelled open. Switch, lock and keycard index. Jetpack flights. Strongly connected components and reachability stats. |
| Planning and following | `bot_path.cpp` | A* with deterministic tie-breaks, Dijkstra cost fields, lazy string-pulling, link actions, door Use with `neartag` fallback, lift call/wait/ride, switch detours with keycard fetch, jetpack take-off/climb/cruise/land, stuck detection with link penalties, failed-goal caching, ledge guard (sprite-bridge aware, momentum braking, airborne recovery). |
| Bot brain | `dukebot.cpp` | Movement goes through the nav graph. Items are valued per tick of real travel time, including respawn timing read from the respawn markers. Roams when idle or when the enemy is unreachable. Turning is proportional and capped. Combat is unchanged (next phase). |
| Engine fix | `baselayer.cpp` | `engineFPSLimit` no longer hangs on 0 Hz displays (headless X, some VMs and remote desktops). |

### Console commands (playtesting)

| Command | What it does |
|---|---|
| `bot_nav_show 1` / `2` | Draws nav nodes (white = main area, magenta = cut off, red = orphan); `2` also draws links. Shown on the 2D map (Tab). |
| `bot_path_show 1` | Draws each bot's current path on the 2D map. |
| `bot_stats` | Prints graph statistics and per-bot distance, stuck time and think time. |
| `bot_debug 1` / `2` | Logs stuck events, deaths, lock detours and jetpack flights to the console and log. `2` adds waypoint context. |
| `bot_nav_dump <file>` | Writes the graph, walls, spawns and items to a text file. Render it with `tools/bottest/render_nav.py`. |
| `bot_nav_why <sectA> <sectB> [liftLevel]` | Explains step by step why the closest nodes of two sectors are or aren't linked. |
| `bot_physics` | Measures run, jump, fall and jetpack physics with BotSim. |
| `bot_navtest <ticks> [file]` | Runs a match, writes a JSON report, then quits (used by the sweep). |
| `bot_turbo <n>` | Offline only: runs the game faster than real time. |
| `bot_give_jetpack` | Offline test cheat: gives every bot a full jetpack. |

Start a bot match with, for example, `netduke32 -q8 -a -v1 -l1` (7 bots on E1L1).

### Automated checks

- `DUKE3D_GRP=... tools/bottest/sweep.sh 9000 8` runs every Atomic map for 5 minutes with 8 players and prints a summary.
- `DUKE3D_GRP=... tools/bottest/determinism.sh 2 4 3000 6` runs the same match twice and requires identical per-tick bot traces and reports. It passes.
- A real 2-instance netgame couldn't be run in the cloud sandbox: it has no IPv6, which NetDuke32's ENet needs. **Please check a LAN or online game with bots on your PC.** In the console, desyncs show as `Desynchronized!`.

### Known gaps / next steps

1. **Map-load cost.** Not a priority (user's call: slower loads are fine if bots navigate better). The build now takes up to about 10 s (E4L9), because of the extra BotSim and door retests.
2. **Stuck events.** About 4.8 per bot-minute after the stuck-event work below. The biggest remaining category is "pushing-wall" (28%). Its causes are monsters in the way (test runs have monsters on), sprite-top nodes, narrow gaps, and red-wall steps the sweep and the real player disagree on. Local avoidance of other players is not implemented yet.
3. **Connectivity.** Still not modelled: ST15/SE17 warp elevators, breakable walls (SE13, which need explosives), and riding a train *to* another station (a train can be boarded or left only while docked; a bot left on a platform waits for it).
4. **Human feel.** Per-bot personality (route preferences, aggression), look-ahead viewing and fair-knowledge enemy tracking (bots still know where their target is) belong with the combat phase.
5. **Combat phase.** Aiming, weapon choice and tactics. The follower's goal interface (move to a point) is ready for combat to drive positioning.

### Final sweep (all 41 Atomic maps, 8 players, 5 minutes each, commit ebdb8d184)

- All maps load and run, with 0 errors.
- The physics replica matched the engine on 92–100% of bot-ticks per map.
- **Item reach** (non-secret pickups reachable from a spawn) averages 62.7%. It ranges from 27% (E1L6) to 100%.
- **Average bot speed** is 2,310 units/s.
- **Items picked:** 5,977 across all maps.
- **Fall deaths:** 27 in total. The old bot lost up to 75 per map on E2L4.
- **Stuck events** average 12.1 per bot-minute.
- **Think time** peaks at 179 µs per bot.
- **Graph build** takes 0.3–4.9 s, and 7.7 s on E4L9.
- The determinism check gives identical traces and reports.

The per-map table can be regenerated with `tools/bottest/sweep.sh 9000 8`.

## Stuck events and moving sectors (session 2, 2026-11-28)

**Tooling.**
- `tools/bottest/logsweep.sh` runs maps in parallel with `bot_debug` on and keeps each map's log; a full sweep takes about 2 minutes.
- `tools/bottest/stuckreport.py` classifies the `STUCK` lines.
- `tools/bottest/mapinfo.py` reads sectors, SEs and doors straight from the GRP.
- `bot_debug 1` adds context lines to every stuck event:
  - `STUCKX`: movement, gap, nearby players, combat context and inputs;
  - `STUCKL`: the door sector's state and Use presses;
  - `STUCKH`: hitscan probes;
  - `STUCKN` / `STUCKC`: the target sector's heights and a player-sized clipmove replay.
- Failed plans log `PLANFAIL`.

**Causes found and fixed** (stuck events per bot-minute 12.1 -> 4.8):
1. **False alarms after combat.** The follower isn't called while fighting, so its stuck timer kept running. It now restarts after a gap.
2. **Doors reversed by Use.** Use reverses a moving door, and bots pressed it every 8 ticks while the door opened. Use is now never pressed while lotag bit 0x8000 is set and the door is animating.
3. **Remote doors.** P_CheckSectors ignores Use on door sectors holding an ACTIVATOR or MASTERSWITCH. These are now locked links, opened by any switch or touchplate with the activator's lotag, choosing the cheapest to reach. Other details:
   - stand nodes are never inside doors;
   - switches in niches use a node in sight up to 768 units away;
   - activators that only close doors (hitag 2) are skipped.
4. **Circular keycard detours.** The bot fetched a card through the door it opens. Detours can't use locked links, and giving up bans that sector for 60 s.
5. **Shared link-failure memory.** Synced counts per link: each stuck event adds 4 s of cost, and each traversal removes it.
6. **The sweep climbed ledges.** getzrange snaps to the highest floor within 163 units. Walk links rising more than a step are now replayed with BotSim; failures become jump candidates.
7. **Crouch-jumps into vents.** The follower crouched straight away; it now tucks in 4 ticks after take-off, as BotSim proved. Bots also jump when stalled below a jump link's ledge.
8. **SE31/SE32 floor and ceiling movers** that close a sector in one state are "SE doors": sampled open, flagged as doors and always remote. Firing them again mid-move would stop them, so the bot waits.
9. **Door edges.** Links whose player-radius sweep brushes a door sector are re-tested with the door shut; if that fails, the link needs the door.
10. **Moving sectors (frames).**
    - Covers SE0 rotating sectors, SE6/SE14 subway cars and SE30 trains.
    - Every tick, their nodes are moved to where the sector is now, using the same transform ms() applies to the walls (`BotNav_UpdateFrames`).
    - Stored links across a frame boundary only hold while the two ends keep their build-time distance.
    - Instead, A* makes up links between the frame's boundary nodes and fixed nodes nearby, matched at the predicted time of arrival. Rotating sectors are predicted from the last tick's turn; trains link only while stopped.
    - A bot on a turning floor takes the floor's motion out of its steering, so it doesn't run on the spot against E2L10's ring (which moves at about 184 u/tick).

**Sweep after these changes** (all 41 maps, 8 players, 5 min; values from the start of the session in brackets):

| Metric | Now | Start of session |
|---|---|---|
| Stuck events per bot-minute | 4.79 | 12.06 |
| Stuck seconds per bot-minute | 10.9 | 15.6 |
| Item reach | 66.9% | 62.7% |
| Items picked | 7,607 | 5,977 |
| Average speed | 2,612 u/s | 2,310 |
| Fall deaths | 22 | 27 |
| Max think time | 175 us | 179 |
| Errors | 0 | 0 |

- Item reach is highest on E2L10 (100%, from 60) and E4L9 (93%, from 66).
- The determinism check gives identical results on E1L1, E2L10 (rotating ring) and E3L6 (subway).

## Exploration, secrets and puzzles (session 3, 2026-11-28)

Tests now run with monsters off (as in normal deathmatch; `MONSTERS=1` in `tools/bottest/run.sh` turns them back on), so numbers before and after this point are not comparable.

**Grading.** Map exploration and pathfinding are measured by `bot_navtest` and printed by `summarize.py`:
- rooms visited (area-weighted sectors) and walked coverage of the explorable area (reachable on foot from a spawn *and* able to get back);
- trips (planned vs actual time, slow and abandoned trips);
- secrets: found, reachable on foot, reachable with a jetpack, secret pickups taken, and for each unreachable secret the first missing link and why it fails (`BotNav_WhyReason`).

**Behaviour.**
- **Fair hunting.** Bots remember where and when they last saw each player and only hunt players seen in the last 5 s.
- **Patrols.** Otherwise they head for places they have not visited for the longest (per-bot sector visit times). Collect (30 s) and explore (15 s) phases alternate. While exploring, every secret is a candidate target (4x weight), and pickups in secret areas are worth up to 40 more.
- **Breakable walls (SE13).**
  - Sectors with a C-9 wall are sampled blown open, and links through them carry `NLF_BREAK`.
  - A charge can be set off with any gun; a crack needs a rocket or devastator.
  - The blast detour walks to a node that sees the trigger at a safe distance, aims (yaw and pitch, as combat does), switches weapon with a pulsed key, and fires until the wall goes.
  - `bot_goto <sector>` (offline) sends all bots somewhere, to check a puzzle.
- **Jetpack secrets.** The build records, for each secret's target node, whether it can be reached from a spawn without flying (`secretNeedsJet`). The walk check skips locked links with no known switch. The target is a node inside the secret if it has one (walkable first), and only otherwise one in a neighbour, so a ledge secret stays a flying target. Exploring bots skip jetpack-only secrets unless they carry at least 320 units of fuel, and weight them 8x when they do. Few bots hold fuel for long, so the measured effect is small: 8–9 of the 21 jetpack-only secrets are found per sweep. The main gain is that bots without fuel stop chasing targets they cannot reach.

**Graph and follower fixes found through the secrets report and the sweeps.**
1. **Gap bridging.** Neighbouring sectors (directly or through one node-less sector) left with no link either way get their three closest node pairs within 640 units tested in both directions.
2. **Crouch links are tested both ways.** The reverse used to be copied. A node pushed inside a step's clip distance in a vent can be left but not entered, and the copy made links bots could never follow.
3. **Link success was credited to the link ahead.** `Path_LinkSucceeded` ran for the link the bot was about to take, cancelling that link's failure count on every attempt, so a bad link never reached the block threshold. It now credits the link that got the bot to the waypoint. Stuck events dropped about 20% and repaths about 25%.
4. **Switch doors that close again.** After a switch opens a door, a bot that finds it shut again (auto-close, or another player toggled it) goes back to the switch after 2 s instead of waiting out the 10 s give-up delay. Once it has opened the door 3 times without getting through, it gives up on that door for 60 s and plans around it. This was E4L8's dip-switch door. The last link of a path is credited too, once.
5. **Thin sectors crossed inside one 64-unit sweep step** are found by intersecting the step with the walls of the sectors left and entered. That now covers exit sectors (a bot must never end the round) and breakable walls, as well as doors.
6. **Falls after an SE7 warp.** A room-over-room warp can drop the player from high up in the paired sector (E4L11: a pit leads to the top of a 1,300-unit shaft). Teleport links now model the whole fall and are dropped when it kills. A mid-air warp keeps the fall speed, so the fall before the warp counts too. A spot where just standing fires such a warp is marked `NNF_DEADLY`, and no link leads onto it.
7. **Review fixes.** Transport, jetpack and lift-ride links were all flagged as breakable walls (breakSect defaulted to sector 0), so bots stopped using lifts. A cleared move asked for the knee as its weapon. BotNav_BreakShut misjudged crawlspace-height breakable sectors.

**Sweep** (41 maps, 8 bots, 5 min, monsters off):

| Metric | Now | Session start (monsters off) |
|---|---|---|
| Stuck events per bot-minute | 3.29 | 5.02 |
| Stuck seconds per bot-minute | 10.6 | 13.3 |
| Repaths per bot-minute | 4.88 | — |
| Rooms visited (area-weighted) | 80.1% | — (79.6% before patrols) |
| Item reach | 72.5% | 66.9% |
| Items picked | 8,889 | 8,828 |
| Secrets found / reachable on foot / with jetpack (of 205) | 65 / 111 / 132 | 48 / 88 / — |
| Secret pickups taken | 671 | — |
| Fall deaths | 25 | — |
| Max think time | 280 µs | 227 |
| Errors | 0 | 0 |

Secrets found moves between about 64 and 75 from run to run with the same graph. A small change to the graph changes the whole match, so compare reachability (which is exact) rather than a single run's found count.

**Known gaps.**
- **E2L4** loses about 85 bots per 5 minutes to deaths that are not frags (19 of them falls). This predates this session and is not investigated yet. *Correction (2026-12-08): that count took suicides twice; world deaths are 53 and 37 in two seeds. Most happen in a region with three spawns and no way out (see "Bug fixes", session 5).*
- **Stranded bots and split maps** (session 4, 2026-11-30; see below).
- **Sprite-top nodes.** A bot on the floor can count as having reached a node on a crate top (E4L8 sector 306) and then try a link it can only take from up there.
- **Stuck events by cause.** The largest remaining categories are "moving-no-progress" (20%), doors (11%), strafe drift (10%), pushing a wall (7%), and jump and swim links (7% each).

## Stranded bots and split maps (session 4, 2026-11-30)

**Tooling.**
- Seeded sweeps: `bot_seed`; `logsweep.sh` with `SEEDS="1 2"`; `summarize.py` and `compare.py` take several folders.
- `navquery.py`:
  - `sect` / `comp` / `node` views;
  - a `split` view (the big components, their spawns, and the sector borders between them);
  - `png` renders.
- `bot_nav_why n<A> n<B>` sweeps one node pair, and also tries a jump.
- `bot_at` and `bot_mark`.
- `/mapcase` skill.
- Windows CI build (`.github/workflows/windows-build.yml`, VS2022 Release x64). Its first run caught an MSVC-only error: `near` is a macro in the Windows headers.

**Measure.** A node is a *trap* if no path without jetpack flights leads from it back to the main component (the largest strongly connected one). Nodes on moving sectors count as connected, because their links are made up at run time. The report gives stranded seconds per bot-minute (bots standing on trap nodes) and the sectors where they stood.

**Finding.** Many maps' graphs fall apart into several big regions. Only 253 of 329 spawn points are in the main component. On E3L3, 79% of the nodes are outside it; on E1L6, 70%; on E4L8, 65%. Bots spent about 11 s per bot-minute stranded. The causes differ from map to map:
- E1L2 has a spawn on a lift (sector 201) that had no links at either height. Bridging now also runs at each lift height.
- E2L2's island around sectors 181/245 has one spawn. Its exits are low trenches (sectors 176/182, a slit about 14 units high) and a rising floor (SE31) with floating rotating platforms (SE0+SE29). It looks like a puzzle.
- E2L2's main regions are joined by a train (SE30). The stored graph can't see this, but A* makes up the links at run time. *Unconfirmed (2026-12-08): with the train placed at each of its two locators, its nodes meet only the floor of its own shaft (sector 184), never a station; see "Bug fixes", session 5.*

**Changes.**
1. **Bridging improvements.** Bridging now also runs with lifts at their activated height. As well as the three closest node pairs, it tries nodes on either side of points spread along each opening, every 512 units. A long strip's closest pairs all sit in a corner, where the end wall blocks the way.
2. **Trap avoidance.** A* never takes a link from a non-trap node into a trap node, so bots no longer walk into pits or dead-end regions they can't leave. A bot that is already in a trap (it spawned there, or a moving map piece left it there) patrols its own region instead of failing a plan every tick.
3. **Review refinement.** Trap nodes are now those that cannot walk back to a spawn point in the main component:
   - no jetpack flights count (an open pit joins the main component only through its jetpack link);
   - no locks without a known switch count.

   Patrols outside traps skip trap targets. A trapped bot patrols its region's trap nodes only, and only while it is on the ground. Against step 2 (2 seeds):
   - rooms visited 79.3% → 80.2%, coverage 54.6% → 55.4%;
   - failed goals 9,537 → 8,658, secret pickups 719 → 766;
   - stuck events 3.37 → 3.53 per bot-minute, items picked 9,158 → 8,986 (more of the map gets explored).
4. **Trap regions.** Trap regions are the strongly connected parts of the trap nodes over walkable links. A trapped bot patrols only its own region; a component can also hold a pit whose only exit is a flight. A bot counts as trapped only when:
   - it is on the ground or underwater, and not flying;
   - it lacks the fuel for its region's cheapest route out (`trapExitFuel` plus the reserve; a roofed pit has none). With enough fuel, it plans its way out through the jetpack links. A route can pass through other trap regions (a hop to an inner ledge, a drop into a lower pit), and it costs its dearest flight, because A* checks fuel one flight at a time.

   Trapped bots accept patrol spots from 256 units away (regions can be small). A follow-up sweep against the first version of step 4: failed goals 9,014 → 8,366, trips 5,002 → 5,970, stuck time 10.4 → 10.1 s per bot-minute.

   Secret targets prefer walkable nodes that are not traps. The sweep is neutral against step 3: rooms 79.9%, stuck events 3.50 per bot-minute, items 8,977.

   Left over:
   - A trapped bot can still aim at enemies it sees outside its region (E4L6, a bot in vent sector 20), which costs failed plans but no stuck time.
   - A* checks fuel one flight at a time, against what the bot has when it plans, while each flight in the game uses fuel up. On a route with two flights, a bot can land on an inner ledge without the fuel for the second; it then patrols there.

**Sweep** (2 seeds, 41 maps, 8 bots, 5 min):

| Metric | Before | After |
|---|---|---|
| Failed plans of stranded bots | 6,068 | 1,056 |
| Failed goals | 12,098 | 9,537 |
| Trips completed | 2,712 | 5,356 |
| Stuck seconds per bot-minute | 10.7 | 10.1 |
| Stranded seconds per bot-minute | 11.2 | 10.8 |
| Average speed | 2,684 u/s | 2,761 u/s |
| Rooms visited | 79.1% | 79.3% |
| Items picked | 9,148 | 9,158 |

Stranded time barely drops: bots now stay out of traps, but many spawn in regions that the graph cuts off.

**Next.** Join the split regions. `navquery.py split` lists the borders per map. The next causes to check are doors and lifts between regions, node-less connectors, trains, and puzzles. Ask the user about puzzle areas. A station area reachable only by train still counts as a trap; it would need the trains' docking positions to count as connected.

### Split census and moving sectors (2026-12-01)

**Census.** `logsweep.sh DUMP=1` keeps each map's nav dump (it now also carries each node's trap region and moving sector). `tools/bottest/splits.py <dir> <GRP>` lists every component outside the main one that has a spawn or at least 200 nodes, with its links to and from the main component. It labels each region from the map data: platform, underwater, puzzle, lift, door, jetpack, high. "Puzzle" is noisy: activators and touchplates sit on most borders.

76 of 329 spawn points are outside the main component. The largest regions holding spawns are:
- fully cut off (no links either way): E4L6 (5,088 nodes, 3 spawns), E4L8 (4,218, 3), E3L3 (3,432, 3), E4L4 (16,673, 2), E1L3 (10,911, 1);
- reachable from the main area with no way back: E4L7 (8,066 nodes, 3 spawns, 470 links in);
- able to reach the main area but not be reached from it: E1L1 (10,214 nodes, 2 spawns, 35 links out), E2L7 (3,340, 2), E1L6, E4L11.

**Moving sectors in the trap rule.** Every moving-sector node used to count as connected, so a region with a rotating platform was never a trap. E2L2's island was one: 753 failed plans in one seed.
- A rotating sector (SE0) only ever links at run time to its "outer" nodes, the fixed nodes it was linked to at build time. The trap pass now gets edges both ways between its boundary nodes and those outer nodes.
- Only trains stay as seeds, because they can stop next to any doorway. *Since 2026-12-08, SE30 trains outside the main component are not seeds; their locator stops are edges instead (see "Bug fixes", session 5).*

Sweep (2 seeds) against the previous commit:
- stranded plan failures 1,270 → 475;
- failed goals 7,768 → 7,160;
- rooms visited 79.6% → 80.4%, items 8,974 → 9,048;
- stranded seconds 10.5 → 11.7 per bot-minute. This is a measurement correction: islands like E2L2's now count.

### Feelers (2026-12-02)

The user asked whether a "lidar" approach would help. A research agent measured engine ray costs (hitscan about 0.3 µs over 1,024 units, cansee about 0.2 µs) and matched the stuck events against the existing STUCKH ray probes. Its conclusion: rays can only help with walking into walls and players (pushing-wall, final-approach-blocked and player-blocking, about 15% of stuck events). The other stuck causes (no progress while moving, strafe drift, doors and links) and the split regions are not things a bot fails to see. Making bots learn the map by sight would go against "bots know the maps".

**Implementation.** `BotPath_FeelerDist`: one hitscan from the bot's own sprite, 28 units above its feet (steps don't count), against walls and blocking sprites (CLIPMASK0).
- **In the follower**, on plain walk links, on the ground, not on moving sectors and not in water:
  - a centre ray toward the waypoint (range up to 512);
  - if it hits within 192 units, two more rays at ±30°;
  - the bot then veers 45° to the clearer side for 8 ticks.
- **In combat strafing:** a 256-unit ray toward the strafe side flips the strafe away from a nearby wall.
- **Logging:** `AVOID` lines under `bot_debug 1`, and an avoid count in the report.

**Result** (4 seeds, 41 maps, 8 bots, 5 min, against `d4ee43b1b`):

| Metric | Before | After |
|---|---|---|
| Failed goals | 8,401 | 5,815 |
| Repaths per bot-minute | 4.94 | 4.51 |
| Stuck events per bot-minute | 3.44 | 3.34 |
| Rooms visited | 79.6% | 79.8% |
| Max think time | 183 µs | 169 µs |

- The targeted stuck categories fell only 7% (528 → 490), short of the 25% aimed for. Strafe drift did not change.
- Feelers fire about 2 times per bot-minute.
- With two seeds, rooms looked down 1.0 point, but four seeds show no change: the seed-to-seed spread of rooms visited is 2.6 points, so compare with at least four seeds.
- A "shoulder ray" variant (two parallel rays 128 units to either side, for corners the body clips) fired 48 times per bot-minute and made things worse: 142 more "no progress" stuck events and 943 fewer trips. It was dropped.

**Review fixes** (same day):
- **Stairs.** The ray now carries on through any doorway onto a floor the bot can step up to. Before, the 4th step of a staircase read as a wall, and bots swerved on every upward staircase.
- **Ledges.** A side counts only if the floor 128 and 256 units along it is walkable: no drop, no step too high, no hurting floor, no wall.
- **Look-ahead.** 320 units, about 1.5 ticks at running speed.
- **Avoid state.** It resets on a new waypoint or plan, and is not used within 128 units of the last waypoint.
- **Strafe flip.** It flips only if the other side has at least 128 more units of room.

Result, 4 seeds against `d4ee43b1b`:

| Metric | Before | After |
|---|---|---|
| Failed goals | 8,401 | 6,357 |
| Repaths per bot-minute | 4.94 | 4.42 |
| Stuck events per bot-minute | 3.44 | 3.31 |
| Speed | 2,760 u/s | 2,790 u/s |
| Max think time | 183 µs | 168 µs |
| Rooms visited | 79.6% | 79.5% |

Feelers fire 3.75 times per bot-minute. Ledge-guard stuck events fell by a third. The wall and player stuck categories barely moved. A follow-up makes the ray stop at blocking walls in doorways (fences, glass, force fields); the stair fix had let it through them. The avoid state now also resets on every new plan and on skip-ahead. Four seeds against the previous version: rooms 79.5% → 80.0%, items 9,138 → 9,235, everything else unchanged within noise.

### Why regions are cut off: the border report (2026-12-03)

`bot_split_report` (offline; `logsweep.sh SPLITS=1`, totals with `tools/bottest/borders.py`) takes every region outside the main graph component that has a spawn or 200+ nodes. It picks the closest node pairs across the region's border and tests each pair out of the region and into it:
1. Does a link exist?
2. Would the build's own link test make one (a dry run that leaves nothing behind)?
3. If not, why: walk, crouch and jump sweeps; step height and room above it; a blocking wall's picture; a blocking sprite; a low ceiling; a lethal drop.

**First finding.** 365 pairs that the link test would link had never been tried. They sat in 128 regions, holding 52 of the 76 cut-off spawns. Bridging skips any sector pair that already has a link somewhere, and the normal pass only tries close neighbours.

**Joining pass.** `Nav_JoinComponents`, at the end of `Nav_BuildLinks`, fixes that. It computes the graph's strongly connected parts on foot. For every border between different parts, it tests the closest node pair both ways with the normal link test, up to 8 pairs per pair of parts. It runs twice.
- It makes about 2,100 links over all maps; 11 untried pairs remain. (Correction: most of these were copies of links that already existed. A one-way link leaves its two ends in different parts, so the pass tested the same pair again. Since 825c6cda0 it skips existing links; on its own it makes about 150 new links.)
- In play the 4-seed sweep is neutral (every headline number within noise). Build time is up about 30%.
- The spawns outside the main component do not change (76 of 329): most new links lead *into* cut-off regions, and the way back stays blocked.

**What really cuts regions off** (border pairs, out of / into regions):

| Barrier | Out | In |
|---|---|---|
| Blocking walls in openings: railings, windows, glass, mirrors, force fields (picture 1151 over 663) | 282 | 270 |
| Solid walls | 117 | 95 |
| Steps 24–96 units (within the 84-unit jump reach, but the jump test fails from the chosen take-off; often with little room above the ledge) | 183 | 132 |
| Steps over 96 units (lifts, jetpack) | 98 | 106 |
| Low ceilings | 78 | 54 |
| Blocking sprites, mostly GRATE1 (595) and CRACK1 (546) | 30 | 28 |

**Next.** The "platforming" share: jumps with a better take-off point (a run-up, from further back) and crouch-jumps onto ledges with little headroom. After that, lifts and puzzles (force fields, touchplates) per case.

### Platforming: jumps across cut-off borders (2026-12-03)

**Measured first.** For every border pair, the split report ran four jump variants: the build's jump, a later take-off (jump after 0 to 20 ticks of running), a running start (full speed at the take-off node), and a jump on first contact. The later take-off and the running start would add only 6 to 11 pairs each way, so the follower needs no run-up action.

The plain jump already works on 139 border pairs leading out of cut-off regions and 101 leading in. The build had never tested them: it tried a jump only when the target was more than a step higher (16 units). It never tried one over a sill, through a window, across a gap, or down past something that blocks a walk.

**Change.**
- `Nav_TryLink` also tries the jump when the walk is blocked by a low opening (in the air, the eye only needs to clear the top of a window or vent), and for level and downward jumps.
- The landing's fall damage, from the replica, goes into the link's damage and cost.
- The jump test fails inside an exit sector: the engine ends the round for any player in one, even in the air. It also fails within 6144 of an SE7 room-over-room warp, the engine's own rule.

**Tried everywhere first (825c6cda0), then restricted.** Allowing these jumps on every pair gave the largest graph gain (spawns in the main component 253 → 258 of 329, reachable items 2,195 → 2,274 of 3,000). But stuck events on jump links rose 225 → 354 per 4 seeds, mostly on level jumps (86 → 374) and downward jumps (20 → 207) where a walking route already existed.
- One example: a level jump onto an SE31 floor that was tested raised and is lowered in play.
- Another: a level jump into a window the bot hits in mid-air.

Since 963705a60, level, downward and low-opening jumps are tried only in the joining pass, where they connect parts of the graph that are otherwise cut off. Everywhere else the old rule stands.

**Follower.**
- On a jump link the ledge guard stands down only within 128 of the take-off node, or in the air on the bot's own jump. Before, it stood down for the whole link; that was harmless while all jumps went up a ledge.
- The "stalled below the ledge" jump is for upward jumps only.
- For a level or downward jump, a bot pushed away from the take-off node walks back to it before jumping.

**Results, 4 seeds, 41 maps, against 8e485f900:**

| | 8e485f900 | 963705a60 |
|---|---|---|
| Spawns in the main component | 253 | 254 |
| Reachable items (graph) | 2,195 | 2,242 |
| Item reach % | 72.7 | 74.3 |
| Secrets reachable (on foot / with jetpack) | 112 / 134 | 120 / 142 |
| Failed goals | 7,158 | 6,107 |
| Stranded seconds per bot-minute | 12.00 | 11.56 |
| Stuck events per bot-minute | 3.31 | 3.36 |
| Stuck events on jump links (4 seeds) | 225 | 276 |
| Rooms visited | 79.9% | 79.3% |
| Items picked | 9,119 | 9,114 |
| Build time (41 maps) | 93.8 s | 101.4 s |

- Rooms and items are within noise: the seed spread for rooms is 0.7 to 3.1 points.
- Secret pickups (756 → 709) are within noise too: the seed spread is about 100.
- Fall deaths 26 → 31 are not from jumps: deaths while falling on jump links are 16 before and 15 after.
- Trips done fell from 6,198 to 5,438 because trips are longer (43 → 47 ticks planned per trip). Bots now go to spots that were cut off before.

**Remaining barriers, the top three:**
- blocking walls (railings, glass, force fields): about 280 pairs each way;
- solid walls: about 120;
- steps over 96 units (lifts, jetpack): about 100.

## Bug fixes (session 5, 2026-12-08)

The fixes come from the Tier 0 list in `docs/research/navigation-roadmap.md`, each found in sweep logs or the source first. Baseline: 70f2898 (PR #1 merged).

**Fixed.**
- **Nuke button ended the round (E4L8, seed 1, tick 794).** The Use backstop only scanned STAT_ACTOR within 1400, but nuke buttons are STAT_MISC. The engine also probes Use after the tick's move, from the sprite's sector, so the bot's own probe can miss what the engine finds. The backstop now scans every stat list, and every wall, for level-enders (nuke buttons, lotag 65535) within the 1280 Use reach plus a tick of movement. E4L8 seed 1 now plays all 9000 ticks.
- **False STUCK after a skip-ahead.** A skip moves the waypoint, usually further away, but the best distance so far was still measured to the old one. A bot running down a long straight path tripped STUCK and charged links it never tried. A skip now resets the progress baseline; the stall timer keeps running.
- **Bot idle for minutes with PLANFAIL (E4L7 seed 1, 1,666 plan failures).** The bot was under water next to the warp sector. It steered at the far end of the surfacing link, about 10,000 units away across the warp, and pressed jump everywhere, so it pinned itself to the wrong ceiling. STUCK then blocked every surfacing link through the shared failure memory, and every plan failed.
  - Dive, surface and teleport links now steer to the link's start node until the warp fires. Jump (swim up) is pressed only inside the warp sector. Rising or sinking towards the warp line counts as progress.
  - When the only thing between two nodes of one component is failure blocks, A* plans again ignoring them.
  - E4L7 seed 1: 1,666 → 76 plan failures.
- **Surfacing links that can't surface.** P_ProcessInput holds a swimmer PMINHEIGHT under the lowest ceiling within its clip radius unless that is the warp sector's own ceiling, and P_Emerge needs the swimmer within 1080 of that ceiling. Next to a wall under a lower ceiling a bot rises to 20 units below the warp line and stays there (E4L4 sector 376). Surfacing links are now made only from nodes where a probe at the swimmer's height finds the sector's own ceiling. getzrange counts a neighbour's ceiling only from below it, so the probe starts at swim height, not near the ceiling.
  - 36,746 → 31,905 surfacing links over the 41 maps, with items and spawns reachable unchanged (2,371 and 295).
- **Lift ride cost was 4× too high.** Lifts move `extra * TICSPERFRAME` a tick (G_DoSectorAnimations), and the cost divided by `extra`. The cost is now one ride, half a ride of waiting, and 20 ticks for stepping on and Use.
- **Lift waits never ended.** Waiting for or riding a lift reset the stall timer every tick. After 10 s it now counts as stuck, which charges the link (`LIFTWAIT` in the log).
- **Wide force fields.** Only the first wall segment of a field in a sector was indexed, so the others stayed shut during the build and no links went through them. Every segment now opens; the first still stands for the sector.
- **Jump links: "upward".** The follower decided "up a ledge" from the floor it stood on, while the builder decided it from the two nodes. It now uses the builder's rule. A bot walks back to the take-off only while it is at the take-off's height and not already at the landing.
- **Two bots reversed each other's door.** Every bot's input for a tick is made before any of it runs, so two bots at one shut door both pressed Use and the second press closed it again. The first bot to think claims the door for 8 ticks. A claim whose Use the safety check vetoes is released.
- **Switch detours that time out** now count as failed goals and log `DETOUR-GIVEUP`.
- **Trains in the trap rule.** Every train node was a seed, so any region holding a train was never a trap. E2L4's pit region (component 61: 3,794 nodes, 3 of the map's 8 spawns, 2 SE30 trains at the bottom of a 2,152-unit plasma pit) had links in from the main part and none out, yet counted as connected.
  - An SE30 train moves between two locators (A_FindLocator: lotag 0 and 1 in the track sector, `t_data[0]`). The trap pass places each train at both locators and adds edges to the fixed nodes it meets there.
  - A train is still a seed when it is in the main component.
  - A locked link on a moving sector (an ST31 car with a MASTERSWITCH) counts as walkable, as A* treats it.

**Results, 4 seeds, 40 maps (E4L8 left out of seed 1: its baseline log holds E4L9), against 70f2898:**

| | 70f2898 | 3c267aa |
|---|---|---|
| Stuck events per bot-minute | 3.55 | 2.50 |
| Stuck seconds per bot-minute | 8.82 | 8.71 |
| Repaths per bot-minute | 4.75 | 4.10 |
| Stranded seconds per bot-minute | 4.11 | 5.15 |
| Rooms visited | 76.3% | 76.9% |
| Items picked | 9,335 | 9,415 |
| Secrets found | 71 | 76 |
| Failed goals | 5,784 | 3,482 |
| Failed plans, same component | 3,548 | 1,264 |
| Fall deaths | 27 | 22 |
| Max think time | 664 µs | 153 µs |

Stuck events by cause, the biggest moves: moving-no-progress 639 → 29, strafe drift 362 → 38 and resumed-after-gap 211 → 25 (the skip-ahead fix), swim links 298 → 152, surfacing links 89 → 16. Doors (450 → 478), crouch links (293 → 326) and pushing a wall (261 → 308) are now the largest causes.

Stranded time rose where it had been hidden: E2L4 +28 s per bot-minute (the pit region is now a trap), E2L2 +5 (its train and shaft, below). On E4L7 (+5.6) and E1L5 (+2.8) the trap nodes are the same as before; the bots spent more time in trap regions that already existed.

Determinism: `determinism.sh` identical on E1L1, E4L7, E2L4, E4L4 and E2L2 (seed 1 where named), and the determinism reviewer found no hazards in any change.

**Open questions and next steps.**
- **E2L2's train (sector 157).** Placed at either locator, its nodes meet only the floor of its shaft (sector 184), never a station. Its region (component 38, which also holds stations 70 and 255) is cut off from the main area in the graph. Either the train really is a dead end, or it docks somewhere the locator model misses. A clip of a ride would settle it.
- **E1L1 sector 229:** stranded plan failures 109 → 229 over 4 seeds. Solved in session 7: a fan blocks the only way off the roof, and the bots didn't walk into the fall-in warp beyond it.
- **Savegames.** Loading a game restarts `gameTick` at 0 without resetting bot state, so stored "until tick" values (link blocks, give-ups, door claims) can come back into force. Peers that played the same session hold the same values, so this desyncs only if they had different histories. `G_LoadPlayer` should reset the bots and rebuild the graph.
- **The surfacing probe runs with doors forced open,** like the rest of the build. A door sector next to a warp sector shows its open ceiling.
- **Formatting** (solved in session 6): the PostToolUse hook now formats only the lines that differ from HEAD, so edits no longer reformat whole files.
- **Windows CI** now runs on every `ccr-*` branch; it only ran on the first session's branch before. It passed on 2bfd12b, a288e19 and 3c267aa.

## Combat (phase 2, session 6, 2026-12-08)

The facts behind these choices (weapon numbers, splash bands, hitscan spread, projectile speeds), with source references, are in `docs/research/duke3d-engine-gameplay-weapons.md`.

**Layout.** The combat code is in `bot_combat.cpp`. `DukeBot_GetInput` calls it in five steps, which pass what they decide in a `BotTick_t`:
1. `BotCombat_Perceive`;
2. the item goal;
3. `BotCombat_Fight`;
4. navigation;
5. `BotCombat_Evade` and `BotCombat_Inventory`.

The original combat code stays in `dukebot.cpp` as `Baseline_*`, word for word, for A/B tests.

**What a bot notices.** A bot notices enemies in front of it (a cone of about 135°), any enemy within 768, and any it already knows about.
- **Line of sight:** from its eye to the enemy's head, middle or knees. Walls that block hitscan block it too.
- **Hearing:** gunfire within 6,144, through walls too. It gives a position, not a target to shoot.
- **Being hit:** the bot knows who hit it (`actor[].htowner`) and where they stood.
- **Target choice:** the closest, with a bonus for the current target and for whoever just hit it.
- **Out of sight:** it hunts its last target's last known position for 5 s, then anyone it has heard.

**Aiming.**
- **When it sees a new target,** the bot waits 4–10 ticks before firing. Its starting error is 24–55 angle units and 4–11 of pitch, from its own seed.
- **The error shrinks to 3/4 each tick.** Jitter keeps it from settling while the target crosses the bot's view (in proportion to the angle swept per tick).
- **Turning:** the bot snaps up to 160 angle units a tick, like a mouse flick.
- **Lead for projectiles:** two rounds of time-of-flight, capped at 24 ticks.
- **Movement in the same tick:** players act in index order, so the aim adds one tick of the target's movement if the target moves first. It also allows for the bot's own movement.
- **RPG rockets go into the floor by the target's feet** where that spot is in the line of fire. The target's eye is then inside the blast's inner third, so this does what a direct hit does, and a near miss still hurts. Aimed at the body, a miss flew on.
- **Everything else** is aimed at the target's middle (splash is measured from the eye).

**Firing.** A bot fires only when the shot, at the angle it will have after this tick's turn, is within the target's hit width:
- **Hitscan:** about 112 units at the target's distance, plus the weapon's spread.
- **Projectiles:** 200 units; RPG floor shots 400 units with pitch within 6.
- **Rockets:** a hitscan along the shot finds the first impact. A target the rocket meets sooner (where it was led) counts as the impact. That point must be outside the blast radius plus 256 from the bot, less the distance the bot closes on it during the flight at its current velocity (a bot running at its target ran into its own blast). An RPG impact must also be within 1,024 of the target.
- **Quick kick** within 704 on top of any gun.
- **Frozen or shrunk targets:** the bot runs at them, to kick or stomp them.

**Weapon choice** scores each weapon by distance and target state, with +15 for the gun in hand:
- shrunk, frozen or on steroids: no shrinker;
- shrunk or frozen: no freezer;
- too close for its own splash: no RPG or devastator.

A switch only starts between shots (`kickback_pic` 0), so a bot that wants a different gun stops firing until it has it.

**Movement in a fight.** Each weapon has a preferred range. Too far: navigation moves the bot (to the target or to an item it needs), with strafing on top only on plain walk links away from walls. In range: the combat code strafes and backs off when too close. The ledge guard then checks the whole move. If strafing on top of navigation trips the guard, the bot just follows the path.

**Dodging.** RPG rockets, freezer and shrinker shots that will pass within 400 in the next 12 ticks make the bot step off their line.

**Inventory.** A medkit under 60 health (under 90 out of sight). Steroids when weak or down to the boot.

**A/B test.** `bot_ab 1` (offline only) gives odd-numbered bots the original code. Player 0 is the idle local player, so 9 players gives 4 against 4. Free-for-all, so each group also fights itself.

**Results, all 41 maps, 4 against 4, 5 minutes each, seed 1 (the committed code):**

| | Original code | New code |
|---|---|---|
| Kills | 2,416 | 3,861 |
| Deaths | 3,813 | 2,779 |
| Suicides | 198 | 158 |
| Damage dealt | 291,288 | 429,614 |
| Damage to self | 8,007 | 7,039 |
| Enemy in sight (share of time alive) | 46.4% | 37.8% |
| Damage per pistol round | 3.5 | 6.4 |
| Damage per shotgun shell | 21.7 | 52.7 |
| Damage per chaingun round | 3.5 | 5.6 |
| Damage per RPG rocket | 24.2 | 25.5 |

That is a 61.5% kill share and a 59.6% damage share. Over the session the kill share went 39% → 51% → 55% → 60.5% → 60.7% → 60.6% → 61.5%:
- snap aim, a one-tick lead, tolerances from the hit width, quick kick;
- holding fire to let a weapon switch happen;
- centre aim for splash weapons;
- the 4-against-4 setup (8 players had given the original code 4 bots to 3);
- RPG floor shots, which took damage per rocket from 19.5 to 23.8;
- the closing-distance rocket check, which cut damage to self by a quarter (8,972 → 6,651) but not the number of rocket suicides (77 → 73);
- a fresh reaction time and aim error for a target that was out of sight for over a second. The check had compared against a "last seen" tick it had just set, so it never fired. The determinism reviewer found this.

The new code spends less time with an enemy in sight because it notices only what is in front of it. The original saw through the back of its head.

**The RPG is still the weak spot.** Damage per rocket swings between runs: the original code's went 25.6, 22.0, 28.1 and 24.2 over four runs, the new code's 19.5, 23.8, 20.4 and 25.5. About one rocket in eight kills the bot that fired it, in both codes (last run: new 67 of 521 rockets, original 58 of 315). The rest of the self-kill mechanism is not understood yet. Candidates:
- the target, or a third player, stepping into the rocket's path close by;
- the rocket's clip width meeting a corner that the thin hitscan line passed;
- low health from the fight, so even an outer-band blast kills.

A `DEATH` line with the rocket's impact point would settle it.

**Stuck events.** The new code's bots log more stuck events per minute alive than the original's (2.89 against 2.03). This is not worse navigation:
- They reach about 30% more goals (8.84 against 6.83 a minute).
- Per goal reached they get stuck as often as the nav-only build did (0.33; 0.35 in the final nav sweep).
- The original code stands and fights wherever it meets an enemy and dies more, so it travels less.

One real fault was found and fixed. Fight set the strafe flag even where Evade then did not strafe (on a damage walk, a jump or a door link). The ledge guard then ran in full mode and stopped planned walks off ledges. Ledge-guard stalls went from 53 to 7, most of them on E2L4.

**Open questions and next steps.**
- The pipebomb is scored as a last resort and thrown at random between 1,024 and 3,072. Bots never detonate it on purpose; the original code doesn't either.
- Tripbombs, the jetpack in a fight, and fighting under water are not handled.
- Item control (timing armour and big weapons by their 768-tick respawn) is not done; the item choice is still the navigation phase's.
- **Netgame check.** The combat code reads only synchronised state (sprites, `actor[]`, players' `ps`, `gameTick`) and its own seed. `determinism.sh` gave identical traces and reports on E1L1, E2L4, E4L2, E1L5 and E3L8 (seed 1, 4,000 ticks, 8 bots), but a real netgame still has to be tried on the user's PC.
- Combat now waits behind navigation, which is the user's first priority.

## Clip bands, fans and fall-in warps (session 7, 2026-12-08)

Back to navigation, the user's first priority. Baseline: the session 6 commit, swept with 2 seeds (`navB`).

**Fixed.**
- **Link tests that started inside a wall's clip band.** pushmove keeps a player only `walldist - 4` from walls, so nodes can sit just inside the 164-unit wall distance. In ENGINE_EDUKE32 mode clipmove halves the clip line's offset when the move starts behind it, so a sweep from there slipped up steps that a player, held at the full wall distance on the way in, can't climb (a bogus step link on E1L2). `Nav_SweepStart` now moves the start of each link test out of the band of every red wall of its sector that stops a player at that height, by up to 32 units, as the engine's keepaway does. `Nav_StepClipsAt` is the engine's `cliptestsector`, evaluated at the start position.
  - Only red walls. Pushing out of solid walls too moved a start out of a door frame's corner and turned an E2L4 joining-pass jump's HEADROOM failure into BLOCKED, which cut a region off.
- **Fans.** A FANSPRITE blocks (cstat 257, clipdist 32 at spawn) until it is shot; broken, it no longer blocks (`checkhitsprite`). The build now hides fans like players, so links go through them. At run time a bot that has made no progress for a quarter of a second, and whose way a player-sized clipmove finds blocked by a fan, stops and shoots it (pistol, shotgun or chaingun, else the boot) for up to 4 s, then leaves fans alone for 10 s. `FAN` in the log.
  - E1L1's roof vent is the only way off the roof. E4L1 gains 169 main-component nodes and 5 items; E4L11 and E3L1 gain regions too.
- **Fall-in warps.** An SE7 transport that fires as you fall into its sector (E1L1's roof vent) has its link start at a node outside the warp sector. The bot stood on that node. Within 128 of it, or once inside the warp sector, the bot now steers at the warp sector's nearest node, and falling there counts as progress.
- **Items next to walls.** An item nearer a wall than a player can stand (E2L5's shotgun, 128 from one) stopped the bot up to a wall distance short of it. Within `walldist + 32` of the goal on the last waypoint now counts as arrived.

**Tools.**
- `clipsprites.py GRP LOGDIR...`: which sprites block bots (`STUCKC` lines), by type and worst sprite. It found the fans.
- `navquery.py OLD diff NEW`: per sector, nodes that left or joined the main component between two builds, and the largest link-count changes.

**Graph changes checked (all 41 maps, old and new dumps).** Items reachable: E4L1 +5, E3L1 +1, E3L4 +1, E2L8 −3. The E2L8 pickups (pipe-bomb ammo, sector 352) were inside a 2,927-node region with no links out, which A* never enters. Other losses are a few edge nodes each:
- E2L4's secret room (sector 409, the freezethrower) is now a trap region. Its crawl doors are locked from the bots' view (their switch is inside the room), so bots could not plan into it before either (PLANFAIL with start and goal in one component). The only way out in the old graph was a jump from a corner node.
- E4L2 (22 nodes), E2L6 (16), E2L2 (12) and E3L11 (11): edge nodes on a raised floor lip whose crouch links up the step are now rejected. A crouched eye is 18 units above the floor, so any step-up over one unit clips while crouched.

**Results, 2 seeds, all 41 maps, against the session 6 commit:**

| | Session 6 | Session 7 |
|---|---|---|
| Stuck events per bot-minute | 2.67 | 2.70 |
| Stranded seconds per bot-minute | 5.45 | 5.33 |
| Rooms visited | 75.8% | 75.8% |
| Secret pickups | 891 | 938 |
| Failed goals | 8,032 | 5,690 |
| Failed plans, other component | 362 | 202 |
| Failed plans, same component | 1,290 | 1,630 |
| Trips done | 5,551 | 5,719 |
| Fall deaths | 24 | 34 |

Stuck events by cause: final approach 256 → 176, crouch links 344 → 287, teleport links 78 → 50, doors 527 → 514; jump links 242 → 288 and pushing a wall 378 → 410 went up. With all walls pushed (before the narrowing) stuck events were 2.54 a bot-minute; both runs are within the seed noise.

- **Fall deaths** are E2L4's plasma pit: bots fall off walk links over a damage floor near (−13000, 1000), the same places in both builds. Long falls there in the new build: 4 in seed 1, 18 in seed 2.
- **Failed plans in one component** rose on E4L10 (5 → 566) and E2L7 (309 → 1,093). On E4L10 a bot spent the rest of the match shut in closet 705 in both seeds (below).

Determinism: `determinism.sh` identical on E1L1, E1L2, E2L5 and E4L2 (seed 1, 4,000 ticks, 8 bots).

**Open questions and next steps.**
- ~~**Walking upright into a crawl space.**~~ Done: see "Crawl spaces and rubble floors" below.
- **E2L4's pit:** why bots walk off the damage-floor walk links near (−13000, 1000).
- ~~**E1L3:** a SEENINE on an SE13 floor breakable that is passable while intact (the graph is built in the open state).~~ Done: see "Crawl spaces and rubble floors" below.

### Teleporter pads (2026-12-08)

G_MoveTransports sends a player on in the tick they stand on a ground pad (an SE7 on the floor of a lotag 0 sector), unless `transporter_hold` holds them. Landing on a two-way pad sets it to 13, and it stays above zero for as long as the player stays on the pad (player.cpp: it is set back to 2 on reaching 0 while `on_warping_sector`). So a pad can only be left by its teleport when walked onto, and only by walking off when landed on.

**Fixed.**
- **A\* and cost fields obey the pad.** `Path_PadState` follows the search's parents back over the pad: walked onto it (only the teleport), landed on it by teleport (only walking off), or the bot stands on it (walking off, or the teleport unless `transporter_hold` is set). Before, A\* planned across pads (E4L10: from spawn sector 752 across pad 658, which sends you one way into the closet behind remote door 704) and planned the teleport back from the pad a bot had just landed on, where it stood held (E2L1 159 ↔ 134, E1L7, E4L8). `transporter_hold` is synchronized game state.
- **Link tests fail across a pad** (`NAVFAIL_PAD`, "teleporter pad" in `bot_nav_why`): a sweep that enters a pad's sector that is neither its start nor its end.
- **Taking a pad short of its node.** The pad fires as the bot enters its sector, often before it reaches the waypoint in front of the pad (E4L10: a node 64 units short of it). On landing the follower jumped back to that waypoint and steered there in a straight line from the landing spot, into the closet. Now a teleport link up to 4 waypoints ahead whose far node is in the bot's sector, within 1,024 units, counts as taken.

**Results, 2 seeds, all 41 maps, against the clip-band commit:**

| | Before | After |
|---|---|---|
| Stuck events per bot-minute | 2.70 | 2.52 |
| Stuck, teleport links | 50 | 16 |
| Stuck, teleported or respawned | 67 | 38 |
| Stuck, doors | 514 | 383 |
| Failed plans, same component | 1,630 | 1,399 |
| Failed goals on E4L10 (both seeds) | 567 | 16 |
| Trips done | 5,719 | 5,982 |
| Stranded seconds per bot-minute | 5.33 | 5.46 |

The door drop is E4L10's closet. Stranded time moves with E4L11, where one bot spends most of the match in the same cut-off area in every build (8,935 of 9,000 ticks in the old build); which bot, and for how long, changes with the seed.

Determinism: `determinism.sh` identical on E1L1, E2L4, E4L2, E4L10 and E2L1 (seed 1, 4,000 ticks, 8 bots).

**Found on the way.**
- **E2L8's secret room 726** is sealed by two breakable walls (727, 728) set off by one crack (sprite 11) in sector 155; the C-9 charges inside are the hidden kind that only the crack sets off. A bot in the room gave up on one wall (nowhere to shoot from), planned through the other, gave up on that and forgot the first, every tick, each time running a cost field: 1,342 plans and 1.1 ms a think. **Fixed:** a bot now remembers up to 4 given-up walls (`BOTPATH_BLASTGIVEUPS`). In the same match it makes 168 plans at 0.16 ms a think. It is still trapped: the room chain (730, 729, 723, 726) is entered by a jump up from sector 156, a sprite (594) stops the walk back, and the graph counts the sealed walls as exits, so the region is not a trap node region and A\* plans into it. A break link should count as an exit only if a trigger can be shot from that side.
- **E2L5's stretch bridge** (sector 9, ST27/SE20): a bot standing on the extended bridge finds no start node (`Path_BotNode` −1) and fails 524 plans in about 40 seconds.

### Crawl spaces and rubble floors (2026-12-08)

**Fixed.**
- **Walking upright into a crawl space.** P_ProcessInput holds the eye 4 units under a low ceiling (player.cpp), so a player who doesn't crouch steps up into a crawl space as long as the step is at most 20 units, while a crouched eye can't climb any step over a unit (clipmove's red-wall test against `flordist`). The walk sweep asked for 44 units of headroom and the crouch sweep can't climb, so these links were missing. `Nav_TryLink` now tries a third sweep when walking fails for headroom and crouching fails too: the eye is held at `max(floor − eye height, ceiling + PMINHEIGHT)` on every step, as the engine does (`navStoop`). It makes a one-way walk link (the way back is tested on its own). The split report prints `walk-ok-upright` for these pairs.
- **Breakables with a raised floor.** The graph is built with every SE13 blown open, but with ang 512 an SE13 moves only the surface nearer its sprite, and many maps raise the floor part-way instead of sealing the sector: E1L3 176/177 by 24 units, E2L6 205 by 88, E4L11 209–217 by 12–72, E1L6's pit floors by up to 660. `BotNav_BreakShut` called a sector shut only when floor and ceiling nearly met, so bots planned along links at the blown-open height and stood on the rubble above the node (E1L3: 25–35 stuck events a match in 176/177). A breakable now also counts as shut while its floor is more than a step (`PLAYER_STEP_HEIGHT`) off the blown-open floor (`g_nav.sectBreakFloor`). A\* plans through it only if the bot can set it off, and the follower shoots it open first. `Nav_BreakOpenHeights` restores each SE13's own surface as actors.cpp does (owner 1: ceiling, owner 0: floor, other angles: both), so sectors with two (E2L6 110, E2L7 376, E3L8 49) open fully in the build. Before, both heights came from the first SE13 found.

**Reachability:** the main components gain 3,747 nodes (938,351 → 942,098 of 1,200,552) and no map loses any: E3L4 +1,109, E1L5 +1,000, E2L6 +434, E3L11 +316, E4L9 +289, E3L5 +159, E2L4 +112, E2L8 +99. Former trap regions joined: E3L4 100/102, E3L11 100, E2L6 258.

**Results, 2 seeds, all 41 maps, against the teleporter pad commit:**

| | Before | After |
|---|---|---|
| Stuck events per bot-minute | 2.52 | 2.37 |
| Stuck seconds per bot-minute | 11.52 | 11.18 |
| Stranded seconds per bot-minute | 5.46 | 4.98 |
| Failed plans, same component | 1,399 | 1,190 |
| Stuck, crouch links | 293 | 258 |
| Stuck, final approach | 174 | 144 |
| Stuck in rubble sectors (E1L3, E2L6, E3L11, E4L11) | 103 | 5 |
| Trips done | 5,982 | 5,424 |
| Fall deaths | 28 | 38 |

The crawl-space links alone (without the rubble fix) sent more paths over rubble: stuck events in those sectors went from 103 to 178 (E1L3 60 → 92, E2L6 13 → 42), and the rubble fix takes them to 5. Trips done is driven by a few bots that loop on short item trips (one E2L2 bot made 328 of the map's 716 in the old build); with the crawl-space links E2L2 and E1L2 lose 429 and 372, and the matches are otherwise similar. Fall deaths are E2L4's pit again (+5). The worst think time rose (202 → 274 µs) only because another run shared the CPU: the matches with the highest think times are move-for-move the same as in the crawl-space-only sweep.

`tools/bottest/stucklinks.py NAVDIR LOGDIR...` ties STUCK events to the link type and to crouch nodes, using `DUMP=1` dumps: walk links at crouch nodes went from 29 to 62 stuck events with the crawl-space links, 27 of them at one node over E2L6's rubble.

Determinism: `determinism.sh` identical on E1L1, E2L4, E4L2, E1L3 and E2L6 (seed 1, 4,000 ticks, 8 bots).

**Found on the way.**
- **E4L9 sector 110:** nodes on top of trash cans (CANWITHSOMETHING2), which bots shoot to pieces. With `bot_goto 110` all bots aimed at can tops that were gone; in normal play none got stuck there. Nodes on destructible sprites stay in the graph after the sprite is gone.
- **E3L10's overlapping sectors.** Sector 94's floor lies over 55's, and 77's over 127's. The sampler filed the nodes there under 55 and 127, so a bot that `updatesector` puts in 94 searches 94 and its wall neighbours, finds no start node within 1,024 units and fails every plan without a PLANFAIL line: up to 2,529 failed plans and 215 stuck seconds for one bot, several bots in every match. Fixed in the next section.
- **E3L7's swing door (62/63)** is a thick panel: a 64-unit rim (62) around an inner floor (63), turning 90° about its corner. A bot rode it as it opened and stood inside the rim for the rest of the match (2,369 failed plans, 212 stuck seconds in seed 2; the same in the old build's seed 1). Use from inside reaches the door only through 62, and SE11 pauses while a player is near any of its walls, so the way out needs a test.

### Overlapping sectors (2026-12-08)

Build lets sectors overlap: E3L10 is built from several copies of one area at the same floor height (at one spot 55, 77, 87 and 94 all hold the point), and E2L11, E4L2 (278 over 188/189) and E2L4 (13/384, 229/231) have smaller overlaps. A player only changes sector across a red wall, so a player in one copy never reaches another copy at the same spot.

**Fixed.**
- **Every copy gets its own nodes.** `Nav_TryAddNode` dropped a sample within 48 units of any node on the same floor, whatever its sector, so the copy sampled later had no nodes where it lay over an earlier one. Now it dedupes only against its own sector and sectors that share a wall with it (`Nav_SectorsTouch`). The main components gain 7,381 nodes, almost all on E3L10 (+4,161) and E2L11 (+2,842); 7,109 net of the end check below.
- **No links between copies.** The walk sweep's end check accepted a sweep that ended on B's floor height in another sector (a node at a ledge edge), and in overlapping copies at the same height that let links join places no player can cross between: half of E3L10's links (367,819 of 716,705) and 69,865 of E2L11's. The walk, jump landing and jetpack tests now reject an end in a sector that holds B's point without sharing a wall with B's sector (`Nav_OverlapsNode`). Regions reached only through such links leave the main component: E4L2 278 (170 nodes), E2L4 141 and 381–384 (78).

**Results on the affected maps, 2 seeds** (failed plans, stuck seconds, items picked; before → after):

| Map | Failed plans | Stuck seconds | Items |
|---|---|---|---|
| E3L10 | 3,802 / 2,305 → 61 / 0 | 736 / 555 → 196 / 253 | 111 / 148 → 211 / 256 |
| E2L11 | 9 / 5 → 0 / 0 | 221 / 238 → 161 / 182 | 240 / 229 → 235 / 226 |
| E4L2 | 8 / 14 → 20 / 3 | 293 / 341 → 396 / 318 | 297 / 267 → 203 / 297 |
| E2L4 | 13 / 31 → 22 / 49 | 483 / 465 → 517 / 547 | 199 / 187 → 197 / 208 |

With the dedupe fix alone, E3L10's bots found start nodes but then got stuck on links between copies: stuck events went up (67 → 107), mostly at 57 → 53, 57 → 72 and 53 → 72. With the end check they came back down (65). E4L2's extra stuck events are at a swing door in sector 183 that bots also get stuck at in the earlier sweeps.

**Results, 2 seeds, all 41 maps, against the crawl-space commit:**

| | Before | After |
|---|---|---|
| Stuck events per bot-minute | 2.37 | 2.15 |
| Repaths per bot-minute | 4.43 | 3.63 |
| Feeler avoids per bot-minute | 4.59 | 3.66 |
| Rooms visited | 75.5% | 76.5% |
| Failed goals | 5,714 | 1,366 |
| Secret pickups | 896 | 954 |
| Fall deaths | 38 | 32 |
| Suicides | 270 | 228 |
| Secrets reachable on foot | 135 | 134 |

Most of the failed goals were E3L10's (−3,024); E3L7's swing door accounts for another −1,184 by chance (no bot rode it into the trap this time). The secret lost is E2L4's 384, in the 141/381–384 region that only the overlap link 13 ↔ 384 joined to the rest: no bot ever found it in any earlier sweep. How a player gets there (the border report says the nearest gap is 3,136 units) is open.

Determinism: `determinism.sh` identical on E3L10, E1L1, E2L4, E4L2 and E2L11 (seed 1, 4,000 ticks, 8 bots).

### Swing doors (2026-12-09)

A swing door is an ST23 sector (the panel) holding an SE11, which turns it a quarter turn about the sprite when Use operates it; every SE11 with the same hitag turns with it (actors.cpp, sector.cpp). There are 133 panels that can turn, on 24 maps. Before this fix bots got stuck at them 295 times in a two-seed sweep (E4L2 86, E1L2 41, E2L2 23, E4L5 23, E1L1 20, E2L7 20).

**Fixed.**
- **Open or shut.** `Path_DoorClosed` measured the floor-to-ceiling gap, but a panel keeps its heights as it turns (E1L2's secret door 162 is a 32-unit gap 64 units up), so a swing door always looked shut. Bots pressed Use on it every 8 ticks: one press opened it, the next shut it again. In one E1L2 match the secret door was operated 33 times, alternately opened and shut. A swing door is now shut while its lotag bit 0x8000 is clear. It is turning while any SE11 with its hitag has T5 or T6 set, and Use does nothing then (`BotNav_SwingMoving`). The stalled-Use branch for wall-moving doors no longer applies to swing doors, so nothing presses Use on an open one.
- **Keeping clear.** SE11 holds its panel still while any player is within clipdist << 1 (128) of one of its walls (a box test), and keeps holding it while they stay. A bot that waited by the door it opened, or pushed on, kept it shut: 70 holds in that E1L2 match, one bot for 40 ticks in a row. While the door on its path turns, `Path_KeepClearOfSwing` acts within 176 of a moving panel. It steps away from the hinge: out past the end of the panel, which then turns past it to the doorway side. If a wall or a drop is that way, it tries straight away from the panel, then the two sideways directions. Within the panel's reach (plus 240) it holds still. At most 4 seconds of this count as progress.
- **The open panel.** The graph is built with the panel gone, so it had links across the floor the panel turns onto. E1L2's slab lies open across 1,000 × 255 units of the room in front of the secret door, and bots walked into it from both sides. At map load, `Nav_MarkSwingSweeps` turns each panel that can turn (some ST23 sector holds an SE11 with its hitag) to its open position. The position is the wall offsets from spawn (`g_origins`) turned +512 for ang ≤ 1024 and −512 otherwise, as SE11's T4 and `ms()` do. It marks the links (`g_nav.linkSwing`) that end within 160 units of the open panel, cross it, or, starting clear of it, pass within 96 units. A\* skips them while that panel is open or turning, and a bot replans when one of its next two links gets blocked. In all, 23,246 links are marked on the 24 maps.
- **Leaving the side of an open panel.** In the first version, links that started within 160 units of the panel were marked too. A bot standing there when the door opened then failed every plan: 337 failed plans for one E4L2 bot, 184 on E4L5 and 168 on E2L7. Links that start beside the panel and lead away are no longer marked.
- The panel test follows each wall's `point2`, so a panel with two wall loops (E3L7 62, a rim around an inner floor) is handled.

Doors with an SE10 (E1L1 86/87 and 96/97, many on E4L2) shut on their own after their hitag in ticks: their open/shut cycles are the map, not the bots. The nav dump writes the panel sector as a sixth field on `L` lines, and `navquery.py` shows such links as "blocked while swing door N is open".

**Results, 2 seeds, all 41 maps, against the overlapping-sector commit:**

| | Before | After |
|---|---|---|
| Stuck events per bot-minute | 2.15 | 1.94 |
| Stuck seconds per bot-minute | 11.10 | 10.75 |
| Repaths per bot-minute | 3.63 | 3.05 |
| Stranded seconds per bot-minute | 4.99 | 4.89 |
| Stuck events at swing doors | 295 | 43 |
| Stuck events, door cause (all doors) | 372 | 254 |
| Items picked | 10,918 | 11,156 |
| Failed goals | 1,366 | 1,341 |
| Rooms visited | 76.5% | 76.7% |
| Self-damage per bot-minute | 6.57 | 7.47 |

The largest drops in stuck events per bot-minute are on E1L2 (−1.69), E4L7 (−1.59), E4L2 (−1.10) and E4L5 (−1.02). E4L8's extra stranded time and failed goals come from bots caught in its underwater rotating sectors (40, 41 and 323, part of a moving frame), far from its two swing doors. Those spots strand bots in the earlier sweeps too. Self-damage is a combat number and this change touches no combat code; it is not explained yet.

**Still open.** Of the 43 remaining stuck events, E4L2 333–341 (13) and E1L4 280 (9) are locked swing doors (`door|locked` links): bots push on them at the lock. A bot in a doorway when an SE10 door shuts on it steps away from the hinge, which in a double door can lead toward the other panel. Waiting counts as progress for only 4 seconds, so this ends as a stuck event, not a bot held for good.

Determinism: `determinism.sh` identical on E1L1, E2L4, E4L2, E1L2, E4L5 and E3L7 (seed 1, 4,000 ticks, 8 bots).

### Sliding doors, door Use and start nodes (2026-12-09)

**Fixed.**
- **Sliding doors (ST25).** A sliding door keeps its heights: its SE15 drags the wall points sideways (`ms()`), so the floor-to-ceiling test always said open. Use on the sector toggles every SE15 with the same hitag. Lotag bit 0x8000 flips, and T5 is 1 while the door opens and 2 while it closes (actors.cpp). Bots now read that state (`BotNav_SlideSE`, `BotNav_SlideMoving`): the door counts as shut while 0x8000 is clear or while it moves. An ST25 sector without an SE15 is the doorway the panel slides out of. Use on it does nothing, so the graph no longer counts it as a door sector.
- **Nuke buttons by height.** The Use backstop in `Path_SafeToUse` refused a press whenever an exit sprite (a nuke button) was within reach in 2D. But neartag hits a sprite only when a probe height falls within the sprite's picture (`try_facespr_intersect`). E2L5's nuke buttons stand above two doors and a door switch, and bots never opened them. Now only sprites that span the probe heights, within 64 units, count (`Path_SpriteAtUseHeight`).
- **Facing the door.** Use probes straight ahead, along the angle at the start of the tick (P_CheckSectors). In a fight the bot faced its enemy, so its Use went nowhere. The door branch now sets the face angle with `faceUse`, which overrides combat aim. It presses only within 256 angle units (45°) of the door, and holds fire while turned away. Switch presses set `faceUse` too; shooting a fan in the way clears it. Locked doors (lotag 16384) and remote doors get no Use: the switch detour handles them.
- **The first detour.** A switch detour may start only 10 seconds after the last one ended. `detourUntil` started at 0, so no bot took a detour in the first 10 seconds of a match. It now starts far in the past.
- **Start nodes with a way out.** Of the six nearest nodes a bot can walk to, `Path_BotNode` took the first. E2L7's node 0 lies in a wall's clip band, and its only way out is through locked door 1, so a bot that started there failed every plan. `Path_BotNode` now prefers a node with a usable link out (`Path_NodeHasWayOut`).
- **Sealed breakables next to the bot.** E3L6's sector 80 is a pit under the track, sealed (floor = ceiling) until its C-9 charges go off. Its nodes are at the blown-open floor, 46 units under the track. The nearest-node search scored them like any neighbour's nodes, so a bot on the track by the pit started its plans inside the pit and failed every one: 172 failed plans for one bot. E2L6's sector 277 did the same next to a spawn. `BotNav_NearestNodesEx` no longer looks into a neighbouring breakable that is still shut. Where a train stood at build time, the track has no nodes for about 1,000 units, so a bot there now looks up to 4,096 units for a start node when none is within 1,024.
- **Switches behind a sealed wall.** `Nav_IndexLockReach` marks a locked link "far" when, from where the link starts, no switch that opens it can be reached without locked links, the same rule the switch detour plans by. It allowed paths through sealed breakables, which a detour doesn't use either. E3L6 has 39 sectors behind door 66, whose access switch is outside. From inside, the only other way to that switch is through the sealed wall of sector 81. Bots there planned through the door, started a detour that could not plan, and failed every replan: 65 failed plans in one match, and 87 and 30 in the baseline's two seeds. Such links are now far: 103 more on E3L6, 29 on E2L6 and 3 on E1L3. Bots plan through the wall instead, which they can blast, or stay inside.

`tools/bottest/doorstuck.py GRP DIR...` counts STUCK events by the sector lotag of the link they were on. It marks ST23/25/27 sectors that lack their effector, and with `--lotag N` it lists the worst sectors.

**Results, 2 seeds, all 41 maps, against the swing-door commit:**

| | Before | After |
|---|---|---|
| Stuck events per bot-minute | 1.94 | 1.82 |
| Stuck seconds per bot-minute | 10.75 | 10.38 |
| Repaths per bot-minute | 3.05 | 2.84 |
| Stuck events, door cause | 254 | 126 |
| Stuck on links through sliding doors (ST25) | 99 | 9 |
| Stuck on links through ceiling doors (ST20) | 331 | 196 |
| Failed goals | 1,341 | 1,092 |
| Items picked | 11,156 | 11,520 |
| Secret pickups | 980 | 1,022 |
| Stranded seconds per bot-minute | 4.89 | 5.14 |
| Self-damage per bot-minute | 7.47 | 8.08 |
| Kills per bot-minute | 4.54 | 4.46 |

Failed goals fell most on E4L8 (−127), E3L6 (−63) and E2L6 (−46). E1L3 rose (+65), from bots spawning in the 10 sectors around sector 378, whose only ways out are through the sealed breakable 233: the same failures occur in the earlier sweeps, at a rate that depends on how often a bot spawns there. The stranded time is on known trap spots that earlier builds' sweeps show too, at rates that vary with the run: E2L8 540 and 288, E1L4 64 and 540, E4L7 271 and 193. Self-damage rose with the facing step (7.38 → 8.06). Two seeds of one build differ by up to 1.3 (7.07 to 8.73), and the change per map goes both ways (E4L8 +564, E2L3 −486), so the cause is not settled.

**Still open.** The track where a train stood at build time has no nodes, so a bot there starts its plans from up to 4,096 units away; sampling the track with the train moved away would fix it. E3L2 40/41 is one link through two doors, and only the first is recorded.

Determinism: `determinism.sh` identical on E1L1, E2L4, E4L2, E2L5, E2L7, E3L6 and E2L6 (seed 1, 4,000 ticks, 8 bots).

### Star doors, stretch walls and turning bridges (2026-12-09)

Three kinds of moving sector keep their heights as they move. The floor-to-ceiling test always said open, and the graph knew only where they stood at map load.

**Fixed.**
- **Star doors (ST9; ST26 is ST22 heights with ST9 walls).** Use moves the panels' middle points away from the centre of the sector's points by animating wall x or y (`SECTANIM_WALLX/Y`, no dragpoint). Use while they move reverses them. The middle points are those whose x or y equals the centre (the integer average of the points). A door is shut while a middle point sits on the centre (`BotNav_StarDoorShut`), and moving while any of its walls is animating (`BotNav_StarDoorMoving`). The build opens them like the other wall-moving doors (`Nav_OpenWallDoors`). Links through them are tested with the panels open, and tagged with the door when they fail with it shut. E2L4's region around sector 285 (3,800 nodes) was cut off behind star doors and now joins the main part.
- **Flat stretch walls (ST27 with no headroom, and an SE20).** These are walls that pull back to open a passage in the sector beside them: E1L2's 81 and 82 close the gap through sector 155. The build stretches them out when that makes them smaller, samples the sectors beside them afterwards so the gap gets nodes, and tags links through the gap with the wall. Some passages open only when two walls pull back together (81 and 82). Such a passage is tagged when no single wall blocks it but all of them together do; the test puts the walls back in the reverse order it moved them, so a point two walls share ends where it started. These walls hold activators (lotag 267), so they are remote doors now: links through them are locked, and bots detour to the switch. E1L2's region 64 (7,633 nodes, 3 spawns) was a trap behind them.
- **Turning bridges (ST30).** An ST30 sector's SE0 turns the sector about the SE's spot (its pivot, when the SE's angle is 512). When the bridge's activator fires, it also moves the floor to the SE's z, and back the next time it fires (`actors.cpp`). With the default sector extra of 256 it turns 90° in 64 ticks. E2L4's 224 is a 1,408 by 128 strip lying in sector 223, 4 units up. Out, it stands across 223, 55 units high and 5 units under the ceiling, leaving 64-unit gaps at its ends. Its one-shot touchplate in sector 332 sends it out early in a match, and it stays out until someone pulls switch 67 or 562. Once the star doors joined the region behind it, bots walked into it. In the star-door build's two seeds, STUCK, STUCK-LOOP and REPATH lines in sector 223 numbered 723 and 544; with this change, 1 and 0.

  The build now moves each group of bridges that turns together (one activator lotag, else one pivot) to where the game leaves it, and tags in `linkSwing` the links this blocks (`Nav_MarkBridgeSweeps`):
  - links with an end on a bridge;
  - walk and crouch links near it that pass at rest and fail out;
  - other links near it that cross where it stands when out.

  13 maps have turning bridges; E3L2's 14 turn as one group and block 18,606 links when out. A* skips these links while the bridge is out of place (`BotNav_BridgeAtRest`: turned back and down), unless a switch that brings it back is known (`Nav_IndexPuzzles`). Then they count as locked, and a bot whose next link is one goes to the switch first, as for a remote door.
- **Spent touchplates.** A touchplate with a hitag counts down its uses, and is dead when none are left (`t_data[5]`). The switch detour no longer picks a dead one. Dropping dead touchplates from the detour alone made things worse: E1L4's door 540 is opened only by a one-shot touchplate. Once that touchplate was spent, A* still planned through the door's locked links, and with no switch to detour to, bots stood at the door: 34 door STUCK events in two seeds. A locked link whose switches are all spent is now unusable (`Path_HasLiveSwitch`), and the door STUCK events there are 0.

**Results, 2 seeds, all 41 maps, against the sliding-door commit:**

| | Before | After |
|---|---|---|
| Stuck events per bot-minute | 1.82 | 1.79 |
| Stuck seconds per bot-minute | 10.38 | 10.14 |
| Repaths per bot-minute | 2.84 | 2.80 |
| Stranded seconds per bot-minute | 5.14 | 3.28 |
| Feeler avoids per bot-minute | 2.98 | 2.75 |
| Rooms visited | 76.9% | 76.5% |
| Items picked | 11,520 | 11,608 |
| Item reach | 79.0% | 79.7% |
| Secrets reachable | 134 | 137 |
| Secret pickups | 1,022 | 1,048 |
| Fall deaths | 28 | 22 |
| Failed goals | 1,092 | 1,187 |
| Self-damage per bot-minute | 8.08 | 7.98 |
| Kills per bot-minute | 4.46 | 4.52 |

Stranded time fell on E1L2 (−33.5 s per bot-minute), E2L4 (−26.5) and E4L11 (−12.5). Failed plans within one component rose from 772 to 926, most on these maps:
- E4L8 (+104). Breakables and the sectors beside flat stretch walls are now sampled late, which renumbers the nodes and changes the whole match; the graph totals are identical.
- E1L2 (+68); its worst spots are listed under Still open.
- E1L3 (+62) and E4L7 (+44).

They fell on E2L5 (−48) and E3L5 (−39).

**Still open.**
- E2L4 node 23052 (sector 300) lies inside the clip box of a PODFEM sprite. The build test passed its links, but bots loop there.
- On E1L2, jump links from sector 30 land inside sector 32, a ceiling door that shuts by itself (SE10).
- On E1L2, plans fail within one component from sector 183 to 158, from 89 to 218, and from 155 (the gap between the stretch walls) to 187.

Determinism: `determinism.sh` identical on E1L1, E2L4, E4L2, E1L2, E2L3, E4L11 and E3L11 (seed 1, 4,000 ticks, 8 bots), with the final binary. Its nav dumps match the swept binary on 40 maps. On E4L11, 4 links beside the remote sliding doors 228 and 229, which share wall points, are now locked: the shut test puts shared points back in the right order.

### Why plans fail inside one component: the cut report (2026-12-09)

A failed plan whose start and goal share a component used to log only its two ends. With `bot_debug 1` it now also logs a `PLANCUT` line (`Path_DebugPlanCut`, observation only): how many nodes the failed search reached, and the links that cut that part off from the rest, grouped by reason (the tests of `Path_LinkUsable`, in its order), sector pair and door or panel sector. `tools/bottest/plancut.py LOGDIR...` tallies them per map and cause. With `bot_debug 2`, every switch press also logs a `USEPROBE` line: what Use's three probes find from there, the switch's picture, whether its activators are in motion, and the door's heights. A blast detour that finds nowhere to shoot from logs `BLASTNONE`: each trigger of the breakable, the nodes in range the bot can reach, and how many of those see it.

**Fixed.**
- **The Use backstop and E4L8's window.** E4L8's sector 323 is a small room behind door 320, a remote ceiling door with one switch outside (sprite 912) and one inside (916). A nuke button (911) stands in the alcove behind the room's south window. The backstop vetoed every Use within 1,792 units of a level-ender in x and y, whatever the bot faced, so a bot shut in 323 pressed the inside switch every 20 ticks and nothing happened. It gave up, and every plan failed for a minute: 268 failed plans in two seeds. A sprite now counts only when it is ahead of the Use direction, within the probe's width plus 512 units for a tick of movement (`Path_SpriteAhead`; neartag tests every sprite as a face sprite, `try_facespr_intersect`). The engine probes along the angle at the start of the tick, so the backstop checks both the bot's current angle and the angle it is turning to. E4L8's failed plans within one component: 268 → 17.
- **Locked and remote doors with switches on both sides.** A locked door (ACTIVATORLOCKED) toggles its lock from every switch with the activator's lotag, but only the switch closest to the door was recorded. E4L7's door 60 and E1L2's door 80 shut by themselves (SE10), and each has an access switch inside and one outside. From inside, only the outside one counted, so the region behind each door (1,929 nodes with a spawn on E4L7, 1,410 on E1L2) had no way out. The lock's lotag is now recorded (`BotNav_LockLotag`), and the reach index, the live-switch test and the switch choice take every switch with it (`Path_SwitchOpens`). Access switches (ACCESSSWITCH, ACCESSSWITCH2) now count for remote doors, bridges and force fields too, after the plain switches (`Nav_ClosestSwitch`, two passes), while the shared cards allow them: in dukematch everyone holds every card from the start, and using one doesn't use it up (`GAMETYPE_ACCESSATSTART`). E2L5's door 121 opens only from access switches; its nodes were traps. Failed plans within one component: E2L5 146 → 2, E4L7 97 → 25, E1L2 74 → 38, E4L9 55 → 3.
- **Which charge to shoot.** A blast detour picked the first trigger of the breakable by index and gave up if no node in range could see it. It now tries every trigger and keeps the cheapest place to shoot from (`Path_ForEachBreakTrigger`; one cost field per detour). This changed only E2L6, E3L2 and E4L8; failed goals −22.

**Results, 2 seeds, all 41 maps, against the star-door commit:**

| | Before | After |
|---|---|---|
| Stuck events per bot-minute | 1.79 | 1.71 |
| Stuck seconds per bot-minute | 10.14 | 9.66 |
| Repaths per bot-minute | 2.80 | 2.68 |
| Stranded seconds per bot-minute | 3.28 | 3.19 |
| Feeler avoids per bot-minute | 2.75 | 2.85 |
| Rooms visited | 76.5% | 76.1% |
| Items picked | 11,608 | 11,716 |
| Item reach | 79.7% | 81.0% |
| Secret pickups | 1,048 | 1,061 |
| Fall deaths | 22 | 24 |
| Failed goals | 1,187 | 896 |
| Failed plans within one component | 1,852 | 1,284 |
| Self-damage per bot-minute | 7.98 | 8.89 |
| Kills per bot-minute | 4.52 | 4.69 |

Completed trips fell from 5,432 to 4,936, nearly all on E2L5 (−483): bots now leave the region behind door 121, and their trips there are about twice as long (planned 17 and 14 seconds on average before, 30 and 24 after). Stranded time rose on E4L7 (+1.95 s per bot-minute) in its known trap region (8,084 nodes, 3 spawns): its trap nodes are the same as before, and bots that spawn there now get through door 60 and range further inside it. Door STUCK events rose from 128 to 156, mostly on E4L7's ceiling doors 103 and 241, which bots now use: the corridor behind 241 is a 20-unit step up (see Still open). Self-damage is a combat number, and this change touches no combat code.

**Still open.**
- **E4L7's river.** Sector 217 is a shallow-water channel (lotag 1, with SE24 currents) 240 units below the main floor (212) and 28 units below the bank on either side (215, 216). Every way into the region beyond it (83 sectors) leads down into the river, and no link climbs out. In shallow water the step height is 4 units and the jump is cut short (`jumping_counter > 768`), but the replica still rises about 39 units, enough to reach the bank. It then stands on the bank's edge with its centre still over the water, and `clipmove` will not move it into 216: it returns no hit and moves it a few units a tick. Whether a player can climb out there in the real game is not settled.
- **E1L3's breakable 233.** Its three visible charges (570 to 572, in sectors 336 and 337) are seen from no node the bots behind it can reach; the charges those bots can see (in 210 and 212) are hidden ones that only go off in the chain. Only a bot outside can open it.
- **E3L1's breakable 74:** no trigger at all (`break-notrigger`).
- **20-unit steps** (fixed in the next section). The build replays only rises of more than a step (`rise > PLAYER_STEP_HEIGHT`) with the physics replica, and starts the replica's eye exactly 40 units above the floor. In the game the eye settles within 2 units of that height, often below it, and a 20-unit step then blocks. 325 STUCK events in the two seeds are against a node exactly 20 units up (39 at 19 units, 11 at 21).
- E4L3's door 150, a swing door locked by four dip switches; E2L6's region behind the red-key sliding doors 319 and 320 (1,501 nodes with a spawn, the only switch outside).

Determinism: `determinism.sh` identical on E1L1, E2L4, E4L2, E4L8, E1L3, E2L5, E4L7 and E1L2 (seed 1, 4,000 ticks, 8 bots); E1L1 again with the final binary (a bounded log buffer).

### 20-unit steps and standing on a panel (2026-12-09)

**Fixed.**
- **Steps of a full step height.** The engine eases the eye toward 40 units above the floor and stops when half the gap is under 256, so the eye rests up to 510 z units (2 units) below that height (511 above; 511 in this section's first version, see 2026-12-09). After a step up it rests below it. `clipmove` lets a player up a red wall only if the eye is at least `PLAYER_STEP_HEIGHT` (20 units) above the next floor, so a 20-unit step needs the eye at its height exactly or above, and usually blocks. Rises between 18 and 20 units were never replayed with the physics replica (only rises of more than a step were), and passed as walks. The build now replays every rise above `PLAYER_STEP_HEIGHT - NAV_EYE_SETTLE` (about 18 units), starting the replica's eye 511 below its height (510 since 2026-12-09). A walk that fails becomes a jump link where the jump test passes. Across the 41 maps, 12,539 links changed type (11,455 of them rises of exactly 20 units, most walk to jump; 43 jumps became walks, because the lower eye clears a ceiling), and 18 were lost, where neither works. Main components are unchanged on every map; E2L3 has one more trap node. E4L7's ceiling door 241 was one such spot: nodes beside the corridor behind it take the corridor's floor from `getzrange` (20 units up), and bots on the room's floor pushed into the step.
- **Standing on a turned-out bridge or in an open door.** A* skips links with an end on a turned-out bridge, and links across an open swing door's panels. A bot already standing in that sector (it rode the bridge out, or stood in the doorway as the door opened) had no usable link out: on E3L11 in seed 2, two bots stood on bridge 223 for minutes, 569 failed plans. A link from the search's start node is no longer blocked by the panel of the sector that node is in (`astarStart`), and the follower does not drop such a path either.

**Results, 2 seeds, all 41 maps, against the plan-cut commit:**

| | Before | After |
|---|---|---|
| Stuck events per bot-minute | 1.71 | 1.62 |
| Stuck seconds per bot-minute | 9.66 | 9.77 |
| Repaths per bot-minute | 2.68 | 2.54 |
| Stranded seconds per bot-minute | 3.19 | 3.35 |
| Feeler avoids per bot-minute | 2.85 | 2.60 |
| Rooms visited | 76.1% | 75.9% |
| Items picked | 11,716 | 11,617 |
| Item reach | 81.0% | 81.0% |
| Failed goals | 896 | 882 |
| Failed plans within one component | 1,284 | 1,280 |
| Self-damage per bot-minute | 8.89 | 8.62 |
| Kills per bot-minute | 4.69 | 4.65 |

STUCK events against a node exactly 20 units up: 325 → 110. Pushing-wall stuck events 346 → 274, door 156 → 132. Failed plans cut by a panel or bridge within 5 nodes of the start: 23 → 3. Stuck events fell most on E4L7 (−68), E2L3 (−42), E4L5 (−41) and E3L1 (−40). Jump-link stuck events did not rise (237 → 222). Stuck seconds rose by 1.2% while stuck events fell by 5%; the maps with more stuck seconds (E4L11, E3L11, E3L10, E3L6) have no more jump-link stuck events than before. The extra stranded time is on E1L3, E4L7 and E4L8, in trap regions that did not change.

Determinism: `determinism.sh` identical on E1L1, E3L11, E4L5, E4L7, E3L7 and E2L3 (seed 1, 4,000 ticks, 8 bots).

### Door-tile switches, mover doors, one-shot rooms and door ranks (2026-12-09)

**Fixed.**
- **Door-tile walls are switches.** `P_CheckSectors` operates a wall whose picture is a door tile (`CheckDoorTile`, DOORTILE1-23) and has a lotag like a switch. The puzzle index now counts them, so a door they open has a known switch. On E2L2 this is the way into the shaft region (comp 30): its two spawns used to be stranded there.
- **SE31/SE32 doors have two states.** A mover with an ACTIVATOR toggles between the height it has now and its other height: the sprite's z, or the map height kept in `t_data[1]` (`Nav_MoverStates`). The old model combined the lowest floor with the highest ceiling of all movers, a state that never happens, and marked E2L2 room 138 as a door. Now a sector is a door when one state has no standing room and the other has 8 units more than standing height. The build opens the state with more headroom.
- **One-shot rooms.** A sector moved by SE31/SE32 with a MASTERSWITCH and no ACTIVATOR moves once, when the master switch's lotag fires (a touchplate, a switch or a door tile), and stays there. The build now samples it at its final heights (`Nav_MarkOneShot`, `g_nav.sectOneShotZ`), and its links count as a door that is shut until the room has arrived (`BotNav_OneShotDone`) and opening while it moves (`BotNav_OneShotMoving`). Movers stop within about two steps of their target without snapping to it, so arrival allows that much. The first version treated these rooms as remote doors that are never open: failed goals rose from 882 to 3,664 (E2L2 room 138 alone: 797).
- **Jumps through doors.** A jump link was flagged with a door only when it started or ended in one. The jump test now records the first door sector it enters, and a door within reach of its path. For a door it only passes near, the jump is retested with that door shut. E2L5's jump into teleporter room 190 rises through ceiling door 191: it is now `jump[door|locked]`, and bots wait for the door instead of jumping into it.
- **SE7 transports.** Whether a transporter is a floor pad is the engine's own flag (`t_data[4]`, set at spawn), not a comparison of the sprite's z with the floor. With two-state doors, E4L9's teleporter booths 678-681 open 8 units higher and the comparison lost 46 teleport links.
- **Which switch to go to.** With several switches for one lock, the bot took the first three by index and priced them. On E2L2 that sent bots to a switch on the far side of the door. It now prices the three closest to the bot in a straight line (ties to the lower index) with `BotPath_EstimateCost`.
- **A link keeps the door most likely to be shut.** A link records one door. Links inside or leaving a door sector recorded that sector, even when they run along a second, shut door: bots in one-shot room E1L2 85 walked into shut remote door 176, and bots in SE door E3L1 70 into door 68. These two spots alone gave 206 stuck events. Doors now rank (`Nav_DoorRank`). Lowest is the door the link starts in: a bot taking the link stands in it, and the link that brought it there checked it. Next is a one-shot room, open for good once it has arrived. Highest is any other door the link enters, passes or brushes. Every step of the walk test keeps the door of higher rank. A reverse walk link is still copied rather than tested, but when its door is one of its ends the walk back is tested for its doors. The nav dump writes each link's door, lift or breakable sector, and `navquery.py` shows it (`walk[door|locked]@176`); `diff` lists links whose sector changed.
- **Tools.** `mapinfo.py GRP MAP lotag N` lists every sprite and wall with a lotag, and sectors with it as their hitag: a door's or a room's triggers.

**Results, 2 seeds, all 41 maps, against the 20-unit step commit:**

| | Before | After |
|---|---|---|
| Stuck events per bot-minute | 1.62 | 1.61 |
| Stuck seconds per bot-minute | 9.77 | 9.77 |
| Repaths per bot-minute | 2.54 | 2.52 |
| Stranded seconds per bot-minute | 3.35 | 2.37 |
| Feeler avoids per bot-minute | 2.60 | 2.82 |
| Rooms visited | 75.9% | 76.7% |
| Items picked | 11,617 | 11,670 |
| Item reach | 81.0% | 82.6% |
| Secrets reachable | 137 | 142 |
| Failed goals | 882 | 778 |
| Failed plans within one component | 640 | 587 |
| Failed plans from another component (stranded) | 172 | 116 |
| Self-damage per bot-minute | 8.62 | 8.51 |
| Kills per bot-minute | 4.65 | 4.67 |

E2L2 now has every spawn in its main component (8 of 8, was 4), which grew from 16,424 to 18,315 nodes; its stranded time fell by 32 seconds per bot-minute. Reachable items rose on 11 maps, 45 items in all (E3L6 +8, E1L5 +7, E2L3 +6, E3L5 +6, E2L2 +5, E4L9 +5). Before door ranks, door stuck events had risen from 132 to 252; with them they are 144. Failed plans rose on E4L8 (56 to 137) and E3L6 (121 to 176). Both maps' top cut causes are locked doors whose switch detour failed (E4L8 mover doors 0, 53 and 54; E3L6 120-125). The same causes were in the earlier sweep, and their counts swing between seeds (E4L8: 47 and 1).

Determinism: `determinism.sh` identical on E1L2, E3L1, E2L2, E2L8, E4L9 and E2L5 (seed 1, 4,000 ticks, 8 bots).

**Follow-ups (2026-12-09).** `Path_Dist2D` squared in 32 bits, which overflows (undefined behaviour) beyond about 46,000 units: the A* heuristic and other distance checks on large maps got garbage. It now squares in 64 bits and clamps like `Nav_Dist2D`. The wall-door and force-field re-tests in `Nav_TestMove` now compare door ranks too (15 links on E4L10 changed door). Against the commit above, 2 seeds: stuck events 1.61 → 1.58 per bot-minute, stranded 2.37 → 2.46 s (E1L5, where one bot spends nearly every match in trap region 45 either way), failed goals 778 → 799; all within seed noise. `determinism.sh` identical on E4L10, E1L5 and E2L2.

### Switch detours that cannot reach their switch; standing inside a lock (2026-12-09)

A switch detour plans with every still-shut locked link refused (no detours inside detours). `Path_PickUnlockSwitch` priced the candidate switches with the ordinary cost estimate, which does go through locked links, so it could pick a switch that stands behind another shut lock: on E4L8 switch 41 for sector 138 is behind mover doors 53 and 54, and bots set out on that detour, failed to plan it and retried for its full 30 seconds. Switches are now priced by `Path_DetourCost`: an A* search with `detourSwitch` set to that switch, exactly as the detour will plan. It returns the cost, -1 when the search ran out of links, or "unknown" when it hit its 4,000-node budget (the new `astarBudgetHit`). The cheapest priced switch wins, then the nearest unknown one, then the build's fallback if it was not among the three tried and is in reach. When none is, the bot gives the locked sector up for 15 seconds and plans around it.

That give-up exposed an old fault (task 33). A bot standing inside a locked sector (E4L9's stretch door 235, ST27 + SE20, shut around it; E3L3 91) had every link out of it refused, because each records its start sector as its door. With the give-up in place every plan failed for 15 seconds (54 failed plans on E4L9, was 3). A still-locked link is now usable, and costs no lock penalty, from the search's start node when the lock is the sector the bot stands in (`astarStartSect`, the player's `cursectnum`); the follower does not start a detour for that sector either.

Against the previous commit, 2 seeds: failed goals 799 → 724 (E4L8 −44, E4L6 −26), E4L9 failed plans 3 and 2 → 0 and 2, stuck events 1.58 → 1.57 per bot-minute, stranded 2.46 → 2.50 s (E1L4 region 540 in one seed), the rest within noise. `determinism.sh` identical on E4L8, E3L6, E4L9 and E1L1.

### Swimming over a rise; walks that end under a ledge (2026-12-09)

Swimming, clipmove keeps the eye `PLAYER_STEP_HEIGHT` (20 units) above the floor of a sector it moves into when that floor is higher than the current one, and a swimmer rests 15 units off the bottom. The follower held the eye 24 ± 16 units over the target node's floor, so it could sit 8 units over it and press against the edge of a raised passage (E3L3 176 → 66, a tunnel 20 units up; E1L4 63 → 49, 75 → 424; E2L9 140 → 139; E3L11 61 → 49): 122 of 135 swim stuck events in those maps had the eye under 20 units over the target floor. It now swims up whenever the eye is under 24 units over it.

Node heights come from getzrange with the clip radius (163), and pushmove leaves a node 160 units from a wall, so a node beside a higher floor takes that floor's height, while clipmove keeps a walking player 164 units from a wall it cannot step over, just out of reach of it. The walk sweep stops there too, on the low floor, and was accepted because it ended in B's sector (E3L1 241: water nodes "walked" 70 units up to the edge of ramp 309, 33 stuck events at the node; E4L4 117: level links between nodes held 28 units up by vent 116's lip). A walk that ends more than a step under B now fails (`NAVFAIL_UNDER`, "under-ledge" in `bot_nav_why`), and like a walk the replica cannot climb, it is tried as a jump: on E3L1 77 walks from the water became 74 jumps. No map's main component changed.

Against the previous commit, 2 seeds: stuck events 1.57 → 1.36 per bot-minute (swim 173 → 38, at a node at the wrong height 198 → 4, final approach blocked 165 → 134; jump 234 → 256 with the new jump links), stranded 2.50 → 2.21 s, kills 4.68 → 4.78 per bot-minute; repaths 2.53 → 2.85 (E3L1: bots in the water at wall 1522 now repath where they used to stick, from start nodes on the ramp's edge that stand 21 units over them, which node sampling still makes: a follow-up). `determinism.sh` identical on E3L1, E3L3, E4L4 and E2L9.

### Crawl-space mouths; door shocks where their actor puts them (2026-12-09)

A crouching eye rests 18 units over the floor, under clipmove's floor distance (20), and cliptestsector refuses a move into a sector whose floor is higher than the current one when the eye is that low. A crouching bot therefore cannot enter any raised crawl space: on E4L3 it pressed against vent 326's mouth from sector 187 (link-CROUCH was the third biggest stuck cause, 176 events). The follower now holds crouch on a crouch link only once it stands in the node's sector, or while its own floor is no lower than that sector's floor under it. At the mouth of a raised crawl space it stands, steps in, then crouches.

DOORSHOCK sprites (pic 160) block players, and every tick their actor puts them on the floor of their door sector with a height that follows the door's gap. The build saw them where the map places them, so walk tests were blocked by shocks hanging where none stands in play, and passed where one stands. `Nav_OpenDoors` now places each one as its actor would (`Nav_PlaceDoorShocks`), and `Nav_RestoreWorld` puts them back. Links changed only on E2L1, E2L5, E2L6 and E4L1; no main component changed.

Against the previous commit, 2 seeds: stuck events 1.36 → 1.24 per bot-minute (crouch links 176 → 62, jump 256 → 234, door 150 → 148; door-shock clip events in seed 1, 32 → 10), stranded 2.21 → 2.30 s (E3L6 region 103 and E2L5 region 186, both within the spread of earlier sweeps), kills 4.78 → 4.69 per bot-minute. Failed plans on E4L6 rose from 8 to 168: bots behind remote door 304 cannot press its switch (sprite 27), which sits 4 to 12 units over the floor, below all three of a standing player's Use probes. The same failures appear in an older sweep (49 in osD seed 2); which seed shows them depends on whether a bot ends up behind the door. A follow-up. `determinism.sh` identical on E4L3, E2L9, E2L5, E2L6 and E4L1.

### Switches out of Use's reach (2026-12-09)

Use finds a wall switch in 2D at any height, but neartag treats a sprite switch as a face (try_facespr_intersect): a probe finds it only at a height within the sprite. P_CheckSectors probes at the eye and 8 and 16 units under it, so a standing player reaches from about 40 down to 24 units over the floor, a crouching one from 18 down to 2. Two switch detours failed on this:
- E4L6 door 304's switch, sprite 27, sits 4 to 12 units over the floor, under all three of a standing bot's probes. Bots pressed it for 30 seconds, gave up and planned around the door (168 failed plans over two seeds).
- E4L11 door 305's switch, DIPSWITCH sprite 514, is buried under a crater's raised floor (sectors 209-212, 216 and 217 rise 64 units until their C-9 charges, hitag 69, go off), and the bots that spawn in that region (component 79) walked to it again and again.

`Path_SwitchUseReach` compares the sprite's height span (`spriteheightofs`) with those bands, over the floor as it is now. A switch that Use cannot reach from its stand node no longer counts as live (`Path_SwitchLive`, used by `Path_SwitchOpens`, `Path_HasLiveSwitch` and the switch picker), so A* plans around its door. A switch only a crouching player reaches is pressed crouching: the bot holds crouch at the switch and presses once its lowest probe is down to the sprite.

Against the previous commit, 2 seeds: E4L6 failed plans 168 → 10, switch detour give-ups 133 → 79, stuck events 1.24 → 1.21 per bot-minute, items picked 11,826 → 11,997; the rest within noise. E4L11's failed plans rose (53 → 148): the bots cut off behind door 305 no longer walk to its buried switch, and their plans to the rest of the map fail instead. Getting them out needs a detour that sets off the crater's charges first, then presses the switch (a follow-up). `determinism.sh` identical on E4L6, E4L11, E2L5 and E1L1.

### Nodes beside ledges: tried, not adopted (2026-12-09)

pushmove leaves a node 160 units from a wall, inside getzrange's radius (163), so a node beside a ledge too high to step onto takes the ledge's height, while clipmove keeps a player walking up to the ledge 164 units from it, on the floor below. Bots on the low floor then had start nodes that stand over them (the E3L1 repaths of the section above). Three fixes were measured on all maps, 2 seeds each, against the previous commit:
- Re-sampling such a node's height just inside the radius (159) put it on the low floor, but the link test still starts the replica at the node's spot, where it stands on the ledge: walks up 24 units appeared (E4L9 147 → 148) and bots stuck against them. Stuck events 1.21 → 1.80 per bot-minute, repaths 2.83 → 5.46.
- Moving such a node 4 units further out (pushmove with walldist 168) dropped real nodes: in a strip narrower than two radii between ledges (E4L4 367, 186), getzrange always sees a ledge, and a player who walks in from it crosses at the ledge's height. Main components shrank by up to 1,363 nodes.
- Keeping the ledge-height node and adding a second one 4 units out on the low floor (6,844 more nodes) changed nothing measurable: stuck events 1.21 → 1.24, repaths 2.83 → 2.76, stranded 2.29 → 2.25 s, all within the spread of the seeds; E3L1's repaths stayed the same.

None was kept. The ledge-height nodes are right for a player coming off the ledge, and the jump links up to the ledge already start from nodes on the low floor further out.

### Gates, detours with no way, and a check that the build restores the world (2026-12-09)

An ST30 bridge normally rests across a gap and turns out of the way; the graph is built with it at rest, and a bot goes to its switch to turn it back. On E2L5 the island (sector 186) is closed off by bridges 159 and 160, whose rest position leaves no room under the ceiling: they are gates that block the way until a switch turns them out, so the island had no way out and the bots that spawned there were stranded (about 10 s per bot-minute on that map). `Nav_FindGates` marks a group of bridges (one activator lotag, else one SE hitag) as gates when every member can turn and has under 8 units between its rest floor (the SE's T4) and its ceiling. The build turns gates out (`Nav_TurnGatesOut`: walls at the out angle, floor at the SE's z), `Nav_MarkBridgeSweeps` puts the links a gate blocks at rest in `linkSwing`, and at run time a gate is in the way until its SE's extra is 1 (turned out), so A* plans the same switch detour as for a bridge to turn back. Five maps have gates: E1L2, E2L2, E2L3, E2L5 and E4L2. A group that mixes a gate with an ordinary bridge (E1L2 251, E1L3 3) is not handled.

A switch detour whose plan searched the graph and found no way to the switch (or to the card it needs) kept trying for its full 30 seconds (E4L11: switch 2 for door 228, behind locked doors). `BotPath_Plan` now records that case (`noWay`, unlike a plan that failed for lack of a start node), and the detour gives up at once, as it does on a timeout: the sector is given up for 60 seconds and the next detour waits 10. About 39 detours per seed now end this way.

The build changes the world while it tests links (doors opened, lifts moved, gates turned out) and must put it all back on every peer. `BotNav_BuildForMap` now copies every sector, wall and sprite before the build and compares them afterwards, logging any difference as an error. Its first run found a bug in the gate code: `Nav_OpenDoors` emptied the list of saved sectors, so the gates' floors were not put back. Both seeds now log no difference on any map.

Against the previous commit, 2 seeds: stranded 2.29 → 2.02 s per bot-minute (E2L5 −9.85, E3L6 −1.56, E1L3 −1.29; E1L4 +1.43, with the same failed plans in both, so by chance), failed goals 696 → 540 (E4L1 −65, E3L6 −34, E1L2 −24, E2L5 −18), stuck events 1.21 → 1.22 per bot-minute, stuck time 9.19 → 8.92 s, item reach 82.6 → 82.8 %; the rest within noise. `determinism.sh` identical on E2L5, E4L1, E2L2 and E1L1.

### Blowing E4L11's crater open with a pipebomb (2026-12-09)

On E4L11, bots that spawn behind door 305 (component 79, about 3,400 nodes) have one way out: the teleporter behind that door. Its switch, DIPSWITCH sprite 514, is buried in a rock: sectors 209-217 carry SE13s with hitag 69 at angle 512, so each one only raises its floor, to 76 units over the floor of sector 372 around it. Four cracks on the rock (CRACK1-4, sprites 354-357) need an explosive. The region has pipebombs and no RPG. Getting a bot out took a chain of fixes:
- **The switch's stand node.** It was chosen by height from the sealed floor, so it went to the rock's rim (sector 211). Even blown open, that floor is 52 units over the switch, so the switch never counted as live and A* called the door "locked-spent". A sprite switch now stands at one of its 16 nearest nodes from whose floor Use reaches the sprite, upright if one will do (`Nav_SpriteUseReach`).
- **Lock reach.** A sealed breakable no longer counts as a wall when deciding whether a lock's switch is far, as long as it has a trigger that can be set off (`Nav_BreakHasTrigger`; the break triggers are now indexed first).
- **Detours.** A* may cross sealed breakables on a switch detour. The follower starts a blast whenever the next link is one, on a detour too (`Path_StartBlast`, split out of the follower).
- **Pipebombs.** A bot with no RPG may blow a crack with a thrown pipebomb.
  - It throws from 1,024 to 1,536 units away with a short press. On level ground the bomb rolls to about 1,270 units, and it must stop in sight of the crack (`Path_PipebombThrowOk`).
  - It runs as soon as the bomb leaves its hand; the game hands it the detonator.
  - It goes to the cheapest node out of the blast of the bomb and of every crack and visible charge of that breakable: beyond the radius plus 256, or out of their sight from 8 and from 40 units over the floor. The nodes a step away must be out of their sight too (`Path_PipebombSafeAt`).
  - It sets the bomb off only from that node.
  - A crack's own blast has a pipebomb's radius and sets off the other cracks a few ticks later, so once the target is gone the bot holds still for a second.

Each of these showed up in a test run:
- Bots jump onto the sealed rock through sector 211. Its floor is raised only 12 units there, so it does not count as shut.
- A bot stopped at the rock's edge with its centre over the drop, and from there saw a bomb that the edge node did not see.
- A bot set off its bomb while falling off the rock, out of sight for a moment.
- A bot that walked on to the switch was killed by the next crack.

`PLANCUT` lines now follow every failed plan. `plancut.py --across` counts those of bots in another component than their goal.

Against the previous commit, 2 seeds:
- **E4L11:** failed goals 62 → 2, rooms visited 82.6 → 89.0 %, failed plans of bots cut off from their goal 56 → 0.
- **Failed goals, all maps:** 540 → 429 (E4L11 −60, E3L1 −42, E3L6 −14; E4L3 +16).
- **Failed plans:** of bots in another component than their goal 129 → 78; within one component 386 → 325.
- **Stuck events and items:** stuck events 1.22 → 1.22 per bot-minute, items picked 11,990 → 12,116.
- **Stranded time:** 2.02 → 2.08 s per bot-minute (E4L7, E3L6, E1L3). Per bot it moves both ways between seeds, and E4L7's second seed is the same match in both runs, so it is chance.
- **Pipebomb blasts:** 7 in the two sweeps (E4L11 3, E3L1 2, E3L6 2).

`determinism.sh` gave identical traces and reports on E4L11, E1L1, E2L8 and E3L6.

### Bots shut in behind locked doors patrol what they can reach (2026-12-09)

On E2L6, sector 324 holds a spawn in a region of about 1,535 nodes. Its exits are two locked doors: 319/320 (switch sprite 601 in sector 20) and 215/216 (switch sprite 74 in sector 98). Both switches are outside the region, so the only way in is a drop from sector 111 or a jetpack flight from 205. `DukeBot_ChoosePatrol` picked random spots across the whole map, so a bot spawned there planned, failed, waited a second, and tried again: `PLANCUT` blamed `locked-far` 319/320/215/216 for most of E2L6's failed plans.

- `BotPath_CostFieldComplete()` says whether the last cost field ran out of nodes rather than budget. When it did, a node it did not reach cannot be reached now.
- When the last plan found no way (`noWay`), the patrol chooser builds a cost field. If the field is complete, the chooser scores a spread of 32 reached nodes, plus the reached secrets while exploring. It keeps doing so for 30 seconds (`confinedUntil`). When someone opens a door, the field no longer fits in its budget and the bot patrols the whole map again.

First measurement: an earlier version had no 30-second hold and no secrets. Against the previous commit on E2L6, 2 seeds, it cut failed goals from 56 to 24 and failed plans from 48/62 to 25/21. Rooms visited came out at 81.3/69.2 % against 82.5/84.0 %. The 69.2 % is the lowest E2L6 has scored since the graph matured; the confined bot behaved the same in both runs, so it looks like chance.

**The committed version (7bf6748), checked afterwards:**
- **Determinism.** The determinism-reviewer found no hazards.
- **E2L6 against bf98a19, seeds 1-4** (`mapab.sh`):
  - Failed goals 55 → 19, items picked 222 → 234, stuck events 1.37 → 1.23 per bot-minute.
  - Rooms visited 83.4 → 80.5 %. Every seed but one was in the old range (85.4/82.5/84.1 against 81.5-85.7); seed 3 came out at 70.1 %.
- **Seed 3, replayed** with the largest unvisited rooms in the report (`exploreRooms.unseen`) and a `CONFINED` log line per confined pick:
  - The rooms nobody entered are E2L6's underwater area (sectors 281, 4, 5, 7, 280, surface 292), about 10 % of the map's area. It is reached only by diving from sectors 117/118/120, which hurt and which bots barely visit in any run.
  - No confined pick went near it. All of them were in the locked region (sectors 81, 95-97, 195, 205, 215/216, 282-286, 334, 336); E2L6 also has a second small one, sectors 11-13, 337 nodes.
  - So E2L6's room score is two-valued: it depends on whether some bot happens to wander into the water.
- **Next:** bots should go for rooms they have never been in on purpose, not by the chance of a random node landing there.
- **Reviewer's note:** on maps whose main area fits in one cost field (under 20,000 nodes), a bot in the main area whose plan failed also patrols this way for 30 s. Its candidates are then still the whole area it can reach.

Next targets after that:
- **Time stuck.** It has not moved: 8.9 s per bot-minute, while stuck events fell from 3.59 to 1.22 since 2026-12-08, so the stucks that remain last longer.
- **The other locked regions:** E4L4 142/148, E4L3 166/150/20, E1L4 32/44/540 (locked-spent), E1L3 (374 break-notrigger, 217/218, 233).
- **Open questions for the user:** whether E4L7's river (217) can be climbed out of onto 216; whether E1L5's pit 227 has an exit besides remote door 360; whether the starting rooms E2L1 4/18, E1L3 310/378 and E1L4 64 have a real exit.

### Switches Use cannot reach, and locks whose switches are behind other locks (2026-12-09)

Some doors open from a switch no node stands in front of, and some locks have every switch behind another lock. Bots planned around both or retried their detours for 30 seconds.
- **Switches in a niche.** E2L2's door 99 opens at switch 290, a dip switch set in a slot in room 241 that no node stands close enough to press. When no node within reach works, `Nav_SwitchStandFar` looks a few sectors further out for a node from which Use finds the switch (`Nav_UseFinds`, the game's own neartag at the eye and 8 and 16 units under it, tried around the node). If none works and the switch is one a bullet flips (`Nav_ShootableSwitch`: CheckShootSwitchTile's tiles, with CSTAT_SPRITE_BLOCK_HITSCAN), a node from which a hitscan hits it (`Nav_ShotHits`) will do. The switch is then marked `shoot`. At that node the bot faces the switch and fires one shot a second with its fan weapon until the door moves; an enemy in sight comes first. At a far switch the bot aims from where it stands and presses only once its angle is within the sprite's half width (`try_facespr_intersect`), or within half the wall's length.
- **Lock reach at the build runs in rounds.** `Nav_IndexLockReach` decides which locked links are "far" (no switch for the lock reached without passing a far lock). Locks that are open at the start are passable, and so are links leaving a lock's own sector. A lock whose switch is reached only through another lock counts once that lock counts, over up to 4 rounds. A switch never counts through its own lock unless the bot starts inside it: E2L6's switch 3 stands behind door 312, which a touchplate elsewhere opens, and the first version called 312 reachable through itself. Far links: E2L6 793 → 356, E2L2 1,672 → 1,036, E4L3 1,017 → 980, E4L8 17,467 → 772.
- **Inner locks.** When every switch for a lock is behind other shut locks (`Path_PickUnlockSwitch` returns -2), or a detour finds no way to its switch, `Path_InnerLock` plans ordinary trips to the 3 nearest switches, through locks but not through the one being opened (`astarAvoidSect`). The first trip that arrives names the first shut lock on its way, and the bot detours to that lock's switch first; with no lock on the way it goes straight to that switch, which the detour's cost check could not price within its budget. Such a rescue is never chained: a rescue detour that finds no way gives up (`detourRescue`; E3L6's doors 7 and 10 each have their switches behind the other).
- **Plans that never reach the goal.** A* returns a path to the closest node when its open set empties. `BotPath_Plan` now sets `unreached` when that happens without the budget running out, and a detour treats it as no way instead of waiting at the closest node for 30 seconds.
- **The stuck split.** Seconds at a detour's switch now count as `door`, not `noplan` or `path` (`switchWaitLast`).
- **The explore metric** leaves out the area behind locks that nothing opens in a match without monsters (`exploreLocked`: E2L3's doors 195 and 199, 77 % of its area, open only by script or a monster's death; E2L7, E2L8 and E1L3 lose 3-34 %). Rooms and coverage are therefore not comparable with earlier reports on those 10 maps.

Against c03653c, all 41 maps, 2 seeds:
- **Detours:** give-ups 105 → 93, of which timeouts 48 → 34. E3L6's give-ups 48 → 17, its failed goals −21.
- **Inner-lock rescues:** 50 to a lock first, 19 straight to a switch found by the full search, on 15 maps. The most common is E2L6 door 312, via lock 128 (14 times).
- **Failed goals:** 294 → 284. **Failed plans:** 528 → 523.
- **Rooms visited**, on the 31 maps the metric change does not touch: 80.8 → 80.0 %, coverage 54.4 → 54.7 %: no change beyond seed noise.
- **Stuck events:** 1.23 → 1.31 per bot-minute, stuck time 8.71 → 9.00 s. Most of it is bots using routes that were shut before:
  - On E2L2, bots jump onto the SE31 floors of doors 99 and 100 while they are still moving: 10/5 → 17/16 events.
  - On E4L3, lock 150 is now in reach, but it opens with a dip-switch combination (lotag 334, four switches in sector 149), and bots pressed one switch for 30 seconds, flipping it each time.
- **Stranded time:** 2.03 → 2.13 s per bot-minute, nearly all on E3L6 (+2.88). Its stranded sectors (96-103, 25-28) form a spawn region with no links in or out, and the graph is identical in both builds, so the time depends only on who spawns there.
- **Max think time:** 396 → 346 µs.

`determinism.sh` identical on E1L1, E2L4, E4L2, E2L2, E2L6, E3L6 and E4L3; the determinism-reviewer found no hazards.

Switch combinations next: `tools/bottest/dipswitch.py` lists 27 groups of dip, tech and alien switches on 13 maps. A press toggles one switch and fires the lotag only when every other switch of the group shows the picture its hitag asks for, so a group with k switches out of place takes k presses, the last on one of them. Six of the groups open locks (E1L2 243, E4L1 201 and 205, E4L3 334, E4L8 8788, E4L11 12).

### Switch combinations (2026-12-09)

A dip, tech or alien switch sharing its lotag with others is part of a combination. In activateswitch, a press toggles the pressed switch and fires the lotag only when every other switch of the group shows the picture its hitag asks for (0 the first picture, 1 the next). The pressed switch's own picture does not count. So a group with k switches out of place takes k presses, the last of them on one of those k, and a press on a switch already in place puts it out of place. Bots treated every switch with the lock's lotag as a way in: on E4L3, lock 150 (four dip switches in sector 149, lotag 334) drew detours that pressed one switch for 30 seconds, flipping it each time. `tools/bottest/dipswitch.py` lists the 27 groups on 13 maps; six open locks (E1L2 243, E4L1 201 and 205, E4L3 334, E4L8 8788, E4L11 12), the rest remote doors, movers and lights.

- **The build** gathers each group's members (`Nav_IndexCombos`): walls, then sprites in the default status list, the ones activateswitch counts, with the nav switch of each (none if it has no node to stand on).
- **Which switch to press** (`Path_ComboPressOk`, used by `Path_SwitchOpens` and so by every switch picker): while any member is out of place, only a member out of place; with none, any. Never while a member out of place has no node to stand on or Use cannot reach it, so A* then plans around the lock. A member whose hitag is neither 0 nor 1 can never be in place: it goes last, and two of them make the group unsolvable.
- **The detour moves on.** Once its switch is in place (pressed by the bot or by someone else) while another is not, the detour picks the next member out of place, with 30 more seconds for the walk (`COMBO` log line).
- **Two bots at one switch.** Every bot's input for a tick is made before any of it runs, so two bots pressing one toggling switch in the same tick undo each other, and then keep pressing in step. That holds for a lock's own switch as well. `Path_ClaimSwitchUse` lets one bot press or shoot from a stand node's sector at a time (8 ticks), as `Path_ClaimDoorUse` does for doors; a bot's own claim does not stop it.

Checked on the maps with combinations, 2 seeds:
- **E4L3:** lock 150 now opens in both seeds (one `COMBO` step, then `DETOUR-OPEN`); before, both seeds timed out at it twice.
- **E2L11:** a bot set two of the four switches for lotag 7654 and was killed four times on the way to the third, so that detour timed out.
- **All 41 maps** (2 seeds, against the build before): stuck events 1.31 → 1.30 per bot-minute, E4L3 −0.61. Time a bot stands at a detour's switch now counts as door in the stuck split (door +0.30, path −0.36 stuck s/bot-min). Every other headline number moved within noise.

`determinism.sh` identical on E1L1, E2L4, E4L2, E4L3, E2L11 and E4L1; the determinism-reviewer found no hazards. The reviewer noted that a press the Use safety vetoes keeps its switch claim for its 8 ticks; that is harmless.

### What the dumb stuck seconds were: waiting on taken items (2026-12-09)

With `bot_debug 1`, every stuck second counted as noplan, noway or path now logs a `STUCKW` line: what the bot was after (item, roam spot, player, detour, blast) and the state of its plan. `tools/bottest/stuckwhy.py` groups them. On E2L6 and E3L1, 48% of these seconds were bots standing on the spot of an item someone had taken, waiting for it to come back: `DukeBot_ChooseItem` took any taken item due back within 20 s, however short the walk, and a bot that arrived waited out the rest. A bot standing still for 15 s is an easy target and does nothing else.

- **The choice:** a taken item counts only if it is back about when the bot gets there: its respawn time may exceed the trip by at most 3 s, or 6 s for items worth 100 or more (`DukeBot_RespawnSlack`).
- **On arrival:** a bot whose item is still more than that slack plus 2 s away lets it go.

All 41 maps, 2 seeds, against the build before:

| metric | before | after |
|---|---|---|
| stuck s /bot-min | 8.96 | 5.66 |
| of which noplan | 3.17 | 0.67 |
| of which fight | 2.29 | 1.60 |
| items picked | 11,964 | 13,134 |
| kills /bot-min | 4.75 | 4.98 |
| speed u/s | 3,025 | 3,245 |
| rooms visited % | 79.3 | 80.1 |

Fight stuck time fell too: bots waiting on an item fought from where they stood. Secrets found moved by −4, within the ±6 noise. `determinism.sh` identical on E1L1, E2L4, E4L2 and E2L6; the determinism-reviewer found no hazards. What is left of the dumb seconds is mostly path following (70%): bots on a path that gets nowhere (E4L11 206 and 111, E1L1 269), then short respawn waits (15%) and partial paths (11%).

### Bots that stood still: double doors, crawl-space doors, fans and warps (2026-12-09)

The `STUCKW` lines pointed at a handful of spots where bots stood on a path for minutes. Each turned out to be a general fault.

- **Double doors given up one panel at a time.** A bot that fails to open a locked door gives up on that door's sector for a while (`giveUpSect`). E2L6's double door is two sectors with one lock (215 and 216, lotag 66). A bot that gave up on one panel planned through the other, failed there, and went back. The give-up now covers every sector with the same lock lotag (`Path_GaveUpOn`). E2L6 sectors 215/216: 27 and 20 dumb stuck seconds (2 seeds) → 1 and 1.
- **Ceiling doors in crawl spaces.** An ST20 door opens only up to the nearest neighbouring ceiling above its floor (`nextsectorneighborz`). In a crawl space that is lower than the 44 units the follower took as open. So bots saw the open door as shut and pressed Use again, which shuts it (lotag bit 0x8000 toggles), over and over. There are 119 such doors on 33 maps. A ceiling door now counts as open once its headroom reaches that neighbouring ceiling (`Path_HeightDoorLow`). E4L11 sector 111: 77 and 88 dumb seconds → 0 and 6. On the four maps with the most such doors, path stuck time fell from 4.87 to 3.70 s/bot-min.
- **Fans and vent covers underfoot.** A fan lying flat over a pit is a floor (E4L11 206 and 208). The graph is built as if fans were broken, and the probe that finds a fan in the way looks only ahead, never down. A bot standing on a blocking fan (`p->spritebridge`, `p->sbs`) whose next waypoint is 24 or more units below now shoots it. It aims as steeply as a player can look down (the aim code fires only once lined up) and crouches, so the shot meets the fan closer to its feet. Vent grates and panels that break at any hit (GRATE1, PANNEL1-3, CIRCLEPANNEL) count as fans too (`Path_IsFan`); E1L1's vent has a panel over its warp.
- **Warps you fall into.** Within 163 units of an edge, getzrange holds a player up on the floor beside it.
  - E1L1's roof vent (269): bots steered at the warp sector's node nearest the edge and stood at the lip.
  - E4L11's shaft (206) and E2L9's pit (82): the warp's start nodes are on the pit floor, under the warp, so the link is a jump-up warp. Bots at the rim pressed jump, landed on the rim again, and the time in the air counted as falling to the warp, so no stuck event ever fired.

  Now a bot in the warp sector held up above the start node steers for the SE7 itself. Jump is pressed only from the start node's floor, and only a real fall (the floor more than 64 units below) counts as progress. E1L1 269: 71 and 91 dumb seconds → 0 and 0. E4L11 206: 20 and 19 → 0 on four seeds. E2L9 82: 23 and 55 → 0 and 1.

All 41 maps, 2 seeds, against the build before (a8760fa):

| metric | before | after |
|---|---|---|
| stuck s /bot-min | 5.66 | 5.37 |
| of which path | 2.88 | 2.55 |
| of which door | 0.26 | 0.21 |
| stuck events /bot-min | 1.28 | 1.29 |
| items picked | 13,134 | 13,164 |
| kills /bot-min | 4.98 | 4.98 |
| rooms visited % | 80.1 | 80.4 |

Stranded time rose on E2L11 and E4L8 by chance, not because of these changes. On E2L11 a bot spawned in sector 65, a crawl-space cubby behind ceiling door 66. There, the run-time walk test (`BotNav_CanWalkTo`, done standing) always fails for headroom. So the start node fell back to the nearest node, a dead one with no links out, and every plan failed. The graph is the same as before; the next change fixes it.

`determinism.sh` identical on E1L1, E2L4, E4L2, E4L11 and E2L6; the determinism-reviewer found no hazards. `stuckwhy.py` now counts a bot re-arriving at a taken item it cannot stand on (an item by a wall) as a respawn wait, not path following.

### Walks that end a step under their target; the start node in a crawl space (2026-12-09)

- **A stair front.** E2L7 sector 125 is a room whose floor runs along a stair: steps 86-90, each 8 units above the last, the first 8 units over the room. The nodes in 125 along the stair front take the steps' heights (24 and 32 units up), as nodes beside a ledge do (above). The walk test let a walk end up to `PLAYER_STEP_HEIGHT` + 4 units (24) under its target. So the room's floor got walk links to front nodes exactly 24 units up, which no player can make. Bots followed them into the riser, took the node as reached within the 28-unit height tolerance, met the next node 32 units up, and replanned. Each bot did this 25 to 31 seconds per match. A walk now fails when it ends more than a step (20 units) under its target, and is tried as a jump like any other walk under a ledge. E2L7 125: 31 and 25 stuck seconds (2 seeds) → 0 and 0; repaths there 61 and 47 → 0 and 0.
- **Tried first, not kept:** counting a jump's landing as reached only within 8 units of its floor. It did not change E2L7, whose links were walks. On E4L6 it left bots waiting under node 4160/4161: that node stands on a crate (sprite 311) lying on conveyor 32, which carries the crate away. Jump stuck events on eight maps rose from 48 to 80.
- **The start node in a crawl space.** The run-time walk test (`BotNav_CanWalkTo`) walked standing, so a bot in a crawl space found no node it could reach: E2L11's cubby 65, behind ceiling door 66, where a bot spawned and planned from a dead node for the whole match. A walk that fails for headroom is now tried again crouched. E2L11: stranded 2.01 s/bot-min → 0, failed goals 22 → 0.

All 41 maps, 2 seeds, against the build before (b697761):

| metric | before | after |
|---|---|---|
| stuck s /bot-min | 5.37 | 5.22 |
| of which path | 2.55 | 2.46 |
| of which noway | 0.07 | 0.02 |
| stuck events /bot-min | 1.29 | 1.20 |
| repaths /bot-min | 2.98 | 2.69 |
| stranded s /bot-min | 2.15 | 2.08 |
| goals failed | 343 | 265 |
| kills /bot-min | 4.98 | 5.05 |
| rooms visited % | 80.4 | 80.6 |

Walk links fell by 5,956 and jump links rose by 990 on seed 1's maps. Jump stuck events rose from 252 to 268; door stuck events fell from 166 to 130. Main components are the same except on E3L4, where one node of crawl space 94 lost its only link out to 95. The other two nodes there still link through. E1L5's stranded time rose by chance (+2.1 s/bot-min): bots that fall into pit 227 stay there, and how many fall in varies by seed (one bot spent 6,360 ticks there on seed 2 before this change).

`determinism.sh` identical on E1L1, E2L4, E4L2, E2L7, E2L11 and E3L4; the determinism-reviewer found no hazards.

### Props, items out of reach, a breakable that hid a door, and locked doors whose own walls are the switches (2026-12-09)

- **Props.** `clipmove` keeps a player out of a blocking face sprite's square (half-size clipdist × 4 + walldist) while the eye is in the sprite's height band, widened by the step height under it. It stops only crossings into the square: from inside, a walk out passes. Nodes were sampled inside such squares, and `Nav_TryPair` copied each walk out back in without testing it, so bots walked into pods, chairs and hydrants and pushed against them. The build now lists the solid props once (blocking face sprites that are not players or monsters, `Nav_ListProps`) and samples no node whose eye would stand inside one (`Nav_InsideProp`). E2L4's pod 714: STUCK lines in sector 364, 42 → 0 (2 seeds).
- **Items out of reach above.** A player takes an item within RETRIEVEDISTANCE (844) in `A_FindPlayer`'s measure, |dx| + |dy| + |eye z − item z + 28 units| / 16. An item more than about 55 units over a standing player's floor is out of reach. `BotNav_ItemNode` gives the item's node only when its floor is within that height. Bots no longer stand under E4L6's RPG ammo, on a shelf 132 units over sector 39. Item reach fell from 84.1 % to 83.3 %: items like that one now count as unreachable.
- **Items on moving floors.** An SE31 carries the sprites in its sector with its floor. The build stands one-shot rooms at their final heights and two-state doors open, so the reach count and the nav dump now place an item where its floor stands in the graph (`Nav_ItemArrivedPos`). Without this, the height rule dropped E2L10 from 60 to 36 reachable items (ammo on floors that move 48 to 570 units, also E2L3 71 and E1L5 112 and 114). At run time a bot sees the item where it is.
- **A breakable that hid a door.** A link records one door. When it started inside a breakable sector, the breakable took the link, although the bot already stands in it and a breakable you stand in is open. E3L2: links from blown-open room 117 through locked swing door 118 never saw the door shut. Now a breakable the link starts in yields to a door on the way out. E3L2's stuck events fell by 1.6 per bot-minute and its pickups rose by 76 (2 seeds).
- **Dip switches behind a can.** E3L6's dip switches 172 and 177 sit low on the wall behind a blocking can (CANWITHSOMETHING), whose clip box covers the floor in front of them. Their stand nodes are on the can's top, 37 units up, and a crouched bot's lowest Use probe meets the switch's top from there. The path code decided whether to crouch from the sector's floor under the can, found the switch in reach standing, and pressed upright over it until the detour timed out. It now decides from the floor the bot stands on (`actor[].floorz`, a sprite's top included).
- **Locked doors whose own walls are the switches.** A locked sector holds an ACTIVATORLOCKED (the lock's lotag) and may hold a plain ACTIVATOR too. The build took the first activator's closest switch as the door's switch. P_CheckSectors does nothing when Use's probe meets a locked sector, and a door-tile wall between a room and the locked door meets it beyond the wall. E3L6's doors 120-125 open from their own door-tile walls (lotag 3445), which work only once a switch with the lock's lotag (6166) has freed all five. E1L3's split doors 20-22 are the same (37 and 38). The build now skips, for a plain activator, wall switches into a locked sector. The detour goes to the lock's switch, and the bot then opens the freed door with Use as any other.
- **Tried, not kept:** looking further away for a sprite switch's stand node when no node nearby lets Use reach it. 17 switches on 5 maps got a node from which Use or a shot was checked to work, but about 30 sprite switches on 9 maps lost their stand node, among them the switches of E4L8's, E4L10's and E4L11's remote doors.
- **Logs.** `STUCKW` lines now come for door seconds too, and `stuckwhy.py --door` groups them by detour.

All 41 maps, 2 seeds, against the build before (ddc3060), without the last two fixes:

| metric | before | after |
|---|---|---|
| stuck s /bot-min | 5.22 | 5.21 |
| of which path | 2.46 | 2.36 |
| of which door | 0.24 | 0.31 |
| stuck events /bot-min | 1.20 | 1.13 |
| repaths /bot-min | 2.69 | 2.37 |
| stranded s /bot-min | 2.08 | 1.99 |
| items picked | 13,060 | 13,184 |
| goals failed | 265 | 257 |
| kills /bot-min | 5.05 | 4.99 |
| item reach % | 84.1 | 83.3 |

Door seconds rose on E3L6, from the two puzzles above, which more bots met by chance. The last two fixes, E3L6 and E1L3, 4 seeds each:

| metric | before | after |
|---|---|---|
| stuck s /bot-min | 9.66 | 5.67 |
| of which door | 2.84 | 0.05 |
| of which fight | 2.37 | 1.14 |
| of which path | 3.88 | 3.87 |
| items picked | 486 | 530 |
| kills /bot-min | 3.70 | 3.75 |

A bot waiting at those switches with an enemy in sight counted as fighting, so fight seconds fell too.

`determinism.sh` identical on E1L1, E2L4, E4L2, E3L6, E1L3 and E3L2; the determinism-reviewer found no hazards.

### Walks back into a crawl space (2026-12-09)

`Nav_TryPair` copies a flat walk from A to B back as a walk from B to A without testing it. That is wrong where B is a crawl space and A is not: walking out of one passes, walking in fails, and a crouch is what gets in. E4L3's sector 157 is 28 units high, beside sector 158; the walk out was copied back in, and bots walked upright into its mouth until the stuck check gave up. A walk between a crawl node and a standing node is now never copied: the way in is tested on its own and becomes a crouch link.

All 41 maps, 2 seeds, against 043b258:

| metric | before | after |
|---|---|---|
| stuck s /bot-min | 5.04 | 4.91 |
| of which noplan | 0.78 | 0.70 |
| of which path | 2.36 | 2.31 |
| stuck events /bot-min | 1.14 | 1.12 |
| repaths /bot-min | 2.43 | 2.21 |
| stranded s /bot-min | 2.02 | 2.02 |
| items picked | 13,220 | 13,352 |
| failed plans (same / other component) | 180 / 70 | 172 / 62 |

STUCK lines in sectors 157 and 158: E4L3 74 → 7, all maps 122 → 46. The main component lost a few nodes on three maps that only the untested walks had joined (E1L4 −10, E4L9 −7, E2L3 −1). E1L3's stranded time rose by 1.8 s/bot-min with its graph unchanged (bots that fall into its traps vary by match); its failed plans within one component fell from 10 to 0.

`determinism.sh` identical on E1L1, E2L4, E4L2, E4L3 and E1L4; the determinism-reviewer found no hazards.

### Jumps that only passed from inside clipmove's wall distance (2026-12-09)

Bots kept jumping short of E4L3's ledge at sector 47 (84 units up): 29 failed jumps there over 2 seeds. The build's jump test passed from node 8016, 163 units from the ledge wall. pushmove leaves nodes anywhere from 160 to 164 units from a wall (it pushes only within walldist−4), while clipmove keeps a moving player 164 away. clipmove also ignores a wall's line for a move that starts on or behind it, so from 163 the simulated box slipped 80 units toward the wall in one tick. getzrange then saw the ledge's floor and pulled the player up onto it. At runtime the bot stood at 165, where every moving player stops, and its eye peaked 1.1 units short. From 164 or more, even a perfectly settled eye peaks 0.4 units short: the ledge is just past a jump's reach.

The jump test (`Nav_TestJumpInner`) now starts where a moving player stands:

- **Away from walls.** The engine's pushmove, with walldist 169, moves the start to 165 or more from every wall that stops a player at that height. It looks at the walls of neighbouring sectors too and keeps the sector up to date. The walk sweep's `Nav_SweepStart` misses those walls, and it undoes a push that leaves the start sector. That is why it fixed one of the five E4L3 jumps and not the other four.
- **With the eye settled low.** The eye starts `NAV_EYE_SETTLE` (2 units) low, as the walk replay's does: the engine lets the eye rest up to 510 low (511 here at first, see 2026-12-09), and the bot that failed stood 1.35 units low.
- **On lines beside the straight one.** If the straight line fails, the jump is tried on the same line 16 units to either side. Nodes sit on a sampling grid. E2L4's ceiling door 369, 28 units up, leaves a player a gap 56 units wide between its side walls, and the grid put both nodes 4 units outside that gap. From a pushed-out start the straight line jumped into the end of a side wall. Bots on the old graph did get through that door (3 of 7 sent there with `bot_goto 374`, after 6 failed jumps), and without the side lines the 609 nodes behind it would have had no way in.

Graph changes over all 41 maps:

- **Jump links:** 254,735 → 254,682.
- **E3L8:** a 1,120-node region that bots could enter but not leave now has a way out (a 36-unit jump from sector 284 to 314).
- **E2L7 (+596 nodes) and E3L11 (+57):** regions that joined the main component the same way.
- **E3L7's vent 219 (13 nodes) left the main component.** It is 24 units high with its floor 24 units up, so clipmove lets a player in only with the eye at exactly one z. Bots had failed that jump 5 times over 2 seeds, aiming for an item in the vent.
- **Other losses:** 1 to 4 nodes each on E2L2, E3L1, E3L4 and E4L11.
- **Build time:** jump tests take 54 s against 37.5 s, summed over the 41 maps (4 runs at once on 4 cores), so about 0.4 s more per map load. Skipping the side lines when the straight jump never got a step over B's floor would have cut that, but it changed the graph on 25 maps: some side lines pass under a ceiling the straight line bumps.

All 41 maps, 2 seeds, against 1f5e854:

| metric | before | after |
|---|---|---|
| stuck s /bot-min | 4.91 | 4.90 |
| of which path | 2.31 | 2.24 |
| stuck events /bot-min | 1.12 | 1.10 |
| stranded s /bot-min | 2.02 | 1.92 |
| link-JUMP stuck events | 255 | 228 |
| secrets reachable | 140 | 142 |
| items picked | 13,352 | 13,310 |

Failed jumps on E4L3: 20 → 4 over these 2 seeds, and 66 → 10 over seeds 3 to 6. E4L8's stranded time rose on seeds 1 and 2 (bots that fell into the slime pool at sector 171 stayed all match) and fell on seeds 3 to 6 (mean 2,267 → 842 s). Its trap is the same in both graphs, so that is noise.

A walk replay started like this (pushed out by `Nav_SweepStart`) changed only 3 links on E4L6, so it was left as it is.

`determinism.sh` identical on E1L1, E2L4, E4L2, E4L3 and E3L8; the determinism-reviewer found no hazards.

### The browser build: watch the bots or play them (2026-12-09)

The game and the bots build to WebAssembly with Emscripten (`tools/web/build.sh`), and `platform/web/index.html` is a page that runs them. It is published as a private artifact, "Bot Arena". The page carries no game data. The player picks the shareware's `emulator.zip` (archive.org item `3dduke13SW`, unzipped in the browser) or a full `DUKE3D.GRP`, which also opens episodes 2-4. The page keeps the file in IndexedDB. The artifact viewer's security policy (`connect-src 'self'`) stops a page fetching from other sites, and archive.org sends no CORS headers, so the page cannot download the shareware itself.

- **Engine changes, all under `__EMSCRIPTEN__`:**
  - The game's own loops run under ASYNCIFY, and `handleevents` yields to the browser every 4 ms.
  - The timer uses `CLOCK_MONOTONIC`: `CLOCK_MONOTONIC_RAW` fails there and left garbage time, so the game hung after loading.
  - The window is not resizable. Otherwise SDL turned every CSS size change into a new video mode, and the software renderer crashed on small heights (phones in landscape).
  - Threads, OpenGL, codecs and the startup window are off.
- **Watch mode** (`bot_watch 1`, offline only) makes player 0 a bot as well, so the viewer watches a full match.
  - `bot_view` moves the camera between players and sets the overhead map.
  - With `bot_view auto 1` the camera follows the action: the killer 1.5 s after the viewed player dies; after 12 s without a fight in view, a bot that is fighting; after 30 s, the next player.
  - The top-down map shows each bot's planned route (`bot_path_show`) and, if asked, the nav graph (`bot_nav_show`).
  - The page's side panel says what the viewed bot is doing: fighting or hunting someone, going for an item, a switch detour, a wall blast, or roaming, with the waypoints left. This text comes from `web_status`.
- **Play mode** puts the player in as player 0 against the bots. There are keyboard and mouse controls (pointer lock on a click), and touch controls for phones: a move stick, a look area, and fire, jump, crouch, use, weapon, kick, medkit and map buttons. The touch input is added to `ControlInfo` and the button bits like a joystick (`Web_AddInput`). In a watch match, "Take over player 1" turns watch mode off mid-match.
- **Determinism.** The view code (`BotDebug_ViewTick`) changes only `screenpeek`, the local player's map zoom and, while watching offline, the local player's auto-aim. `bot_watch` and `bot_view` refuse to run in a netgame, and also in `autoexec.cfg` on a host or client (`g_netMode`). That file runs before the netgame is set up, while `numplayers` is still 1. A slot marked as a bot there would be handed to the first client to join (found by the determinism-reviewer). Turning watch mode off restores the player's auto-aim setting.
- **Checked:**
  - In headless Chromium, on all six shareware levels and E2L1 of the full version: nav builds took 4-9 s, and watch, map and paths worked.
  - Touch play on a phone profile (Pixel 7, landscape).
  - In the real artifact viewer: the WebAssembly starts, a 7-bot E1L1 match runs, and the file is still there after a reload.
  - Not checked: desktop pointer-lock play and iOS Safari.

### Pushing into walls: an eye that was not at rest; shallow water, tried and not adopted (2026-12-09)

"pushing-wall" was the largest stuck cause: about 300 events a seed (28%). Two causes explained most of the spots that repeat.

**The settled eye was one z unit too low (fixed).** `P_ProcessInput` eases the eye toward its height above the floor by half the gap each tick, and stops when that half, rounded away from zero, is under 256. So a low eye rests up to 510 units below its height, not 511. An eye 511 low is not at rest: it rises 256 in its next tick, before clipmove. Every replay meant to start from a worst-case low eye (`NAV_EYE_SETTLE`: the walk replay of rises over about 18 units, and the jump test) really tested an eye 255 low. E1L1's fire hydrant (sprite 215) is where this showed. getzrange stands a player on a blocking sprite's top anywhere in a square of walldist + clipdist × 4 around it, and the hydrant is 19 units high, so the graph has a plateau 584 units across at its top height. The walk replay onto it passed from 255 low, but bots stood 347 units low at its edge (`STUCK p7 pos 13659 61147`), and clipmove stopped them on the sprite's clip box. `NAV_EYE_SETTLE` is now 510.

Graph changes over all 41 maps: 1,165 walk links became 993 jumps where the rise is a full step; the rest are lost where neither works. The main component is unchanged on 39 maps. E4L2's crawl vent 155 (6 nodes) left it: its one remaining way in is a 36-unit jump from a node outside the main component. E4L9 gained 7 nodes in sector 57.

All 41 maps, 2 seeds, against 518e54c:

| metric | before | after |
|---|---|---|
| stuck s /bot-min | 4.90 | 4.84 |
| of which door | 0.21 | 0.16 |
| of which path | 2.24 | 2.19 |
| stuck events /bot-min | 1.10 | 1.06 |
| repaths /bot-min | 2.33 | 2.20 |
| stranded s /bot-min | 1.92 | 2.00 |
| link-JUMP stuck events | 228 | 206 |
| E1L1 stuck lines around the hydrant | 20 | 8 |

The stranded time moved on E4L7 (+3.9 s/bot-min) and E3L6 (+1.9) and the other way on E1L3 (−1.9); their traps are the same in both graphs.

**Shallow water (tried, not adopted).** About a third of the pushing-wall events, about 140 stuck events a seed of all kinds, were bots in shallow water (ST1, lotag 1) heading for a node on a higher floor in the next sector: E1L5 161 → 246, E1L3 459 → 434, E1L4 80 → 243, E4L4 188 → 172/173, E2L7 374 → 375 and others, ledges 8 to 12 units up. In shallow water the engine holds the eye about 17 units over the highest floor getzrange finds, which near a ledge is the ledge's. Before every move, `P_ProcessInput` calls pushmove with flordist `PLAYER_STEP_HEIGHT`, which takes a red wall as solid unless the eye is a step (20 units) over the next floor, and puts the player back about 160 units out. clipmove, with flordist 4 in water, does not block. So a player gets out of the water onto a floor more than a curb (`CLIPCURBHEIGHT`) higher only when one tick's move is longer than 160 across the wall: a fast run straight at it (E2L6 292 → 122 crosses at tick 7), never at an angle (E1L3 459 → 434). The `bot_simwalk` probe showed it: from a bot's stuck spot in E1L3 459 the replica walks into the ledge and stops about 25 units short, every tick. The build's walk sweep uses only clipmove's rule, so the graph has walk links out of the water that a player rarely walks.

What was tried: the walk sweep failing a step from an ST1 sector into a sector whose floor is more than a curb higher (`NAVFAIL_WADE`), with a jump tested instead, for any rise (water nodes beside a ledge take the ledge's height, so E2L6 292's node had rise 0 and lost its only way out until the jump was tried there too). Variants kept the walk where the replica got over (it does on E2L6), tried 16 start nodes instead of 6 so a wading bot starts from a node in the water, and made a node up a ledge count as reached only from the ledge (the follower's height test sees the ledge's floor from the water too). All 41 maps, 2 seeds, against the settled eye alone:

| metric | settled eye | + jumps out of water, 16 start nodes | + reached only from the ledge |
|---|---|---|---|
| stuck s /bot-min | 4.84 | 4.97 | 5.01 |
| of which path | 2.19 | 2.28 | 2.37 |
| stuck events /bot-min | 1.06 | 1.11 | 1.16 |
| repaths /bot-min | 2.20 | 2.52 | 2.29 |
| pushing-wall stuck events | 290 | 242 | 360 |
| link-JUMP stuck events | 206 | 238 | 225 |
| water-ledge stuck events | 278 | 148 | 398 |

The jumps halved the stuck events at water ledges, but bots that "arrived" at a ledge node from the water (getzrange gives a wading bot the ledge's floor, so the follower's height test passes 80 to 110 units out) then walked at the next node and looped: STUCK-LOOP lines 564 → 746, on E1L3 459 → 434, E1L7 and E4L4. Refusing that arrival broke E1L7's pools (72/74, 84/86, 61/63, 40/42), whose ledge nodes sit on the vertex the pool shares with the ledge, 37 units from a wading bot that cannot reach them. Neither was kept. A fix needs water nodes sampled at the water's own floor rather than getzrange's, which touches every pool on every map.

`bot_simwalk <x> <y> <eyez> <sect> <tx> <ty> [ticks]` (offline) replays a walk with the physics replica from any spot and prints each tick, and `bot_nav_why` on a node pair now prints the walk replay too.

`determinism.sh` identical on E1L1, E2L4, E4L2, E1L3 and E2L6; the determinism-reviewer found no hazards.

### Getting a gun before fighting; the stock bot measured (2026-12-10)

**Why the pistol did 78% of the damage.** New report numbers (the weapon in hand per tick, and how soon a life gets a fighting gun: shotgun, chaingun, RPG, devastator, freezer or expander with ammo) showed that lives last about 11 s, only 26% of them ever got such a gun, about 8 s in, and the pistol was in hand 85% of the time alive. The weapon choice was not at fault: with a gun owned, one was in hand 74% of the time.

**Changes.**
- A bot with no fighting gun adds 150 to the score of a gun pickup, or of ammo for a gun it owns, if the pickup is there now. Such a pickup also passes the exploring phase's filter.
- While its goal is such a pickup, the bot keeps going for it with an enemy in sight, firing on the way, instead of standing to fight with the pistol (`prioritizeItems`). The original code in the A/B test does not do this; it shares the item choice, so the other three changes apply to it too.
- A dead bot drops its item goal and patrol spot: the next life starts elsewhere.
- Pickup values: chaingun 50 → 120, devastator 120 → 150, freezer 25 → 80 (ammo 10 → 15), by damage per tick.

A first version gave the bonus to guns that had just been taken too. Freshly spawned bots then stood on the empty spot: stuck seconds waiting on a respawn went 1,498 → 2,041 over 2 seeds, and stuck time 4.84 → 5.64 s per bot-minute.

**Results, all 41 maps, 2 seeds, against 816b9b3:**

| metric | before | after |
|---|---|---|
| pistol share of damage | 78.1% | 71.7% |
| lives with a fighting gun | 25.7% | 30.9% |
| seconds to the first one | 8.1 | 6.8 |
| alive with one | 27.4% | 33.2% |
| items picked | 13,449 | 15,162 |
| rooms visited | 80.7% | 82.2% |
| kills /bot-min | 5.01 | 5.06 |
| stuck s /bot-min | 4.84 | 5.16 |
| of which fight | 1.47 | 1.60 |
| of which noplan | 0.73 | 0.74 |
| of which path | 2.19 | 2.29 |
| suicides | 250 | 280 |

The bots travel more (13% more pickups), and stuck events per goal reached stay at about 0.20 in the A/B runs.

**A/B test, 4 against 4, 2 seeds:** kill share 62.5% → 63.1%, damage share 60.9% → 60.3%: no change in strength beyond noise. The new code's bots fired 60% more chaingun rounds (11,488 → 18,726) and more than twice the freezer rounds (1,321 → 2,936), and 12% fewer pistol rounds (113,287 → 99,912).

**The stock bot, measured.** Commit 2200dae has the test harness and still the stock bot (StrikerTheHedgefox's, descended from Ken Silverman's 1996 bot): sector BFS steering at wall midpoints, random unsticking, the original combat. Swept on the same test (8 players, 5 minutes a map, one seed, each bot against its own kind; E2L8, E3L4 and E3L7 left out, where that commit's graph build hangs at load):

| over 38 maps | stock bot | 816b9b3 |
|---|---|---|
| stuck s /bot-min | 15.6 | 4.8 |
| speed, units/s | 2,252 | 3,302 |
| fall deaths | 63 (62 on E2L4) | 32 |
| net frags /bot-min | 2.99 | 4.71 |
| peak think time, µs | 60 | 340 |

`determinism.sh` identical on E1L1, E2L4, E4L2 and E3L5; the determinism-reviewer found no hazards.

### Route variety (2026-12-10)

Every bot planned with the same link costs, so between two places they all took the one cheapest route. Each bot now has a route seed for each life, drawn from its own random seed at the start and on the tick it dies (`BotPath_NewLife`). In the search for its own trip, a link's cost rises by 0 to 30% (`BOTPATH_ROUTE_BIAS`), by an integer hash of the seed and the sector the link leads into (`Path_RouteBias`). Costs only rise, so the A* heuristic still holds. Item values, detour and switch pricing and the cost field use the plain costs.

All 41 maps, 2 seeds, against cabf3d9: nothing moved beyond the spread of the seeds.

| metric | before | after |
|---|---|---|
| stuck s /bot-min | 5.16 | 5.07 |
| stuck events /bot-min | 1.20 | 1.21 |
| repaths /bot-min | 2.37 | 2.31 |
| rooms visited | 82.2% | 83.0% |
| coverage | 55.6% | 56.4% |
| fall deaths | 28 | 33 |
| kills /bot-min | 5.06 | 5.09 |

How much the routes themselves differ was not measured; there is no report number for it yet. The planned trip cost in the report now includes the bias, so "slow trips" (actual over twice the planned) reads lower than in earlier sweeps.

`determinism.sh` identical on E1L1, E2L4 and E4L2; the determinism-reviewer found no hazards.

### From the clip review: props that break, lips a settled eye cannot climb, bots that stare at the floor (2026-12-10)

The user reviewed 14 filmed moments (`bot_clip`, the "Dumb Bot Moments" page). Three causes are fixed here.

- **Weak props held routes up (clip 2, E4L2 145).** getzrange stands a player on a blocking sprite's top, so nodes were sampled on the desk phone and lamp of a counter, 30 units over the floor, with walk links up from the floor. The props break (`breakobject` actors of `WEAK` or `MEDIUMSTRENGTH`: phones, lamps, mops, food) and never come back; after that the links led up to nothing and a bot pushed at the counter, turning back and forth. Such props (`BotNav_IsBreakProp`: a blocking, upright, non-enemy actor with 1 to 10 health) are hidden for the build like fans, and a bot shoots one in its way like a fan (`Path_IsFan`). E4L2's main part grew from 28,411 to 28,585 nodes.
- **A lip of a full step into a crawl space (clips 3 and 12, E4L3 211, E1L3 428).** The rule that walks upright into a crawl space (headroom failed, rise within a step) skipped the replay that every other rise over 18 units gets. From a settled eye an exact 20-unit lip is not climbable: the bot stood 164 units out, pushing at the crate. The stoop link now needs `Nav_TestWalkSim` too when the rise is tall. It changed links on five maps.
- **Waiting bots (clip 8, E2L3 407).** 81% of the "noplan" stuck seconds are bots standing on a taken item's spot for the few seconds until it is back (the 2026-12-09 rule). They kept whatever heading the walk ended on, often a wall or a drop, and nothing ever levelled the pitch after a fight: aiming is the only code that sets it. A waiting bot now faces the longest clear direction of eight feelers, and a bot with nobody in sight brings its pitch back to level by up to 8 a tick (not the baseline bots).

All 41 maps, 2 seeds. Each column is one more change on top of the one before.

| metric | 24f0a3a | props | lip | waiting view |
|---|---|---|---|---|
| stuck events /bot-min | 1.21 | 1.16 | 1.15 | 1.20 |
| stuck s /bot-min | 5.07 | 4.96 | 5.00 | 5.13 |
| pushing-wall events | 371 | 338 | 334 | 371 |
| stranded s /bot-min | 2.10 | 1.97 | 1.93 | 2.06 |
| rooms visited % | 83.0 | 82.3 | 82.5 | 81.9 |
| items picked | 15,305 | 15,398 | 15,392 | 15,246 |
| kills /bot-min | 5.09 | 5.11 | 5.12 | 5.07 |

Per map: E4L2 −0.54 stuck events per bot-minute with the prop change, E1L3 −0.84 with the lip change.

The waiting view is a change to how bots look, not to where they go, and its column is within the spread of the seeds for the stuck numbers. Over 4 seeds against the lip build it reads: stuck s 5.16 -> 5.22, rooms 82.4% -> 82.6%, kills /bot-min 5.09 -> 5.04, enemy in sight 37.5% -> 37.2%. The small drop in fighting is consistent across the seeds: a bot whose view is level has further to pitch when the next enemy is above or below it. Kept for how it looks; all eight bots run the same code, so this is the pace of the fights, not a bot getting worse against another.

`determinism.sh` identical on E1L1, E2L4, E4L2, E4L3 and E2L3; the determinism-reviewer found no hazards.

Still open from the review: the E4L5 jetpack loop (clip 1), plans that fail on jetpack-only links (clip 4), the E1L4 submarine (clip 6), standing on a sprite with the route below (clips 7 and 14), RPG and pipebomb self-kills (clips 10 and 13), E1L2's jumping route (clip 11), and the E3L2 switch puzzle (clip 5).

### Walkways made of sprites (2026-12-10)

Clip 7 (E2L7 402, "bad route"): a bot stood on a grate bridge with its waypoint under its feet. The bridge is twelve blocking floor-aligned sprites 112 units over a slime floor, and the graph had nodes only on the slime. The walk test from the room at the bridge's end went out onto the bridge, and since it ended in the target's sector it passed: 174 "walk" links led from the room to the slime nodes under the bridge. `tools/bottest/sprbridge.py` counts such sprites: 187 on 21 of the 41 maps.

- **Nodes on walkways.** `Nav_SampleSector` samples the bounding square of every blocking floor-aligned sprite (not the one-sided ones facing down) that lies 24 units or more over the floor (`NAV_SPRITE_FLOOR_MIN`), from an eye at the sprite's height. A point counts where getzrange gives the sprite's height, whatever holds it there: the last stretch of a bridge rests on the floor of the room it leads into.
- **The walk test** fails when it ends standing on a floor sprite more than that over its target. Failing every walk that ended above its target was tried first and cut real links (E2L2 lost 11 reachable items).
- **The jump test** took any landing in the target's sector as arrival, whatever its height. E2L7 294 is a tube with a sprite floor and a sprite roof 40 units over it: with nodes on the roof, the "jump" from the floor to the roof passed without leaving the ground, and jump stuck events rose from 203 to 369. A landing in the target's sector now counts only with the eye within 24 units of where the target's would be, slopes allowed for. This also removed a few hundred older jump links per map that ended at another height (E1L6 and E3L8 each lost one reachable item to it).
- **Slime** hurts only a player within 16 units of the sector's own floor (`P_HandleDamagingFloors`), so nodes and walks on a walkway or a ledge's edge over slime are no longer hazards (`Nav_HazardAt`).

Graph: E2L7's main part grew from 20,413 to about 24,000 nodes and its reachable items from 58 to 62; E2L8 95 to 99, E4L11 87 to 89, E4L2 49 to 50; E2L4 has one more reachable spawn.

All 41 maps, 2 seeds, against the build before:

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 1.20 | 1.19 |
| stuck s /bot-min | 5.13 | 5.26 |
| of which fight | 1.56 | 1.69 |
| of which path | 2.39 | 2.38 |
| jump-link stuck events | 203 | 216 |
| fall deaths | 36 | 30 |
| item reach % | 82.9 | 83.2 |
| secrets reachable | 142 | 145 |
| goals failed | 229 | 272 |
| rooms visited % | 81.9 | 81.7 |
| kills /bot-min | 5.07 | 5.08 |

E2L7 has 0.97 fewer stuck events per bot-minute and E2L4 15 fewer fall deaths (its walkways are over a drop). The rise in stuck seconds is all fights. Goals failed rose on E3L1 (+21) and E1L3 (+19); not looked into yet.

`determinism.sh` identical on E1L1, E2L7, E4L2 and E2L4 (and on E2L8 before the jump check); the determinism-reviewer found no hazards.


### From the clip review: landing a flight, patrol spots only a jetpack reaches (2026-12-10)

Clip 1 (E4L5 123): a bot flew over a pit, dropped into it, and flew again. The follower advanced past a jetpack waypoint as soon as the bot was within the node's radius and height, in the air or not, so the flight "landed" while hovering beside the ledge and the next walk link began over the pit. A jetpack waypoint (not an underwater one) now counts as reached only when the floor under the bot (`actor[].floorz`) is within 16 units of the node's height.

Clip 4 (E4L3): a bot stood at a wall. `DukeBot_ChoosePatrol` drew a random node in a part of the map that only a jetpack enters (about a fifth of E4L3); with no fuel the plan was partial and the bot waited at its nearest point. The build already floods "on foot from any spawn" for the secret index; that array is now kept (`g_nav.nodeFoot`, `BotNav_OnFoot`), and a bot without fuel that is itself on foot skips patrol nodes that are not.

All 41 maps, 2 seeds, against the build before:

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 1.19 | 1.23 |
| stuck s /bot-min | 5.26 | 5.34 |
| of which path | 2.38 | 2.37 |
| stranded s /bot-min | 2.12 | 1.98 |
| goals failed | 272 | 238 |
| failed plans (log lines) | 515 | 449 |
| jetpack takeoffs | 192 | 151 |
| rooms visited % | 81.7 | 83.2 |
| items picked | 15,146 | 15,314 |
| kills /bot-min | 5.08 | 5.07 |

The stuck numbers are within the noise between like builds (4.96 to 5.22 stuck s). Neither seed's E4L5 match had the clip's flight in it, so the landing rule is checked only by reading and by doing no harm.

`determinism.sh` identical on E1L1, E2L4, E4L2, E4L3 and E4L5; the determinism-reviewer found no hazards.

### The jump landing check, corrected; cracks hidden for the build; self-kill logging (2026-12-10)

Goals failed rose on E3L1 after the walkway change (46 failed plans from sector 72 in two seeds). Two causes, both in the new landing check of the jump test:

- A landing on a crouch node (a ledge under a low ceiling) has the eye at crouch height, 22 units under where the check expected it, so every such jump failed (E3L1 172: 37 to 11). The check now allows the crouch eye when the target is a crouch node.
- The only way out of the room at sector 72 was a "jump" that landed on top of a crack (CRACK1, a blocking wall sprite 60 units over the target) and counted as arrived. The real way is to blast the crack: it sets off the SE13 next to it and is gone. `Nav_HideFans` now hides blocking cracks whose hitag has an SE13, so the build makes walk links through the gap, marked as breakable links as before (E3L1 72 <-> 74: 6 walk[break] each way).

Letting any landing above the target on something solid count was tried first: it brought back the jumps the check was made to stop on E2L7.

All 41 maps, 2 seeds, against the build before: stuck events 1.23 to 1.21 per bot-minute, stuck s 5.34 to 5.26, failed plans on E3L1 46 to 2, goals failed 238 to 233, secrets reachable 145 to 146, item reach 83.2 to 83.3%. E2L7 has more stuck events (40 to 76) in sectors whose links did not change (135, 374, 375); taken as match-to-match noise.

For clip 10 (bots killed by their own rockets, about 250 a sweep): `BotDebug_NoteShot` records each splash-weapon fire decision and the debug code tracks each player's nearest own rocket; a self-kill prints `SELFKILL` (ticks since the decision, expected impact distance, what the line of fire hit) and `SELFROCKET` (the rocket's last distance from the bot, how far it flew, height). First reading: nine in ten self-kills come within 10 ticks of a decision that expected the impact 2,000 units or more away, so the rocket hits something the single hitscan from the eye does not see.

`determinism.sh` identical on E1L1, E2L4, E4L2, E3L1 and E2L7; the determinism-reviewer found no hazards.

### Rockets that killed their owner (2026-12-10)

Clip 10 ("bad RPG usage"). The `SELFKILL`/`SELFROCKET` lines of one sweep: half of the fatal rockets went off within two ticks of leaving, 340 to 1,000 units from the bot, when the fire decision had expected the impact 2,500 units or more away. A rocket leaves `FireDelay` ticks after the press (RPG 4, devastator 3), from wherever the player then stands and points; the bot had judged the line of fire at the press and then turned (the target lost, a path to follow) or run on about 100 units a tick, past a corner or a door frame.

- **Held aim.** The fire decision stores its angle and pitch; `BotCombat_HeldShot` gives them back until the rocket is out, and `dukebot.cpp` turns to them after everything else has had its say.
- **The line from where we will be.** The decision repeats its hitscan from the position `FireDelay` ticks ahead at the present velocity; a hit nearer than the safe distance (or a position outside the map) holds fire.

All 41 maps, 2 seeds:

| metric | before | held aim | + line ahead |
|---|---|---|---|
| own-rocket deaths | 266 | 211 | 169 |
| of which RPG | 160 | 121 | 89 |
| of which devastator | 94 | 81 | 71 |
| self damage /bot-min | 10.60 | 8.86 | 7.91 |
| damage per rocket (RPG) | 25.9 | 25.9 | 28.7 |
| kills /bot-min | 5.06 | 5.09 | 5.02 |
| firing when in sight % | 69.8 | 69.9 | 69.2 |

What is left: rockets at the fringe of the blast against a bot with little health, and early explosions the two lines still miss.

`determinism.sh` identical on E1L1, E2L4, E4L2 and E3L8; the determinism-reviewer found no hazards.

### Puzzles from the map data: dials, doors in a row, switches on a platform's face (2026-12-10)

The user: "We need to add puzzle solving. Might have to work it out from the map file itself." `tools/bottest/puzzles.py` reads every map of the GRP and lists what the switch index did not model: dials, sectors with activators of several lotags, and activator lotags that no switch, touchplate or door tile fires.

What it found on the 41 maps: 5 dials (E1L3 two, E3L2, E4L3, E4L11), 54 sectors with two or more activator lotags, and 48 lotags nothing known fires. Read against the game source, those are fired in ways that are no puzzle step: a train's SE fires its hitag and hitag + 1 as it arrives (E1L4 148, E2L7 145), a door's auto-close timer and the squish guard fire a sector's own activators (`activatebysector`), shooting-gallery targets (DUCK, TARGET) fire their lotag when all of a group are down, and a destroyed reactor starts the master switches with its hitag. A C-9 canister with the same number as an activator is chance: its lotag is a delay and its hitag a blast chain.

E3L2's vault (clip 5) is the worked case. Three ceiling doors, 40, 41 and 42, stand in a row, 64 wide and 64 apart. Each has a dip switch of its own (lotags 9604 to 9606, on the face of a platform in room 129) and all three hang on a dial (lotag 9600) that toggles one, two or three of them per press. Three things were wrong:

- **Dials.** A MULTISWITCH fires `lotag + position` and then moves on one position (`P_ActivateSwitch`). The index knew only its base lotag, so a door on another position had no switch (E1L3's doors 362, 364, 367 and 369, E4L11's 653). `NavSwitch_t.dial` and `BotNav_SwitchFires` match all four; the detour presses until the door moves (at most four presses, since any position that toggles the door comes round). A plain switch is taken before a dial (`Nav_ClosestSwitch`, the four passes over a door's activators, `Path_SwitchOpens`): the dial alone never has E3L2's three doors open together.
- **Doors in a row.** A link keeps one door. A bot in doorway 40 is held back by door 41, 128 units on, and links from the lobby to the vault cross all three. `Nav_MarkSecondDoors` gives a door link up to two further doors (`g_nav.linkDoor2`): switch-operated height doors whose face the link crosses, or within `PLAYER_WALLDIST - 24` of which it ends. A shut one counts like the link's own lock in A* (`Path_LinkUsable`, `Path_LockedPenalty`) and starts a detour in the follower. 13 maps have such links (E3L2 1,322, E4L10 1,016).
- **A switch on a platform's face.** The dips are 16 units over room 129's floor, on the face of a platform 24 high; the 16 nodes nearest them stand on top of it, where Use cannot reach, and the switch counted as dead. `Nav_AddSwitch` now goes on to the niche and far searches in that case and keeps the nearest node only as the last resort (E4L11's buried 514). On 11 other maps this turned 25 switches Use never reached into ones that are shot.

Sent to the vault (`bot_goto 176`), one bot presses the three dips in turn and walks in; before, it opened door 40 at the dial and stood in the doorway. All 41 maps, 2 seeds: only E3L2, E1L3 and E2L11 play differently.

| metric | before | after |
|---|---|---|
| E3L2 stuck events at doors 40-42 (2 seeds) | 18 | 0 |
| E3L2 stuck events /bot-min | 1.64 | 1.28 |
| E1L3 doors opened at a dial (2 seeds) | 0 | 2 |
| E1L3 stranded s /bot-min | 19.42 | 18.86 |
| E1L3 stuck events /bot-min | 1.37 | 1.77 |
| all maps: stuck s /bot-min | 5.20 | 5.21 |
| all maps: goals failed | 236 | 256 |

E1L3's extra stuck events are in sectors 142, 310, 312 and 459, where it had them before, on links without a door. Its 16 more failed goals are plans from rooms 210 and 212 after the bot gave up on breakable 233 (the open case of trap regions behind breakables), which the seeds before hit twice.

Next for puzzles: E1L4's submarine (clip 6), E4L3's dial, which moves four SE25 pistons, and the 54 sectors with several activator lotags outside E3L2 (E4L10 has 24).

`determinism.sh` identical on E1L1, E2L4, E4L2, E3L2 and E1L3; the determinism-reviewer found no hazards.

### E1L4's submarine: water that rises once, switches pressed by swimming (2026-12-10)

Clip 6, and the user: "Underwater in the sub there's a three button puzzle. You have to find the right combination." One of E1L4's spawns is in the submarine (sector 540). A bot that spawned there never left: 13 stranded seconds per bot-minute, and most of its lives ended by drowning.

What the map does. Touchplate 122 in sector 540 fires once, when a player first stands there, and starts a MASTERSWITCH in every room of the submarine. The surface rooms (lotag 1) have an SE31 that raises their floor, the water's surface, to 30 units under the ceiling; the water under them (lotag 2) has an SE32 that takes its ceiling from 112 units over the floor (16 in the strips 57-59) to the rooms' full height. The way out is a hatch in the side, sector 240: 64 units high, 32 thick, its sill 128 units over the floor, above the water until the flood. Its ACTIVATOR 185 is fired by three dip switches on a wall of niche 52, one above the other at 8, 40 and 72 units; the top and bottom ones must be flipped (`dipswitch.py E1L4`).

The build already had the combination and its door. Four things kept bots from using them:

- **The graph was built before the flood.** The water rooms were not one-shot rooms (`Nav_MarkOneShot` took only sectors with lotag 0), so sector 51 stood 112 units deep with its ceiling under the hatch, and no sample in 57-59, 240 or 241 survived pushmove. Water sectors (lotag 1 or 2) that a MASTERSWITCH moves once are now one-shot rooms whatever their heights before, and are built flooded. The hatch then links sector 51 to the open water (73, 525) as a locked door. The surface rooms keep their nodes, at the raised floor, and their dive links; with 30 units of air nothing walks there.
- **One-shot rooms hid the switches' stand node.** A one-shot room's nodes are door nodes, and a switch never stands on a door node. For the stand-node search they are not (`Nav_IndexPuzzles`). The lock reach (`Nav_IndexLockReach`) passes from one one-shot room into another that the same trigger moves: a bot standing in one is there after both arrived.
- **Use under water is a hitscan.** Every underwater sector is tagged, so neartag stops at the first sector edge and never finds a sprite in the next sector. P_CheckSectors then takes the sprite a level hitscan from a unit over the eye meets within 1280 (`A_CheckHitSprite`). `Nav_UseFinds` models that.
- **A switch over a swimmer's head.** The top switch is 72 units up; the build called it one to shoot from the floor, at a pitch of about 80 degrees. `Nav_ShotHits` now refuses shots steeper than a player can look (`NAV_SHOT_MAX_VZ`), and a sprite switch that an underwater node reaches with a level Use at the switch's own height is a swim switch (`NavSwitch_t.swim`): at its stand node the bot swims up or down to the sprite's middle and presses Use there. `Path_SwitchLive` counts a shoot switch as live at any height the build found a shot from.

E1L4, 4 seeds (`mapab.sh`), and all 41 maps, 2 seeds:

| metric | before | after |
|---|---|---|
| E1L4 matches in which the hatch opened (4 seeds) | 0 | 4 |
| E1L4 stranded s /bot-min | 13.06 | 0.00 |
| E1L4 deaths out of air (4 seeds) | 32 | 15 |
| E1L4 stuck events /bot-min | 2.40 | 2.36 |
| E1L4 stuck s /bot-min | 6.55 | 7.43 |
| E1L4 kills (4 seeds) | 106 | 133 |
| E1L4 rooms visited % | 72.5 | 59.5 |
| all maps: stuck events /bot-min | 1.23 | 1.22 |
| all maps: stuck s /bot-min | 5.21 | 5.22 |
| all maps: stranded s /bot-min | 2.03 | 1.69 |
| all maps: goals failed | 256 | 247 |

In each match one bot presses the bottom switch, swims up, presses the top one and leaves through the hatch about 15 seconds in; later bots swim in and out of the submarine (5 stuck events at the hatch in the four matches). E1L4's rooms visited fell because in three of the four old matches one bot reached the far water rooms 122, 155 and 442/443 (9 % of the map) and in three of the four new ones none did; the rooms each bot saw went from 48.1 to 50.1 %. With the eighth bot in the fight, kills rose by a quarter. Not checked further. Bots still run out of air there (task: air-aware swimming).

Other maps that play differently: E3L3 (a water room is now a one-shot room; stuck events -0.06), E3L2 (switch 220 is now shot from a node), E4L9 (switch 835 is no longer shot from under it; stuck events -0.19) and E4L8 (stranded -0.98). The rest are unchanged at the build.

`determinism.sh` identical on E1L1, E2L4, E4L2, E1L4, E4L8 and E4L9; the determinism-reviewer found no hazards.

### Water hops, jetpack flights at doors, sprites on moved floors, swing-door boxes (2026-12-25)

What was left after the submarine, from the two-seed sweep of de80d2a: 7,602 dumb stuck seconds, of which path following 5,184, waits on a taken item's spot 1,361 (left alone: a player waits there too) and partial plans 488. Deaths out of air were 43 of 12,434 (E4L9 19, E3L3 13, E1L4 8), too few to come first. 301 of the 2,330 stuck events were at the rim of shallow water. Four fixes:

- **Hop out of shallow water.** A wading player's pushmove takes any ledge more than a curb over the water's floor as a wall (2026-12-09), so a walk link out of a pool only pushes at its rim. Making those links jumps at the build was tried then and not kept. The follower now does what a player does: wading on a walk link, with a floor more than a curb higher within 256 units ahead, it presses jump (`case NL_WALK` in `BotPath_MoveTo`'s link switch). The graph is unchanged.
- **Jetpack flights at doors.** A jetpack link onto a ledge that is a door's own sector carried no door, and a flight always counted as progress. On E3L5 bots flew up to the ceiling door 148 (opened by a touchplate elsewhere, and it shuts again) and hovered under it until shot. `Nav_BuildJetpackLinks` now gives the link its end's door (so it is locked like any remote door, and the bot goes to the touchplate first), and a flight is progress only while the bot moves (`BotPath_t.flyPos`).
- **Sprites carried with a moved floor.** The build stands one-shot rooms and two-state SE31 floors at another height, but the game's SE31 carries the sprites on the floor with it. E1L2's stage 85 was built 32 units down with its dancer left hanging, so the links across the stage passed under her and bots ran into her clip box (16 stuck events a match). `Nav_CarrySprites` moves blocking sprites with the floor; `Nav_RestoreWorld` puts them back.
- **Swing doors: a box, not a circle.** clipmove keeps a player's box (a square of walldist) off a wall, so a panel standing open at 45 degrees takes 232 units beside it, not 164. E1L4's door 280 left a node 182 from the open panel's face in the graph: the only way through the doorway on paper, and one nobody could stand on. `Nav_PanelNear` tests the box. Two things had to follow:
  - *Links past the open panel.* With that node cut, door 280 had no link left while open. A swing door's panel stands inside the room it shuts off, so what lies past the doorway is the room's neighbour, not the panel's; `Nav_BridgeGaps` now tries pairs between a panel sector and its neighbours' neighbours (E1L4 280-104, E1L3 306-379).
  - *Nobody shut in.* The wider band left nodes whose every link out was marked. A bot standing at one when the door opened failed every plan for the rest of its life (E1L3 306: 385 failed plans in one match). A node with all its links marked keeps those that lead away from the panel without crossing it (`Nav_MarkSwingSweeps`).

A swing door's `STUCKL` line is now followed by `STUCKS` (where the panel stands), and `mapab.sh` takes `BASE_BIN` (a kept binary as the base).

The hop alone, on the eight wettest maps (E1L5, E1L3, E4L4, E1L4, E1L6, E4L7, E2L7, E3L8; 4 seeds, `mapab.sh`):

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 1.82 | 1.29 |
| stuck s /bot-min | 6.44 | 5.42 |
| of which path | 3.81 | 2.95 |
| repaths /bot-min | 3.40 | 2.71 |
| stuck events: pushing a wall | 146 | 54 |
| goals failed | 85 | 61 |
| rooms visited % | 72.8 | 73.4 |

Single matches (seed 1): E3L5 path-stuck seconds under door 148: 27 → 0; E1L2 stuck events against dancer 308: 16 → 0; E1L4 stuck events at door 280: 5 → 0 (path-stuck seconds 27 → 0). Start nodes with every link marked by a swing door (E1L3, 4 seeds): 99 failed plans → 0.

All 41 maps, 2 seeds, everything above against de80d2a:

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 1.22 | 1.04 |
| stuck s /bot-min | 5.22 | 4.93 |
| of which path | 2.41 | 2.12 |
| of which noplan | 0.68 | 0.73 |
| of which door | 0.17 | 0.20 |
| repaths /bot-min | 2.46 | 2.12 |
| stranded s /bot-min | 1.69 | 1.70 |
| stuck events: pushing a wall | 388 | 260 |
| stuck events: door | 140 | 116 |
| stuck events: final approach blocked | 88 | 65 |
| goals failed | 247 | 250 |
| items picked | 15,367 | 15,436 |
| secrets found | 94 | 96 |
| fall deaths | 22 | 21 |
| rooms visited % | 83.4 | 82.3 |

Largest per-map falls in stuck events per bot-minute: E4L4 -1.39, E1L4 -1.21, E3L8 -0.92, E1L2 -0.76, E1L5 -0.66, E1L3 -0.66. Rooms visited fell on two maps by chance, not by the graph (their node, link and reach counts are unchanged or nearly): on E2L8 no bot entered the outdoor room 565 in the seed-1 match, and that one room is 32.6 % of the map (78.9 → 31.2 for that match); on E3L7 rooms 231, 216 and 233 were entered in one of the two old matches and in neither new one. No "the build left sprite" lines in any log (the carried sprites are all put back).

`determinism.sh` identical on E1L1, E2L4, E4L2, E1L4, E1L2, E3L5, E4L4 and E1L3; the determinism-reviewer found no hazards.

Seen on the way, not done yet: nuke barrels are hidden for the build as weak props but the game moves them to another sprite list once seen, so no bot shoots them (E4L7 271 and 66); a grate sprite level with a vent's floor over a pit lets vent walks "reach" the pit floor (E4L1 23); a bot on E2L2's train tries to walk out through the car's wall (157).

### Barrels in the way, a grate level with a vent, ducking into a crawl space, waits that are fair (2026-12-25)

What the dumb stuck seconds were after the last batch (`stuckwhy.py`, 2 seeds, 7,045 s): two thirds "following a path", a fifth waiting on a taken item's spot. Four fixes and one change to the reports:

- **Nuke barrels and rubber cans are shot.** The build hides weak props (`BotNav_IsBreakProp`) and the follower shoots one in its way. Barrels and cans start in STAT_ZOMBIEACTOR, where the test found them at the build, but `G_MoveZombieActors` moves them to STAT_STANDABLE the first time a player sees them, where the follower's test did not: the nodes of E4L7's pads 39 and 40 lie inside the clip boxes of ten barrels nobody shot (sectors 271 and 66, 116 path-stuck seconds in 2 seeds). The test takes both lists. `FAN` lines on E4L7: 1 → 34 in 4 seeds; stuck events in 271: 12 → 0.
- **A grate level with the floor beside it.** E4L1's sector 23 is a pit 68 units deep with armor on its floor and a grate sprite over it, level with vent 22's floor. A walk from the vent ended on the grate with the pit node under it; the walkway rule missed it, because getzrange reports the vent's floor at that height, not the sprite. The walk test now looks up from under the target: a floor-aligned sprite between it and the height the walk ended at fails the walk (`NAVFAIL_LAYER`). The same rule took the roof of E2L4's sprite tube (sectors 98 and 99, 1,791 nodes) out of the main component: its walks "down" through the roof to the tube's floor were the only way off it, and no bot ever stood there. Item, spawn and secret reach are unchanged on all 41 maps.
- **Ducking into a crawl space from a sprite floor.** clipmove's portal test knows sector floors only. From E2L7's tube 294 (a sprite floor 2,188 units over the sector's own) the crawl space 345 is a step up of that height on paper: a crouched eye is under clipmove's floor distance and a standing one over the crawl space's ceiling. The build found a "jump" that ducks four ticks later and gets in while the eye sinks, without ever leaving the ground; the follower ducked only in the air, and stood there jumping (87 stuck events in 4 seeds, 0 after).
- **A crouched walk can end in a fall.** Crouch links took no fall into account: one led out of the end of the same tube and 2,188 units down the shaft, at the price of a crawl. They now get the fall's time and damage like a walk, and a deadly one is not made (8 links on E2L7, 187 on E2L4, 2 on E1L1, 1 on E1L5).
- **Reports: waiting for an item is a stop a player makes too.** A stuck second on the last waypoint of an item goal that is taken (hidden until it respawns) is now its own class, `wait`, beside fight, lift, door and blast; `summarize.py` and `compare.py` print "dumb: the last three" (noplan + noway + path). Older reports count these waits in noplan and path.

All 41 maps, 2 seeds, against 0f140ad:

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 1.04 | 1.03 |
| stuck s /bot-min | 4.93 | 4.83 |
| of which wait | (in noplan, path) | 0.69 |
| of which noplan | 0.73 | 0.11 |
| of which path | 2.12 | 1.89 |
| repaths /bot-min | 2.12 | 1.93 |
| stranded s /bot-min | 1.70 | 1.78 |
| goals failed | 250 | 242 |
| items picked | 15,436 | 15,564 |
| rooms visited % | 82.3 | 82.3 |
| fall deaths | 21 | 21 |
| max think µs | 408 | 358 |

Largest per-map changes in stuck events per bot-minute: E4L7 -1.59, E4L9 -0.74, E3L2 +0.86, E4L4 +0.72. The two rises are not the graph (unchanged on both maps): they are bots frozen by the freezer, which the stuck check takes for bots that cannot get on (see below).

`determinism.sh` identical on E1L1, E2L4, E4L2, E2L7, E4L7 and E4L1; the determinism-reviewer found no hazards.

Seen on the way, not done yet:
- A player killed by the freezer stands frozen with no health, palette 1 and `dead_flag` unset, and thaws with 1 health unless shattered. The bot code tests `dead_flag` only, so a frozen bot keeps planning and trips the stuck check (about 250 "path" seconds per two sweeps, and failure marks on links that were fine); once shattered it respawns only when its path code happens to press Use.
- After a dive a bot sinks 200 to 480 units to the floor node at 6 units a tick; progress counts distance on the map only, so it trips the stuck check and hops upward (E1L4 74 and 525).
- A node on the rim of a lava sector (the player's box rests on the floor beside it) is safe, but the ledge guard's narrow probe reads lava ahead and brakes (E3L10 86 -> 125).

### Frozen bots, sinking after a dive, the rim of a lava pit (2026-12-25)

- **A frozen bot holds still.** A kill by the freezer leaves a statue: the sprite has no health and palette 1, and `P_HandleDeath` leaves `dead_flag` unset. It thaws with 1 health (GAME.CON's THAWTIME) unless someone shatters it; shattered, the sprite is invisible and Use respawns the player. The bot code took `dead_flag` for "dead", so a frozen bot went on planning: it could not move, tripped the stuck check every second and a half, and each time charged a failure to a link that was fine. Most "pushing a wall" stuck events were these (304 → 134 in two sweeps). A shattered bot respawned only when its path code happened to press Use. Now a frozen bot sends no input and drops its path; shattered, it takes the same branch as a dead one (the respawn timer, then Use). The reports count a freeze as a death (it was counted as no death at all, so deaths rise by about 2.5 %), and a thaw as a new life.
- **Sinking counts as getting on.** After a dive warp the bot is at the top of the water and its waypoint is the floor node under it, 200 to 480 units down at 6 units a tick. Progress was distance on the map only: the stuck check fired half way down and its hop took the bot up again (E1L4 74 and 525). Under water the height to an underwater waypoint is now part of the progress measure (`swimGap`), and over an underwater node with a swim link next the follower goes on from where it is, swimming down on the way as a player does. Stuck events on dive links: 22 → 2 on the eight test maps; swim links 34 → 17 on all maps.
- **The rim of a lava pit.** A node whose centre is in a lava sector but which stands 20 or 25 units over the lava rests on the floor beside the pit by the edge of the player's box. It does not hurt, and A* took it as a corner to cut (E3L10: 86 to 79 over 125's rim). The ledge guard's narrow probe reads lava there and brakes a planned walk for good. Making the guard agree with the graph (a wide probe, the game's own 16-unit rule) was tried first: the stalls went (34 → 0 in 4 seeds) but lava deaths on the map rose from 18 to 27, since a step past such a node is in the lava. Instead the node is marked a hazard like the lava itself, so A* uses it only as a last resort: stalls 34 → 0, the map's stuck events 75 → 21, lava deaths 18 → 10.

The eight maps where it matters most (E1L4, E3L10, E3L2, E2L2, E4L8, E4L4, E2L6, E4L2; 4 seeds, `mapab.sh`): stuck events 1.49 → 0.92 per bot-minute, "pushing a wall" 118 → 18, dive links 22 → 2.

All 41 maps, 2 seeds, against a70b9ac:

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 1.03 | 0.81 |
| stuck s /bot-min | 4.83 | 4.52 |
| of which fight | 1.57 | 1.33 |
| of which path | 1.89 | 1.83 |
| dumb (noplan + noway + path) | 2.02 | 1.94 |
| repaths /bot-min | 1.93 | 1.98 |
| stranded s /bot-min | 1.78 | 1.74 |
| stuck events: pushing a wall | 304 | 134 |
| stuck events: jump links | 254 | 236 |
| stuck events: swim links | 34 | 17 |
| rooms visited % | 82.3 | 83.4 |
| items picked | 15,564 | 15,490 |
| goals failed | 242 | 244 |
| deaths (freezes now counted) | 6,276 | 6,433 |
| kills | 6,113 | 6,183 |
| self dmg /bot-min | 8.48 | 7.60 |

Node, link, component and reach counts are the same on every map (the hazard mark changes prices only). `determinism.sh` identical on E1L1, E2L4, E4L2, E1L4, E3L10 and E3L2; the determinism-reviewer found no hazards.

Seen on the way, not done yet:
- The combat code's `Combat_IsEnemy` wants health over 0, so a frozen enemy stops being one, although weapon choice has a case for it (`TGT_FROZEN`): how many freezes thaw without a frag is not measured yet.
- E1L3 459 -> 434: the pool's rim is exactly a curb (8 units) over its floor, and the water hop asks for more than a curb. One bot spent 45 seconds at it in one match.
- Of 491 stuck events on jump links in two sweeps, a quarter are bots on the ground more than 72 units under the jump's target (knocked off, or fallen short), pushing at the wall until the stuck check replans, and two fifths are bots in the air under a ledge, jumping at it.
- E4L1 23: a bot under the grate counts itself shut in while vent cover 24 stands open, and jump links from the room's floor up to the grate's nodes are taken from under the grate.

### A jump key never let go, a roof too low to jump under, walks that were falls (2026-12-25)

A `STUCKJ` log line now follows every stuck event on a jump link (distance and height to the take-off node, room to jump in, `jumping_counter`, the hold). Of 490 such events in two sweeps: 129 with the bot in the air above the take-off, jumping again and again; 139 on the ground at the take-off with the jump failing (41 of them into crouch nodes); 86 stalled away from the take-off; 59 with the target more than 84 units up (out of reach from where the bot was); 47 under a roof too low to jump; 27 others.

- **The jump key needs a fresh press.** `P_ProcessInput` starts a jump only with `jumping_toggle` clear; it is set at take-off and cleared by a tick without the key. The follower's hold (10 ticks) outlasts the jump (8), and a hold renewed on the tick it runs out, or a key held from a swim up to the surface, leaves the toggle set for ever: the bot stands at the take-off with the key down. E1L3 459 -> 434 (a pool's rim, a curb high): 23 stuck events and 45 seconds in one match. The hold now lets go for one tick when it finds the toggle set on the ground. E1L3 459: 53 stuck seconds in two sweeps -> 1.
- **A roof too low to jump under.** The game wants over 56 units between floor and ceiling (getzrange, the player's box). A bot stalled short of the take-off under such a roof pressed the key for nothing; it now goes back to the take-off (`lowRoof`). Not solved by this: E3L1 118 -> 117, where the roof is a fan lying flat at the ledge's height over the take-off itself (hidden for the build like every fan; 19 events in two sweeps). The bot has to shoot it: next.
- **A walk that ends over its target is a drop.** The walk sweep reads the floor with getzrange's box, which keeps reporting a ledge's floor until the player's centre is the clip radius past its edge. A node just off the ledge was "reached" on the ledge with no fall seen, so the link was a walk: the ledge guard, which brakes walks only, then held the bot at the edge when the hidden fall hurt, or the fall was deadly. E2L4's balconies 240 and 284 "walked" to nodes 1,448 and more units down in the reactor pit, and a bot spawned up there stood at the edge for the rest of its life (about 160 stuck seconds in two sweeps, the largest dumb cluster). The fall from where the sweep ended to the target now counts like a drop on the way. In the graphs of all 41 maps: walks -111,494, drops +107,710, warp teleports +900 (falls into SE7 pits), about 2,900 deadly ones gone; nodes, items and spawns reachable unchanged on every map. The main component loses only pit floors under warp effectors that nobody stands on (E3L10 588 nodes, E4L11 91, E4L5 13, E2L5 2).
- **A fall into an SE7 sector that stays on one side of the effector is a drop.** Every seen fall into such a sector was taken for a fall through the effector and refused when it did not cross its height; with the new rule that cut 410 nodes off E1L5's main component (platform 326, 108 units over the floor of 328, effector 370 units up). The crossing test is now part of the case's condition.

All 41 maps, 2 seeds, against c40bda0:

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 0.81 | 0.65 |
| stuck s /bot-min | 4.52 | 4.25 |
| of which path | 1.83 | 1.60 |
| dumb (noplan + noway + path) | 1.94 | 1.73 |
| repaths /bot-min | 1.98 | 1.91 |
| stranded s /bot-min | 1.74 | 1.93 |
| stuck events: jump links | 236 | 160 |
| stuck events: pushing a wall | 134 | 91 |
| stuck events: door | 119 | 86 |
| stuck events: ledge guard | 34 | 13 |
| rooms visited % | 83.4 | 83.4 |
| items picked | 15,490 | 15,521 |
| goals failed | 244 | 232 |
| fall deaths | 24 | 22 |
| deaths | 6,433 | 6,405 |
| self dmg /bot-min | 7.60 | 7.11 |
| trips done | 3,990 | 4,331 |

Stranded time rises because two places are now known for what they are. E2L4's end area (the ring room and the balconies 240 and 284, one Dukematch spawn) has no way out on foot once the false walks into the pit are gone: 448 -> 14,274 stranded ticks, where the bot stood stuck at the edge before. On E2L7 a vent (341, 343, 342, 323) that ends at a breakable wall nobody can trigger lost its "crouch link" out, a 2,188-unit fall into the canyon: one bot sat there for two minutes in one match.

`determinism.sh` identical on E1L1, E2L4, E4L2, E1L3, E3L1, E3L10 and E1L5; the determinism-reviewer found no hazards (it notes that the walk test also runs every tick through `BotNav_CanWalkTo`, so start-node choice and the skip-ahead shortcut see the end fall too).

Seen on the way, not done yet:
- E2L7 294: the vent crosses the canyon as a tube of floor sprites with roof sprites 40 units over them. The graph has it one-way (south to north only). Two causes: the walk sweep clips on the edge of the next floor sprite because it sweeps with a step height of 20, where the game uses 4 on a sprite bridge (`spritebridge`); and a roof sprite exactly at standing eye height (40) is neither floor nor ceiling to getzrange, so the tube's nodes are not crouch nodes.
- E3L1 118: shoot a fan that lies flat over a jump's take-off.
- A long fall, or sinking after a dive, counts as a stuck second when the bot moves under 256 units on the map (E2L4's pit, E1L4 525 and 74).
- E4L4 371: a bot slides to and fro along a wall for 12 seconds, replanning twice a second (`REPATH`, `STUCK-LOOP`).
- A bot stranded with no way out could end it (a human jumps into the pit).

### Sprite tubes, ghost monsters, booths that hold, a stale floor at respawn (2026-12-25, second batch)

Eight causes, each found at one spot and fixed in general.

- **Sprite bridges are walked with a step height of 4.** The game clips with `4 << 8` while `p->spritebridge` is set; the walk sweep used 20 and clipped on the edge of the next floor sprite, or passed where the game does not. `Nav_TestMoveInner` now carries a `bridge` flag from step to step.
- **A flat sprite exactly at the standing eye's height is neither floor nor ceiling to getzrange.** `Nav_TryAddNode` probes again from the crouched eye and takes the lower ceiling, so the nodes under such a roof are crawl nodes. E2L7 294's vent tube across the canyon (floor sprites with roof sprites 40 units over them) was one-way; the vent region now joins the main component (20,937 -> 23,934 nodes). E4L9's tables 695-705 became crawl spaces.
- **A fan lying flat over a jump's take-off** leaves no room to jump (the game wants over 56 units). The build hides fans, so the jump was planned; the bot now shoots the fan (`Path_FanOverhead`). E3L1 118: 24 dumb stuck seconds in two sweeps -> 2.
- **Ghost monsters.** With monsters off, A_Spawn leaves each monster without size in STAT_MISC, and the first tick deletes it. The graph is built before that tick, when the ghost still blocks: getzrange stands a player on it, with no height. E4L4 371 had "walks" up a 32-unit ledge onto a drone's ghost, and bots pushed at the ledge, replanning twice a second (38 dumb seconds in 371 and 372 -> 1). `Nav_HideFans` hides them: 13 maps' graphs change, none loses reach.
- **A switch's stand node needs a link ending on it.** Nodes in a wall's clip band can have links out and none in. E2L1's teleporter booths 72 and 73 are all pad: a bot that lands there is held on the pad (`transporter_hold` is renewed while it stands on the warp sector) and leaves only by the door, which the booth's own dip switch opens. That switch's stand node could not be reached. 122 dumb stuck seconds in booth 73 -> 0, and `CONFINED` lines 100 -> 0 in a match.
- **The ledge guard knows sprite walkways.** It took E2L7 402's grate bridge, 112 units over the slime, for a hurting floor and braked bots in stops and starts at its mouth (sector 135: 65 dumb seconds -> 0; sector 323, where bots were stranded for 3,600 ticks, -> 0). The exception needs a floor sprite under the probe. A first version tested only the height over the sector's floor: at a pool's rim getzrange reports the rim, the brake let go, and bots crept into E4L8's slime pool (stranded ticks there 0 and 124 -> 2,340 and 3,080 in the first sweep of this batch).
- **A stale floor at respawn.** `actor[].floorz` is set by P_ProcessInput, so on the first tick of a life it is the floor where the bot died. `Path_FeetZ` returned it, the start node was chosen on the wrong level, and the first plan was made from there. At E4L8's spawn by the pool a bot that had died in a deep place started "in" the pool, 64 units under it, chose a goal on the pool's island and walked in. `Path_FeetZ` now falls back to the sector floor when the two are more than an eye's height apart.
- **Hot meat.** GAME.CON's HOTMEAT (and SPEAKER) turn blocking only when their code first runs, after the build, so the graph had nodes inside the meat's clip box. E4L1 370: 29 dumb seconds and 20 replan loops -> 0 and 0.

The stuck test changed too (observation only): a one-second window is stuck when the bot moved under 256 units on the map **and under 64 units in height**, so a long fall, a lift ride or sinking after a dive is movement. On the same build that takes 0.42 s per bot-minute off the figure (4.25 -> 3.83), so the "before" column below is 966a0a8 rebuilt with the new test. `STUCKW` lines end with the ground covered in the window (`moved`), and a new `STRANDED` line says how a bot came to stand on a trap node.

All 41 maps, 2 seeds, against 966a0a8 with the new stuck test:

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 0.65 | 0.66 |
| stuck s /bot-min | 3.83 | 3.91 |
| of which path | 1.44 | 1.40 |
| dumb (noplan + noway + path) | 1.57 | 1.55 |
| repaths /bot-min | 1.91 | 1.87 |
| stranded s /bot-min | 1.93 | 1.94 |
| stuck events: jump links | 160 | 147 |
| stuck events: crouch links | 58 | 53 |
| stuck events: ledge guard | 13 | 8 |
| rooms visited % | 83.4 | 83.6 |
| items picked | 15,521 | 15,542 |
| main component, all maps (nodes) | 979,412 | 982,432 |
| deaths | 6,405 | 6,434 |

The totals hardly move, though the six spots above lost about 340 dumb stuck seconds between them (3,814 `STUCKW` dumb lines -> 3,773). On the maps whose graph did not change the matches are identical tick for tick; on the 18 whose graph changed the match unfolds differently and other known spots take their turn. The largest of those are one bug: a node on a ledge under 28 units is "at our height" to a bot on the floor below it, so a bot that comes within reach under it skips the jump and pushes at the ledge (E4L1 152 -> 118, 20 units: 12 -> 33 seconds; E4L6 6 -> 1, 24 units: 2 -> 12). That is next.

`determinism.sh` identical on E1L1, E2L4, E4L2, E2L7, E3L1, E4L4, E2L1, E4L8 and E4L1; the determinism-reviewer found no hazards in three passes over the diff.

Seen on the way, not done yet:
- Arrival at a jump's landing node from the floor below it (above).
- E4L8's slime pool 171: walks between rim nodes cut the pool's corner with only the edge of the player's box on the rim; the guard brakes there and some bots slip in. Make such walks cost like a hurting floor.
- E4L11 89: a pocket too narrow for nodes, two sectors from the nearest (a bot that strafed in failed every plan for five seconds). The start-node search looks only at the sector and its neighbours.
- A bot stranded with no way out could end it (a human jumps into the pit).

### A sweep that starts on the clip line, jump landings, rims over slime, a doorway with no start (2026-12-25, third batch)

Six causes. The first was found by a trace after a wrong guess (the arrival tolerance was blamed first).

- **A sweep that starts exactly 164 units from a ledge wall is behind its clip line.** clipmove holds a moving player's box 165 from a wall it clips, and ignores a wall whose line the move starts on or behind. Nodes sit anywhere from 160 out (pushmove), so a walk test from a node at 164 slipped up a 20-unit ledge no player walks up. E4L1 60: a crouched "walk" from node 3276 up the ledge to 3277; bots pushed at it (sector 152: 33 dumb seconds). `Nav_SweepStart` now pushes the start out to 165 (`PLAYER_WALLDIST + 1`). About 1,700 crouch links went and 2,200 jumps came (all maps: crouch 225,719 -> 224,059, jump 250,051 -> 252,284).
- **In a corner clipmove may name the solid wall beside the ledge.** The link maker tried a jump only when the wall the walk stopped at was a ledge; with the first fix E2L4's jump 32 -> 367, the one way into 609 nodes, was no longer tried. A blocked walk is now jumpable when its stop is up against any ledge wall of that sector (`NavMoveInfo_t.blockSect`).
- **A jump's landing counts as reached only near its height.** The follower took a waypoint as reached within 28 units of height, so under a 24-unit ledge it skipped the jump and pushed at the wall. For a waypoint reached by a jump the tolerance is the rise less 4 units (E4L6 6).
- **A walk along a pool's rim with the player's centre over the pool** is a hazard link: getzrange's box rests on the rim, so the sweep saw no slime. E4L8 pool 171: bots cut the corner, the ledge guard braked and some slipped in (stranded ticks 397 and 1,155 in the two seeds -> 678 and 30; 6 maps before the full sweep: 0 and 0).
- **A pocket too narrow for nodes, two sectors from the nearest** (E4L11 89): the start-node search now goes on to the nodes around the sector's wall neighbours.
- **A bot inside an open swing door's sector whose nearest node is in the sector beside it** had every link out cut by the panel: A*'s exception for "a bot in the panel's sector" looked at the start node's sector, not the bot's. E1L3 306, seed 2: one bot failed 717 plans in a row (a match that happened to hit it; the node marks were the same before). Now 3.

The reports have a new class of stuck second, **turn**: over 512 units covered in the second, back within 256 of where it began, and a goal reached or an item taken within that second. A look at what the dumb "path" seconds were showed 55% of them (1,871 of 3,407) covered 600 units or more and ended where they began; four in five were single seconds, most with an item goal and a fresh plan. That is a bot that took its item and turned round, which a player does too. `STUCKW` lines end with `got N` (ticks since the last goal reached or item taken), so round trips with no `got` can be told apart: those are changes of mind.

All 41 maps, 2 seeds, against ca83983 (the "before" column has no turn class: its turns are in path):

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 0.66 | 0.58 |
| stuck s /bot-min | 3.91 | 3.82 |
| of which turn | - | 0.37 |
| of which path | 1.40 | 0.99 (1.34 by the old count) |
| dumb (noplan + noway + path) | 1.55 | 1.10 (1.47 by the old count) |
| repaths /bot-min | 1.87 | 1.59 |
| stranded s /bot-min | 1.94 | 1.86 |
| feeler avoids /bot-min | 2.36 | 2.13 |
| stuck events: crouch links | 53 | 41 |
| stuck events: door | 100 | 86 |
| stuck events: pushing-wall | 90 | 82 |
| stuck events: jump links | 147 | 152 |
| stuck events: final approach | 45 | 56 |
| goals failed | 272 | 225 |
| rooms visited % | 83.6 | 83.1 |
| items picked | 15,542 | 15,601 |
| secrets found | 91 | 94 |
| main component, all maps (nodes) | 982,432 | 982,372 |
| deaths | 6,434 | 6,336 |

The main component lost 60 nodes, all false links going: E4L4 73 (37 nodes reached by "walks" 80 units up) and E2L7 397 (a 24-unit vent 24 units up, whose mouth leaves the eye a window of one z unit; no items). E3L5's reachable items rose from 44 to 48.

`determinism.sh` identical on E1L1, E2L4, E4L2, E4L1, E4L8, E1L3, E4L6 and E2L7; the determinism-reviewer found no hazards (the turn class is observation only).

Seen on the way, not done yet:
- E1L3 has three spawn regions cut off from the rest (3 of its 8 spawns; the map with the most stranded time). Comp 76 (1,065 nodes): its way out is the blast hole 234/235 of SE13 group 59, and the two C-9 canisters in sector 336 stand in the walk test's way, so the region has no links at all. Comp 72 (741 nodes): behind glass (wall 718 with GLASS over it, sector 311 -> 429); a shot breaks it, and the graph takes it for a wall. A census of all maps' split reports names glass in 3 maps (E1L3, E3L11, E4L8).
- Final-approach stuck events rose (45 -> 56); not yet looked at.
- Round trips with no goal reached (`got` over 30) are the next thing to read in the path seconds: 55 item and 26 roam ones in one seed.

### Cell doors made of bars, a swimmer's start node (2026-12-25, fourth batch)

E1L3 was the map with the most stranded time: three of its eight spawn points lay in regions the graph had cut off, and a bot that spawned there stood until it died (about 13,000 stranded ticks a match, a fifth of all bot time on the map). The first guesses were wrong (the C-9 canisters in the blast hole 234/235, and a pane of glass). The split report's border pair said `blockwall:1191/915`: a blocking wall with MASKWALL4, bars, over it.

- **A swing door can be a row of bars.** The cell doors 319 and 322 are ST23 swing doors with an SE11 like any other, but the door sector is a sliver as high as the room, and what stops a player is the blocking masked wall on it. The build "opens" doors by their heights, so clipmove still met the wall's block bit and no link passed. `Nav_OpenDoors` now clears the block bit on the walls of an ST23 sector with an SE11 (both sides of each red wall) and `Nav_RestoreWorld` puts every one back; the links through get the door as usual, so the follower opens it with Use and A* treats the panel as it does any swing door. 11 such doors in 5 maps: E1L3 319, 322; E1L4 4, 5 (the underwater gates; switch-operated, their links are door|locked); E3L8 4, 5 and E4L6 104, 105 (glass); E4L5 338, 339, 342.
- **A swimmer in mid-water took its start node from the wrong room.** For a player not standing, the nearest-node search scores height loosely and another sector costs only 64 units, so in a deep sector a bot at mid-depth can be nearer to a node of the sector beside it than to its own floor. In E1L4's flooded submarine the sealed tanks 54-56 (142 trap nodes with no links in or out, 100 units over room 61's floor) won: the bot planned from a tank, failed, and was counted stranded. It showed only once more bots swam there (seeds 1 and 2 after the door fix; the sub's graph was the same before). `Path_BotNode` now takes the nearest node of the bot's own sector that is not a trap node, within 2,048 units, when the bot is under water and the best candidate is a trap node of another sector.

Graph: the main component grew on E1L3 (28,958 -> 30,766 nodes, spawns in it 5 -> 7; the eighth is in a region with links out), E1L4 (+571), E4L5 (+625, three more items), E3L8 (+5) and E4L6 (+6); all maps 982,372 -> 985,387.

All 41 maps, 2 seeds, against 77382cb:

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 0.58 | 0.55 |
| stuck s /bot-min | 3.82 | 3.80 |
| dumb (noplan + noway + path) | 1.10 | 1.07 |
| repaths /bot-min | 1.59 | 1.57 |
| stranded s /bot-min | 1.86 | 1.36 |
| rooms visited % | 83.1 | 83.2 |
| items picked | 15,601 | 15,694 |
| secrets found | 94 | 96 |
| goals failed | 225 | 225 |
| stuck events: door | 86 | 80 |
| stuck events: pushing-wall | 82 | 75 |
| stuck events: final approach | 56 | 48 |
| stuck events: jetpack links | 1 | 5 |

On the five maps alone: stuck events 0.66 -> 0.41 per bot-minute, dumb seconds 1.25 -> 0.98, stranded 4.18 -> 0.01, items 1,815 -> 1,908. E1L3's stranded ticks went from 12,749 and 14,638 (two seeds) to 0 and 0. E1L4 keeps 50 stranded ticks in one seed (sectors 61 and 41).

`determinism.sh` identical on E1L1, E2L4, E4L2, E1L3, E1L4, E4L5, E3L8 and E4L6; the determinism-reviewer found no hazards (every wall changed is recorded in the same statement and restored on all four build paths; the start-node scan runs in index order with a strict compare).

Seen on the way, not done yet:
- E4L5: a bot with a jetpack stuck on jetpack links from sectors 123/124 to nodes in 393 (the 4 extra jetpack stuck events).
- E3L6's region beyond its two turnstiles (1,249 trap nodes, one spawn): sectors 2 and 19 are SE0 rotating crosses with blocking MASKWALL4 walls inside the octagons 4 and 20; the game carries a player round with them. About 4,000 stranded ticks a match.
- Spawn regions that are still traps: E2L4's end area (2,253 nodes, no way out), E2L1 (200 nodes behind blocking walls 369 and 378), E4L7's region beyond the river 217 (next section).
- The C-9 canisters still stand in E1L3's blast hole 234/235 (a second way into the cells).
- `bot_mark`'s "goal x y z" field prints a fixed position per bot, not the goal; `goalnode` is right.


### A second jump out of a river, turnstiles (2026-12-25, fifth batch)

Two more spawn regions with no way back to the rest of the map.

**E4L7's river (217).** The region beyond it (7,986 nodes, three of the map's eight spawns) drains into the river, and the only way back is the bank 216, 28 units over the water. The bank runs at an angle to the river. A wading player's jump there is cut short (shallow water holds the eye 17 units over the floor and clips with a step height of 4), clipmove holds its box off the bank's wall, and it lands on the bank's lip with its centre still over the water. A second jump from the lip gets clear; `bot_simwalk` with the new jump arguments showed it tick by tick. `Nav_TestJumpInner` now has two more delay modes for take-offs in shallow water (ST1): hold jump, let go for one tick whenever the replica is back on the ground with the toggle still set, and hold again, for up to 64 ticks instead of 32. The follower needed no change: it already lets go of a held jump for a tick on the ground.

Tried without a height limit first: 4,126 new jump links on 19 maps (rise 24-31 units: 1,668; 32-39: 1,782; 40-47: 390; 48 and over: 156). The only stuck events on new links in a full sweep (9, both seeds) were on E2L9's 64-unit ledge 16 -> 161, where the replica lands on a lip and makes a full second jump and no bot does. So the second jump is tried only up to `NAV_WADE_HOP_MAX` (48 units); with the limit there were no stuck events on new jump links in either seed.

**Turnstiles.** E3L6's region beyond its two turnstiles (1,249 nodes, one spawn) was a trap. The crosses 2 and 19 are SE0 rotating sectors (GPSPEED 96) whose red walls block and carry MASKWALL4 bars; they stand 4 units over the octagons 4 and 20 and cut them into quadrants. The game turns the cross and pushes a player round with it. E4L4 has five more (pairs of arms 103/105, 113/115, 127/129, 139/141, 145/147 around hubs with no headroom). `Nav_IsTurnstile` takes an SE0 sector that is no ST30 bridge, has standing headroom and a blocking red wall. `Nav_OpenDoors` clears the block bit on its walls (kept with the bar doors' walls and restored by `Nav_RestoreWorld`), the sectors next to one are sampled after that (they were sampled with the arms still blocking, so no node stood near them and the first attempt joined nothing), and the turnstile's own sector gets no nodes, since they would turn with it. Rotating sectors with less headroom stay as they were (E4L10 568/569/572, E1L4 6/7/166/167).

In a match the bot walks at the arms and is carried round, about four seconds for the long way. Inside E3L6's turnstiles the replans rose from 11/19 to 75/80 a match and the feeler avoids from 67/106 to 228/233, with 2 stuck seconds there in one seed; a clip looks like a player pushing through a turnstile.

Graph, all maps: main components 985,387 -> 999,573 nodes. E4L7 +7,986 (spawns reachable 5 -> 8), E3L3 +2,138, E4L9 +1,454, E3L6 +1,362 (spawns 7 -> 8), E4L4 +666, E1L5 +580.

All 41 maps, 2 seeds, against d497973:

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 0.55 | 0.55 |
| stuck s /bot-min | 3.80 | 3.78 |
| dumb (noplan + noway + path) | 1.07 | 1.05 |
| repaths /bot-min | 1.57 | 1.62 |
| feeler avoids /bot-min | 2.16 | 2.29 |
| stranded s /bot-min | 1.36 | 0.64 |
| rooms visited % | 83.2 | 83.4 |
| items picked | 15,694 | 15,742 |
| secrets found | 96 | 98 |
| goals failed | 225 | 211 |
| plans failed across components | 40 | 22 |
| stuck events: jump links | 150 | 148 |
| stuck events: pushing-wall | 75 | 67 |
| stuck events: final approach | 48 | 38 |

Stranded time per map: E4L7 23.41 -> 0.00 s per bot-minute, E3L6 5.94 -> 0.00. On E4L7 alone rooms visited rose from 91.8 to 98.0%. E3L6 has 22 more deaths over the two seeds: the turnstiles are now a chokepoint bots fight at.

`determinism.sh` identical on E1L1, E2L4, E4L2, E4L7, E3L6, E4L4, E2L9 and E1L5; the determinism-reviewer found no hazards (the turnstile test reads map data only and runs before any wall is changed; walls saved once, restored on all four build paths).

Seen on the way, not done yet:
- E2L1's start corridor (18/4/5/19, one spawn, 200 trap nodes) ends at the rim of the warp pit 169; the ledge slivers 166/170 between them hold one node each, far along the rim, so no link steps off the corridor's end. The fall goes through two warps into the pool 20 (next section).
- E2L9: old jump links to ledge 161 from nodes 5577, 2011 and 2020 still give 14 to 17 stuck events over two seeds.
- E3L6: plans still fail from the subway cars (sectors 35, 36, 41).
- E1L5's pit 227 and E2L4's end area are still traps.

### Fence doors, switches on hidden floors, players shut in (2026-12-26, sixth batch)

This batch started from E2L1's start corridor (18/4/5/19, one spawn), the worst stranded map (10.95 s per bot-minute), and ended as three general things.

**Getting off the corridor's end.** The corridor ends at the rim of the warp pit 169; the ledge slivers 166/170 between them hold one node each. The joining pass now tries pairs two sectors apart when the sector between holds at most 2 nodes. The fall from there goes through three warps (shaft 214 -> 169 -> 9 -> pool 20), so a walk that falls through one warp follows up to 4 more, each wholly below where the fall comes out (E3L10 31 has three warps a unit apart sideways; without that rule 21 -> 31 became 21 -> 6). A fall through a force field into a warp is no link, and a jump across a force field is tested again with the field on (E2L1's pool jump through walls 154/155 was a free link). After that the graph says what the map does: the corridor drops players into pool 20, and the pool is shut in by force fields (lotag 47).

**Tried and shelved: ending it.** A bot stranded for 20 s walked to a deadly drop or a hurting floor in its region to respawn elsewhere (kept as a patch outside the repo). On E2L1 the gain was nil: the corridor spawn is drawn about 18 times a match and a suicide costs a frag. On E2L4's end area the trapped bots mostly died in fights first.

**Fence doors.** The two-hop borders made E2L2 worse at first (+0.18 stuck events per bot-minute): jumps "landed" on junk nodes inside the clip band of fence sprite 75, which stands on strip 232 between sectors 133 and 230. clipmove holds a player 116 units off a blocking wall sprite in front and 58 behind (its line is offset by walldist turned 45 degrees, and halved for a player already past the front line), and a walk that starts inside that band passes. Rejecting every node inside any blocking wall sprite's band changed 25 maps and cut main components (E2L2 -4,479, E2L6 -2,033, E4L3 -1,270, E4L2 -359, E3L8 -199): much of that connectivity runs through such nodes, some of it real (one-sided sprites, strips beside swing doors). Not kept; the census is future work.
What strip 232 really is: an SE31 floor with an ACTIVATOR (lotag 3113, switch 290, shot from a niche) that sinks 74 units and takes the fence with it, since HandleSE31 carries every sprite at rest on its floor. A two-state SE31 sector with standing headroom in both states, an activator, and a blocking wall sprite that is in a standing player's way in one state only is now a door (`sectSEDoor` 2, open height `sectFenceZ`): 17 on 9 maps (E1L2 114/117/211/229, E1L6 264/297, E2L2 232, E3L1 147, E3L11 98, E4L11 613/617, E4L3 136/140/142/145/146, E4L4 199). The build sinks the fence, samples the sectors beside it after that, and the links across carry the strip as their door. E2L2: 51 `walk[door|locked]` links each way between 133 and 230, the west region (4,463 nodes) leaves through the gate again, honestly this time. E4L3, with five such gates: stuck events 1.63 -> 0.59 per bot-minute.

**Switches on a floor another switch moves.** E2L1's force fields go off at four TECHSWITCH sprites (73-76, a combination needing two presses) that the build could not stand anywhere to press: they sit at the bottom of a slot in the control room's wall, on riser 278 behind panel 280, and both move when LIGHTSWITCH 17 fires activator 55. That switch is behind the C-9 crack 234/235. A sprite switch with no stand node now gets a second look with its sector's SE31, and every sector that activator runs, in the other state (sprites carried, all put back). Found that way it records the riser, its lotag and the floor height it is pressed at; it is live while the riser's own switch is, and the detour presses that one first, stands by while the floor moves, then presses its own switch. On E2L1 the whole chain runs from the map data: blast the crack, light switch, two tech switches, fields off (15 s with `bot_goto 20`). One more on E1L6 (sprite 140 on sector 297).
A force field's "door sector" is the room on one side of it (pool 20 itself), so the lock index's rule that links out of a lock's own sector are free made every link out of the pool "near a switch": bots in the pool planned through the field and pushed at it (36 stuck seconds a match). The rule no longer holds for fields.

**Players shut in.** With the switches known the pool is no trap, but nobody inside can open it. `Nav_ComputeTraps` now also marks shut-in nodes: no trap, but every way back to the spawn most of the map drains to passes a lock that opens only from its other side, with that lock and the node just inside it (429 on E2L1, 2,038 behind E4L3's ceiling door 20, which shuts by itself and has its touchplate outside; some on 37 maps, most of them rooms behind doors that stay open once opened). When a live player stands on one and its lock is shut, one bot outside sets out for the lock's switch at once (`BotPath_OpenLock`, `FETCH`), without waiting to walk up to the lock first, and does not go in. A player who has not moved since a bot last set out for them is not fetched again (the idle local player of the test matches spawned in E4L3's region and drew a fetch every 20 s). A bot shut in patrols what it can reach, looks again every 5 s, and waits at the node just inside the lock while a bot is on its way. Waiting there all the time was tried: it got bots out of E4L3's region sooner but they stood by a door for half a minute, which reads worse than patrolling.
The reports now count a bot shut in behind a shut lock as stranded. That makes E4L3 (+3.99 s per bot-minute), E2L3 (+1.00) and E1L2 (+0.40) look worse than before; those bots were "confined" and uncounted.

Graph, all maps: main components 999,573 -> 999,535 nodes (E2L1 -37: the pool's rim drops that were field-blocked; E2L2 -8 and E1L2 -6: junk nodes on fence strips; E3L11 +11).

All 41 maps, 2 seeds, against 5feb357:

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 0.55 | 0.55 |
| stuck s /bot-min | 3.78 | 3.77 |
| dumb (noplan + noway + path) | 1.05 | 1.02 |
| repaths /bot-min | 1.62 | 1.58 |
| feeler avoids /bot-min | 2.29 | 2.28 |
| stranded s /bot-min (after: shut-in bots counted too) | 0.64 | 0.53 |
| rooms visited % | 83.4 | 83.8 |
| items picked | 15,742 | 15,726 |
| secrets found | 98 | 98 |
| goals failed | 211 | 204 |
| failed plans, same component | 173 | 158 |

Per map: E2L1 stranded 10.95 -> 0.45 s per bot-minute (the fields go off within the first minute in both seeds), E4L3 stuck events -1.04. Worse: E2L3 +0.35 and E3L1 +0.23 stuck events per bot-minute (E3L1: jumps 12 -> 270 and in 241, links this batch did not touch; one match's noise or not, next batch looks).

`determinism.sh` identical on E1L1, E2L4, E4L2, E2L1, E2L2, E4L3, E1L2, E3L1 and E1L6; the determinism-reviewer found no hazards in two passes (the riser toggle and the fence sink are put back exactly on every path; `botPaths[]` and the fetch memory are written only in the bots' tick and reset at map load).

Seen on the way, not done yet:
- Junk nodes inside the bands of static blocking wall sprites (E2L6 324/200/208, E4L3 135/17, E4L2 68-71/378, E3L8, E3L5 202, E1L5 187).
- E1L2 155: a bot with a valid plan stands about 10 s at the wall 81/82 after opening it (10 to 17 stuck seconds a match, classed as path; there before this batch).
- E2L1: bots at the pool's rim (325) start detours for door 301 whose switch they cannot reach and give up at once (4 in one seed).
- E2L4's end area and E1L5's pit 227 are still traps; E2L9 jumps to ledge 161; E3L6 subway cars.

### Jumps at the limit, a hop at a ledge, a plan the follower threw away (2026-12-26, seventh batch)

**Tall jumps.** Of 328 jump stuck events in two seeds, 133 were jumps up 72 units or more. A jump ends when `jumping_counter` reaches 1280, eight ticks after take-off: the eye rises about 63 units, and clipmove lets a player onto a floor whose top is at least 20 units under the eye, so 83 to 84 units is the most a player can do. The replica proved such jumps with nothing to spare (E3L1 12 -> 270, 84 units from a ramp: 22 z units, a tenth of a unit), and two things the build cannot foresee each cost more than that: a take-off while moving down a slope (on the third tick the eye is already over standing height above the floor under it, the game takes its falling branch and the upward speed is 35 less for the rest of the jump) and a take-off with the eye still dipped from a landing. Two changes:
- The build proves a jump of `NAV_TALL_JUMP` (72 units) or more with a handicap: `BotSimState.jumpHandicap` takes `NAV_JUMP_HANDICAP` (80) off the upward speed once, on the tick the jump leaves the ground for good. About 250 jump links went on 18 maps (E3L5 52, E3L11 44, E3L7 38, E1L5 36); no main component lost a node.
- The follower takes such a jump only from within 48 units of the take-off node, standing still, with the eye at rest (within 2 units of standing height); until then it walks to the node at a speed that falls with the distance.

**A hop at a ledge.** A walk link's sweep can climb a full 20-unit step by a tick's luck: clipmove lets a player up only with the eye exactly at standing height, and the engine lets the eye rest up to 2 units low. E2L3's armour ledge (503 -> 288, an exact 20-unit rise behind a wall that runs at an angle) was its map's worst stuck spot, 37 stuck events in two seeds. A bot on a walk link that has made no progress for 8 ticks now asks clipmove what stops it (`Path_LedgeAhead`); when that is a wall with a floor 16 to 72 units over its feet behind it, it jumps. The same hop gets a bot out of a place its path never meant it to be (below).

**Respawn on a lift that left.** A player respawns at the spawn point's height. E2L3 has a spawn at the bottom of a one-way elevator (398, ST19): once the car has gone up, the bot appears 1,220 units under the car, is put on it by the first tick, and `Path_FeetZ` (eye + 40 while in the air) named a start node at the bottom of the shaft. The first plan started there and the bot waited ten seconds for the lift it stood on. In the air `Path_FeetZ` is now never under the sector's floor.

**A plan the follower threw away (E3L7 62/63).** The tall-jump sweep showed one bot standing 250 seconds in E3L7's swinging pen (two nested swing-door sectors with a rim 64 units high), replanning every tick, with no stuck event: A* lets a bot inside an open swing door's sector walk off (by its own sector or its start node's), and the follower's check "a panel now stands across one of my next links" allowed that only when both were the panel's sector. With the start node in the outer sector the plan was made and dropped every tick, which also kept the stuck timer from running. The follower now uses A*'s rule for the first link. The hop above gets a bot that fell in over the rim.

All 41 maps, 2 seeds, against 17f8600:

| metric | before | tall jumps only | after |
|---|---|---|---|
| stuck events /bot-min | 0.55 | 0.51 | 0.42 |
| of which jump links (count) | 158 | 118 | 112 |
| of which pushing at a wall (count) | 70 | | 48 |
| jump stuck events of 72 units or more | 133 | 50 | 40 |
| stuck s /bot-min | 3.77 | 3.78 | 3.45 |
| dumb (noplan + noway + path) | 1.02 | 1.11 | 0.88 |
| repaths /bot-min | 1.58 | 1.52 | 1.03 |
| feeler avoids /bot-min | 2.28 | 2.22 | 2.07 |
| stranded s /bot-min | 0.53 | 0.62 | 0.66 |
| rooms visited % | 83.8 | 84.1 | 83.9 |
| items picked | 15,726 | 15,820 | 15,592 |
| fall deaths | 22 | | 15 |
| goals failed | 204 | 214 | 245 |

The middle column's rise in dumb seconds is the E3L7 bot alone (path 1.24 -> 5.21 on that map; 0.90 after). Per map, stuck events per bot-minute: E2L3 -0.92 (its three spots 37 -> 0 events), E2L4 -0.65, E1L5 -0.53, E4L11 -0.46, E2L5 -0.44. Stranded time rose by chance, not by the graph (trap and shut-in node counts are the same): E1L5 +2.77 (who falls into pit 227), E1L2 +0.71, E4L8 +0.68; four seeds on E1L2, E4L8, E2L4 and E4L3 gave +0.39, +0.33, -1.11 and +0.17. Items differ by less than the spread between seeds (about 200). Goals failed are failed plans, and the rise is bots in places with no plan out: E1L5's pit (+14), E3L3 91 (+11), E4L3 (+12).

Seen on the way, not done yet:
- **E1L5's pit 227.** Done in the eighth batch (the way out is a long jump from its platform); the cave behind it is described there.
- E3L3 91, E3L2 91, E4L3 57/255/199/283: bots that fail every plan from where they are.
- LIFTWAIT timeouts: 10 in two seeds (E1L2, E2L4, E1L6).

### Stepping stones: the long jump out of E1L5's pit (2026-12-26, eighth batch)

E1L5's pit 227 was the largest source of stranded time (8.8 s per bot-minute on that map, a third of all stranded time): bots dropped in from the rim in fights and had no way out in the graph. The way out is a running jump from the platform in the middle of the pit (34, an ST30 bridge 64 units over the pit floor) onto a ledge on the rim (38, 96 units over it), 800 units away, and from there a tall jump up to the street. No pass tried the pair: 34 and 38 are not neighbours, and the walk between them drops to the pit floor and stops at a wall that says nothing about a jump.

- **Joining pass (`Nav_JoinComponents`).** A third kind of candidate, after neighbours and pairs across a sliver: from a sector across a neighbour whose floor is more than a step lower to another raised sector around that one ("stepping stones", `navJumpStone`). They have their own count of 8 per pair of parts, and only the jump test decides.
- **Proof.** Where a long flight meets the far ledge hangs on where it began. Proven from the node alone, 162 such links were made on 24 maps and bots fell short on most of them (jump stuck events 112 -> 166 in two seeds; E3L7 30 -> 55, 768 units and 64 up: 18 events). So a stepping-stone jump is made from a standing start (delay 0, no sideways shift), with the tall-jump handicap, and must also land from 24 units behind the node and from 24 units ahead of it (`NAV_STONE_SLACK`). A sector the take-off sector already borders, or already reaches across a sliver, is no stepping stone: that pair is a candidate of its own, and the same two nodes would be linked twice (found by the determinism review). 36 links on 14 maps are left.
- **Following (`NLF_STANDJUMP`, the bit that means "press jump" on surface and teleport links).** The bot slows down toward the take-off node (the node is on the edge of a drop, and a bot arriving at a run slid off the end of the platform), takes off within 20 units of it at under 4 units a tick with the eye at rest, walks back to the node only while it is nearer than the target, and replans at once when it finds itself on the ground at neither node's height (down in the gap), instead of pushing at the foot of the far ledge.

All 41 maps, 2 seeds, against 7f4f964. The graphs of 17 maps differ (14 with stepping-stone jumps, 3 with a walk, drop or crouch link that the new pairs found); the other 24 graphs are identical to before.

| metric | before | after |
|---|---|---|
| stranded s /bot-min | 0.66 | 0.45 |
| stranded s /bot-min, E1L5 | 8.83 | 0.00 |
| trap nodes: E1L5 / E1L3 / E4L1 | 5,341 / 1,406 / 7,006 | 4,002 / 918 / 6,919 |
| nodes outside the main part, E3L11 | 4,788 | 3,812 |
| stuck events /bot-min | 0.42 | 0.42 |
| of which jump links (count) | 112 | 106 |
| stuck s /bot-min | 3.45 | 3.48 |
| dumb (noplan + noway + path) | 0.88 | 0.87 |
| rooms visited % | 83.9 | 83.9 |
| items picked | 15,592 | 15,670 |
| goals failed | 245 | 237 |

Stepping-stone jumps in the two seeds: 37 take-offs (`LONGJUMP` log lines), 1 stuck event on such a link. On E1L5 over four seeds, stuck seconds inside the pit went from 96 to 7 and failed plans from 14 to 0.

Determinism: `determinism.sh` with `SEED=1`, 4000 ticks, 8 players on E1L1, E2L4, E4L2, E1L5, E1L3, E2L9 and E3L2; the determinism-reviewer on the diff.

What E1L5's pit and cave really are (map data), for whoever takes on the rest:
- The teleporter 477 in the pit leads to secret room 440, a dead end (its doorway 228 ends at a sill no player passes; door 360 leads to a monitor booth).
- The tunnel 82 from the pit to the cave system (1,731 nodes, entered in the graph only by jetpack) is blocked by the platform 34 as it stands at rest: hand switch 382 (lotag 3133) turns the platform 90 degrees and opens a lane 352 units wide to the tunnel's mouth. The graph is built with bridges at rest, so it has no link there. With the platform turned, the jump to ledge 38 is gone (its end is 924 units away).
- In the cave, hand switch 397 (lotag 4770) raises eleven SE31 floors (88-98) into a spiral staircase up to 280, 407 and 408; the build puts two-state movers in the state with more headroom, so the steps are down. 408's "window" 223 is 192 wide between two 12-unit slits: no player's box fits, and its one node is junk. Touchplate 7777 in 408 sets off the canyon's earthquake (77-80). Switch 142 in 410 raises 411 to the niche 412. The way out of the cave is back through the tunnel.
- So the cave needs links that exist only with a bridge turned (and a detour to turn it back for the jump out). Not done: no bot reaches the cave on foot today, so it costs exploration, not stranded time.

### Glass panes, a switch judged from where the bot stands, a barrel on a conveyor (2026-12-26, ninth batch)

Five changes, found by following failed plans and the dumb stuck seconds they led to.

- **A switch's stand node off its sector's floor (`NavSwitch_t.standOver`).** E4L7's door 60 (an ACTIVATORLOCKED) has its access switch in corridor 116, and the node to press it from rests 8 units over its sloped sector floor, on the corridor's sill. The build judged Use reach from the node's height; `Path_SwitchLive` judged it from the sector floor, 8 units lower, and called the switch dead: 50 "no switch can be reached" give-ups in four seeds, bots shut in behind the door for most of a match. The runtime check now adds the height the node rested over the floor at the build. 45 switches on all maps have such a node (`nav: switch ... units over its sector`). On E4L7 over four seeds: give-ups 50 -> 0, `CONFINED` lines 275 -> 32, goals failed 17 -> 6, dumb seconds 0.96 -> 0.76 per bot-minute. No other map's match changed.
- **Glass panes (`BotNav_GlassWall`, `Nav_IndexGlass`, `Path_GlassAhead`).** A blocking masked wall with GLASS or STAINGLASS1 over it breaks at any hit and stops blocking (`A_DamageWall`); the graph treated the 101 of them (17 maps) as walls. E4L4's gate force fields have their outside switches in two ticket booths (166, 168) behind glass at the back of a counter: with the fields up, bots behind the gate failed plan after plan (128 `CONFINED` lines in two seeds). The build takes the block bit off glass with the bars and turnstiles, and a bot whose next step runs into a pane stands and shoots it at its nearest point, at the middle of the opening's height (the pane is looked for only in sectors within two of one; a bot on the counter has its centre in the room outside). The fan-shooting code carries it: `glassWall1`, `BotMove_t.aimWall`.
- **A jump from a crouch node.** The booth's link runs from a node on the counter's lip, under an opening 32 units high, and the game starts no jump with 56 units or less of room: what the build proved was the key held while the player walked across the counter and dropped in. The follower pressed jump within 128 units of the take-off, walked on, and went back to the take-off when the hold ran out, to and fro (20 stuck events in four seeds on E4L4). From a crouch take-off it now holds the key all the way and never goes back: 20 -> 4. The same cleared E2L6's vent 335, a "jump" between two crouch nodes on a flat floor (7 stuck events in two seeds -> 0).
- **A prop that moves ahead of the bot.** The glass opened a route on E1L4 up conveyor shaft 282, which carries a nuke barrel at 8 units a tick; a bot behind it made "progress" every other tick, never stalled, and so never looked for a prop in its way (29 dumb seconds in two seeds, the bot holding full speed and moving 8 units a tick). A bot on the ground moving under 24 units a tick now looks at once, and lets go of a prop that has moved 256 units further off than when it took aim (`fanDist`; a fixed distance re-armed the aim every tick on wide props: 4,030 `FAN` lines for one rubber can on E4L1).
- **Patrol spots with no way to them (`roamFailSect`).** A secret behind a breakable or a lock scores highest every time the bot picks a patrol spot, and each plan that finds no way costs a second or two of standing (E1L4: one bot, seven plans to the same secret; E4L3 176 and 274). The spot's sector is left alone for two minutes, only when the search itself found no way (not when the trouble is the start).
- **Start node beside a one-shot room.** A bot that respawns over E3L3's water 151 beside the platform 91 (a one-shot room that has not arrived) took a platform node as its start and failed two plans; `Path_BotNode` takes a node of the bot's own sector instead, as for swimmers beside a trap.

All 41 maps, 2 seeds, against a1edd9b. 15 graphs differ (the maps with glass a node or link runs into): 6 more nodes, 991 more links, 167 more nodes in the main parts, 6 more items reachable.

| metric | before | after |
|---|---|---|
| stuck events /bot-min | 0.42 | 0.39 |
| stuck s /bot-min | 3.48 | 3.45 |
| dumb (noplan + noway + path) | 0.87 | 0.79 |
| of which path | 0.76 | 0.68 |
| stranded s /bot-min | 0.45 | 0.33 |
| stranded s /bot-min, E4L3 | 4.73 | 0.00 |
| goals failed | 237 | 174 |
| failed plans, same component | 184 | 122 |
| door stuck events (count) | 71 | 61 |
| rooms visited % | 83.9 | 83.6 |
| item reach % | 84.0 | 84.2 |
| items picked | 15,670 | 15,854 |

28 `GLASS` lines in the two seeds (E1L4, E4L3, E4L4, E4L6, E4L11). E4L3's stranded time was bots shut in behind a pane. Worse: E2L6 (dumb 1.31 -> 1.63: more seconds at spots it had before, 307, 16 and 184), E2L4 (stranded +0.55, the end area's spawn, as before).

Determinism: `determinism.sh` with `SEED=1`, 4000 ticks, 8 players on E1L1, E2L4, E4L2, E4L4, E4L7, E1L4, E4L3 and E3L3; the determinism-reviewer on the diff, twice (no desync hazards; its four correctness findings fixed: the glass branch counts as progress, the aim point, letting go of a pane the bot has left or died at, patrol spots barred only on "no way").

Still open, from this batch's survey:
- E2L6 307, 16, 184: dumb path seconds.
- E2L2 105 -> 107: gate bridges 101/108 whose switch stands behind the gate (26 failed plans); E2L8 lock 218 with no switch a bot reaches; E2L4 356/357.
- Dumb "path" seconds by spot: E4L2 129, E2L2 157, E2L8 510, E1L2 84, E4L11 208, E4L1 152, E3L10 64, E2L1 4.

### Links through bars; a fence on a platform strip (2026-12-26, tenth batch)

The worst "following a path, not moving" spot of the ninth batch was E4L2 sector 129 (31 s in two seeds): bots slid to and fro along a grate for the RPG ammo behind it. The alcove behind (70, one of four dog cages 68-71) hung on the main component by one walk link each way through a node that lies exactly on the grate's line: clipmove ignores a line the move starts on or behind.

- **No link across bars.** `Nav_BarsCrossed` tests the straight line between two nodes against every blocking wall-aligned sprite near them (the sprite counts 58 units past each end, half its side blockers' reach), at the eye heights of both ends. A walk that crosses one fails as blocked, naming the sprite as clipmove would (so a jump is still tried); a jump is refused when bars cover every eye height between its top (63 units up) and its lower end; a copied reverse walk is not made through a one-sided sprite. The sixth batch threw out the nodes in the bands and lost real ways along such sprites; here the nodes stay. Vent grates, panels and fans are exempt: the graph runs through them and bots shoot them (the first try cut 3,600 nodes off E2L7's vents).
- **Fences on platform strips.** With the junk links gone, E1L5 lost 14 items: the old graph ran through bars standing on strip 187 (ST16, 64 wide, the length of a passage, with an ACTIVATOR that access switch 6543 fires). That is a fence door of a second kind: the strip sinks to the next neighbouring floor (64 units, into slot 189) and takes the bars along. `Nav_MoverStates` gives it two states, `Nav_SectLotag` no longer calls it a lift, `Nav_FenceBlocks` leaves the slot it sinks into out of its test. Bots now go to the access switch (one `DETOUR-OPEN` for 187 a match) where they pushed at the bars before (19 stuck seconds at 188/190 in two seeds, now 0).

What left the main component, all behind bars that never move: E4L2's cages 68, 70, 71, the cage roofs and the secret 101-103 behind cage 68 (377 nodes, 2 items); E3L5's fenced crater 111 (125 nodes, 1 item); E2L7 366/368 (28); E3L11 101/102 (30). How a player gets into E4L2's secret behind cage 68 is a question for the user.

All 41 maps, two seeds, against the ninth batch:

| | ninth batch | tenth batch |
|---|---|---|
| stuck events / bot-min | 0.39 | 0.39 |
| stuck s / bot-min | 3.45 | 3.46 |
| dumb stuck s / bot-min | 0.79 | 0.77 |
| stranded s / bot-min | 0.33 | 0.37 |
| rooms visited % | 83.6 | 83.0 |
| item reach % | 84.2 | 84.1 |
| items picked | 15,854 | 15,793 |
| goals failed | 174 | 159 |
| failed plans, same component | 122 | 114 |

Per map, dumb seconds per bot-minute: E4L2 1.29 -> 0.29, E1L5 1.12 -> 0.88; E3L5 0.51 -> 1.04 (jumps from 121/153 onto the ledges 60/61, links this batch did not touch; the spot was there before with 13 s, now 31: next). E2L4's stranded seconds rose 1.6 with the same number of `STRANDED` events in four seeds (how long a bot spawned in the end area lives).

### Past a waypoint at a run; one-sided rails (2026-12-26, eleventh batch)

**E3L5 60/61** (the spot the tenth batch left): two crawl windows, 48 units high and 181 deep, between an upper room (121, the window 24 to 40 units over its floor) and a lower one (153, 76 to 100 under it). A trace showed bots going through at 170 units a tick: on the ground in the window for one tick, 98 units from the landing node (reached means within 48 before a crawl link), out in the far room the next. They turned round and pushed at the ledge under the window until the stuck check replanned, and its hop sometimes carried them back through, where the same happened from the other side.

`Path_SkipAhead` skipped only along plain walks. It now also skips past jump, drop and crouch links without a door or lift, on evidence that they are behind the bot: on the ground, not in a jump, feet within a step of the target waypoint's height, and a standing walk with no drop gets there (`BotNav_CanWalkTo` reports whether only its crouched retry passed). While the current link is one of those it looks every other tick. The first version had no height test and made things worse elsewhere (E2L5 202: a bot 32 units under a crawl node "walked" to it, because getzrange's box reports a ledge's floor from its foot; crouch stuck events 33 -> 44).

**One-sided rails.** The tenth batch cut E2L7's lower bunks (366/368, 28 nodes) off: a bot that got onto one failed every plan. Their side rails are one-sided blocking sprites, passed from behind, and the nodes on the rail's line are reached only from behind; `Nav_BarsCrossed` took a start on the line for the front. Now a one-sided sprite blocks only a line that starts strictly in front of it.

From the review of the tenth batch: a fence door is opened straight to the height found at the marking, and the prefilter around a sprite is 8192 units (a sprite over 4,000 long was missed near its ends).

All 41 maps, two seeds, against the tenth batch:

| | tenth batch | eleventh batch |
|---|---|---|
| stuck events / bot-min | 0.39 | 0.40 |
| stuck s / bot-min | 3.46 | 3.44 |
| dumb stuck s / bot-min | 0.77 | 0.78 |
| jump stuck events | 107 | 100 |
| repaths / bot-min | 1.00 | 0.95 |
| rooms visited % | 83.0 | 83.4 |
| items picked | 15,793 | 15,896 |
| goals failed | 159 | 166 |

E3L5: stuck events at the windows 16 -> 0, dumb seconds per bot-minute 1.04 -> 0.58; about 470 skips past such links per sweep of 41 maps. The total did not move (the other maps' differences are the usual scatter between two matches). The review added two conditions before the last sweep: the feet at most 16 units under the target (a rise of 18 to 20 units is a jump link where the settled eye cannot walk it, and the walk test does not replay that) and no jump hold pending.

One sweep before the last had nine stuck events of one kind on E4L4 in one seed, bots standing on the lip of booth 168's counter; not from the skip (no skip by those bots), and none in the last sweep. Found there and left open: the counter sector 167 has 32 units of room, and its portal lets a player in only with the eye in a band 8 units high (20 over its floor, 4 under its ceiling). A crouched eye is under the band; a standing eye is pressed to the top of it after each tick but is above it when clipmove runs. The build's link passes with the eye on its way down from standing. Ducking when stalled was tried: the low eye makes the counter's front a wall, pushmove throws the bot back off the lip, and it jumps up again.

Determinism: E1L1, E2L4, E4L2, E3L5, E2L7, E4L4.

### Pushing at a lock after a failed detour (2026-12-26, twelfth batch)

A fifth of all stuck events (162 of 806 in two seeds) were on a link whose lock was shut. Sorted by what the bot had last done about a lock: 51 of them came within ten seconds of a detour that gave up, at a different lock. After a give-up no detour started for ten seconds, and the path went on through the next lock as if it would open: the bot walked up to it and pushed. E2L2: a detour for door 101 found no way, the bot's next path met the fence door 232, two stuck events at the bars. E3L3: the underwater doors 188 and 191 lead into one room with their switch inside it; giving up on 188 sent the bot to 191.

The wait was there because a bot remembered one given-up lock: between two locks it could open neither of, each give-up forgot the other, and without the wait the two detours (and their full searches) would alternate every tick. Now a bot remembers four (`Path_GiveUpOn`: the same lock's slot, else the one that runs out first), the wait is one second, and ten only when a lock still given up on had to be forgotten for a fifth. A give-up on a remote door covers every door of the same remote lotag.

All 41 maps, two seeds, against the eleventh batch:

| | eleventh batch | twelfth batch |
|---|---|---|
| stuck events / bot-min | 0.40 | 0.36 |
| stuck s / bot-min | 3.44 | 3.37 |
| dumb stuck s / bot-min | 0.78 | 0.72 |
| door stuck events | 68 | 42 |
| stuck events on a locked link | 162 | 86 |
| failed plans, same component | 106 | 114 |
| rooms visited % | 83.4 | 83.3 |

Six maps with the most such events, four seeds (E2L2, E3L3, E4L1, E1L2, E2L11, E4L8): stuck events 0.52 -> 0.36, dumb 1.18 -> 0.89.

Left for the next batch, found on the way: E4L8's teleporter booths (104 <-> 277, each behind a ceiling door). A bot that lands in 277 runs out through the open door 278, 51 units from the door's node on the one tick it is inside (reached means 48), turns round in the room beyond to "reach" it, overshoots into the booth and is teleported back; it went to and fro four times in eight seconds. E3L3's inner rooms need the card switch 6 (locks 61 and 219) before the switch for 188/191 can be reached; those detours time out.

Determinism: E1L1, E2L4, E4L2, E2L2, E3L3, E4L8.

### Past an open door at a run (2026-12-26, thirteenth batch)

E4L8's teleporter booths (104 <-> 277) each stand behind a ceiling door. A trace of one bot: it lands in 277, runs out through the open door 278 and is inside the door's sector for one tick, 51 units from the door's node (a waypoint before a door link counts as reached only within 48). Outside, its waypoint is still the door's node behind it: it turns back, overshoots into the booth and is teleported to 104. Four round trips in a row, twice in one match. The eleventh batch's skip left door links out.

`Path_SkipAhead` now takes walk, swim and crouch links through a door that stands open as passable too (`Path_IsOpenDoorWalk`: not locked shut, the bot not inside the door's sector). The bot is past the door when the standing walk to a waypoint beyond crosses no door sector (`BotNav_CanWalkTo` gives the door its sweep enters) and the walk back to the node before the door's link crosses that door. From review: sliding panels, flat stretch walls and force fields are left out, since the walk sweep names only door sectors it enters; so is a swing door while it turns (the follower keeps clear of the swing); a skip through a lock that a detour opened clears the count of repeated detours, as arriving does; and the test runs only within 512 units of the door's node.

All 41 maps, two seeds, against the twelfth batch:

| | twelfth batch | thirteenth batch |
|---|---|---|
| stuck events / bot-min | 0.36 | 0.36 |
| stuck s / bot-min | 3.37 | 3.47 |
| dumb stuck s / bot-min | 0.72 | 0.76 |
| door stuck events | 42 | 29 |
| stuck events at E4L8's door 278 | 11 | 0 |
| stranded s / bot-min | 0.35 | 0.31 |
| rooms visited % | 83.3 | 82.7 |

Six maps, four seeds (E4L8, E1L1, E2L8, E3L2, E1L2, E4L1): stuck events 0.36 -> 0.24 (E4L8 -0.47, E2L8 -0.31), door stuck events 20 -> 6, dumb 0.91 -> 0.89. The rise in dumb seconds over all maps is three spots that have nothing to do with doors and come and go with the seed: E2L4's item on the rim over the reactor pit (26 s; below), E1L2 155/185/84 (43 s; 44 in the eleventh batch's sweep, 13 in the twelfth's).

Found on the way, for the next batch:

- E4L1's armor closet 23: its swing door 24 is a block 68 units high with 32 units of room over it. A bot opens it, and the link in now crosses the open panel, so it jumps in over where the block stood; inside, the one link out (1418 -> 22677) is marked as blocked by the open panel (both nodes are 15 to 20 units inside the panel's clip band) and the bot is shut in until it dies (49 s in one match). The replica walks out along the panel.
- E3L8 86: a "jump" from shallow water onto a rim node 80 units up that belongs to the water's own sector. The jump test takes a landing back in the water as arrival, because it skips the height check for a water take-off in the target's sector.
- E4L8 318: door 138 has only electrified rail (HURTRAIL, sector 317) in front of it. A* plans the walk at its damage cost and the ledge guard's momentum check brakes it at the rail's edge every time.
- E2L4: an item on the rim of ledge 238 over the reactor pit 253. The bot that takes it stands with its centre over the pit and the guard brakes every move off the rim.

Determinism: E1L1, E2L4, E4L2, E4L8, E2L8, E3L2.

### Four dumb spots and a jetpack under a low roof (2026-12-26, fourteenth batch)

The four spots the thirteenth batch found, plus one more from the same sweep.

- **Boxed in behind an open swing door** (E4L1's closet 23). Every link out of the node crosses the open panel's clip band, so A* had no first step and the bot was "confined" in the closet (63 s in two seeds, 49 s in one match), though the replica walks out. `Path_NodeBoxedIn`: a start node whose links out all cross a panel that is in the way may take one of them (`astarStartBoxed`, set wherever `astarStart` is: A*, the cost field, the start-node choice), and the follower's panel check allows the same.
- **A jump out of water that lands back in it** (E3L8 86). The jump test skipped its landing-height check when the take-off was a water node in the target's sector; it now skips it only for a water target.
- **A planned walk across a hurting floor** (E4L8: the electrified rail 317 is the only way to door 138). The ledge guard's momentum check takes no hurting floor at the bot's own height for danger while the bot is on a walk or crouch link that carries damage (`planHurt`, `levelOk` in `Path_DangerAt`). A pool under a rim still brakes: a first version let every hurting floor pass, and bots slid off rim walks into E4L8's slime pool 171.
- **On a rim** (E2L4: an item on the edge of ledge 238 over the reactor pit). A bot braked onto a rim stands with its box on the ledge and its centre over the drop; every probe from there is over the drop, so the guard reversed the input every tick and the bot twitched on the spot for 17 to 26 s a sweep. On a rim a move back toward the last safe ground (`safePos`, within 512 units and 48 in height) is never braked, since the brake's reversed input would push outward; any other move is judged as before. With no safe ground known nearby, a move is judged by where it ends (probes from 288 units).
- **A jetpack under a low roof** (E3L10 75 -> 85, a ledge 86 units up with the take-off's ceiling 49 over it). The game holds a flying eye 18 units under the ceiling, the link's flight height was over that, and the follower climbed for ever (24 s in one match). `BotNav_FlyEye` gives build and follower one flight height, never nearer the take-off's ceiling than 19 units, and the build no longer looks for the sector at that height with `updatesectorz` (it found the room above).
- `Path_SkipAhead` takes no skip whose walk crosses a hurting floor or its rim (`BotNav_CanWalkTo`'s `hazard`): the links round a pool were planned, the straight line across its corner was not.

All 41 maps, two seeds, against the thirteenth batch:

| | thirteenth batch | fourteenth batch |
|---|---|---|
| stuck events / bot-min | 0.36 | 0.32 |
| stuck s / bot-min | 3.47 | 3.34 |
| dumb stuck s / bot-min | 0.76 | 0.62 |
| of which no way | 0.04 | 0.00 |
| of which path | 0.65 | 0.54 |
| jump stuck events | 99 | 92 |
| door stuck events | 29 | 24 |
| failed plans, same component | 130 | 125 |
| stranded s / bot-min | 0.31 | 0.41 |
| rooms visited % | 82.7 | 82.9 |
| `CONFINED` lines in E4L1's closet 23 | 2,428 | 0 |
| stuck seconds on E3L10's jetpack link | 24 | 0 |
| stuck seconds at E2L4's rim 253 | 26 | 4 |
| stuck seconds at E4L8's rail 318 | 5 | 0 |

Eight maps, four seeds: dumb 1.09 -> 0.75, stuck events 0.41 -> 0.33.

The stranded seconds went up on two maps, neither by a bot getting somewhere new. E4L8: bots that fall into the slime pool 171 (a trap, 64 units under its rim) now live longer there. The jump test's old rule had made "jumps" out of the pool that landed back in it; bots stood in the slime trying them and died in half a minute, and without them they swim about for up to 105 s. No more bots fall in than before (five in four seeds, four now). E1L2: 5,024 of its nodes are shut in behind locks, the count swings between 280 and 2,370 ticks a match from seed to seed, and seed 1 drew the high end.

Open, from this batch: a 64-unit bank out of shallow water. The replica makes it with a second hop and no bot does (E2L9 16 -> 161, capped at 48 units by `NAV_WADE_HOP_MAX` for that reason); the same jump would be the way out of E4L8's pool.

Determinism: E1L1, E2L4, E4L2, E4L8, E4L1, E3L10, E3L8.

### Doors a walk only brushes, shore jumps, floors that give way (2026-12-25, fifteenth batch)

Six fixes from the fourteenth batch's sweep, and one new mechanic the first of them uncovered.

- **A walk that brushes a door** (E2L8 510: the card door 88 at the end of a corridor; bots pushed at the shut door on links that knew no door, 21 dumb seconds in two seeds). A walk records the door it enters, the door nearest its end and the door it starts in; one that runs along a shut door's face inside the player's clip width had none of the three. `Nav_IndexDoorFaces` lists every wall that faces a door sector (`navFaces`; one-shot rooms have no shut face, `Nav_HasDoorFace`), `Nav_BandDoorsAt` collects the doors whose face a sweep's position is within `PLAYER_WALLDIST + 16` of (`info->bandDoor[2]`), and `Nav_TestMove` tests the walk again with each of them shut: a walk that fails then carries that door. A reverse walk is tested, not copied, when the forward one had no door but brushed or started near one (`Nav_TryPair`).
- **A blast trip through a locked door.** A bot on its way to shoot or bomb a breakable planned through locked links (the detour to the lock's switch is dropped while a blast is on), then stood at the lock. `Path_LinkUsable` refuses locked links while `blastSect >= 0`; `PLANCUT` names them `locked-blast`.
- **Shore jumps** (E2L9: from 39 and 15 onto ledge 161, 60 units up, across a corner of the pool 16; 18 dumb seconds). The game ends a jump after four ticks while the player is over shallow water with the eye under 56 units over its floor, so a jump begun at the water's edge is cut at about 12 units; the build's replica took off from further back. For a jump up of 24 to 71 units from dry ground whose first 96 units lie over ST1 water with a floor about level with the take-off, the follower takes off from a spot 300 (or 200) units behind the node on the jump's line, standing still, and a wading bot walks out of the water to that spot first. Not from a take-off that is itself in water, nor over water more than 16 units under the take-off (E3L1 241's walkway: bots walked back along the ramp for a run-up).
- **Held up short of a switch** (E4L2: switch 7 for force field 254; its stand node lies in a wall's clip band and a bot stood 101 units from it for 27 s). A bot within 256 units of the stand node, in its sector, on the ground, that has not moved 16 units for 15 ticks presses from where it is (`heldUp`, `standStallPos/Tick/Seen`). Not for shot or touch switches.
- **Floors that give way** (E2L8 538/539, the corridor behind door 88). A TOUCHPLATE's sector floor is held at the sprite's height by A_Spawn (the map floor is kept in T3) and sinks to the map floor when stepped on; with hitag 1 it stays down. An SE2 earthquake sector starts level (the map slope is kept in T6) and tilts 16 a tick for 95 ticks once its MASTERSWITCH fires, so a slope over 1,520 stops at 1,520. Together they turn a level corridor into a ramp down to the caves 540/541 for good, the first time anyone walks in. The graph was built level: once door 88's links were right, bots got in for the first time and stood on a ramp the graph knew as a floor 64 units higher (33 stuck events in four seeds). `Nav_SettleQuakes` puts such sectors in their final state for the build (`nav: sect N gives way`; 20 sectors on 10 maps) and `Nav_RestoreWorld` puts them back. A sector that is also an SE31/SE32 door keeps the mover's heights.
- **A low prop in the way** (E1L1's hydrant 215 in street 180, 19 units high; 4 to 20 stuck events on a walk link 1,573 units long). `Path_LedgeAhead` (a bot stalled for 8 ticks on a walk link jumps a ledge 16 to 72 units high) now also takes an upright blocking sprite's top for the ledge.

All 41 maps, two seeds, against the fourteenth batch:

| | fourteenth batch | fifteenth batch |
|---|---|---|
| stuck events / bot-min | 0.32 | 0.32 |
| stuck s / bot-min | 3.34 | 3.22 |
| of which door | 0.21 | 0.17 |
| dumb stuck s / bot-min | 0.62 | 0.64 |
| repaths / bot-min | 0.93 | 0.86 |
| stranded s / bot-min | 0.41 | 0.31 |
| rooms visited % | 82.9 | 83.3 |
| goals failed | 174 | 142 |
| failed plans, same component | 125 | 102 |
| pushing-wall and final-approach stuck events | 56 | 41 |
| door stuck events | 24 | 36 |
| dumb seconds in E2L8 510 | 21 | 1 |
| dumb seconds at E2L9's pool 16 | 18 | 3 |
| stuck events in E1L1's street 180 | 4 | 0 |
| stuck events at E1L3's swing door 306 | 20 | 3 |

Eight maps, four seeds (E2L8, E1L5, E1L1, E3L5, E4L10, E4L5, E4L2, E2L9): stuck events 0.27 -> 0.22, dumb 0.57 -> 0.50.

The dumb figure did not move because two old faults became countable, neither made by this batch:

- **Shrunk bots** (E3L2 131: 2 -> 25 dumb seconds; E4L4 229/245). A player hit by the shrinker has its eye 24 units under the floor's height and jumps about 8 units; the bot plans as if it were full size and jumps at a ledge on the spot until it grows back. Which matches see a shrink at a ledge is chance.
- **An item behind a blocking wall** (E2L7 54: chaingun 160 on a shelf in niche 369, behind blocking portal walls). Bots walk to the wall, cannot take it and try again for several seconds. In the fourteenth batch they slid to and fro along the wall, which counted as movement; now they jump on the spot (0 -> 11 dumb seconds).

Door stuck events went up because more links know their door: stops that were "pushing at a wall" or "final approach blocked" are door events now.

Open, from this batch: shrunk bots (no jumps while shrunk, and keep away from enemies); items a bot cannot take (give the item up after an arrival that did not take it); the 68 tall jumps from E2L8's collapsed ramp 539 back up to corridor 536 (16 dumb seconds in two seeds); E3L1 241's jumps from the water onto the ramp's rim (26 dumb seconds in four seeds, as before); E1L5's falls in 227, 245 and 163; and `Nav_SettleQuakes` should save a touchplate floor with `Nav_SaveSector` (in a breakable sector or an ST25 doorway, which `Nav_OpenDoors` also saves, the two restores would run in the wrong order; no Atomic map has one, and the build would log it).

Determinism: E1L1, E2L4, E4L2, E2L8, E2L9, E3L2, E1L5.

### Shrunk bots and things a bot stands at but does not get (2026-12-25, sixteenth batch)

The two faults the fifteenth batch made countable, and what they led to.

1. **Shrunk bots plan as shrunk.** The game sinks a shrunk player's eye 32 units a tick against the pull back to standing height, so it rides 24 units under the floor's height: clipmove takes any floor over a unit higher for a wall and a jump rises about 8 units. `Path_LinkUsable` refuses upward walk, crouch and jump links for a shrunk bot (`astarShrunk`, set wherever `astarBot` is; a sloped floor is no step), a plan made at the other size is dropped (`BotPath_t.planShrunk`), and a shrunk bot neither jumps at a ledge ahead nor uses the feelers (from an eye under the floor's height every sector edge reads as a wall: bots zigzagged on level ground). It takes nothing either (every pickup in GAME.CON starts with `ifp pshrunk`), so it drops its item goal and chooses none, and a failed patrol plan made while shrunk does not put the sector on the two-minute list.
2. **A respawned thing takes six ticks to hand itself out** (GAME.CON's `ifcount 6`; `move` resets the count when it comes back). A bot that had waited on the spot counted "on top of it and still there" for five ticks and gave up one tick early. The count runs only for a thing whose own count is 8 or more (a thing no player has seen yet is asleep in STAT_ZOMBIEACTOR and counts nothing: it is given up as before).
3. **Things left alone for three minutes** (`BotAI_t.noTakeSprite[4]` with the picture, since sprite numbers are used again). A bot that arrived, with the thing still there after five ticks, or at once when it is out of the game's reach from where the path ended (out of sight looking from 8 and 40 units over it, as the game looks from 0 to 41; or the height alone over 844 in `A_FindPlayer`'s measure, unless the bot swims and can still sink), remembers it. Before, only the last goal was skipped, so the same thing was chosen again after one other goal (E2L7 54: the chaingun in niche 369, 11 dumb seconds -> 2; E4L2's ammo 312 behind a wall; E2L4's devastator on the reactor pit's floor under the catwalk). Only within 640 units of the thing: the path code also reports the end of a detour as an arrival, and a thing on E3L6's train has moved on.
4. **"Arrived" by the sector floor's height only when standing on it.** `p->truefz` is the sector's floor also under a walkway of sprites, and `on_ground` stays set under water: a bot 900 units over the gun in E2L4's pit, or swimming 200 over one on a pool's floor (E2L9 94, E4L7's air tank 8), had arrived on every tick. Under water the height to the goal now counts in the progress measure on the last stretch, so the "as close as we can get" arrival does not fire while the bot sinks.

Tried and not kept: steering at the last node, not the goal, until a drop or jump that ends the path is done. Bots then took the 870-unit drop into E2L4's reactor pit for the devastator (4 more fall deaths in two seeds) and dumb seconds rose on E1L5 and E1L2.

All 41 maps, seeds 1 and 2, 9,000 ticks, 8 players:

| | fifteenth batch | sixteenth batch |
|---|---|---|
| stuck events / bot-min | 0.32 | 0.30 |
| stuck s / bot-min | 3.22 | 3.12 |
| dumb stuck s / bot-min | 0.64 | 0.57 |
| of which path | 0.55 | 0.50 |
| stranded s / bot-min | 0.31 | 0.30 |
| rooms visited % | 83.3 | 83.2 |
| items picked | 16,074 | 16,772 |
| kills | 6,189 | 6,252 |
| jump and crouch stuck events | 128 | 108 |
| failed plans, same component | 102 | 124 |
| dumb seconds of shrunk bots | 86 | 51 |
| dumb seconds on E2L7 | 1.39 | 0.91 |

Failed plans went up because a shrunk bot's plan to anything higher now fails, where before it was made and could not be walked.

Open: a shrunk bot should keep away from enemies (it is stepped on); its remaining dumb seconds (51) are mostly plans that fail; the drop link into E2L4's reactor pit should not be there or should be deadly; `NOTAKE` (`bot_debug 1`) lists what bots give up on (263 in 82 matches: a third respawn markers, the rest out of sight or under a walkway).

Determinism: E1L1, E2L4, E4L2, E3L2, E4L4, E2L9, E2L7.

### Rooms drawn over each other, swimmers under a side tunnel, a hole of no width (2026-12-26, seventeenth batch)

Where the sixteenth batch's 0.57 dumb seconds were: the worst sectors were E3L10 95 and 55, E2L1 4, E3L7 143, E3L11 200 and E2L7 403. Nine causes, six from those sectors and three that the batch's own sweep showed.

1. **Links into a copy of the room** (`Nav_OverlapsNode`). E3L10 and E2L11 draw several rooms at one spot and one height. A jump test that came down within its arrival radius of node B, one sector short of B's spot, had "landed" on B though B stands in another room's copy: 1,900 jump links on E3L10, 150 on E2L11, 1 on E4L2. Bots followed paths through a room they were not in and replanned twice a second. The test for "this is a copy, not the place" looked only at the sector the move ended in; the copy of B's spot can be in the sector beside it. Now: B's spot lies in the end sector or one of its wall neighbours, and B's own sector is not within two portals of the end sector. `tools/bottest/overlaplinks.py` lists such links in a dump.
2. **Trash cans with something in them** (`CANWITHSOMETHING` 1-4) have no CON actor: the game's own code breaks them at any hit. Their tops (31 units up, about 970 units across to getzrange) held nodes, which float once a can is shot (E3L11 200: 24 nodes with tall jumps onto ledge 202). They are break props now, hidden for the build and shot when in the way. One item on E3L11 that was "reached" only over a can's top no longer is.
3. **Swimmers held under a side tunnel's ceiling.** A swimmer is held 4 units under the lowest ceiling getzrange reports, and a wall neighbour counts while the eye is between its floor and ceiling: beside a tunnel or window with a lower ceiling a swimmer rising for the surface is pinned short of it for good (E3L7 143/147: bots at the same height with jump held until they drowned or were shot). The surface link's test probed once, at the node's swim height, which on a pool's floor is under the tunnel. It probes every 8 units up to the surface now; 407 surface links went on ten maps (E1L4 94, E4L9 105), and on E1L4 53 nodes left the main part (the strip under the windows 57-59), no spawn or item with them.
4. **Respawn markers are no goal.** The original scoring gave `RESPAWNMARKERGREEN` a point, so a bot went to stand at the marker of a thing it had seen taken, and a marker can stand where a player cannot (E2L1's atomic health, 64 units from a wall). A thing worth waiting for is waited for by its own sprite (`DukeBot_RespawnSlack`).
5. **A hole of no width in a sprite walkway.** From a point exactly on the line between two sectors getzrange can miss a floor sprite that lies across the line, and walk tests between nodes on a grid step onto such lines. On E2L7's grate bridge (402 into 403 at y 16896) the sweep fell through, walked on under the bridge and made a "drop" link. A player is across the line within a tick and never falls: bots ran along the bridge to the far end for the item below, "reached" the floor nodes from above (`Path_AtNodeHeight` takes the sector floor as well as the floor stood on) and ran back. On a walkway the sweep now looks again 8 units on and to each side before it believes a hole. 133 drops went (E2L7 104, E1L5 28).
6. **A drop needs somewhere to step off.** A walk that ends over its target, in the target's sector, is a drop (twelfth batch). Under an overhang that ends at a wall, or on a platform sprite wider than its sector, there is nowhere to fall: the walk goes on the same way for up to 512 units, and when the floor never falls away it is no link (`NAVFAIL_LAYER`). About 4,000 drops onto nodes under platforms went (E2L4 818, E4L2 408, E4L6 269). E4L4's platform 174 (a floor sprite about 2,200 units across on a pillar) is now what it is: reached by jetpack only, with no way down in the graph.
7. **The ledge guard's steer-back after a warp.** In the air over a deadly drop the guard steers back to the last safe ground (within three seconds of standing on it). After a fall through a sky warp that ground is where the fall began. With a teleport link as its waypoint the guard is off, but a bot whose plan changed on the way down got it: out of E4L11 399's sky over the platform 615 it steered "back" toward door 7, 14,000 units west, off the platform, and fell 1,300 units (five deaths in two seeds once the changed drop links made such changes of plan more frequent; one in the sweeps before). The steer-back now needs the safe ground within 1,024 units.
8. **The ledge guard on the last stretch to a node past a sprite's edge.** The build stands a player on a node with the game's own box (163 units), which rests on a floor sprite up to that far past its edge; the guard's probe is 32 wide and sees the drop. On E4L11's platform 615 the take-off nodes for the jump into window 405 stand 96 units past the sprite's edge: bots that now lived to stand there were braked 170 units short and hopped on the spot (62 dumb seconds in two seeds). A probe on the line to a planned walk's waypoint at the bot's own height, within the box's reach of the node and under 64 units off the line, is no danger. Only that last stretch: further back the straight line from where the bot stands is not the plan's.
9. **A crouched walk out of a window with a fall.** A crouch link that carries damage and ends more than 64 units under the bot's feet is a drop to the guard (E4L11: out of window 405 over 399, a bot stood crouched in the window, braked, until its stuck check fired).

Tried and not kept: in `Path_AtNodeHeight`, not taking the sector floor for the bot's height while it stands on a sprite (`p->spritebridge`). Dumb seconds on E2L7 went from 147 to 236 and on E4L9 from 78 to 174 in four seeds: on walkways and tables the follower relies on that clause.
 A second try, the sector floor only where the bot stands under 48 units over it, by the floor it stands on (`p->spritebridge` is not set on every tick a player stands on a sprite's edge): E4L11 399 went from 50 to 26 dumb seconds in one seed and E4L9 347 from 0 to 82. There a path leads over the top of a platform (sprites 600 and 601, 128 units up) by a drop to a floor node under it; counted as reached from on top, the bot goes on overhead to the item under the platform, does not get it and leaves; not counted, it stands over the node for good. Open: a drop whose target lies under the walkway it starts from is no drop (a narrow probe at the walk's end), and the follower must go on past a drop's target until it falls.

All 41 maps, seeds 1 and 2, 9,000 ticks, 8 players:

| | sixteenth batch | seventeenth batch |
|---|---|---|
| stuck events / bot-min | 0.30 | 0.27 |
| stuck s / bot-min | 3.12 | 3.16 |
| dumb stuck s / bot-min | 0.57 | 0.54 |
| of which path | 0.50 | 0.47 |
| of which door (a fair stop) | 0.15 | 0.19 |
| repaths / bot-min | 0.88 | 0.73 |
| stranded s / bot-min | 0.30 | 0.28 |
| rooms visited % | 83.2 | 83.7 |
| items picked | 16,772 | 16,815 |
| kills | 6,252 | 6,206 |
| fall deaths | 19 | 20 |
| failed plans, same component | 124 | 112 |
| path s / bot-min on E3L10 | 1.20 | 0.46 |
| on E3L7 | 1.01 | 0.30 |
| on E3L11 | 0.92 | 0.29 |
| on E2L11 | 0.55 | 0.25 |
| on E1L4 (the water level, below) | 0.44 | 1.25 |
| on E4L11 (platform 615, above) | 0.56 | 1.07 |
| on E1L5 | 0.38 | 0.89 |

Before the guard's steer-back fix the same sweep had 28 fall deaths (E4L11 12). On E1L5 one bot in one seed spent 25 seconds under an 84-unit jump in 378 (the most a player can jump); on E2L9, E4L9, E4L8 and E2L6 the path seconds are up by 0.2 to 0.35 with no one sector behind it. Drop links went from 326,902 to 322,745; the main component changed on four maps (E4L4 -41 nodes: platform 174; E4L11 +25; E3L2 -4; E3L4 -1).

Not in these numbers' favour: on E1L4 in seed 2 a shot in an underwater fight in 303 flipped a dip switch for the water level (SE31 with ACTIVATOR 110 in the dock's water sectors 333, 45, 1, 334 and their underwater parts). The graph is built at the low level; with the water 136 units higher bots waded over their nodes for the rest of the match, 88 dumb seconds. A player flips that switch on purpose. `tools/bottest/twostate.py` lists floors and ceilings an activator moves between two states with standing room in both: 44 groups on 24 maps (E1L4's water, E1L5's raised stairs, E1L6's 35 sectors, E4L11's 18). Links that depend on the state are the next larger piece of work.

The determinism review notes that the step-off test also runs in `BotNav_CanWalkTo` at run time, where a player standing in the way of its four steps makes a drop "no link" while there; the same on every peer.

Determinism: E1L1, E2L4, E4L2, E3L10, E2L11, E3L11, E3L7, E1L4, E2L7, E4L4; with the guard changes E1L1, E2L4, E4L2, E4L11, E2L7, E4L4, E4L8.

### Drops that are none, and who has reached a node from above (2026-12-26, eighteenth batch)

The two things left open by the seventeenth batch, and what it took to get them measured clean.

1. **Drops that no player falls** (`Nav_TestMoveInner`'s tail). A walk that ends above its target became a drop when, going on the same way, the floor fell away within 512 units. Two kinds passed that are none. A node on a platform and the node under it at the same spot were a drop of no length (279 zero-length links on 13 maps, 167 of them drops). And a target under the walkway itself: a narrow getzrange (walldist 4) at the walk's end now has to see a floor more than 24 units down, or the target lies under what the player stands on (E4L9 347: 52 drops from the platform's top to the floor nodes under it; E2L4 51/52: 451, a platform of sprites 128 units up with the room's floor nodes under it). 1,100 of 100,566 drops and 59 crouch links went on 12 maps (E2L4 465, E1L3 148, E2L6 95, E4L6 88, E4L2 71, E2L8 63, E4L9 55, E1L1 45, E4L11 40); no node left the main component but one on E4L2. `bot_nav_why` prints the probe as `under:`.

2. **A node on the sector's floor is not reached from a walkway of sprites** (`Path_AtNodeHeight`). The sector floor under the centre counted as the bot's height wherever it stood, which is right on a ledge's edge (the box rests on the ledge, the centre is past it) and wrong on a platform: from E4L11 399's platform 615, 628 units up, bots "reached" the floor nodes far below and ran about overhead. Now, more than 48 units over the sector floor, getzrange is asked what the bot stands on: a sector, and the old rule holds; a sprite, and it holds only where the graph has no floor at the bot's feet (no node within 24 units of its height and 320 of its spot, in its sector or the sprite's).

   Five other rules were tried first and measured worse, each for a reason worth keeping:
   - *Under 48 units over the sector floor, whatever is stood on*: a bot on a ledge's edge over a pocket (E4L9 453, the foot of two ledges in a corner) no longer reached the node below it.
   - *Any sprite*: bots stand on things the graph has no floor on. On E4L2 a bot landed on the top of a fence (sprite 367, bars 64 units high: a wall sprite's top is a floor to getzrange) and danced there, since its waypoints were all on the floor (23 dumb seconds in two seeds); another player's head is the same.
   - *Floor-aligned sprites only*: beside E4L9's platform the floor getzrange names is the top of the rail sprite 602 next to it, a wall sprite.
   - *Nodes at the feet in the bot's own sector only*: past a platform's edge the centre is in the next sector while the box is still on the platform, and the bot "reached" the node at the platform's foot, turned back for the next one under the platform and never fell (E4L9 347: 48 dumb seconds).
   - *A drop counts only once down, for every drop*: right for a deep one, but on a ledge 32 to 64 units high in a corner the bot crosses the pocket in a tick, is held up by the ledge beyond and stands over a node it now never reaches (drop stuck events 5 -> 21 on eight maps).

3. **A drop off a floor of sprites is taken by walking on** (`dropPast` in `BotPath_MoveToInner`). On a sprite's edge nothing says "past the edge" until the box is clear, and a node at the platform's foot is within the box's reach of the edge: a bot stood over it, or fell a few units, steered back at it and was caught by the edge again (E4L9 343, off platform 347's east side, time after time). For a drop whose take-off node stands on a sprite the steer point is 256 units on past the node the way the link goes, while the floor under the bot is still more than 24 units over the node; arrived at that point with a floor still under it, the bot goes on with its plan. Off a ledge of sectors nothing changes.

4. **A grate lying flat at the feet is no fan in the way** (`Path_BlockingFan`). The look-ahead clipmove uses the step height of a walk (20 units), under which a crouched eye (18 units up) is inside a floor sprite's band: in E2L7 294's vent tube a bot shot out its own floor grate 218, could not cross the hole and ran to and fro for 100 seconds.

Results, 41 maps, seeds 1 and 2, against the seventeenth batch:

| | seventeenth batch | eighteenth batch |
|---|---|---|
| stuck events / bot-min | 0.27 | 0.26 |
| stuck s / bot-min | 3.16 | 3.23 |
| dumb stuck s / bot-min | 0.54 | 0.52 |
| of which path | 0.47 | 0.45 |
| of which door (a fair stop) | 0.19 | 0.27 |
| repaths / bot-min | 0.73 | 0.78 |
| stranded s / bot-min | 0.28 | 0.30 |
| rooms visited % | 83.7 | 83.3 |
| items picked | 16,815 | 16,980 |
| kills | 6,206 | 6,262 |
| fall deaths | 20 | 14 |
| suicides | 200 | 180 |
| failed plans, same component | 112 | 113 |
| path s / bot-min on E4L11 | 1.07 | 0.52 |
| on E1L5 | 0.89 | 0.46 |
| on E2L1 | 1.15 | 0.82 |
| on E2L7 | 0.78 | 0.58 |
| on E1L3 (below) | 0.63 | 1.04 |
| on E2L2 (the train, 157) | 0.70 | 0.95 |
| on E3L11 | 0.29 | 0.51 |

A small gain in the numbers and a cleaner graph. What the sweep turned up, all of it there before and open:

- **E1L3 306**: a swing "door" that is a slab of floor 512 by 1,024, 16 units over the room's, lying in front of the mouth of the secret crawl space 379 (28 units high) until it is turned away. The graph has nodes where the slab lies at rest (built with the door turned). A bot that is on the slab while it is shut pushes at the mouth for good: from 16 units up a crouched eye is over the crawl space's ceiling, and Use from there finds sector 379's tag, not the slab's. It has to step off, press Use at the slab and keep clear while it turns. 3 stuck events before, 15 now by the luck of the match.
- **E4L1 335**: the dip switch 155 for the force fields 228 and 230 lies down a steep chute; its stand node is at the chute's top, from where the build's lowest Use probe touches the sprite's top edge and no press in the game does. A bot presses twice, misses, and waits out the detour's 30 seconds (78 "door" seconds in two seeds before, 197 now: most of the rise in door seconds).
- **E2L4 285**: a bot on the reactor pit's rim, its centre over the pit, counts the drop's node on the pit's floor as reached and then "walks" the pit's floor from up on the rim, held by the ledge guard. A deep drop should count only once down; a low one in a pocket must not (above).
- The idle player 0 of the test harness is stood on by bots now and then; with the "any sprite" rule that showed as a hot spot.

Determinism: E1L1, E2L4, E4L2, E4L9, E4L11, E2L7, E1L3. The review found no hazard; it notes that during a final drop `waypointDist` is the distance to the point past the node, not to the goal.

#### Two of those spots, fixed the same day

- **E4L1's buried switch.** Dip switch 155 (force fields 228 and 230) ends level with the top of the low pad 335 it is sunk in: its top is 2 units over the floor of the one node whose height made a crouched player's lowest Use probe (2 units up) touch its top edge, so `Nav_SpriteUseReach` called it in reach and the stand node was taken without a Use test. No press from there lands (the pad slopes and the bot rests higher). A top under 3 units over the floor is now in the floor (`Nav_SpriteUseReach`, `Path_SwitchUseReach`); the far search then finds node 9480 in the corridor 225, 574 units off and lower, from where one crouched press works. It is the only switch of all 41 maps whose stand node changed.
- **E1L3's slab.** Every walk link onto the slab's place carries the door, so a bot opens it from outside before it walks on; a bot is on top of it only when someone shut it under way, or it came down on it. Use works a swing door only from outside its sector (P_CheckSectors takes the player's own sector only for lifts), and the panel does not turn with a player at its walls. A bot in a shut swing door's sector whose link ends lower than the panel's floor steps off away from where the link leads, facing it, and presses once outside. Not in a pen that is a swing door (E3L7 62/63: the floor inside is the lower one, and the way out is over the rim).

41 maps, two seeds: 39 maps play tick for tick as before. On the two: door seconds 1.78 -> 0.10 per bot-minute, dumb seconds 0.82 -> 0.59, stuck events on the slab 15 -> 2, one more secret found on E1L3. Over all maps door seconds 0.27 -> 0.19, dumb 0.52 -> 0.51.

**Tried and not kept: a pit is reached only once down.** For E2L4 285: on a sector's ledge more than 96 units over the floor under the centre, `Path_AtNodeHeight` said no, and `dropPast` steered such drops on past their node. Without the steering, drop stuck events went 51 -> 303 (a node at the foot of a wall is within the box's reach of the rim, so the bot stops over it and never falls: the reason the lenient rule exists). With it they went to 34, but fall deaths rose 14 -> 24 and stranded seconds on E1L2, E3L1 and E2L4, and dumb seconds did not move. On E2L4 the bots held on the rim before were on a plan through the reactor pit (its floor hurts, and 900 units down): with the rule they went in. The fault there is the plan, not the arrival.

Determinism: E1L1, E2L4, E4L2, E1L3, E4L1.

### Nodes on floors a switch moves (2026-12-26, nineteenth batch)

A floor that an ACTIVATOR moves between two heights with room to stand at both is no door, so the graph was built with it where the map has it and knew nothing of its other state (`twostate.py`: 44 groups on 20 maps). The worst was E1L4's dock: the water in 333, 45, 1 and 334 rises 136 units when either dip switch (116, 303) is flipped, which a stray shot does. From then on every bot in the water waded 136 units over its nodes and reached none: 44 dumb seconds in one match, from tick 330 to its end.

The nodes that stand on such a floor now follow it. `Nav_IndexFloats` (after the world is restored) lists the sectors (an SE31 floor mover with an activator; no door, lift, one-shot room or sector that turns or travels, whose frame moves its nodes already), flags their nodes that stand on the sector's floor `NNF_FLOAT` and notes the floor's height; `BotNav_UpdateFloats`, once a tick before any bot thinks, moves those nodes by as much as the floor has moved. 51 sectors on 14 maps (E1L5 13, E1L3 9, E1L6 5). The floats are moved before the frames each tick, since the frames pair their links by node height. It is the first time the graph changes after the build: from sector heights only, which every peer has alike.

The links stay as built. What the other state opens is not known (the dock's ledges are 4 and 8 units over the raised water: a way out the graph does not have), and what it shuts a bot finds the hard way. A floor a MASTERSWITCH moves once is left alone: E3L9's pit 7, with a spawn at its bottom and its own touchplate, rises 508 units into the arena's floor, and a bot on it plans from the arena's nodes around it only while the pit's own nodes are far below (with them level: 39 failed plans, the pit's only links out being jetpack links). It should be a one-shot room; its sector lotag 3 keeps it from being one.

41 maps, two seeds, against the commit before: five maps play differently.

| | before | floating nodes |
|---|---|---|
| dumb stuck s / bot-min, all maps | 0.51 | 0.50 |
| stuck events / bot-min, all maps | 0.25 | 0.24 |
| goals failed | 180 | 169 |
| E1L4: stuck events / bot-min | 0.81 | 0.38 |
| E1L4: dumb stuck s / bot-min | 1.14 | 0.40 |
| E1L4: items picked | +16 | |
| E4L9: dumb stuck s / bot-min | 0.71 | 0.60 |
| E1L5: dumb stuck s / bot-min (none of it in its 13 such sectors) | 0.51 | 0.70 |

Determinism: E1L1, E2L4, E4L2, E1L4 (seed 2, the water rises at tick 300), E1L5.

### A train that stands on its track's nodes, and a platform that has yet to come down (2026-12-26, twentieth batch)

**E2L2's shuttle (car 157).** The top dumb spot after the nineteenth batch: 27 seconds in two matches, bots in the car pushing at a pillar. The car's touchplate fires once, so the train makes one ride and then stands at the far station for good, on top of the track's own nodes (sector 184, sampled with the car away). A bot in the car is 8 units over those nodes, near enough to start from them, and their links know nothing of the car: its long sides are blocking window walls, and it is open only at the front, between two pillars. The first idea, that the run-time pairs between car nodes and fixed nodes went through the walls, was wrong (a wall test there changed nothing): the bots never used the car's nodes at all.

Now a train's walls count for the fixed nodes around it (`BotNav_TrainBlocks`): a fixed node within a player's clip distance of a wall of the car that a player cannot pass (solid, or blocking) is out of use while the train is there, as a start node (`BotNav_NearestNodesEx`), as a link's end and as a partner across the car's edge, and a stored link between two fixed nodes is refused while such a wall lies between its ends (`Path_FrameLinkOk`). The nodes under the car that are clear of its walls stay: they are places inside the car, and the way out of its front onto the platform 255 runs over them. Pairs across the car's edge and the stops the trap search pairs at get the same wall test (`BotNav_FrameWallBetween`). Turning sectors are left alone.

**E3L6's platform 68.** The sweep for the above showed one bot jumping at the platform from the track for 27 seconds. The platform is a one-shot room: it stands 128 units over the track until touchplate 5534 lowers it, and the graph is built with it down. The 457 jump links onto it carry it as their door and are shut until then, but 36 more pass the C-9 wall 81 on their way, kept that as their one door, and were open as soon as 81 was. A link that ends in a one-shot room which has yet to arrive is now shut whatever door it carries (`Path_LinkUsable`).

41 maps, two seeds, against the nineteenth batch: only these two maps play differently.

| | before | after |
|---|---|---|
| dumb stuck s / bot-min, all maps | 0.50 | 0.48 |
| stuck events / bot-min, all maps | 0.24 | 0.23 |
| repaths / bot-min, all maps | 0.77 | 0.72 |
| E2L2: stuck events / bot-min | 0.49 | 0.10 |
| E2L2: dumb stuck s / bot-min | 1.05 | 0.57 |
| E2L2: dumb seconds in the car (4 seeds) | 16 | 0 |
| E3L6: stuck events / bot-min | 0.68 | 0.48 |

E2L2's items picked fell by about 5 % over four seeds (1,059 to 1,007): bots held up in the car had been taking its ammo and cola at every respawn.

Determinism: E1L1, E2L4, E4L2, E2L2, E3L6.


### Jumps up from a steep ramp (2026-12-26, twenty-first batch)

**E1L5's ramp 282.** The top dumb spot after the twentieth batch (15 seconds in two matches): bots jumping again and again at the rim 256 beside a ramp that falls 7 in 8, far down the ramp from where their jump link begins. The links are sound (69 to 75 units up, proven from the node), but a trace showed what a bot made of one: it reached the take-off node at a run, pressed jump on the spot, and went on downhill. A take-off while running down a slope is no jump (the game takes its falling branch), so the bot dropped along the ramp with the key held, landed 320 units on, 21 units lower, and jumped from there: 38 units short. Then again from where it stalled at the wall.

Now an upward jump of 48 units or more from a node on a steep floor (`BotNav_SteepFloor`: a slope of 1 in 4 or more) is taken as tall jumps are: from within 24 units of the node, nearly standing still, the eye at rest, and a bot elsewhere in the node's sector walks back to it (`steep` in `case NL_JUMP`).

Tried on the way and dropped: testing such jumps at the build from the lowest spot 24 units around the node. On a slope 24 units of ground are a unit and a half of height, so it removed 18 links on 7 maps and nothing else; and the rule with no lower bound on the jump's height, which made bots stop before every hop off a ramp (23 maps played differently, no gain).

| | before | after |
|---|---|---|
| E1L5: stuck jumps off ramp 282 (`STUCKJ`, 4 seeds) | 12 | 0 |
| E1L5: stuck events / bot-min (4 seeds) | 0.20 | 0.14 |
| stuck jumps from steep floors, all maps (2 seeds) | 16 | 9 |
| dumb stuck s / bot-min, all maps | 0.48 | 0.51 |
| stuck events / bot-min, all maps | 0.23 | 0.24 |

17 maps play differently and the all-maps figures are within their noise: the rise is two old open spots that got more of the luck this time (E4L11's sky platform 399, 27 seconds; E3L11's teleporter links out of 167, 10 to 25 seconds), neither on a ramp.

Determinism: E1L1, E2L4, E4L2, E1L5.

### Warps a player falls into: stay on the way in (2026-12-26, twenty-second batch)

**E3L11's pit 62.** An octagonal pit in the yard 167, 256 units deep, with a warp at its bottom to the pool 65; the links into it start at nodes on the yard's floor up to 925 units from the warp. Bots twitched at its rim for seconds (10 to 25 dumb seconds in two matches, more with every bot that came out of a fight there). Two causes in the follower's steering for such a waypoint:

- Within 128 units of the start node it steered for the warp, further off and still nearer the start node than the far node it steered back to the start node. A bot that set out slowly left the 128 units long before it was nearer the far node, was sent back, then on again: forward and back every tick. Now a bot that has set out for a waypoint's warp stays on the way (`BotPath_t.warpCur`, `warpTick`: that waypoint of that plan), while within 640 units of the start node.
- Nearer the far node it steered for that node's spot. The far node lies in the pool, at the same place on the map as the pit, and its spot is 160 units in from two of the pit's walls: within the reach of the player's box (163), so the yard's floor held the bot up "over" the pit, walking to and fro across the spot. Now a bot on the warp's side (in the warp's sector or the start node's) steers for the warp's effector there, never for the far node's spot (`fallIn` in `BotPath_MoveToInner`).

41 maps, two seeds, against the twenty-first batch: four maps play differently.

| | before | after |
|---|---|---|
| stuck events on teleport links, all maps | 14 | 4 |
| E3L11: stuck events / bot-min (4 seeds) | 0.40 | 0.14 |
| E3L11: dumb stuck s / bot-min (4 seeds) | 0.69 | 0.28 |
| E3L11: items picked (4 seeds) | 338 | 373 |
| E3L10: stuck events (2 seeds) | 14 | 6 |
| E2L9: stuck events (2 seeds) | 13 | 5 |
| E4L11: dumb seconds (2 seeds; 34 of them on the sky platform 399, open) | 63 | 84 |
| dumb stuck s / bot-min, all maps | 0.51 | 0.51 |
| repaths / bot-min, all maps | 0.73 | 0.70 |

Determinism: E1L1, E2L4, E4L2, E3L11, E4L11 (seed 2).

### A planned walk along a rim (2026-12-26, twenty-third batch)

**E4L11's sky platform in 399.** The largest dumb spot left (34 seconds in two matches, one bot for 30 of them). The platform is a floor sprite 628 units up; the nodes a bot takes off from for the window 405 stand off its corner, the player's box still on the sprite. A bot that came down out of the sky on the platform's west rim (its centre 123 units past the edge) had a planned walk along the rim to such a node, 270 units on. The ledge guard's probes are 32 wide: on a rim every one of them sees the drop, the way along the rim too, and the last safe ground (before the fall through the sky) was far off, so the guard reversed the input whichever way the bot moved: forward one tick, back the next, 20 units to and fro.

Now a walk whose waypoint is itself over the drop to the probe, planned at the bot's own height by a bot that stands on a rim, is the plan's all the way (`rimWalk` in `BotPath_LedgeGuard`): probes toward the node (within about 27 degrees of the line) are no danger, and probes past the node none while the bot could still stop by it (three times its speed within the distance plus 32).

41 maps, two seeds, against the twenty-second batch: only E4L11 plays differently.

| | before | after |
|---|---|---|
| E4L11: dumb stuck seconds (2 seeds) | 84 | 49 |
| E4L11: stuck events (2 seeds) | 42 | 19 |
| fall deaths, all maps (2 seeds) | 22 | 20 |
| dumb stuck s / bot-min, all maps | 0.51 | 0.49 |
| stuck events / bot-min, all maps | 0.23 | 0.22 |

E2L4 (the reactor pit's rim, 286) and E4L8 (the slime pool's rim) play exactly as before: no bot there walks from a rim to a rim node.

Determinism: E1L1, E2L4, E4L2, E4L11.

## Where things stand (2026-12-26)

Read this section first. The dated sections above are the record of how the bot got here; this one says where it is, what is open and how to pick the work up. Replace it, rather than adding another, when the picture changes.

**The goal.** A bot that plays all 41 Atomic maps (Dukematch, items respawn, monsters off) without visible dumb moments: stuck, stranded, drowning, indecision. Navigation first, combat second. Each fix is measured, checked for determinism, committed and pushed. The user set the direction on 2026-12-08 ("keep iterating until you think it's competent enough") and on 2026-12-25 left the choice of goal and of the next step to the agent; they are asked only for map knowledge, clip reviews and, at the end, the netgame test on their PC.

**The code.** Head is `85bf331` on `ccr-47917a30-pss4h1`; the Windows build passes. The work was paused by the user on 2026-12-26 with a clean tree.

**The numbers.** 41 maps, 8 players, 5 minutes a map, seeds 1 and 2, mean of the two (the code of `85bf331`):

| metric | value |
|---|---|
| stuck events / bot-min | 0.22 |
| stuck s / bot-min | 3.03 |
| of which fair stops: fight 1.05, wait 0.76, turn 0.32, lift 0.19, door 0.18, blast 0.04 | 2.54 |
| of which dumb: path 0.42, noplan 0.07, noway 0.00 | 0.49 |
| repaths / bot-min | 0.69 |
| stranded s / bot-min | 0.29 |
| rooms visited | 83.2 % |
| items a bot can reach | 84.0 % |
| fall deaths, a seed | 20 |
| kills / bot-min | 5.26 |
| suicides, a seed (of 6,508 deaths) | 191 |
| pistol's share of the damage dealt | 72 % |
| enemy in sight with boot or pistol in hand | 78.8 % |
| lives that get a real gun | 31.8 % |
| errors | 0 |

For scale: the dumb figure was 2.19 for path following alone on 2026-12-09. The definitions changed twice since (falls and dives are movement since 2026-12-25; `wait` and `turn` are classes of their own), so only reports made with the same test compare.

**What the dumb seconds are now.** 1,194 in the two seeds, about 0.7 % of the bots' time, and spread flat: path following 947 (no spot over 15), no plan 159 (no spot over 3), partial plans 79. The largest spots, in seconds over both seeds: E2L4 286 15, E3L1 241 15, E1L2 155 12, E2L1 20 12, E4L11 208 11, E2L9 60 10, E4L3 187 10, E2L6 307 9, E3L5 57 9, E4L8 176 9, E1L3 210 9, E2L1 13 8, E4L2 181 8, E4L9 617 8, E3L2 85 7.

What follows from that: no single spot is worth more than about a hundredth of the dumb time, so spot fixes pay less each time. The classes the stuck figure does not show weigh more now:
- indecision (`FLIP` and `DITHER` with `bot_debug 2`; the user ranks visible indecision as high as stuck time), not yet measured across the maps;
- stranded time (0.29 s per bot-minute) and bots that drown or sit in a trap pool;
- combat: the pistol does 72 % of the damage and only a third of lives get a real gun;
- a fresh batch of clips for the user to review, since the last review was on 2026-12-10.

**In progress: E3L1 241 (task open, no code changed).** Sector 241 is shallow water with a flat floor at z 10240. Its east wall at x 27136 borders the sloped banks 309 and 221. A column of 241's nodes stands at x 26976, 160 units from that wall, at heights from 8 to 76 units over the water's floor: getzrange's box reaches the bank from there, so the nodes took the bank's height. Every dumb second in 241 has the bot at x 26971, 165 from the wall, with one of those nodes as its waypoint, a few units away and 29 to 63 units higher. `bot_nav_why n11725 n11992` passes both the walk and the jump from a water node to a bank-height node. This looks like the shallow-water case of 2026-12-09 (pushmove holds a wader off a ledge more than a curb high, the walk sweep does not, and getzrange gives the ledge's floor from the water), in a place where the hop at a pool's rim does not get the bot up. Not yet confirmed: no bot has been traced tick by tick there. Do that first (`bot_trace` on a bot from a `STUCKW` line in 241).

**Open spots**, none over 15 dumb seconds in two seeds:
- E2L4 286/285: the reactor pit's rim, and plans that run through the pit. Counting the pit as reached only once down sent bots in (eighteenth batch).
- E1L2 155/185/84. E2L1 20/275/13 and falls in 307. E4L11 208/483. E2L9 60. E4L3 187. E2L6 307/16/287. E3L5 57. E4L8 176. E1L3 210/55. E4L2 181. E4L9 617. E1L5 186/378/256. E3L2 85. E3L10 77/64. E4L6 328. E4L5 492. E2L2 241 and its bridge detours that fail to plan. E2L8 539/438. E4L1 152. E1L6 7/5. E1L4 509. E4L4 100/155/119/208.
- E3L11 62/218, and a bot that dives from 65 into 67 and is back in 65 two ticks later (seen once, not looked into).
- E4L4's booth counters: a bot that jumps onto the lip in a fight is pinned there.
- E4L8's slime pool 171: a trap; bots that fall in swim until the slime kills them.
- E3L1 64: bots confined. E4L2: the secret behind cage 68. E3L3: detours for card switches.
- E1L5 cave 409: links that exist only with a bridge turned or stairs raised.
- Bots that fail every plan from where they stand: E3L3 91, E3L2 91, E4L3 57/255/199/283.
- E2L5's stretch bridge: no start node on the bridge when it is out. Track sectors under a train parked at the build are not sampled.
- `AIRTANK` is scored while the scuba gear is full. A shrunk bot does not keep away from enemies.

**Open features** (the user's list of 2026-12-09, and what came up since):
- Puzzle solving: combinations, dials, switches on risers, swim switches, fence doors and shut-in players are done. Left: the E1L5 cave, card-switch detours.
- Route diversity: done.
- Jetpack usage: partly there, never measured. A bot goes for a jetpack as an item, A* plans through jetpack links while the fuel lasts (with a reserve), and a bot in a trap region with fuel for the flight out takes it. Open: how often any of that happens in a match, and using it to break a fall or in a fight.
- Weapon diversity: started; see the numbers above.
- Item usage (medkit, steroids, holoduke, boots, scuba, night vision): not started.
- Air-aware swimming (surface before drowning): not started.
- Exploring bots that aim for rooms no bot has entered: not started.
- Shatter frozen enemies: written, not measured, not committed. The change is small: a frozen player (no health, palette 1, visible) stays a target, and a bot with anything but a pistol, shotgun or chaingun in hand runs in for the kick. It needs `/abtest`.

**Not tested here.** A real netgame: the sandbox has no IPv6. Lockstep safety rests on the determinism script and the reviewer; the user tests sync on their PC when the bot is finished.

**Asked of the user, not blocking:** whether E4L8's slime pool with the turning arms has a way out, and how the secret behind E4L2's dog cages opens.

**How to pick the work up.**
1. `git log --oneline | head` and this section. Check that `/root/gamedata/extract/duke3d.grp` is there (`CLAUDE.md`, "Game data").
2. Build, then make the baseline the next change is measured against: `SEEDS="1 2" JOBS=4 tools/bottest/logsweep.sh 9000 8` into a fresh `LOGOUT`, and keep a copy of the binary. Scratch folders from earlier sessions are gone.
3. `python3 -I tools/bottest/stuckwhy.py <s1> <s2> --top 15` for the spots; `clipfind.py` for moments worth filming.
4. One spot or one class at a time: read the field notes for its mechanic (`docs/bot-field-notes.md`), replay with a per-tick trace before changing anything, measure with `mapab.sh` on the map and a two-seed sweep of all maps, then `/botcommit`.
5. Write what was learned: a dated section here, a note under its topic in the field notes, and this section's numbers and lists.
