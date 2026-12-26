# Navigation roadmap: from good to near-perfect (2026-12-08)

> This is the roadmap as written on 2026-12-08, kept as the baseline. Most of it has been worked through since. The current numbers and open list are in the last section of `docs/superpowers/specs/2026-11-27-dukebot-navigation-design.md`.

How this was made:
- A fresh baseline sweep of HEAD (`ab85b02`): 2 seeds, 41 maps, 8 bots, 5 min, monsters off.
- Five code investigations: graph coverage, link execution, the dynamic world, recovery, measurement.
- A survey of other FPS bots, in `reports/FPS bot navigation techniques.md`.
- An independent check of every key claim below, by a reviewer told to try to refute it. Each item says what that check found.

Scratch analysis files (`/tmp/.../scratchpad/ana`, `verify`) do not survive the session; the numbers that matter are copied here.

## Where we stand

**Baseline** (mean of 2 seeds):

| Metric | Value |
|---|---|
| Stuck events per bot-minute | 3.59 |
| Stuck seconds per bot-minute | 8.9 |
| Stranded seconds per bot-minute | 4.2 |
| Item reach | 78.5% |
| Rooms visited | 76.4% |
| Errors | 0 |

Several design-doc figures are out of date. PR #1 merged 8 nav commits the doc does not describe: force fields, sliding and swing doors, crawlspaces, low water gaps, and strip bridging.

**Compared with other bots, the graph is not the weak point.** Our links are proven by an exact integer copy of the player physics. That is stronger than:
- Quake III's float predictor;
- Counter-Strike's and NextBot's hull traces;
- any engine navmesh's off-mesh links.

No earlier Build-engine bot was lockstep-safe: the 1996 dukebot ran only on a single machine, and NetDuke32's own attempt is commented out as "Desynchronized".

**The gap is execution and measurement.** `BotSim` never runs during play (`bot_path.cpp` and `dukebot.cpp` have 0 calls), so every link is followed by open-loop steering.

## Tier 0: bugs found in this review (cheap, deterministic; do first)

1. **A bot ended the round.**
   - On E4L8 (seed 1) a bot pressed nuke button sprite 911 at tick 794, and E4L9 loaded. This happened in 8 of 8 reruns.
   - Cause: `Path_SafeToUse`'s nearby-button backstop walks `STAT_ACTOR`, but nuke buttons are in `STAT_MISC`. The neartag probe also runs from the position before the tick's move.
   - Side effect: the base-s1 E4L8 report actually holds E4L9 data.
   - Verdict: confirmed.
2. **About 25% of STUCK events are false alarms.**
   - `Path_SkipAhead` moves `bp->cur` without re-baselining `progressDist`, so a bot running at full speed "stalls" after 45 ticks.
   - Traced on 16 maps: 537 of 1,599 events were certainly false, and 92 of 116 on E3L9.
   - Each false event charges a link the bot never tried. Three of them block that link, or a whole sector pair, for every bot for 60–300 s.
   - Fix: re-baseline progress when skip-ahead moves the waypoint.
   - Verdict: confirmed. Fix this before trusting any stuck-category ranking.
3. **Bots stand still with no valid plan.** PLANFAIL inside the same component left one bot idle for 49.6 s on E2L1 and another for 220 stuck-seconds on E4L7. STUCK events never record it.
4. **Train nodes hide traps** (`Nav_ComputeTraps` seeds every train frame node as reachable).
   - On E2L4, region 61 (3 spawn ledges and the FLOORPLASMA pit) has links in but none out. 44 of E2L4's 53 world deaths per 5 min (seed 1) happen in that pit.
   - The trains are modelled at the plasma floor; the surfaces players actually ride are blocking floor sprites.
   - Also: the doc's "~85 non-frag deaths" counts suicides twice. The true figure is 53 and 37 world deaths for the two seeds.
5. **Lift ride cost is about 4x too high.** The cost ignores `TICSPERFRAME`: the engine moves lifts `extra*4` units per tick.
   - It changes routes on only 6 maps (detours of at most 5.6 s, about 2% of routes there).
   - It makes items past a lift look a median 3 s (up to 20 s) further away.
   - Fix: replace it with the move time plus a wait term based on where the lift is now. Removing the 4x alone would hide the missing wait term.
6. **Smaller fixes:**
   - Force fields: only the first wall segment is indexed (`bot_nav.cpp:493`), which breaks E2L2's lotag-83 field.
   - The jump-link `upward` test differs from the builder's rule (from the determinism review).
   - Two bots pressing Use on the same tick cancel each other on toggle doors. This is rare (about 0.4% of STUCK events).
   - Lift waits have no cap.
   - Switch detours fail silently for up to 30 s, repeatedly: about 55 s on E4L11.

## Tier 1: "proof == execution", using the physics copy during play

Measured cost: about 1.5 µs per `BotSim_Step` (median over maps; range 0.5–2.8, up to 4 at hard spots). A 32-tick rollout is about 50 µs. Budget in steps, not time.
- A few rollouts per bot per tick are affordable: 0.4–1 ms per tick for 8 bots.
- Full-time model-predictive control is not: about 0.84 ms per tick for 8 bots, more than all current think time.

Pieces, in order:
1. **Link entry gate.** Before committing to a jump, crouch, drop, dive, surface or teleport link, re-prove it with `BotSim` from the bot's real state. If it fails, settle back to the proof's start state and replay the proof's inputs.
   - Quake III did this check during play (`be_ai_move.c`: a 3 s prediction before every jump).
   - Target: link-JUMP 7.9%, CROUCH 7.4%, SWIM 9.9% of stuck events.
   - It also allows bringing back "jumps everywhere". In `825c6cd` that gave +5 spawns in the main component and +79 reachable items, but it was rolled back because of extra stuck events.
2. **Velocity-tracking steering.**
   - Choose the input whose predicted next velocity matches the desired one, slowing for corners, and accept a waypoint once the bot's movement has swept past it.
   - Simulated overshoot on a 90° turn at full speed: 520 → about 233 units, and under 100 with braking.
   - Target: strafe drift and pushing-wall.
3. **Swim depth control** to the clipmove 20-unit step window, and steering toward pre-warp targets for transports.
4. **Diagnose stuck events by re-simulating.** Replay the last ticks in `BotSim`.
   - If the replay also fails, the link or plan is bad: penalise it.
   - If the replay succeeds, something dynamic (a player, door or mover) was in the way: don't poison a good link.
   - Then choose an escape by trying a few moves in `BotSim`, instead of a fixed hop.
5. **Keep links atomic.** Combat strafing must not override the bot in the middle of a link.

## Tier 2: measure "near-perfect" exactly, not through chaotic matches

Match sweeps can only detect changes of about 4–6% in stuck metrics, even with 4 seeds.
- **`bot_linktest`:** run every link class in the real engine, with the real follower, from several start states. The output is a list of failing links instead of an average.
- **`bot_battery`:** a fixed trial set with no opponents, from every spawn to every item and back, using `bot_goto`. It measures success and path efficiency (SPL). Target: at least 99% success and SPL of at least 0.85.
- **Honest denominators:**
  - Drop sealed sectors from the reach percentages: 9.9% of nodes are in sectors no spawn can reach.
  - Re-rank the barrier list: 406 of the 417 "blockwall" border directions are permanently solid. They are correct non-links, not gaps.
- **North-star metric: lost-time share**, (stuck seconds + stranded seconds) / alive time. It is about 22% today; the target is 2% or less. Compare by map with confidence intervals. Also split waits by cause.
- **Run validity:** a run that ends its level early must fail loudly, and reports must be labelled with the right map.

## Tier 3: the moving world as small state machines

- **Warp elevators** (ST15/SE17): 14 pairs on 8 maps, not modelled at all. Model them as two-way teleports with a short delay.
- **Sliding doors (ST9/ST26):** 16 of 23 have no links across. On E2L4 they free 3 spawn ledges.
- **Trains (SE30):** model them as two-stop lifts that run between their locators. Replace the blanket train seed in the trap rule.
- **Floors with two states:** 202 SE31 floors and 54 ST30 bridges have about 62k links that assume one height. Model them as remote lifts.
- **Then:**
  - a time-dependent earliest-arrival A* with predictors for each mover, using only synced effector state;
  - reservations with rotating priority for lifts and doors that take one player at a time;
  - yielding at chokepoints.

## Tier 4: game-rule option for spawns (the user's call)

90–94% of stranded time comes from spawning in a trapped region. 10 maps have trapped spawns, including E1L2, E2L2 and E4L7 with 3 each.
- **The rule:** remap a bot's respawn away from trapped spawn points.
  - Keep the single `krand()` call so humans' spawns are unchanged, and remap using the bot's own seed.
  - Estimated effect: stranded time 4.2 → about 1.0 s per bot-minute. Including the first spawn, about 0.3.
- **Caveat:** it treats the symptom. Joining the regions (Tier 3, plus puzzle questions to the user for E1L2, E2L2, E1L3 and E4L7) is the cure.

## Not recommended

- **Navmesh / Recast:** our graph is already more exact, and it uses floats.
- **Hierarchical routing:** there is no CPU problem to solve.
- **Runtime reinforcement learning:** float inference isn't reproducible across machines, and the best learned navigation reaches only about 90% success. An offline Go-Explore-style trap finder is fine.
- **ORCA / DetourCrowd:** floats, and they are built for crowds.
- **Teleport or take-off-speed cheats.**
